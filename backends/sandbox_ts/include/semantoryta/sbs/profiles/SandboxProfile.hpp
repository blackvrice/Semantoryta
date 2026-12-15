#pragma once
// Sandbox 게임 API 프로필 — blackvrice/Sandbox 의 Host API · 콜백 · 엔진 컴포넌트 표 (Sandbox 커밋 a7f99b9 의 데이터 그대로).
//
// [이전 중] 이 데이터는 Sandbox 소유다. Sandbox 가 Semantoryta 패키지로 옮길 때 이 파일 (profiles/sandbox) 을 Sandbox
// 저장소로 옮기고, Semantoryta 에서는 지운다 (CMake 옵션 SEMANTORYTA_SBS_SANDBOX_PROFILE). 그때까지는 CLI · 시험 ·
// 예제가 Sandbox 스크립트를 그대로 컴파일하도록 여기 둔다. docs/SANDBOX_MIGRATION.md
#include "semantoryta/sbs/api/ApiProfile.hpp"

namespace semantoryta::sbs::profiles {

[[nodiscard]] const api::ApiProfile& sandboxApiProfile() noexcept;

} // namespace semantoryta::sbs::profiles
