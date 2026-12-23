// 결정론적 시뮬레이션(고정 시드 · 호스트 제공 시각 · 스냅샷 저장/복원) 예제
#include <cstdio>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/runtime/Runtime.hpp>

int main() {
    using namespace semantoryta;
    Runtime runtime(RuntimeConfig{.printToLog = false});
    (void)registerBuiltinBackends(runtime);

    auto makeDet = [&](const char* name) {
        ContextConfig cfg = ContextConfig::restricted(name, "lua");
        cfg.deterministic = true;
        cfg.seed = 424242;
        return runtime.createContext(cfg);
    };

    auto c1 = makeDet("sim1");
    auto c2 = makeDet("sim2");
    if (!c1 || !c2) {
        return 1;
    }

    const char* simScript = R"(
score = 0
function step()
    local r = math.random(1, 1000)
    score = score + r + math.floor(semantoryta.time() * 10)
    return score
end
)";
    (void)(*c1)->run(ScriptSource::text("sim.lua", simScript));
    (void)(*c2)->run(ScriptSource::text("sim.lua", simScript));

    // 동일 시드 + 동일 호스트 시각으로 5틱 실행 -> 결과 완전 일치
    std::string snapshot;
    for (int tick = 1; tick <= 5; ++tick) {
        const f64 t = tick * 0.1;
        (*c1)->setDeterministicTime(t);
        (*c2)->setDeterministicTime(t);
        const i64 s1 = (*c1)->call("step")->toInt64().value_or(-1);
        const i64 s2 = (*c2)->call("step")->toInt64().value_or(-2);
        if (s1 != s2) {
            std::fprintf(stderr, "determinism mismatch at tick %d: %lld vs %lld\n", tick,
                         static_cast<long long>(s1), static_cast<long long>(s2));
            return 1;
        }
        if (tick == 3) {
            auto snap = (*c1)->saveSnapshot();
            if (!snap) {
                std::fprintf(stderr, "snapshot failed: %s\n", snap.error().describe().c_str());
                return 1;
            }
            snapshot = std::move(*snap);
        }
    }

    const i64 afterTick5 = (*c1)->global("score")->toInt64().value_or(0);
    // 틱 3 스냅샷으로 복원
    if (auto rr = (*c1)->restoreSnapshot(snapshot); !rr) {
        std::fprintf(stderr, "restore failed: %s\n", rr.error().describe().c_str());
        return 1;
    }
    const i64 restoredTick3 = (*c1)->global("score")->toInt64().value_or(0);
    std::printf("deterministic_simulation: tick5=%lld, restored_tick3=%lld (snapshot %zu bytes)\n",
                static_cast<long long>(afterTick5), static_cast<long long>(restoredTick3), snapshot.size());
    return (restoredTick3 > 0 && restoredTick3 < afterTick5) ? 0 : 1;
}
