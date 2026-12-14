#pragma once
// 스크립트 인스턴스 (Instance 모듈). docs/API.md "Instance".
//
// 스크립트 (클래스 · defineSystem 정의) 하나에서 만든 실행 단위 하나 — 자기 상태 (Lua 테이블 등) · 생명주기 · 오류 상태를
// 갖는다. 콜백 실패는 이 인스턴스만 Error 상태로 만들고 (onError 를 부른다) 다른 인스턴스 · 애플리케이션으로 퍼지지 않는다.
//
// 콜백 호출 규칙 (Semantoryta 기본 — LifecycleNames 로 이름을 바꿀 수 있다):
//   onCreate(args) onLoad() onStart() onEnable() onUpdate(dt) onFixedUpdate(dt) onLateUpdate(dt) onRender()
//   onEvent(name, payload) onAction(action) onPause() onResume() onDisable() onStop() onDestroy() onError(message)
//   onSave() → state   onRestore(state)   onReload(state)
// 스크립트에 그 메서드가 없으면 부르지 않는다 (오류 아님). 상태가 맞지 않으면 InvalidState (destroy 뒤 호출 포함).
//
// 스레드 안전: 인스턴스는 소유 컨텍스트와 같은 스레드에서만 (Runtime · Scheduler 가 보장).

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <semantoryta/backend/Backend.hpp>
#include <semantoryta/event/EventBus.hpp>
#include <semantoryta/lifecycle/Lifecycle.hpp>

namespace semantoryta {

class Context;

class ScriptInstance : public std::enable_shared_from_this<ScriptInstance> {
public:
    ScriptInstance(Context& context, InstanceId id, ScriptId script, InstanceHandle handle, Value args);
    ~ScriptInstance();
    ScriptInstance(const ScriptInstance&) = delete;
    ScriptInstance& operator=(const ScriptInstance&) = delete;

    [[nodiscard]] InstanceId id() const noexcept { return m_id; }
    [[nodiscard]] ScriptId script() const noexcept { return m_script; }
    [[nodiscard]] Context* context() const noexcept { return m_context; }
    [[nodiscard]] LifecycleState state() const noexcept { return m_state; }
    [[nodiscard]] const std::optional<Error>& lastError() const noexcept { return m_lastError; }
    [[nodiscard]] u64 errorCount() const noexcept { return m_errorCount; }
    [[nodiscard]] bool has(LifecycleEvent e) const noexcept { return (m_methods >> static_cast<u32>(e)) & 1u; }

    Result<> initialize(); // Loaded → Initialized: onCreate(args), onLoad()
    Result<> start();      // Initialized → Running: onStart(), onEnable()
    Result<> update(f64 dt);
    Result<> fixedUpdate(f64 dt);
    Result<> lateUpdate(f64 dt);
    Result<> render();
    Result<> dispatchEvent(const Event& e);
    Result<> action(const Value& a);
    Result<> pause();
    Result<> resume();
    Result<> suspend(); // 스케줄러가 재운다 (콜백 없음)
    Result<> wake();
    Result<> stop();    // → Stopped: onDisable(), onStop()
    Result<> destroy(); // → Destroyed: onDestroy() (Running 이면 먼저 stop)
    Result<> recover(); // Error → Running (원인을 고친 뒤 — 핫 리로드는 HotReload 가)

    // 임의 메서드 (Running 에서만)
    Result<Value> call(std::string_view method, std::span<const Value> args = {});
    // 상태 저장 · 복원 (onSave · onRestore). onSave 가 없으면 Null
    Result<Value> save();
    Result<> restore(const Value& state);

    // --- 내부 (Context · HotReload) ---
    [[nodiscard]] InstanceHandle handle() const noexcept { return m_handle; }
    void rebind(ScriptId script, InstanceHandle handle); // 핫 리로드 커밋
    Result<> transition(LifecycleState to);
    void detachFromContext() noexcept; // 컨텍스트가 먼저 없어질 때
    void refreshMethods();
    Result<Value> invokeCallback(LifecycleEvent e, std::span<const Value> args);

private:
    Result<> requireRunning(std::string_view what) const;
    void fail(const Error& e);

    Context* m_context;
    InstanceId m_id;
    ScriptId m_script;
    InstanceHandle m_handle;
    Value m_args;
    LifecycleState m_state = LifecycleState::Loaded;
    LifecycleState m_beforeReload = LifecycleState::Running;
    std::optional<Error> m_lastError;
    u64 m_errorCount = 0;
    u32 m_methods = 0; // LifecycleEvent 비트
    bool m_inErrorHandler = false;
};

} // namespace semantoryta
