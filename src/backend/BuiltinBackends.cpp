#include <semantoryta/backend/BuiltinBackends.hpp>

#if defined(SEMANTORYTA_HAS_BACKEND_LUA)
#include <semantoryta/backends/lua/LuaBackend.hpp>
#endif
#if defined(SEMANTORYTA_HAS_BACKEND_SANDBOXSCRIPT)
#include <semantoryta/backends/sandboxscript/SandboxScriptBackend.hpp>
#include <semantoryta/sbs/api/ApiProfile.hpp>
#if defined(SEMANTORYTA_HAS_SBS_SANDBOX_PROFILE)
#include <semantoryta/sbs/profiles/SandboxProfile.hpp>
#endif
#endif
#if defined(SEMANTORYTA_HAS_BACKEND_NOVA)
#include <semantoryta/backends/nova/NovaBackend.hpp>
#endif

namespace semantoryta {

std::vector<std::string> builtinBackendNames() {
    std::vector<std::string> out;
#if defined(SEMANTORYTA_HAS_BACKEND_LUA)
    out.emplace_back("lua");
#endif
#if defined(SEMANTORYTA_HAS_BACKEND_SANDBOXSCRIPT)
    out.emplace_back("sandboxscript");
#endif
#if defined(SEMANTORYTA_HAS_BACKEND_NOVA)
    out.emplace_back("nova");
#endif
    return out;
}

std::vector<std::string> registerBuiltinBackends(Runtime& runtime) {
    std::vector<std::string> out;
    auto add = [&](std::unique_ptr<IScriptBackend> b) {
        if (!b || runtime.backend(b->info().name) != nullptr) {
            return;
        }
        std::string name = b->info().name;
        if (runtime.registerBackend(std::move(b))) {
            out.push_back(std::move(name));
        }
    };
#if defined(SEMANTORYTA_HAS_BACKEND_LUA)
    add(backends::lua::createBackend());
#endif
#if defined(SEMANTORYTA_HAS_BACKEND_SANDBOXSCRIPT)
    {
        // 호스트가 자기 API 프로필을 이미 주었으면 그것을 쓴다. 아니면 (빌드에 있으면) 이전 중인 Sandbox 프로필
        const sbs::api::ApiProfile* profile = nullptr;
#if defined(SEMANTORYTA_HAS_SBS_SANDBOX_PROFILE)
        if (!sbs::api::apiProfileSet() && !sbs::api::apiProfileFrozen()) {
            profile = &sbs::profiles::sandboxApiProfile();
        }
#endif
        add(backends::sandboxscript::createBackend(profile));
    }
#endif
#if defined(SEMANTORYTA_HAS_BACKEND_NOVA)
    add(backends::nova::createBackend());
#endif
    (void)add;
    return out;
}

} // namespace semantoryta
