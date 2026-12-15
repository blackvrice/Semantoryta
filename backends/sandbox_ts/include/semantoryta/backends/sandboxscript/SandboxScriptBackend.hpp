#pragma once
// SandboxScript 백엔드 (Semantoryta::BackendSandboxScript) — Sandbox 의 제한형 TypeScript 를 그대로 돌린다.
// docs/BACKENDS.md "SandboxScript", docs/analysis/SANDBOX_SCRIPT_ANALYSIS.md.
//
// 컴파일러 · 검증기 · 인터프리터는 Sandbox 에서 옮긴 언어 (<semantoryta/sbs/...>, PROVENANCE.md) 다. 이 어댑터가
// 하는 일:
//   - load: 파일 하나 + 상대 import ("./b") 를 호스트 모듈 해석기로 모아 compileScripts → bc::verify (검증 통과만 실행).
//     바이트코드 (.sbc) 는 Trusted 컨텍스트 + allowBytecode 일 때만 (deserialize → verify).
//   - execute: SandboxScript 는 최상위 실행 코드가 없다 — 모듈 설명 {exports, systems} 을 돌려준다.
//   - invoke: export 함수 ("name" · "scripts/a.ts:name"). 인자 · 결과는 i32 · number · boolean · string (결과만) ·
//     배열 · 구조체 (결과만) · null 상자 · 불투명 (Entity → EntityHandle).
//   - 호스트 함수 (ctx.* · client.*): Sandbox 엔진 표 (api::kHostFunctions) 의 id 그대로 Semantoryta 네이티브 모듈
//     "ctx" · "client" 의 함수로 넘긴다 (권한 · 스레드 검사는 Context::callNative). 등록되지 않았으면 HostError.
//     콜백마다 허락 Capability 표 (api::kCallbacks) 와 도메인 (Server · Client) 을 Sandbox ScriptHost 와 같이 검사한다.
//   - 인스턴스: defineSystem 시스템 하나 = 인스턴스 하나. 메서드 이름은 Sandbox 그대로 (onStart · onTick · onUpdate ·
//     onLateUpdate · onEvent · onAction · onRender · onStop · onMigrate · onPrePhysics) — ContextConfig::lifecycle 에
//     LifecycleNames::sandbox() 를 쓰면 Semantoryta 생명주기와 이어진다.
//   - 한도: 명령 = 연료 (fuel), 메모리 = 아레나 바이트, 깊이 = 호출 깊이. 실행 중단 (interrupt) 은 지원하지 않는다 —
//     연료가 실행 종료를 보장한다.
//
// 디버거 (vm/Debug) · 프로파일 (함수별 연료) 연동은 [계획] — capability 로 알리지 않는다.

#include <memory>

#include <semantoryta/backend/Backend.hpp>

namespace semantoryta::sbs::api {
struct ApiProfile;
}

namespace semantoryta::backends::sandboxscript {

// profile: 이 프로세스의 SandboxScript API 프로필 (호스트 함수 · 콜백 · 엔진 컴포넌트 표 — <semantoryta/sbs/api/ApiProfile.hpp>).
// nullptr 면 이미 정해진 프로필 (또는 빈 프로필) 을 쓴다. 다른 프로필이 이미 쓰이고 있으면 nullptr 을 돌려준다
// (프로필은 프로세스에 하나 — 바이트코드의 Host API 지문이 묶인다).
[[nodiscard]] std::unique_ptr<IScriptBackend> createBackend(const sbs::api::ApiProfile* profile = nullptr);

} // namespace semantoryta::backends::sandboxscript
