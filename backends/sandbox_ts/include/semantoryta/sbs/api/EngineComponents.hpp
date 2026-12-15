#pragma once
// 엔진 컴포넌트 접근 표 (v0.5 M2-T1 — ADR-0080 1, docs/20-CREATOR-ALPHA.md 3.1). 스크립트가 엔진 컴포넌트를 볼 수 있는
// 단일 정의 — Host 표 (HostApi.hpp) 와 같은 방식: 검사기 (import { Transform } from "sandbox"), SDK 선언
// (sandbox.d.ts), Host API 지문, 검증기, 엔진 바인딩 (core/script/EngineComponentAccess) 이 이 표만 본다.
//
//   항목  id (카탈로그 이름 — stableId = fnv1a64(id), 스크립트 컴포넌트와 같다) · 스크립트 이름 · 읽기 도메인 ·
//         필드 (이름 순 — 스크립트 컴포넌트의 칸 순서와 같은 규칙, ADR-0059 2)
//   읽기  Server = 서버 시스템만 (ctx.read · has · query), Both = 클라이언트 시스템도 (client.read … — 복제 월드).
//         복제하지 않는 컴포넌트는 Both 가 될 수 없다 (시험이 카탈로그의 Replicated 와 맞춘다)
//   쓰기  (M2-T2) Server 인 컴포넌트만 ctx.write — 값은 쓰기 버퍼 → 호출 끝에 적용 (스크립트 컴포넌트와 같다). 범위 =
//         카탈로그 FieldMeta (밖이면 HostError — 그 호출의 쓰기를 버린다), 유한 · f32, ClampToWorld 필드는 경계 안으로
//         자른다. 공간 색인은 다음 틱 단계 4 가 다시 만든다, 체력 · 에너지 0 이하는 엔진의 죽음 규칙 (LifecycleSystem)
//   없음  표에 없는 엔진 컴포넌트 (ai.* · core.identity · core.lifetime · debug.* …) 와 표에 없는 필드는 보이지 않는다.
//         import 하면 S416, 실행 때 표에 없는 엔진 stableId 는 HostError. 칸 종류로 나타낼 수 없는 것 (game.score 의
//         배열 · core.tags 의 비트 · core.prefab 의 문자열) 은 [계획] — 따로 API (태그 이름 · 점수 칸) 로
//   버전  항목 · 필드를 더하면 Host API 지문만 바뀐다 (kHostApiVersion 그대로). 빼거나 종류를 바꾸면 kHostApiVersion ++

#include <array>
#include <span>
#include <string_view>

#include "semantoryta/sbs/api/ComponentSchema.hpp"
#include "semantoryta/sbs/api/TableView.hpp"

namespace semantoryta::sbs::api {

enum class EngineRead : u8 { Server, Both };
// 쓰기 (v0.5 M2-T2): None = 엔진 관리 (ctx.write 에 넘기면 S404 · HostError), Server = 서버 시스템이 ctx.write 로
enum class EngineWrite : u8 { None, Server };
// 필드의 쓰기 규칙 (v0.5 M2-T2). 범위는 카탈로그의 FieldMeta 그대로 (엔진 명령과 같은 검사 — 표에 다시 적지 않는다)
enum class EngineFieldRule : u8 {
    None,
    ClampToWorld, // Vec2 위치 — 월드 경계 안으로 자른다 (오류가 아니다, WorldGrid::clampPoint)
};

struct EngineFieldAccess {
    std::string_view name;
    ComponentFieldKind kind; // I32 · F32 · Bool · Vec2 (엔진의 u8 · u32 · Tick 은 I32 로 읽는다)
    EngineFieldRule rule;
    std::string_view doc;
};

struct EngineComponentAccess {
    std::string_view id;         // "core.transform"
    std::string_view scriptName; // "Transform" — import 이름 · 데이터 타입 이름
    EngineRead read;
    EngineWrite write;
    std::span<const EngineFieldAccess> fields; // 이름 순
    std::string_view doc;
};

// 표 — id 순 (데이터는 ApiProfile — 호스트가 준다. 찾기는 id · 스크립트 이름으로)
[[nodiscard]] std::span<const EngineComponentAccess> profileEngineComponents() noexcept;
inline constexpr TableView<EngineComponentAccess, &profileEngineComponents> kEngineComponents{};

[[nodiscard]] const EngineComponentAccess* findEngineComponent(std::string_view id) noexcept;
[[nodiscard]] const EngineComponentAccess* findEngineComponentByScriptName(std::string_view name) noexcept;

// 검사기 · 시험용 스키마 (필드 이름 순, 기본값 0 — 엔진 컴포넌트는 스크립트가 만들지 않는다)
[[nodiscard]] ComponentSchema engineComponentSchema(const EngineComponentAccess& entry);

[[nodiscard]] std::string_view engineReadName(EngineRead r) noexcept;
[[nodiscard]] std::string_view engineWriteName(EngineWrite w) noexcept;

} // namespace semantoryta::sbs::api
