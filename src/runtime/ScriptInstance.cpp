#include <semantoryta/runtime/ScriptInstance.hpp>

#include <array>
#include <format>

#include <semantoryta/profiler/Profiler.hpp>
#include <semantoryta/runtime/Context.hpp>

namespace semantoryta {

ScriptInstance::ScriptInstance(Context& context, InstanceId id, ScriptId script, InstanceHandle handle, Value args)
    : m_context(&context), m_id(id), m_script(script), m_handle(handle), m_args(std::move(args)) {
    refreshMethods();
}

ScriptInstance::~ScriptInstance() {
    // 정리되지 않은 채 사라지면 (컨텍스트 소멸 순서 등) 백엔드 인스턴스만 놓는다 — 콜백은 부르지 않는다
    if (m_context != nullptr && m_handle != 0 && m_state != LifecycleState::Destroyed) {
        m_context->backendContext().destroyInstance(m_handle);
    }
}

void ScriptInstance::refreshMethods() {
    m_methods = 0;
    if (m_context == nullptr || m_handle == 0) {
        return;
    }
    const LifecycleNames& names = m_context->config().lifecycle;
    for (usize i = 0; i < kLifecycleEventCount; ++i) {
        const std::string& n = names.names[i];
        if (!n.empty() && m_context->backendContext().hasMethod(m_handle, n)) {
            m_methods |= (1u << i);
        }
    }
}

void ScriptInstance::detachFromContext() noexcept {
    m_context = nullptr;
    m_handle = 0;
    m_state = LifecycleState::Destroyed;
}

void ScriptInstance::rebind(ScriptId script, InstanceHandle handle) {
    m_script = script;
    m_handle = handle;
    refreshMethods();
}

Result<> ScriptInstance::transition(LifecycleState to) {
    if (m_state == to) {
        return {};
    }
    if (!isValidTransition(m_state, to)) {
        return makeError(ErrorCode::InvalidState,
                         std::format("instance {}: invalid lifecycle transition {} -> {}", m_id,
                                     lifecycleStateName(m_state), lifecycleStateName(to)));
    }
    if (to == LifecycleState::Reloading) {
        m_beforeReload = m_state;
    }
    m_state = to;
    return {};
}

Result<> ScriptInstance::requireRunning(std::string_view what) const {
    if (m_context == nullptr || m_state == LifecycleState::Destroyed) {
        return makeError(ErrorCode::InvalidState, std::format("instance {}: {} after destroy", m_id, what));
    }
    if (m_state != LifecycleState::Running) {
        return makeError(ErrorCode::InvalidState, std::format("instance {}: {} in state {}", m_id, what,
                                                              lifecycleStateName(m_state)));
    }
    return {};
}

void ScriptInstance::fail(const Error& e) {
    ++m_errorCount;
    m_lastError = e;
    if (m_context == nullptr) {
        return;
    }
    m_context->report(e, Severity::Error, m_script, m_id);
    if (m_state != LifecycleState::Error && isValidTransition(m_state, LifecycleState::Error)) {
        m_state = LifecycleState::Error;
    }
    // onError(message) — 그 안의 실패는 다시 onError 를 부르지 않는다 (무한 재귀 방지)
    if (!m_inErrorHandler && has(LifecycleEvent::Error)) {
        m_inErrorHandler = true;
        const std::array<Value, 1> args{Value(e.message)};
        auto r = m_context->backendContext().callMethod(m_handle, m_context->config().lifecycle[LifecycleEvent::Error],
                                                        args);
        if (!r) {
            m_context->report(r.error(), Severity::Error, m_script, m_id);
        }
        m_inErrorHandler = false;
    }
}

Result<Value> ScriptInstance::invokeCallback(LifecycleEvent e, std::span<const Value> args) {
    if (m_context == nullptr) {
        return makeError(ErrorCode::InvalidState, std::format("instance {} has no context", m_id));
    }
    if (!has(e)) {
        return Value();
    }
    const std::string& name = m_context->config().lifecycle[e];
    Profiler::Scope scope(m_context->profiler(), name, ProfileCategory::Callback);
    auto r = m_context->backendContext().callMethod(m_handle, name, args);
    if (!r) {
        Error err = r.error();
        if (err.message.find(name) == std::string::npos) {
            err.message = std::format("{}: {}", name, err.message);
        }
        fail(err);
        return std::unexpected(std::move(err));
    }
    return r;
}

Result<> ScriptInstance::initialize() {
    if (m_state != LifecycleState::Loaded) {
        return makeError(ErrorCode::InvalidState, std::format("instance {}: initialize in state {} (already initialized?)",
                                                              m_id, lifecycleStateName(m_state)));
    }
    const std::array<Value, 1> args{m_args};
    if (auto r = invokeCallback(LifecycleEvent::Create, args); !r) {
        return std::unexpected(r.error());
    }
    if (auto r = invokeCallback(LifecycleEvent::Load, {}); !r) {
        return std::unexpected(r.error());
    }
    return transition(LifecycleState::Initialized);
}

Result<> ScriptInstance::start() {
    if (m_state != LifecycleState::Initialized) {
        return makeError(ErrorCode::InvalidState,
                         std::format("instance {}: start in state {}", m_id, lifecycleStateName(m_state)));
    }
    if (auto r = invokeCallback(LifecycleEvent::Start, {}); !r) {
        return std::unexpected(r.error());
    }
    if (m_state == LifecycleState::Error) {
        return std::unexpected(*m_lastError);
    }
    if (auto t = transition(LifecycleState::Running); !t) {
        return t;
    }
    if (auto r = invokeCallback(LifecycleEvent::Enable, {}); !r) {
        return std::unexpected(r.error());
    }
    return {};
}

namespace {
Result<> asVoid(Result<Value> r) {
    if (!r) {
        return std::unexpected(r.error());
    }
    return {};
}
} // namespace

Result<> ScriptInstance::update(f64 dt) {
    if (auto r = requireRunning("onUpdate"); !r) {
        return r;
    }
    const std::array<Value, 1> args{Value(dt)};
    return asVoid(invokeCallback(LifecycleEvent::Update, args));
}

Result<> ScriptInstance::fixedUpdate(f64 dt) {
    if (auto r = requireRunning("onFixedUpdate"); !r) {
        return r;
    }
    const std::array<Value, 1> args{Value(dt)};
    return asVoid(invokeCallback(LifecycleEvent::FixedUpdate, args));
}

Result<> ScriptInstance::lateUpdate(f64 dt) {
    if (auto r = requireRunning("onLateUpdate"); !r) {
        return r;
    }
    const std::array<Value, 1> args{Value(dt)};
    return asVoid(invokeCallback(LifecycleEvent::LateUpdate, args));
}

Result<> ScriptInstance::render() {
    if (auto r = requireRunning("onRender"); !r) {
        return r;
    }
    return asVoid(invokeCallback(LifecycleEvent::Render, {}));
}

Result<> ScriptInstance::dispatchEvent(const Event& e) {
    if (auto r = requireRunning("onEvent"); !r) {
        return r;
    }
    const std::array<Value, 2> args{Value(e.name), e.payload};
    return asVoid(invokeCallback(LifecycleEvent::Event, args));
}

Result<> ScriptInstance::action(const Value& a) {
    if (auto r = requireRunning("onAction"); !r) {
        return r;
    }
    const std::array<Value, 1> args{a};
    return asVoid(invokeCallback(LifecycleEvent::Action, args));
}

Result<> ScriptInstance::pause() {
    if (auto t = transition(LifecycleState::Paused); !t) {
        return t;
    }
    return asVoid(invokeCallback(LifecycleEvent::Pause, {}));
}

Result<> ScriptInstance::resume() {
    if (m_state != LifecycleState::Paused) {
        return makeError(ErrorCode::InvalidState,
                         std::format("instance {}: resume in state {}", m_id, lifecycleStateName(m_state)));
    }
    if (auto t = transition(LifecycleState::Running); !t) {
        return t;
    }
    return asVoid(invokeCallback(LifecycleEvent::Resume, {}));
}

Result<> ScriptInstance::suspend() {
    if (m_state == LifecycleState::Suspended) {
        return {};
    }
    return transition(LifecycleState::Suspended);
}

Result<> ScriptInstance::wake() {
    if (m_state != LifecycleState::Suspended) {
        return {};
    }
    return transition(LifecycleState::Running);
}

Result<> ScriptInstance::stop() {
    if (m_state == LifecycleState::Stopped) {
        return {}; // 중복 종료는 무시 (오류 아님 — 콜백도 다시 부르지 않는다)
    }
    if (m_state == LifecycleState::Destroyed || m_context == nullptr) {
        return makeError(ErrorCode::InvalidState, std::format("instance {}: stop after destroy", m_id));
    }
    if (m_state == LifecycleState::Loaded || m_state == LifecycleState::Created) {
        // 시작 전 — 콜백 없이 정지 상태로 보지 않는다: 바로 파괴만 허용
        return makeError(ErrorCode::InvalidState, std::format("instance {}: stop before initialize", m_id));
    }
    const bool enabled = m_state == LifecycleState::Running || m_state == LifecycleState::Paused ||
                         m_state == LifecycleState::Suspended;
    const bool wasError = m_state == LifecycleState::Error;
    if (!isValidTransition(m_state, LifecycleState::Stopped)) {
        return makeError(ErrorCode::InvalidState,
                         std::format("instance {}: stop in state {}", m_id, lifecycleStateName(m_state)));
    }
    // 오류 상태에서는 스크립트 콜백을 부르지 않는다 (깨진 상태의 코드를 다시 돌리지 않는다)
    if (!wasError) {
        if (enabled) {
            (void)invokeCallback(LifecycleEvent::Disable, {});
        }
        if (m_state != LifecycleState::Error) {
            (void)invokeCallback(LifecycleEvent::Stop, {});
        }
    }
    m_state = LifecycleState::Stopped; // 콜백 실패로 Error 가 되었어도 정지는 끝낸다
    return {};
}

Result<> ScriptInstance::destroy() {
    if (m_state == LifecycleState::Destroyed) {
        return makeError(ErrorCode::InvalidState, std::format("instance {}: destroyed twice", m_id));
    }
    if (m_context == nullptr) {
        m_state = LifecycleState::Destroyed;
        return {};
    }
    if (m_state != LifecycleState::Stopped && m_state != LifecycleState::Loaded && m_state != LifecycleState::Created &&
        m_state != LifecycleState::Error) {
        if (auto r = stop(); !r) {
            return r;
        }
    }
    if (m_state == LifecycleState::Stopped) {
        (void)invokeCallback(LifecycleEvent::Destroy, {});
    }
    Context* ctx = m_context;
    ctx->backendContext().destroyInstance(m_handle);
    m_handle = 0;
    m_state = LifecycleState::Destroyed;
    m_context = nullptr;
    ctx->forgetInstance(m_id); // this 가 사라질 수 있다 — 마지막에
    return {};
}

Result<> ScriptInstance::recover() {
    if (m_state != LifecycleState::Error) {
        return makeError(ErrorCode::InvalidState,
                         std::format("instance {}: recover in state {}", m_id, lifecycleStateName(m_state)));
    }
    m_lastError.reset();
    return transition(LifecycleState::Running);
}

Result<Value> ScriptInstance::call(std::string_view method, std::span<const Value> args) {
    if (auto r = requireRunning(method); !r) {
        return std::unexpected(r.error());
    }
    Profiler::Scope scope(m_context->profiler(), method, ProfileCategory::Callback);
    auto r = m_context->backendContext().callMethod(m_handle, method, args);
    if (!r) {
        fail(r.error());
    }
    return r;
}

Result<Value> ScriptInstance::save() {
    if (m_context == nullptr || m_state == LifecycleState::Destroyed) {
        return makeError(ErrorCode::InvalidState, std::format("instance {}: save after destroy", m_id));
    }
    if (!has(LifecycleEvent::Save)) {
        return Value();
    }
    const std::string& name = m_context->config().lifecycle[LifecycleEvent::Save];
    return m_context->backendContext().callMethod(m_handle, name, {});
}

Result<> ScriptInstance::restore(const Value& state) {
    if (m_context == nullptr || m_state == LifecycleState::Destroyed) {
        return makeError(ErrorCode::InvalidState, std::format("instance {}: restore after destroy", m_id));
    }
    if (!has(LifecycleEvent::Restore)) {
        return state.isNull() ? Result<>{}
                              : makeError(ErrorCode::Unsupported,
                                          std::format("instance {}: script has no {} to accept saved state", m_id,
                                                      m_context->config().lifecycle[LifecycleEvent::Restore]));
    }
    const std::array<Value, 1> args{state};
    auto r = m_context->backendContext().callMethod(m_handle, m_context->config().lifecycle[LifecycleEvent::Restore],
                                                    args);
    if (!r) {
        return std::unexpected(r.error());
    }
    return {};
}

} // namespace semantoryta
