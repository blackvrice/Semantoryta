// 스크립트 디버깅(중단점 · 스택 프레임 · 지역 변수 조회) 및 프로파일링 예제
#include <cstdio>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/debugger/Debugger.hpp>
#include <semantoryta/runtime/Runtime.hpp>

namespace {

class DemoListener final : public semantoryta::IDebugListener {
public:
    int hits = 0;
    semantoryta::i64 observedLocal = 0;
    size_t stackDepth = 0;

    semantoryta::StepAction onStop(semantoryta::StopReason reason, const semantoryta::Breakpoint*,
                                   semantoryta::IDebugInspector& inspector) override {
        ++hits;
        const auto frames = inspector.callStack();
        stackDepth = frames.size();
        for (const auto& var : inspector.locals(0)) {
            if (var.name == "acc") {
                observedLocal = var.value.toInt64().value_or(0);
            }
        }
        std::printf("debugger stopped (%s) at depth=%zu, acc=%lld\n",
                    std::string(semantoryta::stopReasonName(reason)).c_str(), stackDepth,
                    static_cast<long long>(observedLocal));
        return semantoryta::StepAction::Continue;
    }
};

} // namespace

int main() {
    using namespace semantoryta;
    Runtime runtime(RuntimeConfig{.profiling = true, .printToLog = false});
    (void)registerBuiltinBackends(runtime);

    ContextConfig cfg = ContextConfig::trusted("debug_ctx", "lua");
    auto ctx = runtime.createContext(cfg);
    if (!ctx) {
        return 1;
    }

    DemoListener listener;
    DebugSession session(&listener);
    session.addBreakpoint("calc.lua", 4);
    if (auto r = (*ctx)->attachDebugger(&session); !r) {
        std::fprintf(stderr, "%s\n", r.error().describe().c_str());
        return 1;
    }

    const char* code =
        "local function accumulate(n)\n"
        "    local acc = 0\n"
        "    for i = 1, n do acc = acc + i end\n"
        "    return acc\n"
        "end\n"
        "return accumulate(10)\n";
    auto r = (*ctx)->run(ScriptSource::text("calc.lua", code));
    if (!r) {
        std::fprintf(stderr, "%s\n", r.error().describe().c_str());
        return 1;
    }
    (void)(*ctx)->attachDebugger(nullptr);

    const ProfileReport report = runtime.profilerRef().report();
    std::printf("script_debugging: result=%lld, bp_hits=%d, profile_entries=%zu\n",
                static_cast<long long>(r->toInt64().value_or(0)), listener.hits, report.entries.size());
    return (r->toInt64().value_or(0) == 55 && listener.hits == 1 && listener.observedLocal == 55 &&
            !report.entries.empty())
               ? 0
               : 1;
}
