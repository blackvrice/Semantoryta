// SandboxScript 백엔드 (Sandbox 에서 이전한 컴파일러 · VM) — 호환성 · 한도 · 호스트 함수 · 시스템 인스턴스
#include <doctest/doctest.h>

#include <semantoryta/backends/sandboxscript/SandboxScriptBackend.hpp>
#include <semantoryta/runtime/Runtime.hpp>

using namespace semantoryta;

namespace {

struct Sbs {
    Runtime rt;
    std::vector<std::string> logs;
    int counter = 0;
    Sbs() {
        REQUIRE(rt.registerBackend(backends::sandboxscript::createBackend()).has_value());
        // Sandbox 엔진 호스트 함수 ctx.log · ctx.tick 를 Semantoryta 네이티브 함수로 (실제 게임은 Sandbox 통합이 등록)
        rt.registerModule("ctx")
            .function("log", [this](std::string s) { logs.push_back(std::move(s)); }, {.permission = "sandbox.log"})
            .function("tick", []() { return 120; });
    }
    Context& ctx(ExecutionDomain domain = ExecutionDomain::Server, bool allowLog = true) {
        ContextConfig cfg = ContextConfig::restricted("sbs" + std::to_string(counter++), "sandboxscript");
        cfg.domain = domain;
        cfg.lifecycle = LifecycleNames::sandbox();
        cfg.modules.nativeAllowlist = {"ctx"};
        if (allowLog) {
            REQUIRE(cfg.permissions.allow("sandbox.log").has_value());
        }
        auto c = rt.createContext(std::move(cfg));
        REQUIRE_MESSAGE(c.has_value(), c.error().describe());
        return **c;
    }
};

constexpr const char* kMath = R"(import { i32 } from "sandbox"
export function fib(n: i32): i32 {
  if (n < 2) { return n }
  return fib(n - 1) + fib(n - 2)
}
export function avg(a: number, b: number): number { return (a + b) / 2 }
export function evens(n: i32): i32[] {
  const out: i32[] = []
  for (let i: i32 = 0; i < n; i++) { if (i % 2 === 0) { out.push(i) } }
  return out
}
export function label(n: i32): string { return `n=${n}` }
export function burn(): i32 {
  let x: i32 = 0
  while (true) { x = x + 1 }
  return x
}
export function deep(n: i32): i32 { return deep(n + 1) + 1 }
)";

} // namespace

TEST_CASE("sandboxscript: compile and call exported functions") {
    Sbs s;
    Context& c = s.ctx();
    auto id = c.load(ScriptSource::text("scripts/math.ts", kMath));
    REQUIRE_MESSAGE(id.has_value(), id.error().describe());
    auto desc = c.execute(*id);
    REQUIRE(desc.has_value());
    CHECK(desc->get("exports")->size() == 6);
    CHECK(c.call("fib", std::vector<Value>{Value(20)})->toInt64().value() == 6765);
    CHECK(c.call("avg", std::vector<Value>{Value(1), Value(2)})->toDouble().value() == doctest::Approx(1.5));
    auto ev = c.call("evens", std::vector<Value>{Value(7)});
    REQUIRE(ev.has_value());
    CHECK(*ev == Value::array({Value(0), Value(2), Value(4), Value(6)}));
    CHECK(*c.call("label", std::vector<Value>{Value(3)})->string() == "n=3");
    auto wrong = c.call("fib", std::vector<Value>{Value("x")});
    REQUIRE_FALSE(wrong.has_value());
    CHECK(wrong.error().code == ErrorCode::TypeError);
}

TEST_CASE("sandboxscript: diagnostics carry rule code and location") {
    Sbs s;
    Context& c = s.ctx();
    auto r = c.load(ScriptSource::text("scripts/bad.ts", "import { i32 } from \"sandbox\"\nexport function f(): i32 { return \"x\" }\n"));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().location.file == "scripts/bad.ts");
    CHECK(r.error().location.line == 2);
    CHECK(r.error().message.starts_with("S"));
    auto syn = c.load(ScriptSource::text("scripts/syn.ts", "export function (\n"));
    REQUIRE_FALSE(syn.has_value());
    CHECK(syn.error().code == ErrorCode::SyntaxError);
}

TEST_CASE("sandboxscript: fuel, stack and memory limits") {
    Sbs s;
    Context& c = s.ctx();
    REQUIRE(c.load(ScriptSource::text("scripts/math.ts", kMath)).has_value());
    auto burn = c.call("burn");
    REQUIRE_FALSE(burn.has_value());
    CHECK(burn.error().code == ErrorCode::InstructionLimitExceeded);
    auto deep = c.call("deep", std::vector<Value>{Value(0)});
    REQUIRE_FALSE(deep.has_value());
    CHECK(deep.error().code == ErrorCode::StackOverflow);
    CHECK_FALSE(deep.error().stack.empty());
    auto big = c.call("evens", std::vector<Value>{Value(50'000'000)});
    REQUIRE_FALSE(big.has_value());
    CHECK((big.error().code == ErrorCode::MemoryLimitExceeded || big.error().code == ErrorCode::InstructionLimitExceeded));
}

TEST_CASE("sandboxscript: defineSystem instance with Sandbox callback names and host bridge") {
    Sbs s;
    Context& c = s.ctx();
    auto id = c.load(ScriptSource::text("scripts/sys.ts", R"(import { defineSystem } from "sandbox"
export default defineSystem({
  id: "t.counter",
  onStart(ctx) { ctx.log("start") },
  onTick(ctx) { ctx.log(`tick ${ctx.tick}`) },
})
)"));
    REQUIRE_MESSAGE(id.has_value(), id.error().describe());
    auto inst = c.spawn(*id);
    REQUIRE_MESSAGE(inst.has_value(), inst.error().describe());
    REQUIRE(s.rt.update(1.0 / 60.0).has_value()); // onTick = FixedUpdate (LifecycleNames::sandbox)
    REQUIRE(s.logs.size() >= 2);
    CHECK(s.logs[0] == "start");
    CHECK(s.logs[1] == "tick 120");
}

TEST_CASE("sandboxscript: host function permission and domain are enforced") {
    Sbs s;
    Context& c = s.ctx(ExecutionDomain::Server, /*allowLog=*/false);
    auto id = c.load(ScriptSource::text("scripts/sys.ts", R"(import { defineSystem } from "sandbox"
export default defineSystem({ id: "t.a", onStart(ctx) { ctx.log("x") } })
)"));
    REQUIRE(id.has_value());
    auto inst = c.createInstance(*id);
    REQUIRE(inst.has_value());
    REQUIRE((*inst)->initialize().has_value());
    auto r = (*inst)->start();
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::PermissionDenied);
    CHECK(s.logs.empty());
    // 서버 시스템은 클라이언트 컨텍스트에서 인스턴스가 될 수 없다
    Context& client = s.ctx(ExecutionDomain::Client);
    auto id2 = client.load(ScriptSource::text("scripts/sys.ts", R"(import { defineSystem } from "sandbox"
export default defineSystem({ id: "t.b", onStart(ctx) { ctx.log("x") } })
)"));
    REQUIRE(id2.has_value());
    auto inst2 = client.createInstance(*id2);
    REQUIRE_FALSE(inst2.has_value());
    CHECK(inst2.error().code == ErrorCode::PermissionDenied);
}

TEST_CASE("sandboxscript: bytecode is refused outside trusted contexts") {
    Sbs s;
    Context& c = s.ctx();
    ScriptSource bc;
    bc.name = "x.sbc";
    bc.kind = SourceKind::Bytecode;
    bc.code = "garbage";
    auto r = c.load(bc);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::PermissionDenied);
}
