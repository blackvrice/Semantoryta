// Nova 백엔드 — Nova 컴파일러가 있을 때만 (SEMANTORYTA_NOVA · PATH). 없으면 건너뛰었다고 알린다 (성공으로 세지 않는다)
#include <doctest/doctest.h>

#include <semantoryta/backends/nova/NovaBackend.hpp>
#include <semantoryta/runtime/Runtime.hpp>

using namespace semantoryta;

TEST_CASE("nova: check diagnostics and trusted-only execution" * doctest::skip(backends::nova::findNovaExecutable().empty())) {
    Runtime rt;
    REQUIRE(rt.registerBackend(backends::nova::createBackend()).has_value());
    auto c = rt.createContext(ContextConfig::trusted("nova", "nova"));
    REQUIRE(c.has_value());
    auto bad = (*c)->load(ScriptSource::text("bad.nova", "func main() {\n    let x: int32 = \"a\"\n}\n"));
    REQUIRE_FALSE(bad.has_value());
    CHECK(bad.error().location.line == 2);
    CHECK(bad.error().location.file == "bad.nova"); // 임시 경로가 아니다
    CHECK(bad.error().message.find("N2") == 0);
    auto ok = (*c)->load(ScriptSource::text("ok.nova", "func main() {\n}\n"));
    REQUIRE_MESSAGE(ok.has_value(), ok.error().describe());
    // 함수 호출은 Nova 임베딩 API 가 없어 지원하지 않는다 (docs/NOVA_INTEGRATION.md N-1)
    CHECK((*c)->call("main").error().code == ErrorCode::Unsupported);
    // 제한형 컨텍스트는 한도를 강제할 수 없어 거부
    CHECK_FALSE(rt.createContext(ContextConfig::restricted("r", "nova")).has_value());
}

TEST_CASE("nova: backend reports missing compiler instead of pretending") {
    backends::nova::NovaBackendConfig cfg;
    cfg.executable = "definitely/not/here/nova.exe";
    Runtime rt;
    REQUIRE(rt.registerBackend(backends::nova::createBackend(cfg)).has_value());
    auto c = rt.createContext(ContextConfig::trusted("nova", "nova"));
    REQUIRE(c.has_value());
    auto r = (*c)->load(ScriptSource::text("a.nova", "func main() {}\n"));
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().code == ErrorCode::Unsupported);
}
