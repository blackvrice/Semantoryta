#pragma once
// 고정 폭 정수 별칭 · 공통 식별자 (Core 모듈). Axiontela Base 의 별칭을 그대로 쓴다.

#include <cstddef>
#include <cstdint>
#include <string_view>

#include <axiontela/base/Types.hpp>

namespace semantoryta {

using axiontela::f32;
using axiontela::f64;
using axiontela::i16;
using axiontela::i32;
using axiontela::i64;
using axiontela::i8;
using axiontela::u16;
using axiontela::u32;
using axiontela::u64;
using axiontela::u8;
using axiontela::usize;

// 런타임 안에서 유일한 식별자. 0 = 없음. 런타임마다 1 부터 늘어난다 (재사용하지 않는다)
using ContextId = u64;
using ScriptId = u64;
using InstanceId = u64;
using TaskId = u64;
using SubscriptionId = u64;
using CoroutineId = u64;
using TypeId = u32;

// 실행 신뢰 수준 (docs/SECURITY.md 2장)
// 실행 도메인 (게임 서버 · 클라이언트 분리 — docs/SECURITY.md 7장). Client 는 서버 권한 API 를 부를 수 없다
enum class ExecutionDomain : u8 { Any, Server, Client, Shared };

enum class TrustLevel : u8 {
    Trusted,    // 애플리케이션 개발자의 코드 — Native FFI · 바이트코드 · JIT 허용 가능
    Restricted, // 검증된 런타임 안의 제한형 사용자 스크립트 — 허락된 API 만, 한도 필수
    Isolated,   // 신뢰되지 않은 외부 코드 — 별도 Worker 프로세스 필수 (같은 프로세스에서 실행 거부)
};

[[nodiscard]] constexpr std::string_view trustLevelName(TrustLevel t) noexcept {
    switch (t) {
    case TrustLevel::Trusted:
        return "trusted";
    case TrustLevel::Restricted:
        return "restricted";
    case TrustLevel::Isolated:
        return "isolated";
    }
    return "?";
}

} // namespace semantoryta
