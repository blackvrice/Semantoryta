// Reflection 생성기 · 패키지 · 바이트코드 캐시 · 백엔드 플러그인 (C ABI v1)
#include <doctest/doctest.h>

#include <cstring>
#include <filesystem>
#include <fstream>

#include <axiontela/utility/Sha256.hpp>

#include <semantoryta/bytecode/BytecodeCache.hpp>
#include <semantoryta/package/PackageManifest.hpp>
#include <semantoryta/plugin/BackendPlugin.hpp>
#include <semantoryta/reflection/Generators.hpp>
#include <semantoryta/runtime/Runtime.hpp>
#include <semantoryta/serialization/ValueSerializer.hpp>

using namespace semantoryta;

namespace {

std::filesystem::path tempDir(std::string_view name) {
    auto p = std::filesystem::temp_directory_path() / std::format("semantoryta-test-{}", name);
    std::filesystem::remove_all(p);
    std::filesystem::create_directories(p);
    return p;
}

void writeFile(const std::filesystem::path& p, std::string_view text) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream o(p, std::ios::binary | std::ios::trunc);
    o << text;
}

} // namespace

TEST_CASE("generators: every format produces output that matches the registry") {
    Runtime rt;
    rt.registerModule("mathx")
        .doc("math helpers")
        .function("add", [](f64 a, f64 b) { return a + b; }, {.params = {"a", "b"}, .doc = "sum"})
        .function("old", []() { return 1; }, {.deprecated = true, .deprecationMessage = "use add"})
        .constant("PI", Value(3.14159));
    for (std::string_view fmt : reflection::generatorFormats()) {
        auto out = reflection::generate(fmt, rt.bindings());
        REQUIRE_MESSAGE(out.has_value(), fmt);
        CHECK_MESSAGE(out->find("add") != std::string::npos, fmt);
        // 같은 레지스트리로 다시 만들면 같다 (결정적)
        auto again = reflection::generate(fmt, rt.bindings());
        CHECK(*again == *out);
        CHECK_FALSE(reflection::checkGenerated(*out, *again).has_value());
    }
    auto ts = reflection::generate("typescript", rt.bindings());
    std::string edited = *ts;
    edited.replace(edited.find("add"), 3, "adx");
    auto mismatch = reflection::checkGenerated(*ts, edited);
    REQUIRE(mismatch.has_value());
    CHECK(mismatch->line > 0);
}

TEST_CASE("package: manifest validation and install hooks are refused") {
    auto m = package::PackageManifest::parse(R"({"name":"quest-pack","version":"1.2.0","backend":"lua",
        "entry":"main.lua","dependencies":{"ui-kit":"^0.3.0"},"permissions":["world.entity.read"]})");
    REQUIRE_MESSAGE(m.has_value(), m.error().describe());
    CHECK(m->dependencies.size() == 1);
    CHECK_FALSE(package::PackageManifest::parse(R"({"name":"x","version":"1.0.0","scripts":{"postinstall":"rm -rf /"}})").has_value());
    CHECK_FALSE(package::PackageManifest::parse(R"({"name":"Bad Name","version":"1.0.0"})").has_value());
    CHECK_FALSE(package::PackageManifest::parse(R"({"name":"x","version":"one"})").has_value());
    CHECK_FALSE(package::PackageManifest::parse(R"({"name":"x","version":"1.0.0","entry":"../escape.lua"})").has_value());
    CHECK(package::checkCompatibility(*m, "0.1.0").has_value());
    package::PackageManifest needsNew = *m;
    needsNew.sdk = ">=2.0.0";
    CHECK(package::checkCompatibility(needsNew, "0.1.0").error().code == ErrorCode::VersionMismatch);
    PermissionSet host;
    REQUIRE(host.allow("world.*").has_value());
    CHECK(package::grantedPermissions(*m, host).allows("world.entity.read"));
    CHECK_FALSE(package::grantedPermissions(*m, PermissionSet{}).allows("world.entity.read"));
}

TEST_CASE("package: integrity verification detects tampering and unlisted files") {
    const auto dir = tempDir("pkg");
    writeFile(dir / "main.lua", "return 1");
    writeFile(dir / "lib/util.lua", "return 2");
    package::PackageManifest m;
    m.name = "p";
    m.version = "1.0.0";
    REQUIRE(package::computeFileHashes(m, dir).has_value());
    CHECK(m.files.size() == 2);
    CHECK(package::verifyIntegrity(m, dir).has_value());
    writeFile(dir / "lib/util.lua", "return 3");
    CHECK(package::verifyIntegrity(m, dir).error().code == ErrorCode::IntegrityError);
    REQUIRE(package::computeFileHashes(m, dir).has_value());
    writeFile(dir / "extra.lua", "os.exit()");
    CHECK(package::verifyIntegrity(m, dir).error().code == ErrorCode::IntegrityError);
    CHECK(package::verifyIntegrity(m, dir, /*strict=*/false).has_value());
    std::filesystem::remove_all(dir);
}

TEST_CASE("package: dependency resolution, conflicts, cycles and lock file") {
    auto mk = [](std::string name, std::string ver, std::vector<package::Dependency> deps = {}) {
        package::PackageManifest m;
        m.name = std::move(name);
        m.version = std::move(ver);
        m.dependencies = std::move(deps);
        return m;
    };
    package::PackageIndex idx;
    idx.add(mk("ui", "0.3.1"));
    idx.add(mk("ui", "0.3.4"));
    idx.add(mk("ui", "0.4.0"));
    idx.add(mk("core", "1.0.0", {{"ui", "^0.3.0"}}));
    auto root = mk("game", "1.0.0", {{"core", "^1.0.0"}, {"ui", ">=0.3.2 <0.4.0"}});
    auto r = package::resolveDependencies(root, idx);
    REQUIRE_MESSAGE(r.has_value(), r.error().describe());
    REQUIRE(r->size() == 2);
    CHECK((*r)[1].name == "ui");
    CHECK((*r)[1].version == "0.3.4");
    package::LockFile lock{*r};
    auto parsed = package::LockFile::parse(lock.toJson());
    REQUIRE(parsed.has_value());
    CHECK(parsed->verify(idx).has_value());
    // 버전 충돌
    auto conflict = mk("game", "1.0.0", {{"core", "^1.0.0"}, {"ui", "^0.4.0"}});
    CHECK_FALSE(package::resolveDependencies(conflict, idx).has_value());
    // 순환
    package::PackageIndex cyc;
    cyc.add(mk("a", "1.0.0", {{"b", "^1.0.0"}}));
    cyc.add(mk("b", "1.0.0", {{"a", "^1.0.0"}}));
    auto c = package::resolveDependencies(mk("root", "1.0.0", {{"a", "^1.0.0"}}), cyc);
    REQUIRE_FALSE(c.has_value());
    CHECK(c.error().message.find("cycle") != std::string::npos);
}

TEST_CASE("bytecode cache: hit, version mismatch and corruption") {
    const auto dir = tempDir("bc");
    BytecodeKey key{"lua", "5.4.7", BytecodeCache::sourceHash("return 1"), false};
    {
        BytecodeCache cache(dir);
        REQUIRE(cache.put(key, std::string("\x1bLuaPAYLOAD", 11)).has_value());
    }
    BytecodeCache cache(dir);
    auto hit = cache.get(key);
    REQUIRE(hit.has_value());
    CHECK(hit->size() == 11);
    BytecodeKey other = key;
    other.backendVersion = "5.4.8";
    CHECK_FALSE(cache.get(other).has_value());
    // 저장된 파일을 망가뜨린다
    for (auto& e : std::filesystem::recursive_directory_iterator(dir)) {
        if (e.is_regular_file()) {
            std::fstream f(e.path(), std::ios::in | std::ios::out | std::ios::binary);
            f.seekp(-2, std::ios::end);
            f.put('\x00');
        }
    }
    BytecodeCache fresh(dir);
    auto broken = fresh.get(key);
    REQUIRE_FALSE(broken.has_value());
    CHECK(fresh.stats().rejected == 1);
    CHECK_FALSE(BytecodeCache::decode("not a blob").has_value());
    std::filesystem::remove_all(dir);
}

// --- 정적 플러그인 (C ABI v1) — "echo" 언어: 원문을 그대로 돌려주고, call 은 첫 인자를 돌려준다 -------------------
namespace {
struct EchoCtx {
    std::vector<std::string> scripts;
    const semantoryta_plugin_host* host;
};
void sinkText(semantoryta_plugin_sink* s, std::string_view t) {
    s->write(s->user, reinterpret_cast<const uint8_t*>(t.data()), t.size());
}
const semantoryta_plugin_backend_v1* echoTable() {
    static semantoryta_plugin_backend_v1 t = [] {
        semantoryta_plugin_backend_v1 b{};
        b.struct_size = sizeof(b);
        b.abi_version = SEMANTORYTA_PLUGIN_ABI_VERSION_1;
        b.name = "echo";
        b.language = "Echo";
        b.version = "1.0";
        b.extensions = ".echo";
        b.license = "test";
        b.capabilities = (u64{1} << static_cast<u32>(Capability::Interpreter)) |
                         (u64{1} << static_cast<u32>(Capability::ProcessIsolation)); // 주장해도 무시되어야 한다
        b.context_create = [](const semantoryta_plugin_host* host, const semantoryta_plugin_policy*,
                              semantoryta_plugin_sink*) -> void* { return new EchoCtx{{}, host}; };
        b.context_destroy = [](void* c) { delete static_cast<EchoCtx*>(c); };
        b.load = [](void* c, const char*, const uint8_t* code, size_t n, uint64_t* id, semantoryta_plugin_sink* e) -> int32_t {
            auto* ctx = static_cast<EchoCtx*>(c);
            if (n == 0) {
                sinkText(e, "empty script");
                return static_cast<int32_t>(ErrorCode::SyntaxError);
            }
            ctx->scripts.emplace_back(reinterpret_cast<const char*>(code), n);
            *id = ctx->scripts.size();
            return 0;
        };
        b.execute = [](void* c, uint64_t id, semantoryta_plugin_sink* out) -> int32_t {
            auto* ctx = static_cast<EchoCtx*>(c);
            auto bytes = encodeValue(Value(ctx->scripts.at(id - 1)));
            out->write(out->user, bytes->data(), bytes->size());
            return 0;
        };
        b.unload = [](void*, uint64_t) -> int32_t { return 0; };
        b.call = [](void* c, const char* fn, const uint8_t* args, size_t n, semantoryta_plugin_sink* out) -> int32_t {
            auto* ctx = static_cast<EchoCtx*>(c);
            if (std::strcmp(fn, "native") == 0) { // 호스트 네이티브 함수를 부른다
                return ctx->host->call_native(ctx->host->host_data, "mathx.add", args, n, out);
            }
            auto v = decodeValue(std::span<const u8>(args, n));
            auto bytes = encodeValue(v->at(0));
            out->write(out->user, bytes->data(), bytes->size());
            return 0;
        };
        b.has_function = [](void*, const char* fn) -> int32_t { return std::strcmp(fn, "first") == 0 || std::strcmp(fn, "native") == 0; };
        b.interrupt = [](void*) {};
        return b;
    }();
    return &t;
}
} // namespace

TEST_CASE("plugin: static C ABI backend registers, runs and calls host functions through permission checks") {
    Runtime rt;
    rt.registerModule("mathx").function("add", [](f64 a, f64 b) { return a + b; }, {.permission = "math.use"});
    auto b = wrapStaticPlugin(echoTable());
    REQUIRE(b.has_value());
    CHECK_FALSE((*b)->capabilities().has(Capability::ProcessIsolation));
    REQUIRE(rt.registerBackend(std::move(*b)).has_value());
    auto ctx = rt.createContext(ContextConfig::trusted("p", "echo"));
    REQUIRE(ctx.has_value());
    auto r = (*ctx)->run(ScriptSource::text("a.echo", "hello"));
    REQUIRE_MESSAGE(r.has_value(), r.error().describe());
    CHECK(*r->string() == "hello");
    auto first = (*ctx)->call("first", std::vector<Value>{Value(5), Value(6)});
    REQUIRE(first.has_value());
    CHECK(first->toInt64().value() == 5);
    auto native = (*ctx)->call("native", std::vector<Value>{Value(1.5), Value(2.0)});
    REQUIRE_MESSAGE(native.has_value(), native.error().describe());
    CHECK(native->toDouble().value() == doctest::Approx(3.5));
    auto empty = (*ctx)->run(ScriptSource::text("b.echo", ""));
    REQUIRE_FALSE(empty.has_value());
    CHECK(empty.error().code == ErrorCode::SyntaxError);
    // 잘못된 표
    semantoryta_plugin_backend_v1 bad = *echoTable();
    bad.abi_version = 99;
    CHECK(wrapStaticPlugin(&bad).error().code == ErrorCode::VersionMismatch);
    CHECK_FALSE(loadBackendPlugin("does-not-exist.dll").has_value());
}
