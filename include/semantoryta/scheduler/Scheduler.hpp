#pragma once
// 스크립트 스케줄러 (Scheduler · Coroutine · Async 모듈). docs/API.md "Scheduler".
//
// 한 프레임 (frame(dt)) 의 차례 — 결정적이다 (같은 입력 · 같은 순서):
//   1. 시간 진행 (제어된 시간 원천: 스케줄러 시계는 dt 의 합. 실제 시스템 시간을 보지 않는다)
//   2. 때가 된 작업 (지연 · 주기 · 코루틴 재개) — (실행 시각, 우선순위 큰 것, 작업 번호) 순
//   3. 고정 틱 (누산기: fixedStep 마다 onFixedUpdate, 프레임당 maxFixedStepsPerFrame 까지)
//   4. onUpdate → onLateUpdate — 인스턴스 (우선순위 큰 것, 인스턴스 번호) 순
//   5. 지연 이벤트 큐 배달 (EventBus::dispatchQueued)
//
// 이벤트 기반 실행 · 잠: 인스턴스는 그 콜백 (onUpdate 등) 이 있을 때만 그 단계에 부른다. sleep(id, s) · sleepUntilEvent
// 로 재운 인스턴스는 깨어날 때까지 건너뛴다 (수만 개 인스턴스 중 일하는 것만 돈다).
//
// 예산: frameBudgetMs > 0 이면 onUpdate 단계에서 예산을 넘긴 뒤의 인스턴스는 다음 프레임으로 미룬다 (돌아가며 시작점을
// 옮겨 굶는 인스턴스가 없게). 결정적 모드에서는 예산 (벽시계) 을 쓰지 않는다 — Runtime 이 0 으로 강제.
//
// 병렬: workerThreads > 0 이고 백엔드에 ParallelContexts 가 있으면 onUpdate 단계를 컨텍스트 단위로 나누어 병렬로 돌린다
// (한 컨텍스트 안은 늘 한 스레드 — 언어 런타임의 스레드 안전성을 깨지 않는다). 그 동안 스크립트의 이벤트 발행은 지연
// 큐로 간다.
//
// 코루틴: startCoroutine 이 만든 코루틴은 yield 값으로 다음 재개를 정한다:
//   nil/Null          → 다음 프레임
//   숫자 s            → s 초 뒤 (스케줄러 시계)
//   {event = "name"}  → 그 이벤트가 버스에 발행될 때 (재개 인자 = payload)
// 다른 언어의 코루틴 기능을 에뮬레이션하지 않는다 — 백엔드가 Capability::Coroutine 이 없으면 Unsupported.
//
// 스레드: frame · schedule · cancel 은 런타임 소유 스레드에서. CancellationToken::cancel 은 어느 스레드에서나.

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <semantoryta/backend/Backend.hpp>
#include <semantoryta/event/EventBus.hpp>
#include <semantoryta/lifecycle/Lifecycle.hpp>

namespace semantoryta {

class Runtime;
class Context;
class ScriptInstance;

class CancellationToken {
public:
    CancellationToken() : m_flag(std::make_shared<std::atomic<bool>>(false)) {}
    void cancel() const noexcept { m_flag->store(true, std::memory_order_release); }
    [[nodiscard]] bool cancelled() const noexcept { return m_flag->load(std::memory_order_acquire); }

private:
    std::shared_ptr<std::atomic<bool>> m_flag;
};

struct TaskOptions {
    std::string name;
    i32 priority = 0;
    f64 delay = 0.0;   // 첫 실행까지 (초, 스케줄러 시계)
    f64 period = 0.0;  // > 0 이면 주기 실행
    f64 timeout = 0.0; // > 0 이면 시작부터 이 시간이 지나면 ExecutionTimeout 으로 끝낸다 (코루틴 · 주기 작업)
    ContextId context = 0; // 작업이 속한 컨텍스트 (컨텍스트가 사라지면 함께 취소 · 작업 수 한도)
    std::optional<CancellationToken> token;
    std::function<void(const Error&)> onError; // 비면 Runtime 진단으로
};

enum class TaskState : u8 { Pending, Running, Suspended, WaitingEvent, Finished, Cancelled, Failed, TimedOut };

[[nodiscard]] std::string_view taskStateName(TaskState s) noexcept;

using TaskFn = std::function<Result<>()>;

struct SchedulerConfig {
    f64 fixedStep = 1.0 / 60.0;
    u32 maxFixedStepsPerFrame = 8; // 넘친 시간은 버린다 (나선형 지연 방지) — stats.droppedFixedSteps
    f64 frameBudgetMs = 0.0;       // 0 = 제한 없음
    u32 workerThreads = 0;         // 0 = 병렬 없음
};

struct SchedulerStats {
    u64 frames = 0;
    u64 fixedTicks = 0;
    u64 droppedFixedSteps = 0;
    u64 tasksRun = 0;
    u64 tasksFailed = 0;
    u64 tasksCancelled = 0;
    u64 tasksTimedOut = 0;
    u64 coroutineResumes = 0;
    u64 instanceCallbacks = 0;
    u64 sleepingSkipped = 0;
    u64 deferredByBudget = 0;
    u64 parallelBatches = 0;
    usize liveTasks = 0;
    usize attachedInstances = 0;
};

class Scheduler {
public:
    explicit Scheduler(Runtime& runtime, SchedulerConfig config = {});
    ~Scheduler();
    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    void setConfig(SchedulerConfig config);
    [[nodiscard]] const SchedulerConfig& config() const noexcept { return m_config; }

    // --- 작업 ---
    Result<TaskId> schedule(TaskFn fn, TaskOptions options = {});
    bool cancel(TaskId id);
    bool suspend(TaskId id);
    bool resume(TaskId id);
    [[nodiscard]] std::optional<TaskState> state(TaskId id) const;

    // --- 코루틴 (백엔드 Capability::Coroutine) ---
    Result<TaskId> startCoroutine(Context& context, const FunctionRef& fn, std::span<const Value> args = {},
                                  TaskOptions options = {});

    // --- 인스턴스 ---
    void attach(const std::shared_ptr<ScriptInstance>& instance, i32 priority = 0);
    void detach(InstanceId id);
    void sleep(InstanceId id, f64 seconds);
    void sleepUntilEvent(InstanceId id, std::string eventName);
    void wake(InstanceId id);
    [[nodiscard]] bool sleeping(InstanceId id) const;

    // 한 프레임
    Result<> frame(f64 dt);
    // 이벤트가 발행되었다 (Runtime 이 버스에서 불러준다) — 기다리는 코루틴 · 인스턴스를 깨운다
    void notifyEvent(const Event& e);
    // 컨텍스트가 사라진다 — 그 작업 · 인스턴스를 모두 뗀다
    void removeContext(ContextId id);

    [[nodiscard]] f64 time() const noexcept { return m_time; }
    [[nodiscard]] u64 fixedTick() const noexcept { return m_fixedTick; }
    [[nodiscard]] SchedulerStats stats() const;

private:
    struct Task {
        TaskId id = 0;
        TaskFn fn;
        TaskOptions options;
        TaskState state = TaskState::Pending;
        f64 due = 0.0;
        f64 started = 0.0;
        // 코루틴
        Context* context = nullptr;
        CoroutineId coroutine = 0;
        std::vector<Value> resumeArgs;
        std::string waitEvent;
        bool counted = false; // 컨텍스트 작업 수에 셈
    };
    struct Attached {
        std::weak_ptr<ScriptInstance> instance;
        InstanceId id = 0;
        ContextId context = 0;
        i32 priority = 0;
        f64 wakeAt = 0.0;          // > time 이면 잠
        std::string waitEvent;     // 비지 않으면 그 이벤트까지 잠
    };

    void runDueTasks();
    void runTask(Task& t);
    void finishTask(Task& t, TaskState s, const Error* error);
    Result<> runPhase(LifecycleEvent phase, f64 dt);
    void runInstances(LifecycleEvent phase, f64 dt, std::vector<Attached*>& list, usize begin, usize end);
    bool isAsleep(const Attached& a) const noexcept;
    void sortAttached();

    Runtime& m_runtime;
    SchedulerConfig m_config;
    std::map<TaskId, Task> m_tasks; // 번호 순 = 등록 순
    std::vector<Attached> m_attached;
    std::unordered_map<InstanceId, usize> m_index;
    bool m_attachedDirty = false;
    TaskId m_nextTask = 1;
    f64 m_time = 0.0;
    f64 m_accumulator = 0.0;
    u64 m_fixedTick = 0;
    usize m_budgetCursor = 0;
    SchedulerStats m_stats;
    bool m_inFrame = false;
};

} // namespace semantoryta
