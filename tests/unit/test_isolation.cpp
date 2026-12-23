// 격리 Worker 프로세스: 실행 · 한도 · 시간 초과 강제 종료 · 호스트 호출 · 프로토콜
#include <doctest/doctest.h>

#include <chrono>

#include <semantoryta/isolation/Isolation.hpp>

using namespace semantoryta;
using namespace semantoryta::isolation;

namespace {
WorkerConfig config() {
    WorkerConfig c;
    c.executable = SEMANTORYTA_TEST_WORKER; // tests/CMakeLists.txt
    c.backend = "lua";
    return c;
}
} // namespace

TEST_CASE("isolation: platform report and requirement check") {
    const IsolationSupport s = isolationSupport();
#if defined(_WIN32)
    CHECK(s.processIsolation);
    CHECK(s.memoryLimit);
    CHECK(requireIsolation({}).has_value());
#endif
    IsolationRequirements strict;
    strict.networkRestriction = true; // 어느 플랫폼도 지금은 제공하지 않는다
    auto r = requireIsolation(strict);
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::IsolationUnavailable);
}

TEST_CASE("isolation: worker runs a script and returns values") {
    auto w = WorkerProcess::spawn(config());
    REQUIRE_MESSAGE(w.has_value(), w.error().describe());
    CHECK((*w)->ping()->string() != nullptr);
    auto r = (*w)->run("a.lua", "function sq(x) return x * x end return { answer = 42, list = {1, 2} }");
    REQUIRE_MESSAGE(r.has_value(), r.error().describe());
    CHECK(r->get("answer")->toInt64().value() == 42);
    auto sq = (*w)->call("sq", std::vector<Value>{Value(9)});
    REQUIRE(sq.has_value());
    CHECK(sq->toInt64().value() == 81);
    CHECK((*w)->stats().requests >= 3);
}

TEST_CASE("isolation: script limits still apply inside the worker") {
    WorkerConfig c = config();
    c.scriptLimits.wallTimeMs = 60000; // 명령 수 한도를 본다 — 느린 빌드 (ASan) 에서 시간 한도가 먼저 걸리지 않게
    auto w = WorkerProcess::spawn(c);
    REQUIRE(w.has_value());
    auto r = (*w)->run("loop.lua", "while true do end");
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::InstructionLimitExceeded);
    auto io = (*w)->run("io.lua", "return io == nil and os == nil");
    REQUIRE(io.has_value());
    CHECK(io->toBool().value());
    CHECK((*w)->alive()); // 오류 뒤에도 살아 있다
}

TEST_CASE("isolation: unresponsive worker is killed on request timeout") {
    WorkerConfig c = config();
    c.scriptLimits.instructions = 0; // 연료 없이 — Restricted 기본은 막지만, 여기서는 시간 초과 경로를 보려고 매우 크게
    c.scriptLimits.instructions = u64{1} << 50;
    c.scriptLimits.wallTimeMs = 600000;
    c.process.requestTimeoutMs = 300;
    auto w = WorkerProcess::spawn(c);
    REQUIRE_MESSAGE(w.has_value(), w.error().describe());
    const auto t0 = std::chrono::steady_clock::now();
    auto r = (*w)->run("hang.lua", "while true do end");
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::ExecutionTimeout);
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(10));
    CHECK_FALSE((*w)->alive());
    auto after = (*w)->ping();
    REQUIRE_FALSE(after.has_value());
    CHECK(after.error().code == ErrorCode::WorkerCrashed);
}

TEST_CASE("isolation: host calls are limited to the declared functions and checked by the host") {
    WorkerConfig c = config();
    c.hostFunctions = {"game.spawn"};
    int spawned = 0;
    auto w = WorkerProcess::spawn(c, [&](std::string_view name, std::span<const Value> args) -> Result<Value> {
        if (name != "game.spawn") {
            return makeError(ErrorCode::PermissionDenied, "not allowed");
        }
        ++spawned;
        return Value(static_cast<i64>(args.size()));
    });
    REQUIRE_MESSAGE(w.has_value(), w.error().describe());
    auto r = (*w)->run("h.lua", "return require('game').spawn(1, 2, 3)");
    REQUIRE_MESSAGE(r.has_value(), r.error().describe());
    CHECK(r->toInt64().value() == 3);
    CHECK(spawned == 1);
    auto other = (*w)->run("h2.lua", "return require('system')");
    REQUIRE_FALSE(other.has_value());
}

TEST_CASE("isolation: process memory limit terminates a worker that exceeds it") {
    WorkerConfig c = config();
    c.scriptLimits.memoryBytes = u64{1} << 30; // 스크립트 한도는 넉넉히 — 프로세스 한도가 먼저 걸리게
    c.scriptLimits.instructions = u64{1} << 40;
    c.scriptLimits.wallTimeMs = 60000;
#if defined(__SANITIZE_ADDRESS__)
    c.process.memoryBytes = u64{512} << 20; // ASan 런타임 자체가 64 MiB 안에서 뜨지 못할 수 있다
#else
    c.process.memoryBytes = u64{64} << 20;
#endif
    c.process.requestTimeoutMs = 60000;
    c.process.startupTimeoutMs = 60000; // ASan worker 는 작은 메모리 한도 아래에서 느리게 뜬다
    auto w = WorkerProcess::spawn(c);
    REQUIRE_MESSAGE(w.has_value(), w.error().describe());
    auto r = (*w)->run("big.lua", "local t = {} for i = 1, 1e8 do t[i] = string.rep('y', 4000) .. i end return #t");
    REQUIRE_FALSE(r.has_value());
    INFO(r.error().describe());
    // 스크립트가 메모리 오류를 받거나 (할당 실패 → LUA_ERRMEM) 프로세스가 죽는다 — 어느 쪽이든 호스트는 산다
    CHECK((r.error().code == ErrorCode::MemoryLimitExceeded || r.error().code == ErrorCode::WorkerCrashed));
}

TEST_CASE("isolation: frame codec rejects oversized and malformed frames") {
    std::vector<u8> bad = {0xFF, 0xFF, 0xFF, 0x7F};
    usize pos = 0;
    auto r = readFrame([&](u8* d, usize n) {
        if (pos + n > bad.size()) {
            return false;
        }
        std::copy_n(bad.begin() + static_cast<std::ptrdiff_t>(pos), n, d);
        pos += n;
        return true;
    });
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::IntegrityError);
    auto f = encodeFrame(Value::map({{Value("op"), Value("ping")}}));
    REQUIRE(f.has_value());
    pos = 0;
    auto ok = readFrame([&](u8* d, usize n) {
        if (pos + n > f->size()) {
            return false;
        }
        std::copy_n(f->begin() + static_cast<std::ptrdiff_t>(pos), n, d);
        pos += n;
        return true;
    });
    REQUIRE(ok.has_value());
    CHECK(*ok->get("op")->string() == "ping");
}
