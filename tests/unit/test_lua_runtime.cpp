// Runtime + Lua 백엔드: 바인딩 · 보안 한도 · 권한 · 컨텍스트 간 호출 · 생명주기 · 스케줄러 · 코루틴 · 핫 리로드
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>

#include <semantoryta/backends/lua/LuaBackend.hpp>
#include <semantoryta/debugger/Debugger.hpp>
#include <semantoryta/hot_reload/HotReload.hpp>
#include <semantoryta/profiler/Profiler.hpp>
#include <semantoryta/runtime/Runtime.hpp>

using namespace semantoryta;

namespace {

struct Vec3 {
    f32 x = 0, y = 0, z = 0;
    [[nodiscard]] f32 length() const { return std::sqrt(x * x + y * y + z * z); }
};

struct Fixture {
    Runtime rt;
    std::vector<std::string> printed;
    int secretCalls = 0;

    Fixture() : rt(makeConfig()) {
        REQUIRE(rt.registerBackend(backends::lua::createBackend()).has_value());
        rt.registerModule("mathx")
            .function("add", [](f64 a, f64 b) { return a + b; }, {.params = {"a", "b"}, .doc = "a + b"})
            .function("scale", [](f64 x, f64 k) { return x * k; }, {.params = {"x", "k"}, .defaults = {Value(2.0)}});
        rt.registerModule("game")
            .permission("world.entity.read")
            .function("secret", [this]() { ++secretCalls; return 42; },
                      {.doc = "needs write", .permission = "world.entity.write"})
            .function("peek", []() { return 7; }, {.doc = "needs only module import"});
        rt.registerClass<Vec3>("Vec3", "geo")
            .constructor<f32, f32, f32>({.params = {"x", "y", "z"}})
            .property("x", &Vec3::x)
            .property("y", &Vec3::y)
            .property("z", &Vec3::z)
            .method("length", &Vec3::length);
    }
    RuntimeConfig makeConfig() {
        RuntimeConfig c;
        c.printToLog = false;
        c.printHandler = [this](const Context&, std::string_view t) { printed.emplace_back(t); };
        return c;
    }
    Context& restricted(std::string name = "r", ResourceLimits limits = ResourceLimits::restrictedDefaults()) {
        ContextConfig cfg = ContextConfig::restricted(std::move(name), "lua");
        cfg.limits = limits;
        cfg.modules.nativeAllowlist = {"mathx", "geo"};
        auto c = rt.createContext(std::move(cfg));
        REQUIRE(c.has_value());
        return **c;
    }
    Context& trusted(std::string name = "t") {
        auto c = rt.createContext(ContextConfig::trusted(std::move(name), "lua"));
        REQUIRE(c.has_value());
        return **c;
    }
};

Result<Value> run(Context& c, std::string code, std::string name = "test.lua") {
    return c.run(ScriptSource::text(std::move(name), std::move(code)));
}

} // namespace

TEST_CASE("lua: native module function with default parameter") {
    Fixture f;
    Context& c = f.restricted();
    auto r = run(c, "local m = require('mathx') return m.add(2, 3) + m.scale(5)");
    REQUIRE_MESSAGE(r.has_value(), r.error().describe());
    CHECK(r->toDouble().value() == doctest::Approx(15.0));
    auto bad = run(c, "return require('mathx').add('x', 1)");
    REQUIRE_FALSE(bad.has_value());
    CHECK(bad.error().message.find("add") != std::string::npos);
}

TEST_CASE("lua: native class binding (constructor, property, method)") {
    Fixture f;
    Context& c = f.restricted();
    auto r = run(c, "local V = require('geo').Vec3 local v = V.new(3, 4, 0) v.z = 12 return v:length()");
    REQUIRE_MESSAGE(r.has_value(), r.error().describe());
    CHECK(r->toDouble().value() == doctest::Approx(13.0));
}

TEST_CASE("lua security: infinite loop stops at the instruction limit, pcall cannot swallow it") {
    Fixture f;
    ResourceLimits l = ResourceLimits::restrictedDefaults();
    l.instructions = 200000;
    Context& c = f.restricted("loop", l);
    auto r = run(c, "while true do end");
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::InstructionLimitExceeded);
    auto p = run(c, "local ok = pcall(function() while true do end end) while true do end");
    REQUIRE_FALSE(p.has_value());
    CHECK(p.error().code == ErrorCode::InstructionLimitExceeded);
    auto co = run(c, "local co = coroutine.create(function() while true do end end) coroutine.resume(co) return 1");
    REQUIRE_FALSE(co.has_value());
    CHECK(co.error().code == ErrorCode::InstructionLimitExceeded);
    // 컨텍스트는 다음 호출에서 다시 쓸 수 있다
    auto ok = run(c, "return 1 + 1");
    REQUIRE(ok.has_value());
    CHECK(ok->toInt64().value() == 2);
}

TEST_CASE("lua security: memory limit with retained allocations") {
    Fixture f;
    ResourceLimits l = ResourceLimits::restrictedDefaults();
    l.memoryBytes = 4u << 20;
    l.instructions = 50'000'000;
    l.wallTimeMs = 10000;
    Context& c = f.restricted("mem", l);
    auto r = run(c, "local t = {} for i = 1, 1e7 do t[i] = string.rep('x', 64) .. i end return #t");
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::MemoryLimitExceeded);
}

TEST_CASE("lua security: wall-clock timeout via interrupt hook") {
    Fixture f;
    ResourceLimits l = ResourceLimits::restrictedDefaults();
    l.instructions = 0; // 명령 한도 없음 → 시간 한도가 멈춘다
    l.wallTimeMs = 100;
    ContextConfig cfg = ContextConfig::restricted("time", "lua");
    cfg.limits = l;
    auto cr = f.rt.createContext(cfg);
    if (!cr) {
        // 제한형 컨텍스트에 명령 한도 0 은 허락되지 않을 수 있다 — 그러면 그것도 올바른 거부
        CHECK(cr.error().code == ErrorCode::InvalidArgument);
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    auto r = run(**cr, "while true do end");
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::ExecutionTimeout);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
}

TEST_CASE("lua security: stack depth limit") {
    Fixture f;
    Context& c = f.restricted();
    auto r = run(c, "local function f(n) return f(n + 1) + 1 end return f(1)");
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::StackOverflow);
}

TEST_CASE("lua security: restricted standard library") {
    Fixture f;
    Context& c = f.restricted();
    auto r = run(c, "return io == nil and os == nil and dofile == nil and loadfile == nil and string.dump == nil "
                    "and debug == nil and package == nil");
    REQUIRE_MESSAGE(r.has_value(), r.error().describe());
    CHECK(r->toBool().value());
    auto bin = run(c, "return load('\\27Lua')");
    REQUIRE(bin.has_value()); // load returns nil, msg — binary chunks refused
    CHECK(bin->isNull());
}

TEST_CASE("lua security: module allowlist and permission checks at the native entry point") {
    Fixture f;
    Context& c = f.restricted();
    auto r = run(c, "return require('game')");
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::PermissionDenied);

    // 모듈은 허락하고 import 권한도 주지만 secret 의 권한 (write) 은 주지 않는다
    ContextConfig cfg = ContextConfig::restricted("g", "lua");
    cfg.modules.nativeAllowlist = {"game"};
    REQUIRE(cfg.permissions.allow("world.entity.read").has_value());
    auto g = f.rt.createContext(cfg);
    REQUIRE(g.has_value());
    auto peek = run(**g, "return require('game').peek()");
    REQUIRE_MESSAGE(peek.has_value(), peek.error().describe());
    CHECK(peek->toInt64().value() == 7);
    auto secret = run(**g, "return require('game').secret()");
    REQUIRE_FALSE(secret.has_value());
    CHECK(secret.error().code == ErrorCode::PermissionDenied);
    CHECK(f.secretCalls == 0);
}

TEST_CASE("lua security: module path traversal through require") {
    Fixture f;
    Context& c = f.restricted();
    for (const char* spec : {"../secret", "../../etc/passwd", "/etc/passwd", "C:/Windows/win"}) {
        auto r = run(c, std::string("return require('") + spec + "')");
        REQUIRE_FALSE(r.has_value());
        CHECK((r.error().code == ErrorCode::ModuleResolutionError || r.error().code == ErrorCode::PermissionDenied ||
               r.error().code == ErrorCode::NotFound));
    }
}

TEST_CASE("runtime: restricted contexts refuse dangerous configuration") {
    Fixture f;
    ContextConfig a = ContextConfig::restricted("a", "lua");
    REQUIRE(a.permissions.allow("system.native_ffi").has_value());
    CHECK(f.rt.createContext(a).error().code == ErrorCode::PermissionDenied);
    ContextConfig b = ContextConfig::restricted("b", "lua");
    b.allowBytecode = true;
    CHECK(f.rt.createContext(b).error().code == ErrorCode::PermissionDenied);
    ContextConfig c = ContextConfig::restricted("c", "lua");
    c.modules.nativeAllowlist = {"*"};
    CHECK(f.rt.createContext(c).error().code == ErrorCode::PermissionDenied);
    ContextConfig d = ContextConfig::restricted("d", "lua");
    d.trust = TrustLevel::Isolated;
    CHECK(f.rt.createContext(d).error().code == ErrorCode::IsolationUnavailable);
}

TEST_CASE("runtime: cross-context call cannot escalate permissions") {
    Fixture f;
    // 신뢰된 컨텍스트에 game.secret 을 부르는 함수
    Context& t = f.trusted("admin");
    REQUIRE(run(t, "function doSecret() return require('game').secret() end", "admin.lua").has_value());
    auto fn = t.function("doSecret");
    REQUIRE(fn.has_value());
    // 호스트가 직접 부르면 된다
    auto direct = f.rt.callFunction(nullptr, *fn, {});
    REQUIRE_MESSAGE(direct.has_value(), direct.error().describe());
    CHECK(f.secretCalls == 1);
    // 제한형 컨텍스트가 호출자이면: context.call 권한이 없으면 거부, 있어도 교집합이라 secret 은 거부
    Context& r = f.restricted("user");
    auto denied = f.rt.callFunction(&r, *fn, {});
    REQUIRE_FALSE(denied.has_value());
    CHECK(denied.error().code == ErrorCode::PermissionDenied);
    ContextConfig cfg = ContextConfig::restricted("user2", "lua");
    REQUIRE(cfg.permissions.allow("context.call").has_value());
    auto r2 = f.rt.createContext(cfg);
    REQUIRE(r2.has_value());
    auto stillDenied = f.rt.callFunction(*r2, *fn, {});
    REQUIRE_FALSE(stillDenied.has_value());
    CHECK(stillDenied.error().code == ErrorCode::PermissionDenied);
    CHECK(f.secretCalls == 1);
}

TEST_CASE("runtime: script errors stay in their context") {
    Fixture f;
    Context& a = f.restricted("a");
    Context& b = f.restricted("b");
    REQUIRE(run(a, "x = 1").has_value());
    auto e = run(b, "error('boom')");
    REQUIRE_FALSE(e.has_value());
    CHECK(e.error().code == ErrorCode::RuntimeError);
    CHECK(a.global("x")->toInt64().value() == 1);
    CHECK(b.global("x")->isNull()); // 전역 상태는 컨텍스트마다
}

TEST_CASE("lifecycle: instance callbacks, invalid transitions, error state") {
    Fixture f;
    Context& c = f.restricted();
    auto id = c.load(ScriptSource::text("comp.lua", R"(
local C = {}
function C:onCreate(args) self.n = args.start or 0 end
function C:onStart() self.started = true end
function C:onUpdate(dt) self.n = self.n + 1 end
function C:onFixedUpdate(dt) self.fixed = (self.fixed or 0) + 1 end
function C:onSave() return { n = self.n } end
function C:onRestore(s) self.n = s.n end
function C:get() return self.n end
function C:fail() error('bad') end
return C
)"));
    REQUIRE(id.has_value());
    REQUIRE(c.execute(*id).has_value());
    auto inst = c.createInstance(*id, Value::map({{Value("start"), Value(10)}}));
    REQUIRE_MESSAGE(inst.has_value(), inst.error().describe());
    auto& i = **inst;
    CHECK(i.start().error().code == ErrorCode::InvalidState); // not initialized yet
    REQUIRE(i.initialize().has_value());
    CHECK(i.initialize().error().code == ErrorCode::InvalidState); // double init
    REQUIRE(i.start().has_value());
    CHECK(i.state() == LifecycleState::Running);
    REQUIRE(i.update(0.016).has_value());
    REQUIRE(i.update(0.016).has_value());
    CHECK(i.call("get")->toInt64().value() == 12);
    auto saved = i.save();
    REQUIRE(saved.has_value());
    CHECK(saved->get("n")->toInt64().value() == 12);
    auto bad = i.call("fail");
    REQUIRE_FALSE(bad.has_value());
    REQUIRE(i.stop().has_value());
    REQUIRE(i.destroy().has_value());
    CHECK(i.state() == LifecycleState::Destroyed);
    CHECK_FALSE(i.update(0.016).has_value()); // after destroy
    CHECK_FALSE(i.call("get").has_value());
}

TEST_CASE("scheduler: fixed tick, delayed and periodic tasks, cancellation") {
    Fixture f;
    Context& c = f.restricted();
    auto id = c.load(ScriptSource::text("tick.lua", R"(
local C = {}
function C:onCreate() self.ticks = 0 self.frames = 0 end
function C:onFixedUpdate(dt) self.ticks = self.ticks + 1 end
function C:onUpdate(dt) self.frames = self.frames + 1 end
function C:counts() return { self.ticks, self.frames } end
return C
)"));
    REQUIRE(id.has_value());
    REQUIRE(c.execute(*id).has_value());
    auto inst = c.spawn(*id);
    REQUIRE_MESSAGE(inst.has_value(), inst.error().describe());
    int delayed = 0, periodic = 0, cancelled = 0;
    REQUIRE(f.rt.scheduler().schedule([&]() -> Result<> { ++delayed; return {}; }, {.delay = 0.05}).has_value());
    REQUIRE(f.rt.scheduler().schedule([&]() -> Result<> { ++periodic; return {}; }, {.period = 0.02}).has_value());
    auto cid = f.rt.scheduler().schedule([&]() -> Result<> { ++cancelled; return {}; }, {.delay = 0.05});
    REQUIRE(cid.has_value());
    CHECK(f.rt.scheduler().cancel(*cid));
    for (int k = 0; k < 6; ++k) {
        REQUIRE(f.rt.update(1.0 / 60.0).has_value());
    }
    auto counts = (*inst)->call("counts");
    REQUIRE(counts.has_value());
    CHECK(counts->at(0).toInt64().value() == 6); // 1/60 step, 6 frames of 1/60
    CHECK(counts->at(1).toInt64().value() == 6);
    CHECK(delayed == 1);
    CHECK(periodic >= 4);
    CHECK(cancelled == 0);
}

TEST_CASE("coroutine: yields, delays and event waits through the scheduler") {
    Fixture f;
    ContextConfig cfg = ContextConfig::restricted("co", "lua");
    REQUIRE(cfg.permissions.allow("event.publish").has_value());
    auto cr = f.rt.createContext(cfg);
    REQUIRE(cr.has_value());
    Context& c = **cr;
    REQUIRE(run(c, R"(
steps = {}
function quest()
  steps[#steps + 1] = 'start'
  coroutine.yield()
  steps[#steps + 1] = 'next frame'
  coroutine.yield(0.05)
  steps[#steps + 1] = 'after delay'
  coroutine.yield({ event = 'door.open' })
  steps[#steps + 1] = 'door'
  return 'done'
end
function count() return #steps end
)").has_value());
    auto fn = c.function("quest");
    REQUIRE(fn.has_value());
    REQUIRE(f.rt.scheduler().startCoroutine(c, *fn).has_value());
    REQUIRE(f.rt.update(1.0 / 60).has_value());
    CHECK(c.call("count")->toInt64().value() == 1);
    REQUIRE(f.rt.update(1.0 / 60).has_value());
    CHECK(c.call("count")->toInt64().value() == 2);
    for (int k = 0; k < 6; ++k) {
        REQUIRE(f.rt.update(1.0 / 60).has_value());
    }
    CHECK(c.call("count")->toInt64().value() == 3); // waiting for the event
    REQUIRE(f.rt.publish("door.open").has_value());
    REQUIRE(f.rt.update(1.0 / 60).has_value());
    CHECK(c.call("count")->toInt64().value() == 4);
}

TEST_CASE("events: script subscription and permission") {
    Fixture f;
    ContextConfig cfg = ContextConfig::restricted("ev", "lua");
    REQUIRE(cfg.permissions.allow("event.subscribe").has_value());
    auto cr = f.rt.createContext(cfg);
    REQUIRE(cr.has_value());
    REQUIRE(run(**cr, "got = 0 semantoryta.subscribe('hit', function(e) got = got + e.amount end)").has_value());
    REQUIRE(f.rt.publish("hit", Value::map({{Value("amount"), Value(5)}})).has_value());
    REQUIRE(f.rt.publish("hit", Value::map({{Value("amount"), Value(2)}}), true).has_value());
    REQUIRE(f.rt.update(0.0).has_value());
    CHECK((*cr)->global("got")->toInt64().value() == 7);
    // event.publish 권한 없음
    auto denied = run(**cr, "semantoryta.publish('x', {})");
    REQUIRE_FALSE(denied.has_value());
    CHECK(denied.error().code == ErrorCode::PermissionDenied);
}

TEST_CASE("hot reload: state migrates on success, previous version kept on failure") {
    Fixture f;
    Context& c = f.restricted();
    auto id = c.load(ScriptSource::text("hr.lua", R"(
local C = {}
function C:onCreate() self.n = 1 end
function C:onSave() return { n = self.n } end
function C:onRestore(s) self.n = s.n end
function C:onUpdate() self.n = self.n + 1 end
function C:value() return self.n end
return C
)"));
    REQUIRE(id.has_value());
    REQUIRE(c.execute(*id).has_value());
    auto inst = c.spawn(*id);
    REQUIRE(inst.has_value());
    REQUIRE(f.rt.update(0.016).has_value());
    REQUIRE(f.rt.update(0.016).has_value());
    HotReloader hr(f.rt);
    std::vector<ReloadEvent> seen;
    hr.setListener([&](const ReloadEvent& e) { seen.push_back(e); });
    // 실패 (문법 오류) — 이전 버전 유지
    auto bad = hr.reload(c, *id, "local C = { return C");
    CHECK_FALSE(bad.success);
    CHECK((*inst)->call("value")->toInt64().value() == 3);
    // 성공 — value 가 10 배, 상태 n 이전
    auto good = hr.reload(c, *id, R"(
local C = {}
function C:onCreate() self.n = 1 end
function C:onSave() return { n = self.n } end
function C:onRestore(s) self.n = s.n end
function C:onUpdate() self.n = self.n + 1 end
function C:value() return self.n * 10 end
return C
)");
    REQUIRE_MESSAGE(good.success, (good.error ? good.error->describe() : ""));
    CHECK(good.instancesMigrated == 1);
    CHECK(seen.size() == 2);
    // 같은 인스턴스 객체가 새 코드로 옮겨졌다 (상태 n = 3 유지, value = n * 10)
    CHECK((*inst)->state() == LifecycleState::Running);
    CHECK((*inst)->call("value")->toInt64().value() == 30);
}

TEST_CASE("determinism: seeded contexts produce identical random sequences") {
    Fixture f;
    auto make = [&](const char* name) -> Context& {
        ContextConfig cfg = ContextConfig::restricted(name, "lua");
        cfg.deterministic = true;
        cfg.seed = 1234;
        auto c = f.rt.createContext(cfg);
        REQUIRE_MESSAGE(c.has_value(), c.error().describe());
        return **c;
    };
    const std::string code = "local t = {} for i = 1, 8 do t[i] = math.random(1, 1000000) end return t";
    auto a = run(make("d1"), code);
    auto b = run(make("d2"), code);
    REQUIRE(a.has_value());
    REQUIRE(b.has_value());
    CHECK(*a == *b);
    // 결정적 컨텍스트는 system.time 을 요청해도 받지 못한다 (런타임이 거부 규칙을 더한다)
    ContextConfig timed = ContextConfig::restricted("d3", "lua");
    timed.deterministic = true;
    REQUIRE(timed.permissions.allow("system.time").has_value());
    auto t = f.rt.createContext(timed);
    REQUIRE(t.has_value());
    CHECK(run(**t, "return os == nil")->toBool().value());
}

TEST_CASE("interrupt: another thread stops a running script") {
    Fixture f;
    ResourceLimits l = ResourceLimits::restrictedDefaults();
    l.instructions = 0;
    l.wallTimeMs = 0;
    Context& c = f.trusted("long");
    (void)l;
    std::atomic<bool> started{false};
    std::thread killer([&] {
        while (!started.load()) {
            std::this_thread::yield();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        f.rt.interruptAll();
    });
    started = true;
    auto r = run(c, "while true do end");
    killer.join();
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::Interrupted);
}

namespace {
struct Recorder final : IDebugListener {
    std::vector<std::pair<StopReason, u32>> stops;
    std::vector<std::string> localNames;
    std::string stackTop;
    Value evaluated;
    StepAction onStop(StopReason reason, const Breakpoint*, IDebugInspector& in) override {
        auto stack = in.callStack();
        stops.emplace_back(reason, stack.empty() ? 0u : stack[0].location.line);
        if (stops.size() == 1) {
            for (auto& v : in.locals(0)) {
                localNames.push_back(v.name);
            }
            stackTop = stack.empty() ? "" : stack[0].function;
            evaluated = in.evaluate(0, "a * 10").value_or(Value());
            return StepAction::StepOver;
        }
        return StepAction::Continue;
    }
};
} // namespace

TEST_CASE("debugger: line breakpoint, locals, evaluate, step over") {
    Fixture f;
    ContextConfig cfg = ContextConfig::trusted("dbg", "lua");
    cfg.debugging = true;
    auto c = f.rt.createContext(cfg);
    REQUIRE(c.has_value());
    Recorder rec;
    DebugSession session(&rec);
    session.addBreakpoint("dbg.lua", 3);
    REQUIRE((*c)->attachDebugger(&session).has_value());
    auto r = run(**c, "local function calc(a)\n  local b = a + 1\n  local c2 = b * 2\n  return c2\nend\nreturn calc(4)\n",
                 "dbg.lua");
    REQUIRE_MESSAGE(r.has_value(), r.error().describe());
    CHECK(r->toInt64().value() == 10);
    REQUIRE(rec.stops.size() >= 2);
    CHECK(rec.stops[0].first == StopReason::Breakpoint);
    CHECK(rec.stops[0].second == 3);
    CHECK(rec.stops[1].first == StopReason::Step);
    CHECK(rec.stops[1].second == 4);
    CHECK(std::find(rec.localNames.begin(), rec.localNames.end(), "b") != rec.localNames.end());
    CHECK(rec.evaluated.toInt64().value_or(0) == 40);
    // Restricted 컨텍스트는 system.debug 권한 없이 디버깅할 수 없다
    ContextConfig r2 = ContextConfig::restricted("dbg2", "lua");
    r2.debugging = true;
    CHECK(f.rt.createContext(r2).error().code == ErrorCode::PermissionDenied);
}

TEST_CASE("profiler: function call counts and chrome trace export") {
    Fixture f;
    Context& c = f.trusted("prof");
    REQUIRE(run(c, "function leaf() local s = 0 for i = 1, 100 do s = s + i end return s end\n"
                   "function root() for i = 1, 10 do leaf() end end", "prof.lua").has_value());
    f.rt.profilerRef().setEnabled(true);
    REQUIRE(c.call("root").has_value());
    f.rt.profilerRef().setEnabled(false);
    const ProfileReport rep = f.rt.profilerRef().report();
    const auto leaf = std::find_if(rep.entries.begin(), rep.entries.end(), [](const ProfileEntry& e) {
        return e.name.find("leaf") != std::string::npos;
    });
    REQUIRE(leaf != rep.entries.end());
    CHECK(leaf->calls == 10);
    CHECK(f.rt.profilerRef().toChromeTrace().find("traceEvents") != std::string::npos);
    CHECK_FALSE(f.rt.profilerRef().toFoldedStacks().empty());
}
