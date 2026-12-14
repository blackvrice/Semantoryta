#pragma once
// 빌드 정보 (Core 모듈) — 헤더 매크로 (semantoryta/core/Version.hpp) 와 링크된 라이브러리의 값이 같은지 볼 때.

#include <string_view>

#include <semantoryta/core/Types.hpp>

namespace semantoryta {

struct BuildInfo {
    u32 major = 0;
    u32 minor = 0;
    u32 patch = 0;
    u32 abiVersion = 0;       // C ABI (semantoryta.h)
    u32 pluginAbiVersion = 0; // 백엔드 플러그인 C ABI
    std::string_view version; // "0.1.0"
    std::string_view gitCommit;
    std::string_view compiler;
    std::string_view platform; // "windows" · "linux" · "macos"
    std::string_view architecture; // "x64" · "arm64"
};

[[nodiscard]] BuildInfo buildInfo() noexcept;

} // namespace semantoryta
