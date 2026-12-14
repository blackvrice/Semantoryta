#pragma once
// Value 이진 직렬화 (Serialization 모듈). 스크립트 상태 저장 · 복원, 격리 Worker IPC, 바이트코드 캐시 메타데이터에 쓴다.
//
// 형식 (★ 버전 1 — 바꾸면 kValueFormatVersion 을 올리고 옛 버전 읽기를 남긴다):
//   "SMV1" (4 바이트, encode 의 머리 — encodeBody 는 없음) + 값 하나
//   값 = ValueType (u8) + 본문. 정수 zigzag/LEB128 (Axiontela ByteWriter), 실수 IEEE LE, 문자열 · 바이트 = 길이 + 내용,
//   Array = 개수 + 값들, Map = 개수 + (키, 값) 들, 수학 타입 = f32 LE 들.
//
// 직렬화할 수 없는 값 (같은 프로세스 · 런타임 안에서만 뜻이 있는 것): Object · Function 은 기본 거부 (TypeError —
// "not serializable"). Handle · EntityHandle · ResourceHandle 은 숫자라 쓸 수 있지만, 복원한 쪽에서 다시 검증해야 한다
// (allowHandles = false 면 거부). Custom 은 encoded 바이트만 (data 포인터는 가지 않는다).
//
// 스레드 안전: 상태 없는 함수.

#include <span>
#include <vector>

#include <semantoryta/value/Value.hpp>

namespace semantoryta {

inline constexpr u8 kValueFormatVersion = 1;

struct ValueCodecOptions {
    bool allowHandles = true;   // Handle · EntityHandle · ResourceHandle · Enum
    bool allowReferences = false; // Object · Function (같은 런타임 · 같은 프로세스 안의 전송에만 — 저장 금지)
    u32 maxDepth = 64;
    usize maxBytes = usize{64} << 20;     // decode 입력 상한
    usize maxElements = usize{1} << 22;   // 배열 · 맵 항목 · 문자열 바이트 합 상한 (decode)
};

[[nodiscard]] Result<std::vector<u8>> encodeValue(const Value& v, const ValueCodecOptions& options = {});
[[nodiscard]] Result<Value> decodeValue(std::span<const u8> bytes, const ValueCodecOptions& options = {});

// 머리 없는 본문만 (다른 형식 안에 넣을 때)
[[nodiscard]] Result<> encodeValueBody(const Value& v, std::vector<u8>& out, const ValueCodecOptions& options = {});

// 이 값 (과 그 안의 모든 값) 을 직렬화할 수 있는가 — 안 되면 첫 위치의 설명 ("[2].owner: Object is not serializable")
[[nodiscard]] Result<> checkSerializable(const Value& v, const ValueCodecOptions& options = {});

} // namespace semantoryta
