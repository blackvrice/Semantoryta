#include <cstdio>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/core/Version.hpp>
#include <semantoryta/runtime/Runtime.hpp>

int main() {
    using namespace semantoryta;
    Runtime rt;
    (void)registerBuiltinBackends(rt);
    rt.registerModule("app").function("twice", [](i64 x) { return x * 2; });
    ContextConfig cfg = ContextConfig::restricted("consumer", "lua");
    cfg.modules.nativeAllowlist = {"app"};
    auto c = rt.createContext(cfg);
    if (!c) {
        std::fprintf(stderr, "%s\n", c.error().describe().c_str());
        return 1;
    }
    auto r = (*c)->run(ScriptSource::text("c.lua", "return require('app').twice(21)"));
    std::printf("consumer (Semantoryta %s): %s\n", SEMANTORYTA_VERSION_STRING, r ? r->toDisplayString().c_str() : r.error().describe().c_str());
    return r && r->toInt64().value_or(0) == 42 ? 0 : 1;
}
