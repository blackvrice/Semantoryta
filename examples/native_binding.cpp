// 7 · 8. 네이티브 함수 · 클래스 바인딩 + 권한 — 같은 등록 정보로 TypeScript 선언도 만든다
#include <cmath>
#include <cstdio>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/reflection/Generators.hpp>
#include <semantoryta/runtime/Runtime.hpp>

namespace {
struct Vec2 {
    float x = 0, y = 0;
    [[nodiscard]] float length() const { return std::sqrt(x * x + y * y); }
};
} // namespace

int main() {
    using namespace semantoryta;
    Runtime runtime;
    (void)registerBuiltinBackends(runtime);
    int spawned = 0;
    runtime.registerModule("game")
        .doc("game API (example)")
        .function("clamp", [](double x, double lo, double hi) { return x < lo ? lo : (x > hi ? hi : x); },
                  {.params = {"x", "lo", "hi"}, .defaults = {Value(0.0), Value(1.0)}, .doc = "clamp x"})
        .function("spawn", [&](std::string kind) { ++spawned; return kind + "#" + std::to_string(spawned); },
                  {.params = {"kind"}, .doc = "spawn an entity", .permission = "world.entity.write"});
    runtime.registerClass<Vec2>("Vec2", "game")
        .constructor<float, float>({.params = {"x", "y"}})
        .property("x", &Vec2::x)
        .property("y", &Vec2::y)
        .method("length", &Vec2::length);

    ContextConfig cfg = ContextConfig::restricted("mod", "lua");
    cfg.modules.nativeAllowlist = {"game"};
    (void)cfg.permissions.allow("world.entity.write");
    auto ctx = runtime.createContext(cfg);
    if (!ctx) {
        std::fprintf(stderr, "%s\n", ctx.error().describe().c_str());
        return 1;
    }
    auto r = (*ctx)->run(ScriptSource::text("mod.lua", R"(
local game = require("game")
local v = game.Vec2.new(3, 4)
return { clamp = game.clamp(5), len = v:length(), id = game.spawn("npc") }
)"));
    if (!r) {
        std::fprintf(stderr, "%s\n", r.error().describe().c_str());
        return 1;
    }
    std::printf("%s\n", r->toDisplayString().c_str());

    // 권한 없는 컨텍스트 — 네이티브 진입점에서 거부된다
    ContextConfig denied = ContextConfig::restricted("guest", "lua");
    denied.modules.nativeAllowlist = {"game"};
    auto guest = runtime.createContext(denied);
    auto blocked = (*guest)->run(ScriptSource::text("guest.lua", "return require('game').spawn('x')"));
    std::printf("guest spawn: %s\n", blocked ? "allowed (unexpected)" : blocked.error().describe().c_str());

    auto dts = reflection::generate("typescript", runtime.bindings());
    std::printf("--- generated TypeScript declarations (%zu bytes) ---\n%s\n", dts->size(), dts->substr(0, 600).c_str());
    return blocked || spawned != 1 ? 1 : 0;
}
