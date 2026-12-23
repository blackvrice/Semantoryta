#include <semantoryta/scheduler/Scheduler.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <thread>

#include <semantoryta/runtime/Runtime.hpp>

namespace semantoryta {

std::string_view taskStateName(TaskState s) noexcept {
    switch (s) {
    case TaskState::Pending:
        return "pending";
    case TaskState::Running:
        return "running";
    case TaskState::Suspended:
        return "suspended";
    case TaskState::WaitingEvent:
        return "waiting-event";
    case TaskState::Finished:
        return "finished";
    case TaskState::Cancelled:
        return "cancelled";
    case TaskState::Failed:
        return "failed";
    case TaskState::TimedOut:
        return "timed-out";
    }
    return "?";
}

Scheduler::Scheduler(Runtime& runtime, SchedulerConfig config) : m_runtime(runtime), m_config(config) {}

Scheduler::~Scheduler() {
    for (auto& [id, t] : m_tasks) {
        if (t.coroutine != 0 && t.context != nullptr) {
            t.context->destroyCoroutine(t.coroutine);
        }
    }
}

void Scheduler::setConfig(SchedulerConfig config) {
    m_config = config;
}

// ---------------------------------------------------------------------------------------------------------------
// 작업

Result<TaskId> Scheduler::schedule(TaskFn fn, TaskOptions options) {
    if (!fn) {
        return makeError(ErrorCode::InvalidArgument, "empty task function");
    }
    if (options.delay < 0.0 || options.period < 0.0 || options.timeout < 0.0) {
        return makeError(ErrorCode::InvalidArgument, "task delay/period/timeout must be >= 0");
    }
    Task t;
    if (options.context != 0) {
        Context* c = m_runtime.context(options.context);
        if (c == nullptr) {
            return makeError(ErrorCode::InvalidHandle, std::format("unknown context {}", options.context));
        }
        if (auto r = c->resources().acquireTask(); !r) {
            return std::unexpected(r.error());
        }
        t.counted = true;
        t.context = c;
    }
    t.id = m_nextTask++;
    t.fn = std::move(fn);
    t.due = m_time + options.delay;
    t.started = m_time;
    t.options = std::move(options);
    const TaskId id = t.id;
    m_tasks.emplace(id, std::move(t));
    return id;
}

Result<TaskId> Scheduler::startCoroutine(Context& context, const FunctionRef& fn, std::span<const Value> args,
                                         TaskOptions options) {
    auto co = context.createCoroutine(fn);
    if (!co) {
        return std::unexpected(co.error());
    }
    if (auto r = context.resources().acquireTask(); !r) {
        context.destroyCoroutine(*co);
        return std::unexpected(r.error());
    }
    Task t;
    t.id = m_nextTask++;
    t.context = &context;
    t.counted = true;
    t.coroutine = *co;
    t.resumeArgs.assign(args.begin(), args.end());
    t.due = m_time + options.delay;
    t.started = m_time;
    options.context = context.id();
    t.options = std::move(options);
    const TaskId id = t.id;
    m_tasks.emplace(id, std::move(t));
    return id;
}

void Scheduler::finishTask(Task& t, TaskState s, const Error* error) {
    t.state = s;
    switch (s) {
    case TaskState::Cancelled:
        ++m_stats.tasksCancelled;
        break;
    case TaskState::TimedOut:
        ++m_stats.tasksTimedOut;
        break;
    case TaskState::Failed:
        ++m_stats.tasksFailed;
        break;
    default:
        break;
    }
    if (error != nullptr) {
        if (t.options.onError) {
            t.options.onError(*error);
        } else if (t.context != nullptr) {
            t.context->report(*error);
        } else {
            m_runtime.diagnostics().report(Diagnostic::fromError(*error));
        }
    }
    if (t.coroutine != 0 && t.context != nullptr) {
        t.context->destroyCoroutine(t.coroutine);
        t.coroutine = 0;
    }
    if (t.counted && t.context != nullptr) {
        t.context->resources().releaseTask();
        t.counted = false;
    }
}

bool Scheduler::cancel(TaskId id) {
    auto it = m_tasks.find(id);
    if (it == m_tasks.end()) {
        return false;
    }
    finishTask(it->second, TaskState::Cancelled, nullptr);
    if (!m_inFrame) {
        m_tasks.erase(it);
    }
    return true;
}

bool Scheduler::suspend(TaskId id) {
    auto it = m_tasks.find(id);
    if (it == m_tasks.end() || it->second.state == TaskState::Finished || it->second.state == TaskState::Cancelled) {
        return false;
    }
    it->second.state = TaskState::Suspended;
    return true;
}

bool Scheduler::resume(TaskId id) {
    auto it = m_tasks.find(id);
    if (it == m_tasks.end() || it->second.state != TaskState::Suspended) {
        return false;
    }
    it->second.state = TaskState::Pending;
    it->second.due = std::min(it->second.due, m_time);
    return true;
}

std::optional<TaskState> Scheduler::state(TaskId id) const {
    auto it = m_tasks.find(id);
    if (it == m_tasks.end()) {
        return std::nullopt;
    }
    return it->second.state;
}

void Scheduler::runTask(Task& t) {
    ++m_stats.tasksRun;
    t.state = TaskState::Running;
    if (t.coroutine != 0) {
        ++m_stats.coroutineResumes;
        std::vector<Value> args = std::move(t.resumeArgs);
        t.resumeArgs.clear();
        auto step = t.context->resume(t.coroutine, args);
        if (!step) {
            const Error e = step.error();
            finishTask(t, isLimitError(e.code) && e.code == ErrorCode::ExecutionTimeout ? TaskState::TimedOut
                                                                                         : TaskState::Failed,
                       &e);
            return;
        }
        if (step->state == CoroutineStep::State::Finished) {
            finishTask(t, TaskState::Finished, nullptr);
            return;
        }
        // yield 값 해석: Null = 다음 프레임, 숫자 = 초, {event = "name"} = 이벤트 대기
        const Value& y = step->value;
        t.state = TaskState::Pending;
        if (y.isNull()) {
            t.due = m_time; // 다음 프레임 (이번 프레임에는 다시 돌지 않는다 — runDueTasks 가 막는다)
        } else if (auto secs = y.toDouble(); secs && y.type() != ValueType::Bool) {
            t.due = m_time + std::max(0.0, *secs);
        } else if (y.type() == ValueType::Map) {
            const Value* ev = y.get("event");
            auto name = ev != nullptr ? ev->toStringView() : Result<std::string_view>(std::unexpected(Error{}));
            if (name && !name->empty()) {
                t.waitEvent = std::string(*name);
                t.state = TaskState::WaitingEvent;
            } else {
                t.due = m_time;
            }
        } else {
            t.due = m_time;
        }
        return;
    }
    Result<> r = t.fn();
    if (!r) {
        const Error e = r.error();
        finishTask(t, TaskState::Failed, &e);
        return;
    }
    if (t.options.period > 0.0) {
        t.state = TaskState::Pending;
        t.due += t.options.period;
        if (t.due <= m_time) {
            t.due = m_time + t.options.period; // 많이 밀렸으면 따라잡지 않는다
        }
    } else {
        finishTask(t, TaskState::Finished, nullptr);
    }
}

void Scheduler::runDueTasks() {
    // 이번 프레임에 돌 작업을 먼저 고른다 (실행 중 추가된 작업 · 다시 예약된 작업은 다음 프레임)
    std::vector<Task*> due;
    for (auto& [id, t] : m_tasks) {
        if (t.state == TaskState::Finished || t.state == TaskState::Cancelled || t.state == TaskState::Failed ||
            t.state == TaskState::TimedOut || t.state == TaskState::Suspended) {
            continue;
        }
        if (t.options.token && t.options.token->cancelled()) {
            finishTask(t, TaskState::Cancelled, nullptr);
            continue;
        }
        if (t.options.timeout > 0.0 && m_time - t.started > t.options.timeout) {
            const Error e = Error{ErrorCode::ExecutionTimeout,
                                  std::format("task '{}' timed out after {:.3f}s", t.options.name, t.options.timeout), {}, {}, {}};
            finishTask(t, TaskState::TimedOut, &e);
            continue;
        }
        if (t.state == TaskState::WaitingEvent) {
            continue;
        }
        if (t.due <= m_time) {
            due.push_back(&t);
        }
    }
    std::stable_sort(due.begin(), due.end(), [](const Task* a, const Task* b) {
        if (a->due != b->due) {
            return a->due < b->due;
        }
        if (a->options.priority != b->options.priority) {
            return a->options.priority > b->options.priority;
        }
        return a->id < b->id;
    });
    for (Task* t : due) {
        if (t->state != TaskState::Pending) {
            continue; // 앞 작업이 취소함
        }
        runTask(*t);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// 인스턴스

void Scheduler::attach(const std::shared_ptr<ScriptInstance>& instance, i32 priority) {
    if (!instance || instance->context() == nullptr) {
        return;
    }
    if (m_index.contains(instance->id())) {
        m_attached[m_index[instance->id()]].priority = priority;
        m_attachedDirty = true;
        return;
    }
    Attached a;
    a.instance = instance;
    a.id = instance->id();
    a.context = instance->context()->id();
    a.priority = priority;
    m_index[a.id] = m_attached.size();
    m_attached.push_back(std::move(a));
    m_attachedDirty = true;
}

void Scheduler::detach(InstanceId id) {
    auto it = m_index.find(id);
    if (it == m_index.end()) {
        return;
    }
    m_attached[it->second].instance.reset(); // 프레임 중일 수 있다 — 표시만 하고 sortAttached 에서 지운다
    m_attached[it->second].id = 0;
    m_index.erase(it);
    m_attachedDirty = true;
}

void Scheduler::sortAttached() {
    if (!m_attachedDirty || m_inFrame) {
        return;
    }
    std::erase_if(m_attached, [](const Attached& a) { return a.id == 0 || a.instance.expired(); });
    std::stable_sort(m_attached.begin(), m_attached.end(), [](const Attached& a, const Attached& b) {
        if (a.priority != b.priority) {
            return a.priority > b.priority;
        }
        return a.id < b.id;
    });
    m_index.clear();
    for (usize i = 0; i < m_attached.size(); ++i) {
        m_index[m_attached[i].id] = i;
    }
    m_attachedDirty = false;
}

void Scheduler::sleep(InstanceId id, f64 seconds) {
    auto it = m_index.find(id);
    if (it != m_index.end()) {
        m_attached[it->second].wakeAt = m_time + std::max(0.0, seconds);
    }
}

void Scheduler::sleepUntilEvent(InstanceId id, std::string eventName) {
    auto it = m_index.find(id);
    if (it != m_index.end()) {
        m_attached[it->second].waitEvent = std::move(eventName);
    }
}

void Scheduler::wake(InstanceId id) {
    auto it = m_index.find(id);
    if (it != m_index.end()) {
        m_attached[it->second].wakeAt = 0.0;
        m_attached[it->second].waitEvent.clear();
    }
}

bool Scheduler::sleeping(InstanceId id) const {
    auto it = m_index.find(id);
    return it != m_index.end() && isAsleep(m_attached[it->second]);
}

bool Scheduler::isAsleep(const Attached& a) const noexcept {
    return a.wakeAt > m_time || !a.waitEvent.empty();
}

void Scheduler::notifyEvent(const Event& e) {
    for (auto& [id, t] : m_tasks) {
        if (t.state == TaskState::WaitingEvent && t.waitEvent == e.name) {
            t.waitEvent.clear();
            t.state = TaskState::Pending;
            t.due = m_time;
            t.resumeArgs = {e.payload};
        }
    }
    for (Attached& a : m_attached) {
        if (!a.waitEvent.empty() && a.waitEvent == e.name) {
            a.waitEvent.clear();
        }
    }
}

void Scheduler::removeContext(ContextId id) {
    for (auto it = m_tasks.begin(); it != m_tasks.end();) {
        Task& t = it->second;
        if (t.options.context == id || (t.context != nullptr && t.context->id() == id)) {
            if (t.coroutine != 0 && t.context != nullptr) {
                t.context->destroyCoroutine(t.coroutine);
                t.coroutine = 0;
            }
            t.counted = false;
            t.context = nullptr;
            t.state = TaskState::Cancelled;
            ++m_stats.tasksCancelled;
            if (!m_inFrame) {
                it = m_tasks.erase(it);
                continue;
            }
        }
        ++it;
    }
    for (Attached& a : m_attached) {
        if (a.context == id) {
            m_index.erase(a.id);
            a.id = 0;
            a.instance.reset();
            m_attachedDirty = true;
        }
    }
}

namespace {

bool hasPhase(const ScriptInstance& inst, LifecycleEvent phase) {
    return inst.has(phase);
}

Result<> callPhase(ScriptInstance& inst, LifecycleEvent phase, f64 dt) {
    switch (phase) {
    case LifecycleEvent::Update:
        return inst.update(dt);
    case LifecycleEvent::FixedUpdate:
        return inst.fixedUpdate(dt);
    case LifecycleEvent::LateUpdate:
        return inst.lateUpdate(dt);
    case LifecycleEvent::Render:
        return inst.render();
    default:
        return {};
    }
}

} // namespace

void Scheduler::runInstances(LifecycleEvent phase, f64 dt, std::vector<Attached*>& list, usize begin, usize end) {
    for (usize i = begin; i < end; ++i) {
        Attached* a = list[i];
        auto inst = a->instance.lock();
        if (!inst || inst->state() != LifecycleState::Running) {
            continue;
        }
        (void)callPhase(*inst, phase, dt); // 실패는 인스턴스 Error 상태 + 진단 — 다른 인스턴스는 계속
    }
}

Result<> Scheduler::runPhase(LifecycleEvent phase, f64 dt) {
    std::vector<Attached*> list;
    list.reserve(m_attached.size());
    for (Attached& a : m_attached) {
        if (a.id == 0) {
            continue;
        }
        auto inst = a.instance.lock();
        if (!inst || inst->state() != LifecycleState::Running || !hasPhase(*inst, phase)) {
            continue;
        }
        if (isAsleep(a)) {
            ++m_stats.sleepingSkipped;
            continue;
        }
        list.push_back(&a);
    }
    if (list.empty()) {
        return {};
    }
    m_stats.instanceCallbacks += list.size();

    // 병렬: 컨텍스트 단위로 묶어 workerThreads 개 스레드로 (모든 해당 백엔드가 ParallelContexts 일 때만)
    if (phase == LifecycleEvent::Update && m_config.workerThreads > 0) {
        bool parallelOk = true;
        std::vector<std::pair<ContextId, std::vector<Attached*>>> groups;
        for (Attached* a : list) {
            auto inst = a->instance.lock();
            Context* c = inst ? inst->context() : nullptr;
            if (c == nullptr || !c->backend().capabilities().has(Capability::ParallelContexts)) {
                parallelOk = false;
                break;
            }
            auto g = std::find_if(groups.begin(), groups.end(), [&](const auto& p) { return p.first == a->context; });
            if (g == groups.end()) {
                groups.emplace_back(a->context, std::vector<Attached*>{a});
            } else {
                g->second.push_back(a);
            }
        }
        if (parallelOk && groups.size() > 1) {
            ++m_stats.parallelBatches;
            std::atomic<usize> next{0};
            const usize threads = std::min<usize>(m_config.workerThreads, groups.size());
            auto work = [&]() {
                for (usize gi = next.fetch_add(1); gi < groups.size(); gi = next.fetch_add(1)) {
                    auto& g = groups[gi].second;
                    runInstances(phase, dt, g, 0, g.size());
                }
            };
            // std::jthread 는 Apple libc++ 에 없다 → 예외가 나도 합류하는 std::thread 묶음
            struct JoiningPool {
                std::vector<std::thread> threads;
                ~JoiningPool() { join(); }
                void join() {
                    for (auto& t : threads) {
                        t.join();
                    }
                    threads.clear();
                }
            } pool;
            pool.threads.reserve(threads - 1);
            for (usize i = 1; i < threads; ++i) {
                pool.threads.emplace_back(work);
            }
            work();
            pool.join();
            return {};
        }
    }

    // 예산 (벽시계 — 결정적 모드가 아닐 때만 의미): 넘기면 나머지는 다음 프레임에 이어서
    if (phase == LifecycleEvent::Update && m_config.frameBudgetMs > 0.0) {
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        const usize n = list.size();
        const usize first = m_budgetCursor % n;
        usize done = 0;
        for (; done < n; ++done) {
            const usize i = (first + done) % n;
            runInstances(phase, dt, list, i, i + 1);
            const f64 ms = std::chrono::duration<f64, std::milli>(Clock::now() - start).count();
            if (ms >= m_config.frameBudgetMs && done + 1 < n) {
                ++done;
                m_stats.deferredByBudget += n - done;
                break;
            }
        }
        m_budgetCursor = (first + done) % n;
        return {};
    }
    runInstances(phase, dt, list, 0, list.size());
    return {};
}

Result<> Scheduler::frame(f64 dt) {
    if (m_inFrame) {
        return makeError(ErrorCode::InvalidState, "Scheduler::frame is not reentrant");
    }
    if (!(dt >= 0.0)) {
        return makeError(ErrorCode::InvalidArgument, "frame dt must be >= 0");
    }
    sortAttached();
    m_inFrame = true;
    Profiler::Scope scope(m_runtime.profilerRef().enabled() ? &m_runtime.profilerRef() : nullptr, "frame",
                          ProfileCategory::Scheduler);
    m_time += dt;
    ++m_stats.frames;

    runDueTasks();

    // 고정 틱
    if (m_config.fixedStep > 0.0) {
        m_accumulator += dt;
        u32 steps = 0;
        while (m_accumulator + 1e-12 >= m_config.fixedStep) {
            if (steps >= m_config.maxFixedStepsPerFrame) {
                const auto dropped = static_cast<u64>(m_accumulator / m_config.fixedStep);
                m_stats.droppedFixedSteps += dropped;
                m_accumulator -= static_cast<f64>(dropped) * m_config.fixedStep;
                break;
            }
            m_accumulator -= m_config.fixedStep;
            ++m_fixedTick;
            ++m_stats.fixedTicks;
            (void)runPhase(LifecycleEvent::FixedUpdate, m_config.fixedStep);
            ++steps;
        }
    }
    (void)runPhase(LifecycleEvent::Update, dt);
    (void)runPhase(LifecycleEvent::LateUpdate, dt);

    m_inFrame = false;
    // 끝난 작업 정리
    std::erase_if(m_tasks, [](const auto& kv) {
        const TaskState s = kv.second.state;
        return s == TaskState::Finished || s == TaskState::Cancelled || s == TaskState::Failed ||
               s == TaskState::TimedOut;
    });
    sortAttached();
    return {};
}

SchedulerStats Scheduler::stats() const {
    SchedulerStats s = m_stats;
    s.liveTasks = m_tasks.size();
    s.attachedInstances = m_index.size();
    return s;
}

} // namespace semantoryta
