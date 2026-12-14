#pragma once
// 스크립트 프로파일러 (Profiler 모듈). docs/API.md "Profiler".
//
// 꺼져 있으면 (기본) 기록 함수는 원자 플래그 하나만 보고 돌아간다 — 실행 경로의 비용이 거의 없다.
// 켜면:
//   - 백엔드가 지원하면 (Capability::Profiling) 스크립트 함수마다 enter/leave — 호출 수 · 포함 · 제외 시간
//   - 네이티브 바인딩 호출마다 (Runtime) — 바인딩 오버헤드
//   - 인스턴스 콜백 · 컨텍스트 간 호출 · 이벤트 처리 · 스케줄러 프레임
// 내보내기: 표 (report) · Chrome Trace JSON (chrome://tracing, Perfetto) · 접힌 스택 (flame graph — inferno · speedscope).
//
// 스레드 안전: 스레드마다 따로 스택을 쌓는다 (thread_local). 집계는 뮤텍스. 여러 스레드가 동시에 기록해도 된다.

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <semantoryta/core/Types.hpp>

namespace semantoryta {

enum class ProfileCategory : u8 { ScriptFunction, NativeBinding, Callback, CrossContext, Event, Scheduler, Compile };

[[nodiscard]] std::string_view profileCategoryName(ProfileCategory c) noexcept;

struct ProfileEntry {
    std::string name;
    ProfileCategory category = ProfileCategory::ScriptFunction;
    u64 calls = 0;
    u64 inclusiveNs = 0;
    u64 exclusiveNs = 0;
    u64 maxNs = 0;
};

struct ProfileReport {
    std::vector<ProfileEntry> entries; // 포함 시간 내림차순
    u64 totalNs = 0;                   // 기록 구간 (enable ~ snapshot)
    u64 droppedEvents = 0;
};

class Profiler {
public:
    Profiler();
    void setEnabled(bool on) noexcept;
    [[nodiscard]] bool enabled() const noexcept { return m_enabled.load(std::memory_order_relaxed); }
    // 추적 이벤트 (Chrome Trace) 를 보관할 최대 수 — 0 = 보관하지 않는다 (집계만). 기본 0
    void setTraceCapacity(usize n);

    void enter(std::string_view name, ProfileCategory category) noexcept;
    void leave() noexcept;

    [[nodiscard]] ProfileReport report() const;
    void reset();
    [[nodiscard]] std::string toChromeTrace() const;   // {"traceEvents":[...]}
    [[nodiscard]] std::string toFoldedStacks() const;  // "a;b;c <ns>\n" (exclusive)
    [[nodiscard]] std::string toText(usize top = 20) const;

    // RAII 구간
    class Scope {
    public:
        Scope(Profiler* p, std::string_view name, ProfileCategory c) noexcept : m_p(p != nullptr && p->enabled() ? p : nullptr) {
            if (m_p != nullptr) {
                m_p->enter(name, c);
            }
        }
        ~Scope() {
            if (m_p != nullptr) {
                m_p->leave();
            }
        }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        Profiler* m_p;
    };

private:
    struct TraceEvent {
        std::string name;
        ProfileCategory category;
        u64 startNs;
        u64 durationNs;
        u64 thread;
    };
    static u64 nowNs() noexcept;

    std::atomic<bool> m_enabled{false};
    mutable std::mutex m_mutex;
    std::unordered_map<std::string, ProfileEntry> m_entries;
    std::unordered_map<std::string, u64> m_folded;
    std::vector<TraceEvent> m_trace;
    usize m_traceCapacity = 0;
    u64 m_dropped = 0;
    u64 m_startNs = 0;
    u64 m_epoch = 0; // reset 마다 — 스레드 스택을 무효로
};

} // namespace semantoryta
