// 코루틴 Yield / Resume · 이벤트 대기 · 스케줄러 통합 예제
#include <cstdio>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/runtime/Runtime.hpp>

int main() {
    using namespace semantoryta;
    Runtime runtime(RuntimeConfig{.printToLog = false});
    (void)registerBuiltinBackends(runtime);

    ContextConfig cfg = ContextConfig::restricted("co_ctx", "lua");
    auto ctx = runtime.createContext(cfg);
    if (!ctx) {
        return 1;
    }

    auto r = (*ctx)->run(ScriptSource::text("co.lua", R"(
steps = 0
function quest()
    steps = 1
    coroutine.yield()               -- 다음 프레임까지 대기
    steps = 2
    coroutine.yield(0.5)            -- 0.5초 대기
    steps = 3
    local ev = coroutine.yield({ event = "boss_defeated" })
    steps = 4 + (ev or 0)
end
)"));
    if (!r) {
        std::fprintf(stderr, "%s\n", r.error().describe().c_str());
        return 1;
    }

    auto fn = (*ctx)->function("quest");
    if (!fn) {
        return 1;
    }
    auto taskId = runtime.scheduler().startCoroutine(**ctx, *fn);
    if (!taskId) {
        return 1;
    }

    (void)runtime.update(0.1); // step 1 -> yield next frame
    (void)runtime.update(0.1); // step 2 -> yield 0.5s
    (void)runtime.update(0.6); // step 3 -> wait event
    (void)runtime.publish("boss_defeated", Value(10));
    (void)runtime.update(0.1); // step 4 + 10 = 14 -> finished

    const i64 steps = (*ctx)->global("steps")->toInt64().value_or(0);
    const auto state = runtime.scheduler().state(*taskId);
    const auto stats = runtime.scheduler().stats();
    std::printf("coroutine: steps=%lld, state=%s, resumes=%llu\n", static_cast<long long>(steps),
                state ? std::string(taskStateName(*state)).c_str() : "finished(cleaned)",
                static_cast<unsigned long long>(stats.coroutineResumes));
    return (steps == 14 && (!state || *state == TaskState::Finished) && stats.coroutineResumes >= 4) ? 0 : 1;
}
