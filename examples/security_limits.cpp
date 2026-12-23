// 18 · 19 · 20. 메모리 한도 · 실행 한도 · 권한 기반 스크립트 — 오류는 그 컨텍스트에 머문다
#include <cstdio>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/runtime/Runtime.hpp>

using namespace semantoryta;

static int expect(Context& c, const char* name, const char* code, ErrorCode want) {
    auto r = c.run(ScriptSource::text(name, code));
    if (r) {
        std::printf("%-12s UNEXPECTED SUCCESS\n", name);
        return 1;
    }
    std::printf("%-12s -> %s\n", name, r.error().describe().c_str());
    return r.error().code == want ? 0 : 1;
}

int main() {
    Runtime runtime;
    (void)registerBuiltinBackends(runtime);
    ContextConfig cfg = ContextConfig::restricted("untrusted", "lua");
    cfg.limits.instructions = 1'000'000;
    cfg.limits.memoryBytes = 8u << 20;
    cfg.limits.wallTimeMs = 30000; // 명령 · 메모리 한도를 보여 주는 예제 — 느린 빌드에서 시간 한도가 먼저 걸리지 않게
    auto ctx = runtime.createContext(cfg);
    if (!ctx) {
        return 1;
    }
    Context& c = **ctx;
    int failures = 0;
    failures += expect(c, "loop.lua", "while true do end", ErrorCode::InstructionLimitExceeded);
    failures += expect(c, "pcall.lua", "pcall(function() while true do end end) return 1", ErrorCode::InstructionLimitExceeded);
    failures += expect(c, "memory.lua", "local t = {} for i = 1, 1e8 do t[i] = ('x'):rep(32) .. i end",
                       ErrorCode::MemoryLimitExceeded);
    failures += expect(c, "recurse.lua", "local function f() return f() + 1 end return f()", ErrorCode::StackOverflow);
    failures += expect(c, "io.lua", "return io.open('secret.txt')", ErrorCode::RuntimeError); // io 가 없다
    failures += expect(c, "require.lua", "return require('../outside')", ErrorCode::ModuleResolutionError);
    auto ok = c.run(ScriptSource::text("ok.lua", "return 'context still usable'"));
    std::printf("after errors: %s\n", ok ? ok->toDisplayString().c_str() : ok.error().describe().c_str());
    return failures == 0 && ok ? 0 : 1;
}
