#pragma once
// Value ↔ JSON 텍스트 (Serialization 모듈). 매니페스트 · API 메타데이터 · IDE 진단 · 디버그 출력에 쓴다.
//
// - toJson: Null/Bool/숫자/String/Array/Map 만 표현할 수 있다. Map 의 키는 String 이어야 한다. 그 밖 (Object · Function ·
//   Handle · Bytes · 수학 타입) 은 TypeError — 정보를 잃는 변환을 조용히 하지 않는다. NaN · Inf 도 TypeError.
// - parseJson: RFC 8259. 정수는 Int64 (넘으면 Float64), 소수 · 지수는 Float64. 깊이 상한 (기본 128) · 입력 크기 상한.
//   객체 키 차례를 지킨다. 같은 키가 두 번 = ParseError 대신 SyntaxError (모호한 입력을 받지 않는다).
//
// 스레드 안전: 상태 없는 함수.

#include <string>
#include <string_view>

#include <semantoryta/value/Value.hpp>

namespace semantoryta {

struct JsonWriteOptions {
    bool pretty = false;
    u32 indent = 2;
};

struct JsonReadOptions {
    u32 maxDepth = 128;
    usize maxBytes = usize{64} << 20;
};

[[nodiscard]] std::string jsonEscape(std::string_view s); // 따옴표 없이 이스케이프한 본문
[[nodiscard]] bool isValidUtf8(std::string_view s) noexcept; // 엄격 (과잉 길이 · 대리 · 범위 밖 거부)
[[nodiscard]] Result<std::string> toJson(const Value& v, const JsonWriteOptions& options = {});
[[nodiscard]] Result<Value> parseJson(std::string_view text, const JsonReadOptions& options = {});

} // namespace semantoryta
