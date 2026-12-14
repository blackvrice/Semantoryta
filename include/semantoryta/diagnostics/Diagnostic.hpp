#pragma once
// 구조화된 진단 (Diagnostics 모듈). docs/API.md "Diagnostics".
//
// 컴파일 · 실행 · 바인딩 · 권한 · 한도 오류를 같은 모양으로 — IDE (Studio · IDE) 가 그대로 표시할 수 있다 (toJson).
// 신뢰되지 않은 스크립트 사용자에게 보낼 때는 sanitizeForUntrusted 로 호스트 절대 경로 · 내부 정보를 지운다.
//
// 스레드 안전: 값 타입. DiagnosticSink 는 내부 뮤텍스 — 여러 스레드가 동시에 report 해도 된다.

#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <semantoryta/core/Error.hpp>

namespace semantoryta {

enum class Severity : u8 { Hint, Info, Warning, Error, Fatal };

[[nodiscard]] std::string_view severityName(Severity s) noexcept;

struct Diagnostic {
    ErrorCode code = ErrorCode::Unknown;
    Severity severity = Severity::Error;
    std::string message;
    SourceLocation location;
    std::vector<StackFrame> stack;
    std::string language; // "lua" · "sandboxscript" · "nova"
    std::string backend;
    ContextId context = 0;
    ScriptId script = 0;
    InstanceId instance = 0;
    std::string backendCode;  // 언어 고유 진단 코드 ("N2101", "S426")
    std::string suggestedFix; // 비면 없음

    [[nodiscard]] static Diagnostic fromError(const Error& e, Severity severity = Severity::Error);
    // 한 줄 JSON 객체 (IDE · CLI --diagnostic-format json)
    [[nodiscard]] std::string toJson() const;
    // "file:line:col: error[RuntimeError]: message"
    [[nodiscard]] std::string toText() const;
};

// 신뢰되지 않은 사용자에게 보일 진단: 절대 경로 (C:\… · /home/…) 는 파일 이름만 남기고, InternalError · BackendError 의
// 메시지는 일반 문구로 바꾼다 (호스트 내부 정보가 새지 않게). 원본은 호스트 로그에만.
[[nodiscard]] Diagnostic sanitizeForUntrusted(const Diagnostic& d);
// 문자열 안의 호스트 절대 경로를 지운다 (Windows 드라이브 · UNC · POSIX /home /Users /tmp /var …)
[[nodiscard]] std::string redactHostPaths(std::string_view text);

class DiagnosticSink {
public:
    using Listener = std::function<void(const Diagnostic&)>;

    void report(Diagnostic d);
    void setListener(Listener l);
    [[nodiscard]] std::vector<Diagnostic> snapshot() const;
    void clear();
    // 보관 상한 (넘으면 오래된 것부터 버린다). 기본 1024
    void setCapacity(usize n);

private:
    mutable std::mutex m_mutex;
    std::vector<Diagnostic> m_items;
    Listener m_listener;
    usize m_capacity = 1024;
};

} // namespace semantoryta
