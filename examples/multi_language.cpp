// 5 · 6 · 9 · 10. 다중 언어 — SandboxScript (Sandbox 제한형 TS) 와 Lua 가 같은 런타임에서, 공통 Value · 이벤트로 통신
#include <cstdio>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/runtime/Runtime.hpp>

int main() {
    using namespace semantoryta;
    Runtime runtime;
    (void)registerBuiltinBackends(runtime);
    auto ts = runtime.createContext(ContextConfig::restricted("rules", "sandboxscript"));
    ContextConfig luaCfg = ContextConfig::restricted("ui", "lua");
    (void)luaCfg.permissions.allow("event.subscribe");
    (void)luaCfg.permissions.allow("context.call");
    auto lua = runtime.createContext(luaCfg);
    if (!ts || !lua) {
        std::fprintf(stderr, "%s\n", (!ts ? ts.error() : lua.error()).describe().c_str());
        return 1;
    }
    if (auto r = (*ts)->run(ScriptSource::text("scripts/rules.ts", R"(import { i32 } from "sandbox"
export function damage(base: i32, armor: i32): i32 {
  const d: i32 = base - armor
  if (d < 1) { return 1 }
  return d
}
)")); !r) {
        std::fprintf(stderr, "%s\n", r.error().describe().c_str());
        return 1;
    }
    // Lua → (호스트가 검증한 함수 참조) → SandboxScript
    auto damage = (*ts)->function("damage");
    auto viaHost = runtime.callFunction(*lua, *damage, std::vector<Value>{Value(30), Value(12)});
    std::printf("Lua context calls TS damage(30, 12) = %s\n",
                viaHost ? viaHost->toDisplayString().c_str() : viaHost.error().describe().c_str());
    // 이벤트: 호스트 → Lua 구독자 (TS 쪽 규칙 결과를 페이로드로)
    (void)(*lua)->run(ScriptSource::text("ui.lua", R"(
semantoryta.subscribe("hit", function(e) print("UI: show " .. e.amount .. " damage") end)
)"));
    (void)runtime.publish("hit", Value::map({{Value("amount"), *viaHost}}));
    return viaHost && viaHost->toInt64().value_or(0) == 18 ? 0 : 1;
}
