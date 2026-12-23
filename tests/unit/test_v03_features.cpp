// Semantoryta v0.3.0 종합 단위 · 통합 · 회귀 · 스트레스 · 메모리 누수 · 바이트코드 · 결정론 · Mock Backend 시험
#include <doctest/doctest.h>

#include <atomic>
#include <cstdlib>
#include <numeric>
#include <span>
#include <string>
#include <vector>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/runtime/Runtime.hpp>

using namespace semantoryta;

namespace {

// ---------------------------------------------------------------------------------------------------------------
// 테스트 전용 경량 Mock Backend (다중 언어 확장 구조 검증)
// ---------------------------------------------------------------------------------------------------------------

class MockExprContext final : public IBackendContext {
public:
    explicit MockExprContext(IHostBridge& host) : m_host(host) {}

    Result<ScriptId> load(const ScriptSource& source) override {
        if (source.kind == SourceKind::Bytecode) {
            if (!source.code.starts_with("MOCKBC1")) {
                return makeError(ErrorCode::IntegrityError, "invalid mock bytecode header");
            }
        }
        const ScriptId id = m_nextId++;
        m_scripts[id] = source.code;
        return id;
    }

    Result<Value> execute(ScriptId script) override {
        auto it = m_scripts.find(script);
        if (it == m_scripts.end()) {
            return makeError(ErrorCode::InvalidHandle, "unknown mock script");
        }
        ++m_stats.calls;
        const std::string& code = it->second;
        if (code.starts_with("MOCKBC1:")) {
            return Value(std::stoll(code.substr(8)));
        }
        if (code.starts_with("return ")) {
            return Value(std::stoll(code.substr(7)));
        }
        if (code == "global_x") {
            return m_globals["x"];
        }
        return Value(code);
    }

    Result<> unload(ScriptId script) override {
        m_scripts.erase(script);
        return {};
    }

    Result<FunctionRef> findFunction(std::string_view path) override {
        if (path == "double_it") {
            return FunctionRef{m_host.policy().id, 1};
        }
        return makeError(ErrorCode::NotFound, "mock function not found");
    }

    Result<Value> invoke(const FunctionRef& fn, std::span<const Value> args) override {
        ++m_stats.calls;
        if (fn.id == 1 && args.size() == 1) {
            auto n = args[0].toInt64();
            if (!n) {
                return std::unexpected(n.error());
            }
            return Value(*n * 2);
        }
        return makeError(ErrorCode::InvalidHandle, "invalid mock function");
    }

    void releaseFunction(const FunctionRef&) override {}

    Result<Value> getGlobal(std::string_view name) override {
        auto it = m_globals.find(std::string(name));
        return it == m_globals.end() ? Value() : it->second;
    }

    Result<> setGlobal(std::string_view name, const Value& value) override {
        m_globals[std::string(name)] = value;
        return {};
    }

    void interrupt() noexcept override { ++m_stats.interrupts; }
    [[nodiscard]] MemoryStats memoryStats() const override { return m_mem; }
    [[nodiscard]] ExecutionStats executionStats() const override { return m_stats; }

private:
    IHostBridge& m_host;
    std::unordered_map<ScriptId, std::string> m_scripts;
    std::unordered_map<std::string, Value> m_globals;
    ScriptId m_nextId = 1;
    MemoryStats m_mem;
    ExecutionStats m_stats;
};

class MockExprBackend final : public IScriptBackend {
public:
    MockExprBackend() {
        m_info.name = "mock-expr";
        m_info.language = "MockExpr 1.0";
        m_info.version = "1.0.0";
        m_info.extensions = {".mexpr"};
        m_info.license = "MIT";
        m_info.description = "Minimal test backend verifying multi-language extensibility";
        m_caps = BackendCapabilities{Capability::Interpreter, Capability::Bytecode, Capability::InstructionLimit,
                                     Capability::MemoryLimit, Capability::StackDepthLimit};
    }
    [[nodiscard]] const BackendInfo& info() const noexcept override { return m_info; }
    [[nodiscard]] BackendCapabilities capabilities() const noexcept override { return m_caps; }
    Result<std::unique_ptr<IBackendContext>> createContext(IHostBridge& host) override {
        return std::unique_ptr<IBackendContext>(std::make_unique<MockExprContext>(host));
    }
    Result<> validateBytecode(std::string_view bytes) const override {
        if (!bytes.starts_with("MOCKBC1:")) {
            return makeError(ErrorCode::IntegrityError, "invalid mock bytecode signature");
        }
        return {};
    }
    Result<std::string> disassembleBytecode(std::string_view bytes) const override {
        if (auto r = validateBytecode(bytes); !r) {
            return std::unexpected(r.error());
        }
        return "MOCK_RET " + std::string(bytes.substr(8));
    }

private:
    BackendInfo m_info;
    BackendCapabilities m_caps;
};

struct TrackingAllocatorState {
    std::atomic<u64> allocs{0};
    std::atomic<u64> frees{0};
    std::atomic<i64> liveBytes{0};
    std::atomic<i64> peakBytes{0};
};

void* trackingRealloc(void* ud, void* ptr, usize oldSize, usize newSize) noexcept {
    auto* st = static_cast<TrackingAllocatorState*>(ud);
    if (newSize == 0) {
        if (ptr != nullptr) {
            st->frees.fetch_add(1, std::memory_order_relaxed);
            st->liveBytes.fetch_sub(static_cast<i64>(oldSize), std::memory_order_relaxed);
            std::free(ptr);
        }
        return nullptr;
    }
    void* p = std::realloc(ptr, newSize);
    if (p != nullptr) {
        st->allocs.fetch_add(1, std::memory_order_relaxed);
        const i64 delta = static_cast<i64>(newSize) - (ptr != nullptr ? static_cast<i64>(oldSize) : 0);
        const i64 cur = st->liveBytes.fetch_add(delta, std::memory_order_relaxed) + delta;
        i64 prev = st->peakBytes.load(std::memory_order_relaxed);
        while (cur > prev && !st->peakBytes.compare_exchange_weak(prev, cur, std::memory_order_relaxed)) {
        }
    }
    return p;
}

} // namespace

TEST_CASE("v0.3: custom allocator tracking and zero-leak verification") {
    TrackingAllocatorState allocState;
    {
        Runtime rt(RuntimeConfig{.printToLog = false});
        (void)registerBuiltinBackends(rt);

        ContextConfig cfg = ContextConfig::restricted("alloc_ctx", "lua");
        cfg.allocator = CustomAllocator{&trackingRealloc, &allocState};
        cfg.gcPolicy = GcPolicy{.mode = GcMode::Incremental, .pause = 150, .stepMultiplier = 200};
        auto ctx = rt.createContext(cfg);
        REQUIRE(ctx.has_value());

        auto r = (*ctx)->run(ScriptSource::text("mem.lua", R"(
local t = {}
for i = 1, 500 do t[i] = "item_" .. i end
return #t
)"));
        REQUIRE(r.has_value());
        CHECK(r->toInt64().value() == 500);

        CHECK((*ctx)->gcStep(32).has_value());
        (*ctx)->collectGarbage();

        const MemoryStats ms = (*ctx)->memoryStats();
        CHECK(ms.allocations > 0);
        CHECK(ms.deallocations > 0);
        CHECK(ms.peakHeapBytes >= ms.heapBytes);
        CHECK(ms.gcRuns >= 2);

        const RuntimeStats rs = rt.statistics();
        CHECK(rs.totalHeapBytes == ms.heapBytes);
        CHECK(rs.totalAllocations == ms.allocations);
        CHECK(rs.totalDeallocations == ms.deallocations);
        CHECK(rs.totalGcRuns == ms.gcRuns);

        // 수동 GC 정책 전환 검증
        CHECK((*ctx)->setGcPolicy(GcPolicy{.mode = GcMode::Manual}).has_value());
        CHECK((*ctx)->setGcPolicy(GcPolicy{.mode = GcMode::Generational}).has_value());
    }
    // Runtime 파괴 후 사용자 정의 할당자에 남은 바이트가 0이어야 함 (메모리 누수 없음)
    CHECK(allocState.allocs.load() > 0);
    CHECK(allocState.frees.load() > 0);
    CHECK(allocState.liveBytes.load() == 0);
}

TEST_CASE("v0.3: context pause, resume, reset reuse, and cancellation token") {
    Runtime rt(RuntimeConfig{.printToLog = false});
    (void)registerBuiltinBackends(rt);

    auto ctxR = rt.createContext(ContextConfig::restricted("ctrl", "lua"));
    REQUIRE(ctxR.has_value());
    Context& ctx = **ctxR;

    CHECK(ctx.state() == ContextState::Ready);
    auto id = ctx.load(ScriptSource::text("a.lua", "x = (x or 0) + 1; return x"));
    REQUIRE(id.has_value());
    CHECK(ctx.execute(*id)->toInt64().value() == 1);

    // 일시정지 -> 실행 거부 -> 재개 -> 정상 실행
    REQUIRE(ctx.pause().has_value());
    CHECK(ctx.state() == ContextState::Paused);
    auto pausedRes = ctx.execute(*id);
    CHECK_FALSE(pausedRes.has_value());
    CHECK(pausedRes.error().code == ErrorCode::InvalidState);

    REQUIRE(ctx.resumeExecution().has_value());
    CHECK(ctx.state() == ContextState::Ready);
    CHECK(ctx.execute(*id)->toInt64().value() == 2);

    // CancellationToken 취소 검증
    CancellationToken tok;
    ctx.setCancellationToken(tok);
    tok.cancel();
    auto cancelledRes = ctx.execute(*id);
    CHECK_FALSE(cancelledRes.has_value());
    CHECK(cancelledRes.error().code == ErrorCode::Cancelled);
    ctx.clearCancellationToken();

    // Context reset() 재사용 검증 — 기존 전역 변수 x가 초기화되어야 한다
    REQUIRE(ctx.reset().has_value());
    CHECK(ctx.state() == ContextState::Ready);
    CHECK(ctx.global("x")->isNull());
    auto id2 = ctx.load(ScriptSource::text("b.lua", "return (x or 0) + 10"));
    REQUIRE(id2.has_value());
    CHECK(ctx.execute(*id2)->toInt64().value() == 10);
}

TEST_CASE("v0.3: lua bytecode validation, invalid bytecode rejection, and disassembler") {
    Runtime rt(RuntimeConfig{.printToLog = false});
    (void)registerBuiltinBackends(rt);

    ContextConfig cfg = ContextConfig::trusted("bc_ctx", "lua");
    cfg.allowBytecode = true;
    auto ctxR = rt.createContext(cfg);
    REQUIRE(ctxR.has_value());
    Context& ctx = **ctxR;

    auto sid = ctx.load(ScriptSource::text("ok.lua", "return 21 * 2"));
    REQUIRE(sid.has_value());
    auto dumped = ctx.dumpBytecode(*sid, false);
    REQUIRE(dumped.has_value());

    // 정상 바이트코드 검증 및 역어셈블
    CHECK(ctx.validateBytecode(*dumped).has_value());
    auto dis = ctx.disassembleBytecode(*dumped);
    REQUIRE(dis.has_value());
    CHECK(dis->find("Lua 5.4 bytecode") != std::string::npos);

    // 정상 바이트코드 로드 및 실행
    ScriptSource bcSrc;
    bcSrc.name = "ok.luac";
    bcSrc.kind = SourceKind::Bytecode;
    bcSrc.code = *dumped;
    auto bcRun = ctx.run(bcSrc);
    REQUIRE(bcRun.has_value());
    CHECK(bcRun->toInt64().value() == 42);

    // 1. 잘린 바이트코드 거부
    CHECK_FALSE(ctx.validateBytecode(dumped->substr(0, 10)).has_value());
    // 2. 잘못된 매직 시그니처 거부
    std::string badMagic = *dumped;
    badMagic[0] = 'X';
    CHECK(ctx.validateBytecode(badMagic).error().code == ErrorCode::IntegrityError);
    // 3. 호환되지 않는 버전 (0x53 = Lua 5.3) 거부
    std::string badVer = *dumped;
    badVer[4] = 0x53;
    CHECK(ctx.validateBytecode(badVer).error().code == ErrorCode::VersionMismatch);
    // 4. 손상된 LUAC_DATA 거부
    std::string badData = *dumped;
    badData[7] = 0x00;
    CHECK(ctx.validateBytecode(badData).error().code == ErrorCode::IntegrityError);
    // 5. 검증 실패 바이트코드는 Context::load에서도 차단
    ScriptSource badSrc;
    badSrc.name = "bad.luac";
    badSrc.kind = SourceKind::Bytecode;
    badSrc.code = badVer;
    auto badLoad = ctx.load(badSrc);
    CHECK_FALSE(badLoad.has_value());
    CHECK(badLoad.error().code == ErrorCode::VersionMismatch);
}

TEST_CASE("v0.3: native binding std::span and duplicate registration detection") {
    {
        Runtime rt(RuntimeConfig{.printToLog = false});
        (void)registerBuiltinBackends(rt);
        rt.registerModule("vec")
            .function("sum",
                      [](std::span<const i32> xs) -> i64 {
                          return std::accumulate(xs.begin(), xs.end(), i64{0});
                      })
            .function("join", [](std::span<const std::string> parts) -> std::string {
                std::string out;
                for (usize i = 0; i < parts.size(); ++i) {
                    if (i > 0) {
                        out += ",";
                    }
                    out += parts[i];
                }
                return out;
            });

        ContextConfig cfg = ContextConfig::restricted("span_ctx", "lua");
        cfg.modules.nativeAllowlist = {"vec"};
        auto ctx = rt.createContext(cfg);
        REQUIRE(ctx.has_value());
        auto r = (*ctx)->run(ScriptSource::text("s.lua", R"(
local v = require("vec")
return { s = v.sum({10, 20, 30, 40}), j = v.join({"a", "b", "c"}) }
)"));
        REQUIRE(r.has_value());
        CHECK(r->get("s")->toInt64().value() == 100);
        CHECK(r->get("j")->toStringView().value() == "a,b,c");
    }

    // 중복 상수 · 중복 속성 검출
    {
        Runtime rt(RuntimeConfig{.printToLog = false});
        (void)registerBuiltinBackends(rt);
        rt.registerModule("dup").constant("PI", Value(3.14)).constant("PI", Value(3.14159));
        CHECK_FALSE(rt.bindings().validate().has_value());
        auto ctx = rt.createContext(ContextConfig::restricted("c", "lua"));
        CHECK_FALSE(ctx.has_value());
        CHECK(ctx.error().code == ErrorCode::NativeBindingError);
    }
    {
        struct Dummy {
            int a = 0;
        };
        Runtime rt(RuntimeConfig{.printToLog = false});
        (void)registerBuiltinBackends(rt);
        rt.registerClass<Dummy>("Dummy").property("a", &Dummy::a).property("a", &Dummy::a);
        CHECK_FALSE(rt.bindings().validate().has_value());
    }
}

TEST_CASE("v0.3: deterministic mode, host clock, and snapshot save/restore") {
    Runtime rt(RuntimeConfig{.printToLog = false});
    (void)registerBuiltinBackends(rt);

    auto makeDet = [&](const char* name) {
        ContextConfig cfg = ContextConfig::restricted(name, "lua");
        cfg.deterministic = true;
        cfg.seed = 987654321;
        return rt.createContext(cfg);
    };
    auto c1 = makeDet("det1");
    auto c2 = makeDet("det2");
    REQUIRE(c1.has_value());
    REQUIRE(c2.has_value());

    const char* code = R"(
state = { count = 0, acc = 0 }
function tick()
    state.count = state.count + 1
    state.acc = state.acc + math.random(1, 100) + math.floor(semantoryta.time() * 100)
    return state.acc
end
)";
    REQUIRE((*c1)->run(ScriptSource::text("det.lua", code)).has_value());
    REQUIRE((*c2)->run(ScriptSource::text("det.lua", code)).has_value());

    (*c1)->setDeterministicTime(1.25);
    (*c2)->setDeterministicTime(1.25);
    const i64 a1 = (*c1)->call("tick")->toInt64().value();
    const i64 a2 = (*c2)->call("tick")->toInt64().value();
    CHECK(a1 == a2);

    // 스냅샷 저장 -> 상태 변경 -> 복원
    auto snap = (*c1)->saveSnapshot();
    REQUIRE(snap.has_value());

    (*c1)->setDeterministicTime(9.99);
    const i64 nextVal = (*c1)->call("tick")->toInt64().value();
    CHECK(nextVal > a1);

    REQUIRE((*c1)->restoreSnapshot(*snap).has_value());
    CHECK((*c1)->global("state")->get("count")->toInt64().value() == 1);
    CHECK((*c1)->global("state")->get("acc")->toInt64().value() == a1);

    // 손상된 스냅샷 거부
    CHECK_FALSE((*c1)->restoreSnapshot("corrupted-snapshot").has_value());
}

TEST_CASE("v0.3: multi-language extensibility via custom MockExprBackend") {
    Runtime rt(RuntimeConfig{.printToLog = false});
    REQUIRE(rt.registerBackend(std::make_unique<MockExprBackend>()).has_value());

    IScriptBackend* b = rt.backend("mock-expr");
    REQUIRE(b != nullptr);
    CHECK(rt.backendForFile("test.mexpr") == b);
    CHECK(b->capabilities().has(Capability::Bytecode));
    CHECK_FALSE(b->capabilities().has(Capability::Coroutine));

    ContextConfig cfg = ContextConfig::trusted("mock_ctx", "mock-expr");
    cfg.allowBytecode = true;
    auto ctx = rt.createContext(cfg);
    REQUIRE(ctx.has_value());

    CHECK((*ctx)->run(ScriptSource::text("a.mexpr", "return 123"))->toInt64().value() == 123);
    CHECK((*ctx)->call("double_it", std::array<Value, 1>{Value(21)})->toInt64().value() == 42);

    // Mock 바이트코드 검증 및 역어셈블
    CHECK((*ctx)->validateBytecode("MOCKBC1:77").has_value());
    CHECK_FALSE((*ctx)->validateBytecode("BADMAGIC").has_value());
    CHECK((*ctx)->disassembleBytecode("MOCKBC1:77").value() == "MOCK_RET 77");

    ScriptSource bc;
    bc.name = "a.mbc";
    bc.kind = SourceKind::Bytecode;
    bc.code = "MOCKBC1:77";
    CHECK((*ctx)->run(bc)->toInt64().value() == 77);
}

TEST_CASE("v0.3: stress test repeated context create/reset/destroy with zero leak") {
    TrackingAllocatorState allocState;
    {
        Runtime rt(RuntimeConfig{.printToLog = false});
        (void)registerBuiltinBackends(rt);
        for (int i = 0; i < 20; ++i) {
            ContextConfig cfg = ContextConfig::restricted("stress_" + std::to_string(i), "lua");
            cfg.allocator = CustomAllocator{&trackingRealloc, &allocState};
            auto ctx = rt.createContext(cfg);
            REQUIRE(ctx.has_value());
            REQUIRE((*ctx)->run(ScriptSource::text("s.lua", "local x = 0; for i=1,200 do x = x + i end; return x"))
                        ->toInt64()
                        .value() == 20100);
            REQUIRE((*ctx)->reset().has_value());
            REQUIRE((*ctx)->run(ScriptSource::text("s2.lua", "return 7"))->toInt64().value() == 7);
            REQUIRE(rt.destroyContext((*ctx)->id()).has_value());
        }
    }
    CHECK(allocState.liveBytes.load() == 0);
}
