#pragma once
// API 프로필 — SandboxScript 언어가 아는 호스트 표 (호스트 함수 · 불투명 타입 · 콜백 · 엔진 컴포넌트).
//
// 언어 (문법 · 검사기 · 코드 생성 · 검증기 · VM) 와 ABI 스키마 (AbiType · HostFunction · HostCapability · CallbackInfo ·
// EngineComponentAccess · GameEventKind) 는 Semantoryta 가 갖고, 어떤 함수 · 컴포넌트 · 콜백이 있는지 (표의 데이터) 는
// 호스트가 갖는다. 호스트는 첫 컴파일 · 실행 전에 한 번 setApiProfile 로 준다 (프로세스 하나에 하나 — 그 뒤에는 바꿀 수
// 없다: 바이트코드의 Host API 지문 · import 자리가 이 표에 묶인다).
//
// 프로필을 주지 않으면 빈 표 — 언어 핵심 (수 · 문자열 · 배열 · 구조체 · 수학 내장 함수 · defineSystem 없는 export 함수)
// 만 컴파일된다.
#include <span>
#include <string_view>

#include "semantoryta/sbs/api/EngineComponents.hpp"
#include "semantoryta/sbs/api/HostApi.hpp"

namespace semantoryta::sbs::api {

struct ApiProfile {
    std::string_view name; // "sandbox" — 진단 · 로그용
    std::span<const HostFunction> hostFunctions;
    std::span<const OpaqueTypeInfo> opaqueTypes;
    std::span<const CallbackInfo> callbacks;
    std::span<const EngineComponentAccess> engineComponents;
};

// 첫 사용 (apiProfile 호출) 전에만 바꿀 수 있다. 이미 쓰였으면 false (같은 프로필을 다시 주면 true).
bool setApiProfile(const ApiProfile& profile) noexcept;
[[nodiscard]] const ApiProfile& apiProfile() noexcept; // 부르면 동결된다
[[nodiscard]] bool apiProfileFrozen() noexcept;
[[nodiscard]] bool apiProfileSet() noexcept; // setApiProfile 이 한 번이라도 성공했나 (동결하지 않는다)

} // namespace semantoryta::sbs::api
