// SandboxScript 백엔드 (Sandbox 에서 이전한 컴파일러 · VM) — 호환성 · 한도 · 호스트 함수 · 시스템 인스턴스
#include <doctest/doctest.h>

#include <semantoryta/backends/sandboxscript/SandboxScriptBackend.hpp>
#include <semantoryta/debugger/Debugger.hpp>
#include <semantoryta/runtime/Runtime.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <chrono>
#include <thread>
#include <semantoryta/sbs/api/ApiProfile.hpp>
#include <semantoryta/sbs/lang/DiagnosticHelp.hpp>
#include <semantoryta/sbs/profiles/SandboxProfile.hpp>

using namespace semantoryta;

namespace {

struct Sbs {
    Runtime rt;
    std::vector<std::string> logs;
    int counter = 0;
    Sbs() {
        REQUIRE(rt.registerBackend(backends::sandboxscript::createBackend(&sbs::profiles::sandboxApiProfile())).has_value());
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

TEST_CASE("sandboxscript: API profile is fixed per process once used") {
    Sbs s; // Sandbox 프로필로 만들고 쓴다
    Context& c = s.ctx();
    REQUIRE(c.load(ScriptSource::text("scripts/p.ts", "import { i32 } from \"sandbox\"\nexport function f(): i32 { return 1 }\n")).has_value());
    CHECK(sbs::api::apiProfileFrozen());
    CHECK(sbs::api::apiProfile().name == "sandbox");
    CHECK(sbs::api::apiProfile().hostFunctions.size() > 0);
    // 같은 프로필은 다시 줘도 되고, 다른 프로필은 거부된다 (바이트코드 지문이 묶인다)
    CHECK(sbs::api::setApiProfile(sbs::profiles::sandboxApiProfile()));
    sbs::api::ApiProfile other{"other", {}, {}, {}, {}};
    CHECK_FALSE(sbs::api::setApiProfile(other));
    CHECK(backends::sandboxscript::createBackend(&other) == nullptr);
}

namespace {
constexpr const char* kDebug = "import { i32 } from \"sandbox\"\n"
                               "export function calc(a: i32): i32 {\n"
                               "  const b: i32 = a + 1\n"
                               "  const c2: i32 = b * 2\n"
                               "  return c2\n"
                               "}\n";

struct SbsRecorder final : IDebugListener {
    std::vector<std::pair<StopReason, u32>> stops;
    std::vector<std::string> localNames;
    std::string topFunction;
    std::string watched;
    StepAction first = StepAction::StepOver;
    StepAction onStop(StopReason reason, const Breakpoint*, IDebugInspector& in) override {
        auto stack = in.callStack();
        stops.emplace_back(reason, stack.empty() ? 0u : stack[0].location.line);
        if (stops.size() == 1) {
            for (auto& v : in.locals(0)) {
                localNames.push_back(v.name);
            }
            topFunction = stack.empty() ? "" : stack[0].function;
            watched = std::string(in.evaluate(0, "b").value_or(Value("?")).toStringView().value_or("?"));
            return first;
        }
        return StepAction::Continue;
    }
};

Context& trustedSbs(Sbs& s, std::string name, bool debugging = false) {
    ContextConfig cfg = ContextConfig::trusted(std::move(name), "sandboxscript");
    cfg.debugging = debugging;
    cfg.limits.instructions = 0; // 연료 상한 없음 — 멈춤은 interrupt · 벽시계로
    auto c = s.rt.createContext(std::move(cfg));
    REQUIRE_MESSAGE(c.has_value(), c.error().describe());
    return **c;
}
} // namespace

TEST_CASE("sandboxscript: debugger breakpoint, locals, watch, step over, conditional") {
    Sbs s;
    Context& c = trustedSbs(s, "sbsdbg", true);
    SbsRecorder rec;
    DebugSession session(&rec);
    session.addBreakpoint("scripts/dbg.ts", 4);
    REQUIRE(c.attachDebugger(&session).has_value());
    REQUIRE(c.load(ScriptSource::text("scripts/dbg.ts", kDebug)).has_value());
    auto r = c.call("calc", std::vector<Value>{Value(4)});
    REQUIRE_MESSAGE(r.has_value(), r.error().describe());
    CHECK(r->toInt64().value() == 10);
    REQUIRE(rec.stops.size() >= 2);
    CHECK(rec.stops[0].first == StopReason::Breakpoint);
    CHECK(rec.stops[0].second == 4);
    CHECK(rec.stops[1].first == StopReason::Step);
    CHECK(rec.stops[1].second == 5);
    CHECK(rec.topFunction == "calc");
    CHECK(std::find(rec.localNames.begin(), rec.localNames.end(), "b") != rec.localNames.end());
    CHECK(rec.watched == "5");

    // 조건이 거짓이면 멈추지 않는다 · 세션에서 지운 중단점은 다음 호출에서 빠진다
    session.clearBreakpoints();
    session.addBreakpoint("dbg.ts", 4, "a"); // 짧은 경로 · 조건 = a (0 이면 거짓)
    rec.stops.clear();
    session.applyAction(StepAction::Continue, 0);
    REQUIRE(c.call("calc", std::vector<Value>{Value(0)}).has_value());
    CHECK(rec.stops.empty());
    REQUIRE(c.call("calc", std::vector<Value>{Value(2)}).has_value());
    REQUIRE_FALSE(rec.stops.empty());
    CHECK(rec.stops[0].first == StopReason::Breakpoint);

    // Stop 은 실행을 Interrupted 로 끝낸다
    rec.stops.clear();
    rec.first = StepAction::Stop;
    session.applyAction(StepAction::Continue, 0);
    auto stopped = c.call("calc", std::vector<Value>{Value(3)});
    REQUIRE_FALSE(stopped.has_value());
    CHECK(stopped.error().code == ErrorCode::Interrupted);

    // 떼면 BRK 를 되돌린다 — 멈추지 않는다
    REQUIRE(c.attachDebugger(nullptr).has_value());
    rec.stops.clear();
    CHECK(c.call("calc", std::vector<Value>{Value(4)})->toInt64().value() == 10);
    CHECK(rec.stops.empty());
}

TEST_CASE("sandboxscript: interrupt from another thread and wall-clock limit") {
    Sbs s;
    Context& c = trustedSbs(s, "sbsint");
    REQUIRE(c.load(ScriptSource::text("scripts/math.ts", kMath)).has_value());
    std::thread killer([&c] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        c.interrupt();
    });
    auto r = c.call("burn");
    killer.join();
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::Interrupted);

    ContextConfig cfg = ContextConfig::trusted("sbswall", "sandboxscript");
    cfg.limits.instructions = 0;
    cfg.limits.wallTimeMs = 50;
    auto w = s.rt.createContext(std::move(cfg));
    REQUIRE(w.has_value());
    REQUIRE((*w)->load(ScriptSource::text("scripts/math.ts", kMath)).has_value());
    const auto t0 = std::chrono::steady_clock::now();
    auto t = (*w)->call("burn");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    REQUIRE_FALSE(t.has_value());
    CHECK(t.error().code == ErrorCode::ExecutionTimeout);
    CHECK(ms < 2000);
    // 다음 호출은 정상
    CHECK((*w)->call("fib", std::vector<Value>{Value(10)})->toInt64().value() == 55);
}

#if defined(SEMANTORYTA_SBS_SOURCE_DIR)
// Sandbox 의 같은 시험에서 옮겨 왔다 (컴파일러 소스가 여기 있으므로): 소스의 모든 "Sxxx" 리터럴이 고치는 법 표에 있고,
// 표의 모든 코드를 소스가 쓴다
TEST_CASE("sandboxscript: diagnostic help table matches compiler sources") {
    namespace fs = std::filesystem;
    std::set<std::string> used;
    const std::regex literal("\"(S[0-9]{3})\"");
    for (const char* sub : {"src/sbs", "include/semantoryta/sbs"}) {
        for (const auto& e : fs::recursive_directory_iterator(fs::path(SEMANTORYTA_SBS_SOURCE_DIR) / sub)) {
            const std::string ext = e.path().extension().string();
            if (!e.is_regular_file() || (ext != ".cpp" && ext != ".hpp") || e.path().filename() == "DiagnosticHelp.cpp") {
                continue;
            }
            std::ifstream in(e.path(), std::ios::binary);
            std::stringstream ss;
            ss << in.rdbuf();
            const std::string text = ss.str();
            for (std::sregex_iterator it(text.begin(), text.end(), literal), end; it != end; ++it) {
                used.insert((*it)[1].str());
            }
        }
    }
    REQUIRE(used.size() > 50);
    for (const std::string& c : used) {
        CAPTURE(c);
        CHECK(sbs::findDiagnosticHelp(c) != nullptr);
    }
    for (const sbs::DiagnosticHelp& h : sbs::diagnosticHelpTable()) {
        CAPTURE(h.code);
        CHECK(used.count(std::string(h.code)) == 1);
    }
}
#endif
