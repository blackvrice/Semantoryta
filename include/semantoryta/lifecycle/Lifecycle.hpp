#pragma once
// 스크립트 생명주기 (Lifecycle 모듈). docs/API.md "Lifecycle".
//
// 상태:
//   Created → Loaded → Initialized → Running ⇄ Paused / Suspended / Reloading / Error → Stopped → Destroyed
//
// 잘못된 전환 (중복 초기화 · 중복 종료 · 종료 뒤 호출) 은 InvalidState — isValidTransition 이 단일 규칙이다.
// 콜백 이름은 LifecycleNames 로 바꿀 수 있다: Semantoryta 기본 (onCreate · onUpdate …) 과 Sandbox 호환
// (LifecycleNames::sandbox() — onTick = FixedUpdate, onUpdate = Update, onStart · onStop · onEvent · onAction · onRender ·
// onLateUpdate, 그 밖 이름은 Sandbox 에 없다 — docs/analysis/SANDBOX_SCRIPT_ANALYSIS.md 4장).

#include <array>
#include <string>
#include <string_view>

#include <semantoryta/core/Error.hpp>

namespace semantoryta {

enum class LifecycleState : u8 {
    Created,
    Loaded,
    Initialized,
    Running,
    Paused,
    Suspended, // 스케줄러가 재움 (콜백을 부르지 않는다 — 이벤트 · 시간으로 깨어난다)
    Reloading,
    Error,
    Stopped,
    Destroyed,
};

[[nodiscard]] std::string_view lifecycleStateName(LifecycleState s) noexcept;
[[nodiscard]] bool isValidTransition(LifecycleState from, LifecycleState to) noexcept;
// 이 상태에서 콜백 (update · event …) 을 부를 수 있는가
[[nodiscard]] constexpr bool acceptsCallbacks(LifecycleState s) noexcept {
    return s == LifecycleState::Running;
}

enum class LifecycleEvent : u8 {
    Create,
    Load,
    Start,
    Enable,
    Disable,
    Update,
    FixedUpdate,
    LateUpdate,
    Event,
    Action,
    Render,
    Pause,
    Resume,
    Reload,
    Stop,
    Destroy,
    Error,
    Save,    // 상태 저장 (핫 리로드 · 직렬화) — onSave() → Value
    Restore, // 상태 복원 — onRestore(state)
};
inline constexpr usize kLifecycleEventCount = 19;

[[nodiscard]] std::string_view lifecycleEventName(LifecycleEvent e) noexcept;

// 이벤트 → 스크립트 메서드 이름 (빈 이름 = 그 언어 · 호환 모드에 없음)
struct LifecycleNames {
    std::array<std::string, kLifecycleEventCount> names;

    [[nodiscard]] const std::string& operator[](LifecycleEvent e) const noexcept {
        return names[static_cast<usize>(e)];
    }
    std::string& operator[](LifecycleEvent e) noexcept { return names[static_cast<usize>(e)]; }

    // onCreate · onLoad · onStart · onEnable · onDisable · onUpdate · onFixedUpdate · onLateUpdate · onEvent · onAction ·
    // onRender · onPause · onResume · onReload · onStop · onDestroy · onError · onSave · onRestore
    [[nodiscard]] static LifecycleNames semantoryta();
    // Sandbox defineSystem 호환: onStart · onTick (FixedUpdate) · onUpdate · onLateUpdate · onEvent · onAction · onRender ·
    // onStop · onMigrate (Restore)
    [[nodiscard]] static LifecycleNames sandbox();
};

} // namespace semantoryta
