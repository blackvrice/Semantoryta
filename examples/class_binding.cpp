// 클래스 바인딩 · 열거형 · std::span 매개변수 바인딩 예제
#include <cmath>
#include <cstdio>
#include <numeric>
#include <span>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/runtime/Runtime.hpp>

namespace {

enum class DamageKind : int { Physical = 1, Fire = 2, Ice = 3 };

struct Actor {
    std::string name;
    float hp = 100.0f;

    Actor(std::string n, float h) : name(std::move(n)), hp(h) {}
    void damage(float amount, DamageKind kind) {
        const float mult = kind == DamageKind::Fire ? 1.5f : 1.0f;
        hp = std::max(0.0f, hp - amount * mult);
    }
    [[nodiscard]] bool alive() const { return hp > 0.0f; }
    static float sumDamage(std::span<const float> hits) {
        return std::accumulate(hits.begin(), hits.end(), 0.0f);
    }
};

} // namespace

int main() {
    using namespace semantoryta;
    Runtime runtime;
    (void)registerBuiltinBackends(runtime);

    runtime.registerModule("combat")
        .enumeration<DamageKind>("DamageKind",
                                 {{"Physical", DamageKind::Physical},
                                  {"Fire", DamageKind::Fire},
                                  {"Ice", DamageKind::Ice}})
        .cls<Actor>("Actor")
        .constructor<std::string, float>({.params = {"name", "hp"}})
        .property("name", &Actor::name)
        .property("hp", &Actor::hp)
        .method("damage", &Actor::damage, {.params = {"amount", "kind"}})
        .method("alive", &Actor::alive)
        .staticMethod("sumDamage", &Actor::sumDamage, {.params = {"hits"}});

    ContextConfig cfg = ContextConfig::restricted("combat_ctx", "lua");
    cfg.modules.nativeAllowlist = {"combat"};
    auto ctx = runtime.createContext(cfg);
    if (!ctx) {
        std::fprintf(stderr, "%s\n", ctx.error().describe().c_str());
        return 1;
    }

    auto r = (*ctx)->run(ScriptSource::text("combat.lua", R"(
local combat = require("combat")
local hero = combat.Actor.new("Knight", 100)
hero:damage(20, combat.DamageKind.Fire)
local total = combat.Actor.sumDamage({10, 15, 25})
return { name = hero.name, hp = hero.hp, alive = hero:alive(), total = total }
)"));
    if (!r) {
        std::fprintf(stderr, "%s\n", r.error().describe().c_str());
        return 1;
    }
    std::printf("class_binding: %s\n", r->toDisplayString().c_str());
    const bool ok = r->get("hp")->toDouble().value_or(0.0) == 70.0 &&
                    r->get("total")->toDouble().value_or(0.0) == 50.0 &&
                    r->get("alive")->toBool().value_or(false);
    return ok ? 0 : 1;
}
