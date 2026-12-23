// 복수 Runtime 생성 및 Runtime 간 완전 상태 격리 예제
#include <cstdio>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/runtime/Runtime.hpp>

int main() {
    using namespace semantoryta;

    Runtime rtA(RuntimeConfig{.name = "runtime-A", .printToLog = false});
    Runtime rtB(RuntimeConfig{.name = "runtime-B", .printToLog = false});
    (void)registerBuiltinBackends(rtA);
    (void)registerBuiltinBackends(rtB);

    rtA.registerModule("env").function("id", []() { return std::string("A"); });
    rtB.registerModule("env").function("id", []() { return std::string("B"); });

    ContextConfig cfgA = ContextConfig::restricted("ctx", "lua");
    cfgA.modules.nativeAllowlist = {"env"};
    ContextConfig cfgB = ContextConfig::restricted("ctx", "lua");
    cfgB.modules.nativeAllowlist = {"env"};

    auto ctxA = rtA.createContext(cfgA);
    auto ctxB = rtB.createContext(cfgB);
    if (!ctxA || !ctxB) {
        return 1;
    }

    (void)(*ctxA)->run(ScriptSource::text("a.lua", "shared_counter = 100; return require('env').id()"));
    (void)(*ctxB)->run(ScriptSource::text("b.lua", "shared_counter = 200; return require('env').id()"));

    const i64 valA = (*ctxA)->global("shared_counter")->toInt64().value_or(0);
    const i64 valB = (*ctxB)->global("shared_counter")->toInt64().value_or(0);
    const RuntimeStats stA = rtA.statistics();
    const RuntimeStats stB = rtB.statistics();
    std::printf("Runtime A: counter=%lld, heap=%llu B | Runtime B: counter=%lld, heap=%llu B\n",
                static_cast<long long>(valA), static_cast<unsigned long long>(stA.totalHeapBytes),
                static_cast<long long>(valB), static_cast<unsigned long long>(stB.totalHeapBytes));
    return (valA == 100 && valB == 200 && stA.totalHeapBytes > 0 && stB.totalHeapBytes > 0) ? 0 : 1;
}
