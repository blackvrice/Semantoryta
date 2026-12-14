// 1 · 2. 기본 스크립트 실행 (Lua) — 런타임 · 백엔드 · 제한형 컨텍스트 · 실행 · 함수 호출
#include <cstdio>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/runtime/Runtime.hpp>

int main() {
    using namespace semantoryta;
    Runtime runtime;
    const auto names = registerBuiltinBackends(runtime); // 등록한 백엔드 이름
    std::printf("backends:");
    for (const auto& n : names) {
        std::printf(" %s", n.c_str());
    }
    std::printf("\n");
    // Restricted = 기본 거부 권한 · 명령 · 메모리 · 깊이 한도
    auto ctx = runtime.createContext(ContextConfig::restricted("main", "lua"));
    if (!ctx) {
        std::fprintf(stderr, "%s\n", ctx.error().describe().c_str());
        return 1;
    }
    auto result = (*ctx)->run(ScriptSource::text("hello.lua", R"(
print("hello from Lua")
function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end
return { answer = 42 }
)"));
    if (!result) {
        std::fprintf(stderr, "%s\n", result.error().describe().c_str());
        return 1;
    }
    std::printf("script returned %s\n", result->toDisplayString().c_str());
    auto fib = (*ctx)->call("fib", std::vector<Value>{Value(20)});
    if (!fib || fib->toInt64().value_or(0) != 6765) {
        return 1;
    }
    std::printf("fib(20) = %lld\n", static_cast<long long>(*fib->toInt64()));
    return 0;
}
