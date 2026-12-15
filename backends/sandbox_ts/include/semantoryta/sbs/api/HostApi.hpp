#pragma once
// Host API 표 — 스크립트가 부르는 엔진 함수의 단일 정의. ADR-0057, docs/19-SANDBOXSCRIPT.md 10장.
//
// 이 표 하나를 컴파일러의 타입 검사 (v0.3 M1-T2), 로드 때 이름 묶기 · 검증기 (M1-T3), C++ 바인딩 등록 검사 (M2-T2),
// sandbox.d.ts 생성 (M2-T2) 이 읽는다. 항목의 id 는 영속 이름이다 (바이트코드 import 표가 이 이름으로 부른다 — 표의
// 순서 · 인덱스는 영속하지 않는다). 항목을 지우거나 시그니처를 바꾸면 kHostApiVersion 을 올린다 (더하기만이면 그대로).
//
// 클라이언트 항목 (v0.3 M5-T3, ADR-0067): 주인 ClientContext · 도메인 Client — client.tick · frame · dt · read · has ·
// query (읽기만 — 복제 월드) · label · print (화면 글자). 서버 항목과 이름 · 주인이 달라 서로 부를 수 없다 (검사기가
// 주인 타입으로 찾는다). 컴포넌트 항목 (v0.3 M3-T3, ADR-0060): ctx.read · has · query · write. 컴포넌트를 받는 항목은
// 제네릭이다 — 매개변수 Component (ComponentRef<T>) 가 T 를 정하고, ComponentData (T) · ComponentDataOrNull (T | null)
// 이 그 T 다 (검사기가 인자의 컴포넌트 타입으로 푼다). VM 은 T 를 칸 목록으로 펼쳐 넘기고 결과 칸 목록에서 T 를 만든다
// (Interpreter).

#include <array>
#include <span>
#include <string>
#include <string_view>

#include "semantoryta/sbs/foundation/types/Types.hpp"
#include "semantoryta/sbs/api/Callbacks.hpp"
#include "semantoryta/sbs/api/TableView.hpp"

namespace semantoryta::sbs::api {

inline constexpr u32 kHostApiVersion = 1;

// ABI 타입 (ADR-0057 4). 스크립트 타입 이름은 abiTypeName
enum class AbiType : u8 {
    Void,
    Bool,
    I32,
    Number,
    String,
    Entity,        // 불투명 — 호출 안에서만 유효한 개체 핸들
    ServerContext, // 콜백의 ctx (서버 도메인)
    // 컴포넌트 (v0.3 M3-T3) — 한 항목 안에서 같은 T
    Component,           // ComponentRef<T> — 불투명 (stableId), 바이트코드 LOADK
    ComponentData,       // T — 구조체 (필드 이름 순)
    ComponentDataOrNull, // T | null
    EntityList,          // Entity[] (질의 결과 — saveId 오름차순)
    ClientContext,       // 클라이언트 콜백의 ctx (v0.3 M5-T3 — 값은 .sbc 에 남는다: 끝에만 더한다)
    EntityOrNull,        // Entity | null (v0.5 M2-T3 — ctx.spawn 의 결과, 레지스터는 상자)
    NumberList,          // number[] (v0.5 M8-T8 — ctx.pathPoints 의 결과, 원소 = f64)
};

enum class HostDomain : u8 { Server, Client };

// 효과 종류 — 권한 · 비용 검토의 단위 (ADR-0057 1)
// Display = 화면 표시 (클라이언트), Output = 클라이언트가 내보내는 것 — 신호 · 소리 (v0.5 M2-T6)
enum class HostEffect : u8 { Read, Write, Structural, Random, Log, Display, Output };

// 주인 (ctx) 을 뺀 매개변수 상한 — 5 = ctx.shapeCast (v0.12 RT-06-6). .sbc import 의 인자 수 상한 (+1) 이 같이 늘었다
// (옛 파일은 4 이하라 그대로 읽힌다)
inline constexpr usize kMaxHostParams = 5;

struct HostFunction {
    std::string_view id;     // "ctx.tick" — 영속 이름
    AbiType owner;           // 이 타입의 멤버다 (ctx.tick → ServerContext)
    std::string_view member; // 스크립트에서 쓰는 이름 ("tick")
    bool property;           // true = 속성 (ctx.tick), false = 메서드 (ctx.log(…))
    AbiType result;
    std::array<AbiType, kMaxHostParams> params;
    std::array<std::string_view, kMaxHostParams>
        paramNames; // d.ts 의 매개변수 이름 (정규형 · 지문에는 들어가지 않는다)
    u8 paramCount;
    HostDomain domain;
    HostEffect effect;
    HostCapability capability; // 권한 묶음 (v0.5 M2-T7 — Callbacks.hpp, 22 3.2). 지문에 든다
    u32 fuelBase;              // 연료 비용 — 부를 때마다. 질의는 결과 개체마다 더 (HostResult::extraFuel)
    std::string_view doc;
};

// 표 (데이터는 ApiProfile — 호스트가 준다). 찾기는 id · (owner, member) 로
[[nodiscard]] std::span<const HostFunction> profileHostFunctions() noexcept;
inline constexpr TableView<HostFunction, &profileHostFunctions> kHostFunctions{};

// 제네릭 항목 (Component 매개변수가 있다) 인가
// 월드 상태 항목 (ctx.state · setState) — 컴포넌트 인자가 defineState 의 것이어야 한다 (다른 항목은 그 반대)
[[nodiscard]] constexpr bool isStateFunction(const HostFunction& f) noexcept {
    return f.id == "ctx.state" || f.id == "ctx.setState";
}

[[nodiscard]] constexpr bool isComponentGeneric(const HostFunction& f) noexcept {
    for (u8 i = 0; i < f.paramCount; ++i) {
        if (f.params[i] == AbiType::Component) {
            return true;
        }
    }
    return false;
}

// 불투명 SDK 타입 — "sandbox" 모듈이 내보내는 타입 이름
struct OpaqueTypeInfo {
    AbiType abi;
    std::string_view name;
    std::string_view doc;
};
[[nodiscard]] std::span<const OpaqueTypeInfo> profileOpaqueTypes() noexcept;
inline constexpr TableView<OpaqueTypeInfo, &profileOpaqueTypes> kOpaqueTypes{};

[[nodiscard]] std::string_view abiTypeName(AbiType t) noexcept;
[[nodiscard]] const HostFunction* findHostFunction(std::string_view id) noexcept;
[[nodiscard]] const HostFunction* findHostMember(AbiType owner, std::string_view member) noexcept;
[[nodiscard]] usize hostFunctionIndex(const HostFunction& f) noexcept;
// 표 지문 — 항목 정규형의 FNV-1a 64 (.sbc 머리 [M1-T3]). 순서와 무관하게 id 정렬 순으로 만든다
[[nodiscard]] u64 hostApiFingerprint();
// 항목 정규형 한 줄: "ctx.log ServerContext.log(string): void server log 16"
[[nodiscard]] std::string canonicalSignature(const HostFunction& f);

} // namespace semantoryta::sbs::api
