// Semantoryta 벤치마크 — 단순 반복 측정 (평균 · P50 · P95 · P99). 결과는 실행한 기계 · 빌드 구성에서만 의미가 있다.
//   semantoryta_bench [--quick] [--filter <substr>]
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/hot_reload/HotReload.hpp>
#include <semantoryta/isolation/Isolation.hpp>
#include <semantoryta/runtime/Runtime.hpp>
#include <semantoryta/serialization/Json.hpp>
#include <semantoryta/serialization/ValueSerializer.hpp>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

using namespace semantoryta;
using Clock = std::chrono::steady_clock;

namespace {

bool g_quick = false;
std::string g_filter;

double workingSetMiB() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)) != 0) {
        return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    }
#endif
    return 0.0;
}

// fn 을 samples 번 측정한다 (각 표본 = ops 번 호출). ns/op 로 보고.
void bench(const char* name, int samples, int ops, const std::function<void()>& fn) {
    if (!g_filter.empty() && std::strstr(name, g_filter.c_str()) == nullptr) {
        return;
    }
    if (g_quick) {
        samples = std::max(3, samples / 5);
    }
    fn(); // 예열
    std::vector<double> ns;
    ns.reserve(static_cast<size_t>(samples));
    for (int s = 0; s < samples; ++s) {
        const auto t0 = Clock::now();
        for (int i = 0; i < ops; ++i) {
            fn();
        }
        ns.push_back(std::chrono::duration<double, std::nano>(Clock::now() - t0).count() / ops);
    }
    std::sort(ns.begin(), ns.end());
    double sum = 0;
    for (double v : ns) {
        sum += v;
    }
    const double n = static_cast<double>(ns.size());
    auto pct = [&](double p) { return ns[std::min(ns.size() - 1, static_cast<size_t>(std::ceil(p * n)) - 1)]; };
    std::printf("%-48s %12.1f %12.1f %12.1f %12.1f %12.0f\n", name, sum / n, pct(0.50), pct(0.95), pct(0.99),
                1e9 / (sum / n));
}

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "benchmark setup failed: %s\n", what);
        std::exit(1);
    }
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--quick") == 0) {
            g_quick = true;
        } else if (std::strcmp(argv[i], "--filter") == 0 && i + 1 < argc) {
            g_filter = argv[++i];
        }
    }
#if defined(NDEBUG)
    const char* config = "Release";
#else
    const char* config = "Debug";
#endif
    std::printf("Semantoryta benchmarks (%s build) — times in ns/op\n", config);
    std::printf("%-48s %12s %12s %12s %12s %12s\n", "benchmark", "mean", "p50", "p95", "p99", "ops/s");

    // --- 런타임 · 컨텍스트 -----------------------------------------------------------------------------------
    bench("runtime create+register backends+destroy", 20, 5, [] {
        Runtime rt;
        (void)registerBuiltinBackends(rt);
    });
    Runtime rt(RuntimeConfig{.printToLog = false});
    check(!registerBuiltinBackends(rt).empty(), "backends");
    volatile double sink = 0;
    rt.registerModule("bench")
        .function("add", [](f64 a, f64 b) { return a + b; })
        .function("noop", []() {});
    int ctxCounter = 0;
    bench("lua context create+destroy (restricted)", 20, 20, [&] {
        auto c = rt.createContext(ContextConfig::restricted("tmp" + std::to_string(ctxCounter++), "lua"));
        check(c.has_value(), "context");
        (void)rt.destroyContext((*c)->id());
    });
    ContextConfig cfg = ContextConfig::restricted("bench", "lua");
    cfg.modules.nativeAllowlist = {"bench"};
    cfg.limits.instructions = 0;
    cfg.limits.instructions = u64{1} << 40;
    cfg.limits.wallTimeMs = 600000;
    cfg.limits.memoryBytes = u64{1} << 30;
    auto ctxR = rt.createContext(cfg);
    check(ctxR.has_value(), "lua context");
    Context& lua = **ctxR;
    const std::string script = "local b = require('bench')\n"
                               "function add(a, b2) return a + b2 end\n"
                               "function callNative(n) local s = 0 for i = 1, n do s = b.add(s, 1) end return s end\n"
                               "function loop(n) local s = 0 for i = 1, n do s = s + i end return s end\n"
                               "function fib(n) if n < 2 then return n end return fib(n-1) + fib(n-2) end\n";
    check(lua.run(ScriptSource::text("bench.lua", script)).has_value(), "script");
    bench("lua script load+compile (5 functions)", 30, 50, [&] {
        auto id = lua.load(ScriptSource::text("tmp.lua", script));
        check(id.has_value(), "load");
        (void)lua.unload(*id);
    });

    // --- 호출 ----------------------------------------------------------------------------------------------
    auto addFn = lua.function("add");
    check(addFn.has_value(), "add");
    const std::vector<Value> args2{Value(1.0), Value(2.0)};
    bench("native->lua call add(a,b) (cached FunctionRef)", 50, 2000, [&] { sink = sink + rt.callFunction(nullptr, *addFn, args2)->toDouble().value(); });
    bench("native->lua call by name add(a,b)", 50, 2000, [&] { sink = sink + lua.call("add", args2)->toDouble().value(); });
    bench("lua->native 10k calls bench.add (per run)", 20, 1, [&] {
        sink = sink + lua.call("callNative", std::vector<Value>{Value(10000)})->toDouble().value() / 10000;
    });
    bench("lua pure loop 1e5 iterations (per run)", 20, 1, [&] {
        sink = sink + lua.call("loop", std::vector<Value>{Value(100000)})->toDouble().value();
    });
    bench("lua fib(20) (per run)", 20, 1, [&] { sink = sink + lua.call("fib", std::vector<Value>{Value(20)})->toDouble().value(); });
    auto nativeFib = [](auto&& self, int n) -> int { return n < 2 ? n : self(self, n - 1) + self(self, n - 2); };
    bench("native C++ fib(20) (baseline)", 20, 1, [&] { sink = sink + nativeFib(nativeFib, 20); });

{
    ContextConfig scfg = ContextConfig::restricted("sbs", "sandboxscript");
    scfg.limits.instructions = u64{1} << 40;
    auto sbsR = rt.createContext(scfg);
    if (sbsR) {
        Context& sbs = **sbsR;
        check(sbs.run(ScriptSource::text("scripts/b.ts", R"(import { i32 } from "sandbox"
export function add(a: i32, b: i32): i32 { return a + b }
export function fib(n: i32): i32 { if (n < 2) { return n } return fib(n - 1) + fib(n - 2) }
)")).has_value(), "sbs script");
        auto sadd = sbs.function("add");
        const std::vector<Value> iargs{Value(1), Value(2)};
        bench("native->sandboxscript call add(a,b)", 50, 2000, [&] { sink = sink + static_cast<double>(rt.callFunction(nullptr, *sadd, iargs)->toInt64().value()); });
        bench("sandboxscript fib(20) (per run)", 20, 1, [&] { sink = sink + static_cast<double>(sbs.call("fib", std::vector<Value>{Value(20)})->toInt64().value()); });
        // 교차 언어: Lua 컨텍스트가 호출자 (권한 교집합 검사 포함)
        ContextConfig xcfg = ContextConfig::restricted("caller", "lua");
        (void)xcfg.permissions.allow("context.call");
        auto caller = rt.createContext(xcfg);
        bench("cross-context call lua-caller -> sandboxscript add", 50, 2000,
              [&] { sink = sink + static_cast<double>(rt.callFunction(*caller, *sadd, iargs)->toInt64().value()); });
    }
}

    // --- 값 변환 ----------------------------------------------------------------------------------------------
    std::vector<MapEntry> entries;
    for (int i = 0; i < 16; ++i) {
        entries.push_back({Value("k" + std::to_string(i)), Value::array({Value(i), Value(i * 0.5), Value("s")})});
    }
    const Value doc = Value::map(std::move(entries));
    bench("value SMV1 encode+decode (16-entry map)", 50, 500, [&] {
        auto b = encodeValue(doc);
        sink = sink + static_cast<double>(decodeValue(*b)->size());
    });
    bench("value JSON write+parse (16-entry map)", 50, 200, [&] {
        auto j = toJson(doc);
        sink = sink + static_cast<double>(parseJson(*j)->size());
    });
    bench("value copy (copy-on-write, 16-entry map)", 50, 5000, [&] {
        Value c = doc;
        sink = sink + static_cast<double>(c.size());
    });

    // --- 이벤트 -----------------------------------------------------------------------------------------------
    {
        EventBus bus;
        int hits = 0;
        for (int i = 0; i < 10; ++i) {
            (void)bus.subscribe("tick", [&](const Event&) -> Result<> { ++hits; return {}; });
        }
        bench("event publish sync (10 native subscribers)", 50, 2000, [&] { (void)bus.publish(Event{"tick", {}, 0, 0}); });
        bench("event enqueue+dispatch 100 deferred", 30, 10, [&] {
            for (int i = 0; i < 100; ++i) {
                (void)bus.enqueue(Event{"tick", {}, 0, 0});
            }
            (void)bus.dispatchQueued();
        });
        sink = sink + hits;
    }

    // --- 인스턴스 규모 (onUpdate per frame) ----------------------------------------------------------------------------
    for (int count : {1, 100, 1000, 10000}) {
        if (g_quick && count > 1000) {
            continue;
        }
        Runtime srt(RuntimeConfig{.printToLog = false});
        (void)registerBuiltinBackends(srt);
        ContextConfig icfg = ContextConfig::restricted("inst", "lua");
        icfg.limits.memoryBytes = u64{2} << 30;
        auto ic = srt.createContext(icfg);
        check(ic.has_value(), "instance context");
        auto id = (*ic)->load(ScriptSource::text("c.lua", "local C = {} function C:onCreate() self.n = 0 end "
                                                         "function C:onUpdate(dt) self.n = self.n + dt end return C"));
        check(id && (*ic)->execute(*id).has_value(), "instance script");
        const double before = workingSetMiB();
        const auto t0 = Clock::now();
        for (int i = 0; i < count; ++i) {
            check((*ic)->spawn(*id).has_value(), "spawn");
        }
        const double spawnMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        const double after = workingSetMiB();
        char name[96];
        std::snprintf(name, sizeof(name), "frame update, %d lua instances (per frame)", count);
        bench(name, count >= 10000 ? 10 : 30, 1, [&] { (void)srt.update(1.0 / 60.0); });
        std::printf("    spawn %d instances: %.2f ms total, %.1f us/instance; working set +%.2f MiB (%.0f bytes/instance)\n",
                    count, spawnMs, spawnMs * 1000.0 / count, after - before,
                    (after - before) * 1024 * 1024 / count);
    }

    // --- v0.3.0 추가 벤치마크: 문자열 · 배열/객체 · 코루틴 전환 · 다중 컨텍스트 ------------------------------
    {
        check(lua.run(ScriptSource::text("extra_bench.lua", R"(
function str_work(n)
    local t = {}
    for i = 1, n do t[i] = "k" .. i end
    return table.concat(t, ",")
end
function arr_work(n)
    local a = {}
    for i = 1, n do a[i] = i * 2 end
    local s = 0
    for i = 1, n do s = s + a[i] end
    return s
end
function co_pingpong()
    local i = 0
    while true do
        i = i + 1
        coroutine.yield(i)
    end
end
)")).has_value(),
              "extra bench");
        bench("lua string concat 1000 items (per run)", 20, 1, [&] {
            sink = sink + static_cast<double>(lua.call("str_work", std::vector<Value>{Value(1000)})->string()->size());
        });
        bench("lua array write+sum 10000 items (per run)", 20, 1, [&] {
            sink = sink + lua.call("arr_work", std::vector<Value>{Value(10000)})->toDouble().value();
        });
        auto coFn = lua.function("co_pingpong");
        auto co = lua.createCoroutine(*coFn);
        check(co.has_value(), "coroutine bench");
        bench("lua coroutine resume/yield round trip", 50, 2000, [&] {
            sink = sink + lua.resume(*co)->value.toDouble().value();
        });
        lua.destroyCoroutine(*co);

        // 다중 컨텍스트 (4개) 순차 호출 비용
        std::vector<Context*> multiCtx;
        for (int i = 0; i < 4; ++i) {
            auto mc = rt.createContext(ContextConfig::restricted("mc_" + std::to_string(i), "lua"));
            check(mc.has_value(), "multi context");
            check((*mc)->run(ScriptSource::text("m.lua", "function step(x) return x + 1 end")).has_value(), "mc script");
            multiCtx.push_back(*mc);
        }
        const std::vector<Value> arg1{Value(1)};
        bench("multi-context (4 contexts) call step(1)", 40, 500, [&] {
            for (Context* c : multiCtx) {
                sink = sink + c->call("step", arg1)->toDouble().value();
            }
        });
        const MemoryStats ms = lua.memoryStats();
        std::printf("    lua bench context memory: heap=%llu B, peak=%llu B, allocs=%llu, frees=%llu\n",
                    static_cast<unsigned long long>(ms.heapBytes), static_cast<unsigned long long>(ms.peakHeapBytes),
                    static_cast<unsigned long long>(ms.allocations), static_cast<unsigned long long>(ms.deallocations));
    }

    // --- 핫 리로드 --------------------------------------------------------------------------------------------
    {
        auto hc = rt.createContext(ContextConfig::restricted("hr", "lua"));
        const char* code = "local C = {} function C:onCreate() self.n = 0 end function C:onSave() return {n=self.n} end "
                           "function C:onRestore(s) self.n = s.n end return C";
        auto id = (*hc)->load(ScriptSource::text("hr.lua", code));
        (void)(*hc)->execute(*id);
        for (int i = 0; i < 100; ++i) {
            (void)(*hc)->spawn(*id);
        }
        HotReloader hr(rt);
        ScriptId current = *id; // 리로드마다 새 ScriptId (ReloadEvent::newScript)
        bench("hot reload, 100 instances with state migration", 20, 1, [&] {
            auto r = hr.reload(**hc, current, code);
            if (!r.success) {
                std::fprintf(stderr, "reload failed: %s\n", r.error ? r.error->describe().c_str() : "?");
                std::exit(1);
            }
            current = r.newScript;
        });
    }

    // --- 격리 Worker IPC --------------------------------------------------------------------------------------
#if defined(SEMANTORYTA_BENCH_WORKER)
    {
        isolation::WorkerConfig wc;
        wc.executable = SEMANTORYTA_BENCH_WORKER;
        const auto t0 = Clock::now();
        auto w = isolation::WorkerProcess::spawn(wc);
        const double spawnMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        if (w) {
            std::printf("    isolated worker spawn (incl. handshake): %.2f ms\n", spawnMs);
            (void)(*w)->run("w.lua", "function add(a, b) return a + b end");
            bench("isolated worker ping round trip", 30, 100, [&] { (void)(*w)->ping(); });
            bench("isolated worker call add(a,b) round trip", 30, 100, [&] {
                sink = sink + (*w)->call("add", args2)->toDouble().value();
            });
        } else {
            std::printf("    isolated worker unavailable: %s\n", w.error().describe().c_str());
        }
    }
#endif
    std::printf("(sink %g)\n", static_cast<double>(sink));
    return 0;
}
