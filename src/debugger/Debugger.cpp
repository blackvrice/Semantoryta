#include <semantoryta/debugger/Debugger.hpp>

#include <algorithm>
#include <array>

namespace semantoryta {

std::string_view stopReasonName(StopReason r) noexcept {
    constexpr std::array<std::string_view, 6> kNames{"breakpoint", "step", "pause", "exception", "function breakpoint",
                                                     "entry"};
    const auto i = static_cast<usize>(r);
    return i < kNames.size() ? kNames[i] : std::string_view("?");
}

u64 DebugSession::addBreakpoint(std::string file, u32 line, std::string condition) {
    std::scoped_lock lock(m_mutex);
    Breakpoint b;
    b.id = m_nextId++;
    b.file = std::move(file);
    b.line = line;
    b.condition = std::move(condition);
    m_breakpoints.push_back(b);
    m_lineBreakpointCount.store(static_cast<u32>(m_breakpoints.size()));
    return b.id;
}

u64 DebugSession::addFunctionBreakpoint(std::string functionName) {
    std::scoped_lock lock(m_mutex);
    const u64 id = m_nextId++;
    m_functionBreakpoints.emplace_back(id, std::move(functionName));
    return id;
}

bool DebugSession::removeBreakpoint(u64 id) {
    std::scoped_lock lock(m_mutex);
    const auto before = m_breakpoints.size() + m_functionBreakpoints.size();
    std::erase_if(m_breakpoints, [id](const Breakpoint& b) { return b.id == id; });
    std::erase_if(m_functionBreakpoints, [id](const auto& p) { return p.first == id; });
    m_lineBreakpointCount.store(static_cast<u32>(m_breakpoints.size()));
    return before != m_breakpoints.size() + m_functionBreakpoints.size();
}

void DebugSession::setEnabled(u64 id, bool enabled) {
    std::scoped_lock lock(m_mutex);
    for (Breakpoint& b : m_breakpoints) {
        if (b.id == id) {
            b.enabled = enabled;
        }
    }
}

void DebugSession::clearBreakpoints() {
    std::scoped_lock lock(m_mutex);
    m_breakpoints.clear();
    m_functionBreakpoints.clear();
    m_lineBreakpointCount.store(0);
}

std::vector<Breakpoint> DebugSession::breakpoints() const {
    std::scoped_lock lock(m_mutex);
    return m_breakpoints;
}

DebugSession::StopDecision DebugSession::shouldStop(std::string_view file, u32 line, u32 depth) {
    StopDecision d;
    if (m_pauseRequested.exchange(false)) {
        d.stop = true;
        d.reason = StopReason::Pause;
        return d;
    }
    const StepAction mode = m_mode.load();
    const u32 base = m_stepDepth.load();
    std::scoped_lock lock(m_mutex);
    // 같은 줄에서 연속으로 멈추지 않는다 (한 줄에 명령이 여러 개)
    const bool sameLine = (line == m_lastLine && file == m_lastFile);
    if (mode == StepAction::StepInto && !sameLine) {
        d.stop = true;
    } else if (mode == StepAction::StepOver && depth <= base && !sameLine) {
        d.stop = true;
    } else if (mode == StepAction::StepOut && depth < base) {
        d.stop = true;
    }
    if (d.stop) {
        d.reason = StopReason::Step;
    }
    for (const Breakpoint& b : m_breakpoints) {
        if (b.enabled && b.line == line && b.file == file && !sameLine) {
            d.stop = true;
            d.reason = StopReason::Breakpoint;
            d.breakpoint = b;
            break;
        }
    }
    if (!sameLine || d.stop) {
        m_lastFile = std::string(file);
        m_lastLine = line;
    }
    return d;
}

bool DebugSession::isFunctionBreakpoint(std::string_view function) const {
    std::scoped_lock lock(m_mutex);
    return std::any_of(m_functionBreakpoints.begin(), m_functionBreakpoints.end(),
                       [&](const auto& p) { return p.second == function; });
}

bool DebugSession::registerHit(u64 breakpointId) {
    std::scoped_lock lock(m_mutex);
    for (Breakpoint& b : m_breakpoints) {
        if (b.id == breakpointId) {
            ++b.hits;
            return b.hitCondition == 0 || (b.hits % b.hitCondition) == 0;
        }
    }
    return false;
}

void DebugSession::applyAction(StepAction action, u32 depth) noexcept {
    m_mode.store(action);
    m_stepDepth.store(depth);
    if (action == StepAction::Continue) {
        std::scoped_lock lock(m_mutex);
        // 계속 — 같은 줄의 중단점에 다시 멈추지 않게 lastLine 은 그대로 둔다
    }
}

} // namespace semantoryta
