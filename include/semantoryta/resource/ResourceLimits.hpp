#pragma once
// 실행 자원 한도 (Resource 모듈). docs/SECURITY.md 4장.
//
// 0 = 한도 없음. Restricted · Isolated 컨텍스트는 instructions · memoryBytes · wallTimeMs 가 0 이 아니어야 한다
// (Runtime::createContext 가 검사 — 그리고 백엔드가 그 한도를 실제로 강제할 수 있어야 한다: Capability).
//
// 어떤 한도를 누가 지키나:
//   instructions · memoryBytes · stackDepth · wallTimeMs   백엔드 (Capability InstructionLimit · MemoryLimit · Interrupt)
//   stringBytes · arrayLength                              값 변환 경계 (스크립트 → 호스트) + 백엔드가 지원하면 안쪽
//   modules · tasks · coroutines · events                  Runtime (ResourceTracker)
//   cpuTimeMs · 프로세스 메모리                              격리 Worker 프로세스 (Job Object · rlimit)
//
// 스레드 안전: ResourceLimits 는 값. ResourceTracker 는 원자 계수기 — 여러 스레드가 동시에 써도 된다.

#include <atomic>
#include <memory>
#include <string_view>

#include <semantoryta/core/Error.hpp>

namespace semantoryta {

// 실행 취소 토큰 — 어느 스레드에서나 cancel() 가능. Context 및 Scheduler 작업과 공유한다.
class CancellationToken {
public:
    CancellationToken() : m_flag(std::make_shared<std::atomic<bool>>(false)) {}
    void cancel() const noexcept { m_flag->store(true, std::memory_order_release); }
    [[nodiscard]] bool cancelled() const noexcept { return m_flag->load(std::memory_order_acquire); }

private:
    std::shared_ptr<std::atomic<bool>> m_flag;
};

struct ResourceLimits {
    u64 instructions = 0;      // 호출 하나 (execute · invoke · resume) 의 명령 수 (백엔드 단위 — Lua VM 명령 등)
    u64 memoryBytes = 0;       // 컨텍스트 힙 (백엔드 할당자)
    u32 stackDepth = 0;        // 스크립트 호출 깊이
    u64 wallTimeMs = 0;        // 호출 하나의 벽시계 시간
    u64 cpuTimeMs = 0;         // 격리 Worker 의 CPU 시간 (프로세스 단위)
    u32 stringBytes = 0;       // 스크립트 → 호스트로 건너는 문자열 하나
    u32 arrayLength = 0;       // 스크립트 → 호스트로 건너는 배열 · 맵 하나의 항목 수
    u32 valueDepth = 64;       // 값 변환의 중첩 깊이 (순환 참조 · 깊은 구조 방지 — 0 은 쓰지 않는다)
    u32 modules = 0;           // 컨텍스트가 불러올 수 있는 모듈 수
    u32 tasks = 0;             // 컨텍스트의 예약 작업 수
    u32 coroutines = 0;        // 동시에 살아 있는 코루틴 수
    u32 eventsPerFrame = 0;    // 컨텍스트가 프레임마다 발행할 수 있는 이벤트 수
    u32 eventDepth = 16;       // 동기 이벤트 재진입 깊이 (무한 재귀 방지)
    u32 objects = 0;           // 컨텍스트가 만든 네이티브 객체 수
    u32 fileHandles = 0;       // 열린 파일 수 (파일 API 바인딩이 지킨다)

    // 신뢰되지 않은 코드의 보수적 기본값
    [[nodiscard]] static ResourceLimits restrictedDefaults() noexcept;
};

// 한도 이름 (진단 · 매니페스트)
[[nodiscard]] Result<> validateLimitsForTrust(const ResourceLimits& limits, TrustLevel trust);

// Runtime 이 지키는 계수기 — 컨텍스트마다 하나
class ResourceTracker {
public:
    explicit ResourceTracker(const ResourceLimits& limits) noexcept : m_limits(limits) {}

    // 하나 늘린다 — 한도를 넘으면 늘리지 않고 LimitExceeded
    Result<> acquireModule();
    Result<> acquireTask();
    void releaseTask() noexcept;
    Result<> acquireCoroutine();
    void releaseCoroutine() noexcept;
    Result<> acquireObject();
    void releaseObject() noexcept;
    Result<> countEvent(); // 이번 프레임
    void beginFrame() noexcept;

    [[nodiscard]] u32 modules() const noexcept { return m_modules.load(std::memory_order_relaxed); }
    [[nodiscard]] u32 tasks() const noexcept { return m_tasks.load(std::memory_order_relaxed); }
    [[nodiscard]] u32 coroutines() const noexcept { return m_coroutines.load(std::memory_order_relaxed); }
    [[nodiscard]] u32 objects() const noexcept { return m_objects.load(std::memory_order_relaxed); }
    [[nodiscard]] u32 eventsThisFrame() const noexcept { return m_events.load(std::memory_order_relaxed); }
    [[nodiscard]] const ResourceLimits& limits() const noexcept { return m_limits; }

private:
    static Result<> acquire(std::atomic<u32>& counter, u32 limit, std::string_view what);

    ResourceLimits m_limits;
    std::atomic<u32> m_modules{0};
    std::atomic<u32> m_tasks{0};
    std::atomic<u32> m_coroutines{0};
    std::atomic<u32> m_objects{0};
    std::atomic<u32> m_events{0};
};

} // namespace semantoryta
