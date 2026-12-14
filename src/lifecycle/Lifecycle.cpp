#include <semantoryta/lifecycle/Lifecycle.hpp>

namespace semantoryta {

std::string_view lifecycleStateName(LifecycleState s) noexcept {
    constexpr std::array<std::string_view, 10> kNames{"Created", "Loaded",    "Initialized", "Running", "Paused",
                                                      "Suspended", "Reloading", "Error",       "Stopped", "Destroyed"};
    const auto i = static_cast<usize>(s);
    return i < kNames.size() ? kNames[i] : std::string_view("?");
}

bool isValidTransition(LifecycleState from, LifecycleState to) noexcept {
    using S = LifecycleState;
    if (from == S::Destroyed) {
        return false; // 끝 상태
    }
    if (to == S::Destroyed) {
        // 실행 중에 바로 파괴하지 않는다 — 먼저 Stop (onStop 이 불린다). 시작 전 상태는 바로 파괴할 수 있다
        return from == S::Created || from == S::Loaded || from == S::Stopped || from == S::Error;
    }
    switch (from) {
    case S::Created:
        return to == S::Loaded || to == S::Error;
    case S::Loaded:
        return to == S::Initialized || to == S::Error;
    case S::Initialized:
        return to == S::Running || to == S::Stopped || to == S::Error;
    case S::Running:
        return to == S::Paused || to == S::Suspended || to == S::Reloading || to == S::Error || to == S::Stopped;
    case S::Paused:
        return to == S::Running || to == S::Reloading || to == S::Error || to == S::Stopped;
    case S::Suspended:
        return to == S::Running || to == S::Reloading || to == S::Error || to == S::Stopped;
    case S::Reloading:
        // 성공 = 원래 상태로 (Running · Paused · Suspended), 실패 롤백도 원래 상태로, 이전 실패 상태 복귀 = Error
        return to == S::Running || to == S::Paused || to == S::Suspended || to == S::Error;
    case S::Error:
        // 고친 스크립트로 다시 불러오기 · 명시적 복구 · 정지
        return to == S::Reloading || to == S::Running || to == S::Stopped;
    case S::Stopped:
        return false; // Destroyed 만 (위에서)
    case S::Destroyed:
        return false;
    }
    return false;
}

std::string_view lifecycleEventName(LifecycleEvent e) noexcept {
    constexpr std::array<std::string_view, kLifecycleEventCount> kNames{
        "Create", "Load",   "Start", "Enable", "Disable", "Update", "FixedUpdate", "LateUpdate", "Event", "Action",
        "Render", "Pause",  "Resume", "Reload", "Stop",   "Destroy", "Error",      "Save",       "Restore"};
    const auto i = static_cast<usize>(e);
    return i < kNames.size() ? kNames[i] : std::string_view("?");
}

LifecycleNames LifecycleNames::semantoryta() {
    LifecycleNames n;
    for (usize i = 0; i < kLifecycleEventCount; ++i) {
        n.names[i] = "on" + std::string(lifecycleEventName(static_cast<LifecycleEvent>(i)));
    }
    return n;
}

LifecycleNames LifecycleNames::sandbox() {
    LifecycleNames n; // 나머지는 빈 이름 (Sandbox defineSystem 에 없는 콜백)
    n[LifecycleEvent::Start] = "onStart";
    n[LifecycleEvent::FixedUpdate] = "onTick";
    n[LifecycleEvent::Update] = "onUpdate";
    n[LifecycleEvent::LateUpdate] = "onLateUpdate";
    n[LifecycleEvent::Event] = "onEvent";
    n[LifecycleEvent::Action] = "onAction";
    n[LifecycleEvent::Render] = "onRender";
    n[LifecycleEvent::Stop] = "onStop";
    n[LifecycleEvent::Restore] = "onMigrate";
    return n;
}

} // namespace semantoryta
