#pragma once
// 백엔드 플러그인 불러오기 (Plugin 모듈). C ABI 는 semantoryta/plugin/semantoryta_plugin.h, 설명은 docs/PLUGINS.md.
//
//   auto backend = semantoryta::loadBackendPlugin("plugins/echo_backend.dll");   // 동적
//   runtime.registerBackend(std::move(*backend));
//   auto b2 = semantoryta::wrapStaticPlugin(semantoryta_plugin_entry(SEMANTORYTA_PLUGIN_ABI_VERSION_1)); // 정적 링크
//
// 플러그인은 신뢰된 코드다 — 호스트 애플리케이션만 이 함수를 부른다. 스크립트에 노출하지 않는다.

#include <filesystem>
#include <memory>

#include <semantoryta/backend/Backend.hpp>
#include <semantoryta/plugin/semantoryta_plugin.h>

namespace semantoryta {

struct PluginInfo {
    std::filesystem::path path;
    std::string name;
    u32 abiVersion = 0;
};

[[nodiscard]] Result<std::unique_ptr<IScriptBackend>> loadBackendPlugin(const std::filesystem::path& library);
[[nodiscard]] Result<std::unique_ptr<IScriptBackend>> wrapStaticPlugin(const semantoryta_plugin_backend_v1* table);

} // namespace semantoryta
