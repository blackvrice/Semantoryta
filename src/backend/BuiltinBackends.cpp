#include <semantoryta/backend/BuiltinBackends.hpp>

#if defined(SEMANTORYTA_HAS_BACKEND_LUA)
#include <semantoryta/backends/lua/LuaBackend.hpp>
#endif
#if defined(SEMANTORYTA_HAS_BACKEND_SANDBOXSCRIPT)
#include <semantoryta/backends/sandboxscript/SandboxScriptBackend.hpp>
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
    add(backends::sandboxscript::createBackend());
#endif
#if defined(SEMANTORYTA_HAS_BACKEND_NOVA)
    add(backends::nova::createBackend());
#endif
    (void)add;
    return out;
}

} // namespace semantoryta
