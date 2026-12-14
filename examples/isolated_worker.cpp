// 21. 격리 Worker 프로세스 — 신뢰되지 않은 스크립트를 별도 프로세스 (Windows: Job Object + 제한 토큰 + Low IL) 에서
#include <cstdio>

#include <semantoryta/isolation/Isolation.hpp>

int main() {
    using namespace semantoryta;
    using namespace semantoryta::isolation;
    const IsolationSupport s = isolationSupport();
    std::printf("process isolation: %d, memory limit: %d, fs write restriction: %d, network restriction: %d\n",
                s.processIsolation, s.memoryLimit, s.filesystemWriteRestriction, s.networkRestriction);
    if (auto r = requireIsolation({}); !r) {
        std::printf("refusing untrusted scripts here: %s\n", r.error().describe().c_str());
        return 0; // 격리를 못 하는 플랫폼에서는 실행을 거부하는 것이 올바른 동작
    }
    WorkerConfig cfg;
    cfg.executable = SEMANTORYTA_EXAMPLE_WORKER;
    cfg.hostFunctions = {"game.reward"};
    auto worker = WorkerProcess::spawn(cfg, [](std::string_view name, std::span<const Value> args) -> Result<Value> {
        std::printf("host call %.*s(%zu args) — validated on the host side\n", static_cast<int>(name.size()), name.data(),
                    args.size());
        return Value(true);
    });
    if (!worker) {
        std::fprintf(stderr, "%s\n", worker.error().describe().c_str());
        return 1;
    }
    auto r = (*worker)->run("mod.lua", "print('inside the worker') return require('game').reward(10)");
    std::printf("result: %s\n", r ? r->toDisplayString().c_str() : r.error().describe().c_str());
    auto hang = (*worker)->run("hang.lua", "while true do end");
    std::printf("runaway script: %s\n", hang ? "?" : hang.error().describe().c_str());
    return r && !hang ? 0 : 1;
}
