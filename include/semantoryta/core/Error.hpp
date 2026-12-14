#pragma once
// 오류 · 결과 (Core 모듈). docs/API.md "Core".
//
// - 실패할 수 있는 공개 함수는 Result<T> 를 돌려준다. 예외를 밖으로 던지지 않는다 (C ABI 경계 · 백엔드 경계에서 잡는다).
// - 스크립트 오류 (문법 · 실행 · 한도 초과) 도 Error 로 — Error::location 에 원본 위치, stack 에 호출 경로.
// - 지원하지 않는 기능은 ErrorCode::Unsupported — 성공처럼 처리하지 않는다.
//
// 스레드 안전: 값 타입. 서로 다른 객체는 동시에 써도 된다.
//
//   semantoryta::Result<int> parse(std::string_view s) {
//       if (s.empty()) return semantoryta::makeError(semantoryta::ErrorCode::InvalidArgument, "empty");
//       return 42;
//   }

#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include <semantoryta/core/Types.hpp>

namespace semantoryta {

// ★ 값은 C ABI (semantoryta_status) 와 같다 — 바꾸거나 재사용하지 않고 끝에 더한다.
enum class ErrorCode : u16 {
    Ok = 0,
    Unknown,
    InvalidArgument,
    InvalidState,           // 잘못된 생명주기 전환 · 종료 뒤 호출
    InvalidHandle,          // 없거나 세대가 다른 핸들 · 다른 런타임의 핸들
    NotFound,
    AlreadyExists,
    Unsupported,            // 백엔드 · 플랫폼이 지원하지 않는다 (Capability 로 미리 알 수 있다)
    SyntaxError,
    SemanticError,
    TypeError,              // 값 변환 · 인자 타입 불일치
    CompileError,
    RuntimeError,           // 스크립트가 던진 오류
    NativeBindingError,     // 네이티브 함수가 실패했다
    ModuleResolutionError,  // 모듈을 찾지 못함 · 허락되지 않은 경로 · 순환
    PermissionDenied,
    MemoryLimitExceeded,
    InstructionLimitExceeded,
    ExecutionTimeout,
    StackOverflow,
    Interrupted,            // interrupt() 로 멈춤
    Cancelled,
    BackendError,           // 백엔드 내부 오류
    IoError,
    IntegrityError,         // 체크섬 · 바이트코드 검증 실패
    VersionMismatch,
    IsolationUnavailable,   // 요구한 격리 수준을 이 플랫폼에서 제공할 수 없다
    WorkerCrashed,          // 격리 Worker 프로세스가 죽었다
    LimitExceeded,          // 그 밖의 자원 한도 (이벤트 · 모듈 · 작업 · 객체 수 · 문자열 길이)
    InternalError,
};
inline constexpr ErrorCode kLastErrorCode = ErrorCode::InternalError;

[[nodiscard]] std::string_view errorCodeName(ErrorCode code) noexcept;

// 원본 위치 (1 부터, 없으면 0)
struct SourceLocation {
    std::string file; // 가상 경로 ("scripts/main.lua") — 신뢰되지 않은 사용자에게 보일 수 있다 (호스트 절대 경로 금지)
    u32 line = 0;
    u32 column = 0;
    u32 endLine = 0;
    u32 endColumn = 0;

    [[nodiscard]] bool empty() const noexcept { return file.empty() && line == 0; }
    bool operator==(const SourceLocation&) const = default;
};

struct StackFrame {
    std::string function; // 비면 익명 · 최상위
    SourceLocation location;
};

struct Error {
    ErrorCode code = ErrorCode::Unknown;
    std::string message;
    SourceLocation location;
    std::vector<StackFrame> stack; // 안쪽 (오류 자리) 부터
    std::string backend;           // "lua", "sandboxscript", … 없으면 빈 문자열

    // "RuntimeError: <message> [file:line:col]"
    [[nodiscard]] std::string describe() const;
};

template <class T = void>
using Result = std::expected<T, Error>;

[[nodiscard]] inline std::unexpected<Error> makeError(ErrorCode code, std::string message) {
    return std::unexpected<Error>(Error{code, std::move(message), {}, {}, {}});
}
[[nodiscard]] inline std::unexpected<Error> makeError(ErrorCode code, std::string message, SourceLocation where) {
    return std::unexpected<Error>(Error{code, std::move(message), std::move(where), {}, {}});
}
[[nodiscard]] inline std::unexpected<Error> makeError(Error e) {
    return std::unexpected<Error>(std::move(e));
}

// 오류 코드가 실행 한도 초과인가 (메모리 · 명령 · 시간 · 스택 · 그 밖 한도)
[[nodiscard]] constexpr bool isLimitError(ErrorCode c) noexcept {
    return c == ErrorCode::MemoryLimitExceeded || c == ErrorCode::InstructionLimitExceeded ||
           c == ErrorCode::ExecutionTimeout || c == ErrorCode::StackOverflow || c == ErrorCode::LimitExceeded;
}

} // namespace semantoryta
