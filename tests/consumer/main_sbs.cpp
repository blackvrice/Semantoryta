// 패키지만으로 SandboxScript 를 쓰는 호스트 — 언어 헤더 · API 프로필 · 백엔드
#include <cstdio>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/runtime/Runtime.hpp>
#include <semantoryta/sbs/api/ApiProfile.hpp>
#include <semantoryta/sbs/vm/Interpreter.hpp>

int main() {
    using namespace semantoryta;
    Runtime rt;
    (void)registerBuiltinBackends(rt); // 다른 프로필을 주지 않았으므로 패키지의 Sandbox 프로필
    ContextConfig cfg = ContextConfig::restricted("consumer_sbs", "sandboxscript");
    auto c = rt.createContext(cfg);
    if (!c) {
        std::fprintf(stderr, "%s\n", c.error().describe().c_str());
        return 1;
    }
    auto id = (*c)->load(ScriptSource::text("scripts/a.ts", "import { i32 } from \"sandbox\"\n"
                                                             "export function twice(x: i32): i32 { return x * 2 }\n"));
    auto r = id ? (*c)->call("twice", std::vector<Value>{Value(21)}) : Result<Value>(std::unexpected(id.error()));
    std::printf("consumer_sbs: profile '%.*s' (%zu host functions), interrupt check every %llu insns: %s\n",
                static_cast<int>(sbs::api::apiProfile().name.size()), sbs::api::apiProfile().name.data(),
                sbs::api::apiProfile().hostFunctions.size(),
                static_cast<unsigned long long>(sbs::vm::kInterruptCheckInterval),
                r ? r->toDisplayString().c_str() : r.error().describe().c_str());
    return r && r->toInt64().value_or(0) == 42 ? 0 : 1;
}
