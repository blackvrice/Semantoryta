#pragma once
// 통합 스크립트 디버거 인터페이스 (Debugger 모듈). docs/API.md "Debugger".
//
// DebugSession 은 언어와 무관한 디버거 상태 (중단점 · 단계 모드 · 일시 정지 요청) 를 갖고, 백엔드 (Capability::Debugging) 가
// 실행 중에 shouldStop 을 물어 멈출 곳을 정한다. 멈추면 백엔드가 IDebugListener::onStop 을 실행 스레드에서 부른다 —
// 리스너는 IDebugInspector 로 호출 스택 · 지역 변수 · 전역을 읽고, 다음 동작 (계속 · 단계) 을 돌려준다.
//
// IDE · DAP (Debug Adapter Protocol) 연동: onStop 안에서 다른 스레드의 명령을 기다리면 원격 디버거가 된다 (tools/debugger_adapter
// 는 [계획]). 원격 디버깅은 기본 꺼짐 — Runtime 이 ContextPolicy::debugging 이 true 인 컨텍스트에만 붙인다.
// 신뢰되지 않은 프로덕션 스크립트에서는 디버거를 붙이지 않는다 (디버거는 권한을 넓히지 않는다 — evaluate 도 같은 컨텍스트의
// 같은 권한으로 돈다).
//
// 스레드 안전: 중단점 · pause 요청은 어느 스레드에서나 (뮤텍스). onStop 은 실행 스레드.

#include <atomic>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <semantoryta/core/Error.hpp>
#include <semantoryta/value/Value.hpp>

namespace semantoryta {

struct Breakpoint {
    u64 id = 0;
    std::string file; // 가상 경로 ("scripts/main.lua") — 청크 이름과 비교
    u32 line = 0;
    std::string condition;  // 비면 무조건. 백엔드 언어의 식 (같은 권한으로 평가)
    u32 hitCondition = 0;   // n 번째 도달마다 (0 = 매번)
    std::string logMessage; // 비지 않으면 멈추지 않고 로그만 (logpoint)
    bool enabled = true;
    u32 hits = 0;
};

enum class StepAction : u8 { Continue, StepInto, StepOver, StepOut, Stop };
enum class StopReason : u8 { Breakpoint, Step, Pause, Exception, FunctionBreakpoint, Entry };

[[nodiscard]] std::string_view stopReasonName(StopReason r) noexcept;

struct DebugFrame {
    u32 level = 0; // 0 = 맨 안쪽
    std::string function;
    SourceLocation location;
};

struct DebugVariable {
    std::string name;
    Value value;
    std::string typeName; // 언어 고유 타입 ("table", "function")
};

class IDebugInspector {
public:
    virtual ~IDebugInspector() = default;
    [[nodiscard]] virtual std::vector<DebugFrame> callStack() const = 0;
    [[nodiscard]] virtual std::vector<DebugVariable> locals(u32 level) const = 0;
    [[nodiscard]] virtual std::vector<DebugVariable> upvalues(u32 level) const = 0;
    [[nodiscard]] virtual Result<Value> global(std::string_view name) const = 0;
    // 지정한 프레임에서 식을 평가 (Watch · 조건) — 같은 컨텍스트 · 같은 권한 · 같은 한도
    virtual Result<Value> evaluate(u32 level, std::string_view expression) = 0;
    [[nodiscard]] virtual std::string_view errorMessage() const = 0; // Exception 일 때
};

class IDebugListener {
public:
    virtual ~IDebugListener() = default;
    virtual StepAction onStop(StopReason reason, const Breakpoint* bp, IDebugInspector& inspector) = 0;
    virtual void onLog(const Breakpoint& bp, std::string_view message) { (void)bp; (void)message; }
};

class DebugSession {
public:
    explicit DebugSession(IDebugListener* listener = nullptr) : m_listener(listener) {}

    void setListener(IDebugListener* l) noexcept { m_listener = l; }
    [[nodiscard]] IDebugListener* listener() const noexcept { return m_listener; }

    u64 addBreakpoint(std::string file, u32 line, std::string condition = {});
    u64 addFunctionBreakpoint(std::string functionName);
    bool removeBreakpoint(u64 id);
    void setEnabled(u64 id, bool enabled);
    void clearBreakpoints();
    [[nodiscard]] std::vector<Breakpoint> breakpoints() const;
    void setBreakOnException(bool on) noexcept { m_breakOnException.store(on); }
    [[nodiscard]] bool breakOnException() const noexcept { return m_breakOnException.load(); }

    // 다음 줄에서 멈춘다 (어느 스레드에서나)
    void requestPause() noexcept { m_pauseRequested.store(true); }

    // --- 백엔드용 ---
    // 이 줄 · 깊이에서 멈출까? 멈추면 reason · 중단점 (조건 · 도달 수는 백엔드가 condition 을 평가한 뒤 hit 로 알린다)
    struct StopDecision {
        bool stop = false;
        StopReason reason = StopReason::Step;
        std::optional<Breakpoint> breakpoint;
    };
    [[nodiscard]] StopDecision shouldStop(std::string_view file, u32 line, u32 depth);
    [[nodiscard]] bool isFunctionBreakpoint(std::string_view function) const;
    // 조건이 참일 때 백엔드가 부른다 — 도달 수를 세고 hitCondition 을 본다 (멈춰야 하면 true)
    bool registerHit(u64 breakpointId);
    // onStop 의 결과를 반영한다 (단계 모드 · 기준 깊이)
    void applyAction(StepAction action, u32 depth) noexcept;
    [[nodiscard]] bool hasLineBreakpoints() const noexcept { return m_lineBreakpointCount.load() != 0; }
    [[nodiscard]] bool stepping() const noexcept { return m_mode.load() != StepAction::Continue || m_pauseRequested.load(); }
    [[nodiscard]] bool stopRequested() const noexcept { return m_mode.load() == StepAction::Stop; }

private:
    mutable std::mutex m_mutex;
    std::vector<Breakpoint> m_breakpoints;
    std::vector<std::pair<u64, std::string>> m_functionBreakpoints;
    u64 m_nextId = 1;
    std::atomic<u32> m_lineBreakpointCount{0};
    IDebugListener* m_listener = nullptr;
    std::atomic<bool> m_pauseRequested{false};
    std::atomic<bool> m_breakOnException{false};
    std::atomic<StepAction> m_mode{StepAction::Continue};
    std::atomic<u32> m_stepDepth{0};
    std::string m_lastFile;
    u32 m_lastLine = 0;
};

} // namespace semantoryta
