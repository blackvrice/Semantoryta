#pragma once
// 언어별 바이트코드 캐시 (Bytecode 모듈). docs/API.md "Bytecode".
//
// Semantoryta 는 공통 바이트코드 · VM 을 만들지 않는다 — 각 백엔드의 바이트코드 (Lua 청크 · SandboxScript .sbc 등) 를
// 그대로 담고, 다음을 붙여 검증한다:
//   헤더 "SMBC" · 형식 버전 · 백엔드 이름 · 백엔드 (엔진) 버전 · SDK 버전 · 원문 SHA-256 · 내용 SHA-256 · 디버그 정보 유무
// get 은 키 (백엔드 · 엔진 버전 · 원문 해시 · strip 여부) 가 모두 같고 내용 해시가 맞을 때만 돌려준다. 다르면 캐시 항목을
// 지우고 NotFound / IntegrityError.
//
// ⚠ 바이트코드는 신뢰된 컨텍스트에서만 실행한다 (Context::load 가 Trusted + allowBytecode 를 요구한다). 해시는 우발적
// 손상 · 버전 불일치를 막을 뿐, 악의적으로 만든 바이트코드를 안전하게 만들지 않는다.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include <semantoryta/core/Error.hpp>

namespace semantoryta {

struct BytecodeKey {
    std::string backend;        // "lua"
    std::string backendVersion; // "5.4.7"
    std::string sourceHash;     // SHA-256 hex of source text
    bool stripped = false;      // 디버그 정보 없음
};

struct BytecodeEntry {
    BytecodeKey key;
    std::string sdkVersion;
    std::string payload;
};

struct BytecodeCacheStats {
    u64 hits = 0;
    u64 misses = 0;
    u64 rejected = 0; // 손상 · 버전 불일치로 버림
    u64 stores = 0;
};

class BytecodeCache {
public:
    // directory 가 비면 메모리 캐시만
    explicit BytecodeCache(std::filesystem::path directory = {});

    [[nodiscard]] Result<std::string> get(const BytecodeKey& key);
    Result<> put(const BytecodeKey& key, std::string_view payload);
    void clear();
    [[nodiscard]] const BytecodeCacheStats& stats() const noexcept { return m_stats; }

    [[nodiscard]] static std::string sourceHash(std::string_view source);
    [[nodiscard]] static std::string encode(const BytecodeKey& key, std::string_view payload);
    [[nodiscard]] static Result<BytecodeEntry> decode(std::string_view blob);

private:
    [[nodiscard]] std::filesystem::path pathFor(const BytecodeKey& key) const;
    [[nodiscard]] static std::string memoryKey(const BytecodeKey& key);

    std::filesystem::path m_dir;
    std::unordered_map<std::string, std::string> m_memory;
    BytecodeCacheStats m_stats;
};

} // namespace semantoryta
