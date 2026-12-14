// 11 · 12 · 13 · 14. 생명주기 · 스케줄러 · 코루틴 · 고정 Tick
#include <cstdio>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/runtime/Runtime.hpp>

int main() {
    using namespace semantoryta;
    Runtime runtime;
    (void)registerBuiltinBackends(runtime);
    ContextConfig cfg = ContextConfig::restricted("world", "lua");
    (void)cfg.permissions.allow("event.subscribe");
    auto ctx = runtime.createContext(cfg);
    if (!ctx) {
        return 1;
    }
    Context& c = **ctx;
    auto id = c.load(ScriptSource::text("npc.lua", R"(
local Npc = {}
function Npc:onCreate(args) self.name = args.name self.ticks = 0 end
function Npc:onStart() print(self.name .. " started") end
function Npc:onFixedUpdate(dt) self.ticks = self.ticks + 1 end
function Npc:onStop() print(self.name .. " stopped after " .. self.ticks .. " ticks") end
return Npc
)"));
    if (!id || !c.execute(*id)) {
        return 1;
    }
    auto npc = c.spawn(*id, Value::map({{Value("name"), Value("guard")}}));
    if (!npc) {
        std::fprintf(stderr, "%s\n", npc.error().describe().c_str());
        return 1;
    }
    // 코루틴 — 프레임 · 시간 · 이벤트를 기다린다
    (void)c.run(ScriptSource::text("quest.lua", R"(
function quest()
  print("quest: waiting 0.1 s")
  coroutine.yield(0.1)
  print("quest: waiting for door.open")
  coroutine.yield({ event = "door.open" })
  print("quest: door opened — done")
end
)"));
    auto quest = c.function("quest");
    if (!quest || !runtime.scheduler().startCoroutine(c, *quest)) {
        return 1;
    }
    for (int frame = 0; frame < 30; ++frame) {
        if (frame == 20) {
            (void)runtime.publish("door.open");
        }
        if (auto r = runtime.update(1.0 / 60.0); !r) {
            std::fprintf(stderr, "%s\n", r.error().describe().c_str());
            return 1;
        }
    }
    (void)(*npc)->stop();
    const auto s = runtime.scheduler().stats();
    std::printf("scheduler: frames=%llu fixedTicks=%llu\n", static_cast<unsigned long long>(s.frames),
                static_cast<unsigned long long>(s.fixedTicks));
    return 0;
}
