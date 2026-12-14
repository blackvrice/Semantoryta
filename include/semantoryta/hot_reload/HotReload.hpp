#pragma once
// 스크립트 핫 리로드 (HotReload 모듈). docs/API.md "HotReload".
//
// 과정 (Context::reload 가 한다):  변경 감지 → 컴파일 → 검증 (최상위 실행) → 새 인스턴스 준비 → 상태 이전 (onSave →
// migrate → onReload/onRestore) → 커밋.  어느 단계든 실패하면 새 상태를 버리고 이전 스크립트 · 인스턴스를 그대로 둔다.
//
// HotReloader 는 파일 감시 (폴링: 수정 시각 + 내용 SHA-256 — 시각만 바뀐 저장은 무시) 와 결과 알림 (리스너 + 이벤트
// "semantoryta.reload") 을 맡는다. Studio · IDE 는 리스너나 이벤트로 결과를 바로 보여 준다.
//
// 한계 (docs/ARCHITECTURE.md 9장):
//   - 이미 일어난 외부 부작용 (네이티브 호출로 바꾼 월드 상태 등) 은 되돌리지 않는다.
//   - 실행 중인 코루틴 · 이벤트 구독은 이전 함수를 계속 가리킨다 (스크립트가 onReload 에서 다시 구독해야 한다).
//   - require 로 불러온 모듈의 캐시는 백엔드 안에 남는다 — 모듈 파일 변경은 그 모듈을 쓰는 진입 스크립트를 다시
//     불러와도 반영되지 않는다 [계획: 모듈 의존성 그래프 리로드].
//
// 스레드: 런타임 소유 스레드에서만.

#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <semantoryta/runtime/Runtime.hpp>

namespace semantoryta {

struct ReloadEvent {
    ContextId context = 0;
    std::string script; // 가상 이름
    ScriptId oldScript = 0;
    ScriptId newScript = 0; // 실패하면 0
    bool success = false;
    u32 instancesMigrated = 0;
    f64 milliseconds = 0.0;
    std::optional<Error> error;
};

class HotReloader {
public:
    explicit HotReloader(Runtime& runtime);

    // 스크립트를 파일과 묶는다. file 이 비면 ScriptSource::hostPath
    Result<> watch(Context& context, ScriptId script, std::filesystem::path file = {});
    void unwatch(ContextId context, ScriptId script);
    void unwatchContext(ContextId context);
    [[nodiscard]] usize watchedCount() const noexcept { return m_watched.size(); }

    // 바뀐 파일을 모두 다시 불러온다
    std::vector<ReloadEvent> poll(const ReloadOptions& options = {});
    // 새 원문으로 바로 (편집기 저장 버퍼 · 테스트)
    ReloadEvent reload(Context& context, ScriptId script, std::string newCode, const ReloadOptions& options = {});

    void setListener(std::function<void(const ReloadEvent&)> listener) { m_listener = std::move(listener); }

private:
    struct Watched {
        ContextId context = 0;
        ScriptId script = 0;
        std::filesystem::path file;
        std::filesystem::file_time_type stamp{};
        std::string digest;
    };
    void notify(const ReloadEvent& e);

    Runtime& m_runtime;
    std::vector<Watched> m_watched;
    std::function<void(const ReloadEvent&)> m_listener;
};

} // namespace semantoryta
