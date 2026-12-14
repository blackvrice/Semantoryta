// semantoryta CLI — 스크립트 실행 · 검증 · 백엔드 조회 · 바인딩/문서 생성 (docs/CLI.md).
//
//   semantoryta run <file> [--trusted] [--allow <perm>]... [--isolated] [--call <fn> [--arg <json>]...]
//                          [--backend <name>] [--deterministic --seed <n>]
//   semantoryta compile <file>         컴파일만 (백엔드가 원문을 받아들이는지)
//   semantoryta validate <file>        compile + 진단을 JSON 으로
//   semantoryta backends               등록된 백엔드
//   semantoryta capabilities <backend> capability 목록
//   semantoryta inspect <file>         백엔드 · 크기 · SHA-256 · 컴파일 결과
//   semantoryta profile <file>         프로파일러를 켜고 실행한 뒤 보고서 (--trace out.json)
//   semantoryta generate-bindings [--format <fmt>] [--out <file>]   (fmt: generatorFormats)
//   semantoryta generate-docs [--out <file>]                         (Markdown)
//   semantoryta isolation              이 플랫폼의 격리 지원 수준
//   semantoryta version
//
// 기본 신뢰 수준은 Restricted (권한 없음 · 기본 한도). Nova 컴파일 · 실행은 Nova 자체 CLI 의 몫이며, 여기서는 Nova
// 백엔드가 제공하는 만큼만 (docs/NOVA_INTEGRATION.md).

#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include <axiontela/utility/Sha256.hpp>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/core/BuildInfo.hpp>
#include <semantoryta/isolation/Isolation.hpp>
#include <semantoryta/reflection/Generators.hpp>
#include <semantoryta/runtime/Runtime.hpp>
#include <semantoryta/serialization/Json.hpp>

using namespace semantoryta;

namespace {

struct Args {
    std::string command;
    std::vector<std::string> positional;
    std::vector<std::string> allow;
    bool trusted = false;
    bool isolated = false;
    bool deterministic = false;
    u64 seed = 0;
    std::string call;
    std::vector<Value> callArgs; // --arg <json>
    std::string format = "typescript";
    std::string out;
    std::string trace;
    std::string backend;
};

int usage() {
    std::cerr << "usage: semantoryta <run|compile|validate|backends|capabilities|inspect|profile|generate-bindings|"
                 "generate-docs|isolation|version> [options]\n"
                 "see docs/CLI.md\n";
    return 2;
}

bool parse(int argc, char** argv, Args& a) {
    if (argc < 2) {
        return false;
    }
    a.command = argv[1];
    for (int i = 2; i < argc; ++i) {
        const std::string s = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) {
                throw std::runtime_error("missing value after " + s);
            }
            return argv[++i];
        };
        if (s == "--trusted") {
            a.trusted = true;
        } else if (s == "--isolated") {
            a.isolated = true;
        } else if (s == "--allow") {
            a.allow.push_back(next());
        } else if (s == "--call") {
            a.call = next();
        } else if (s == "--arg") {
            const std::string text = next();
            auto v = parseJson(text);
            if (!v) {
                throw std::runtime_error("--arg is not JSON: " + text);
            }
            a.callArgs.push_back(std::move(*v));
        } else if (s == "--deterministic") {
            a.deterministic = true;
        } else if (s == "--seed") {
            a.seed = std::stoull(next());
        } else if (s == "--format") {
            a.format = next();
        } else if (s == "--out") {
            a.out = next();
        } else if (s == "--trace") {
            a.trace = next();
        } else if (s == "--backend") {
            a.backend = next();
        } else if (s.starts_with("--")) {
            throw std::runtime_error("unknown option " + s);
        } else {
            a.positional.push_back(s);
        }
    }
    return true;
}

std::optional<std::string> readFile(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        return std::nullopt;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return std::move(ss).str();
}

int writeOut(const Args& a, std::string_view text) {
    if (a.out.empty()) {
        std::cout << text;
        return 0;
    }
    std::ofstream o(a.out, std::ios::binary | std::ios::trunc);
    o << text;
    if (!o) {
        std::cerr << "error: cannot write " << a.out << "\n";
        return 1;
    }
    std::cerr << "wrote " << a.out << "\n";
    return 0;
}

int printError(const Error& e) {
    std::cerr << "error: " << e.describe() << "\n";
    for (const StackFrame& f : e.stack) {
        std::cerr << "    at " << f.function << " (" << f.location.file << ":" << f.location.line << ")\n";
    }
    return 1;
}

IScriptBackend* pickBackend(Runtime& rt, const Args& a, const std::filesystem::path& file) {
    IScriptBackend* b = a.backend.empty() ? rt.backendForFile(file.filename().string()) : rt.backend(a.backend);
    if (b == nullptr) {
        std::cerr << "error: no backend for '" << file.filename().string() << "' (see `semantoryta backends`)\n";
    }
    return b;
}

ContextConfig makeConfig(const Args& a, const IScriptBackend& b, const std::filesystem::path& file) {
    ContextConfig cfg = a.trusted ? ContextConfig::trusted("cli", b.info().name) : ContextConfig::restricted("cli", b.info().name);
    for (const auto& p : a.allow) {
        if (auto r = cfg.permissions.allow(p); !r) {
            std::cerr << "warning: " << r.error().message << "\n";
        }
    }
    cfg.deterministic = a.deterministic;
    cfg.seed = a.seed;
    std::error_code ec;
    const auto dir = std::filesystem::absolute(file, ec).parent_path();
    cfg.modules.roots.push_back(ModuleRoot{"", dir});
    return cfg;
}

int cmdRun(const Args& a, bool profile) {
    if (a.positional.empty()) {
        return usage();
    }
    const std::filesystem::path file = a.positional[0];
    if (a.isolated) {
        auto code = readFile(file);
        if (!code) {
            std::cerr << "error: cannot read " << file.string() << "\n";
            return 1;
        }
        isolation::WorkerConfig wc;
        wc.executable = isolation::defaultWorkerExecutable();
        wc.backend = a.backend.empty() ? "lua" : a.backend;
        for (const auto& p : a.allow) {
            (void)wc.permissions.allow(p);
        }
        auto w = isolation::WorkerProcess::spawn(wc, {}, [](std::string_view t) { std::cout << t << "\n"; });
        if (!w) {
            return printError(w.error());
        }
        auto r = (*w)->run(file.filename().string(), *code);
        if (!r) {
            return printError(r.error());
        }
        if (!a.call.empty()) {
            r = (*w)->call(a.call, a.callArgs);
            if (!r) {
                return printError(r.error());
            }
        }
        if (!r->isNull()) {
            std::cout << r->toDisplayString() << "\n";
        }
        return 0;
    }
    RuntimeConfig rc;
    rc.profiling = profile;
    rc.printToLog = false;
    rc.printHandler = [](const Context&, std::string_view t) { std::cout << t << "\n"; };
    Runtime rt(rc);
    registerBuiltinBackends(rt);
    IScriptBackend* b = pickBackend(rt, a, file);
    if (b == nullptr) {
        return 1;
    }
    auto ctx = rt.createContext(makeConfig(a, *b, file));
    if (!ctx) {
        return printError(ctx.error());
    }
    auto id = (*ctx)->loadFile(file);
    if (!id) {
        return printError(id.error());
    }
    auto r = (*ctx)->execute(*id);
    if (r && !a.call.empty()) {
        r = (*ctx)->call(a.call, a.callArgs);
    }
    if (!r) {
        return printError(r.error());
    }
    if (!r->isNull()) {
        std::cout << r->toDisplayString() << "\n";
    }
    if (profile) {
        std::cout << rt.profilerRef().toText(30);
        if (!a.trace.empty()) {
            std::ofstream o(a.trace, std::ios::binary | std::ios::trunc);
            o << rt.profilerRef().toChromeTrace();
            std::cerr << "wrote " << a.trace << " (chrome://tracing)\n";
        }
    }
    return 0;
}

int cmdCompile(const Args& a, bool json) {
    if (a.positional.empty()) {
        return usage();
    }
    const std::filesystem::path file = a.positional[0];
    Runtime rt;
    registerBuiltinBackends(rt);
    IScriptBackend* b = pickBackend(rt, a, file);
    if (b == nullptr) {
        return 1;
    }
    auto ctx = rt.createContext(makeConfig(a, *b, file));
    if (!ctx) {
        return printError(ctx.error());
    }
    auto id = (*ctx)->loadFile(file);
    if (json) {
        Value::Array diags;
        if (!id) {
            const Error& e = id.error();
            diags.push_back(Value::map({{Value("code"), Value(std::string(errorCodeName(e.code)))},
                                        {Value("message"), Value(e.message)},
                                        {Value("file"), Value(e.location.file)},
                                        {Value("line"), Value(e.location.line)},
                                        {Value("column"), Value(e.location.column)},
                                        {Value("severity"), Value("error")}}));
        }
        const Value doc = Value::map({{Value("file"), Value(file.filename().string())},
                                      {Value("backend"), Value(b->info().name)},
                                      {Value("ok"), Value(id.has_value())},
                                      {Value("diagnostics"), Value::array(std::move(diags))}});
        std::cout << toJson(doc, JsonWriteOptions{.pretty = true}).value_or("{}") << "\n";
        return id ? 0 : 1;
    }
    if (!id) {
        return printError(id.error());
    }
    std::cout << "ok: " << file.filename().string() << " (" << b->info().name << ")\n";
    return 0;
}

int cmdBackends() {
    Runtime rt;
    registerBuiltinBackends(rt);
    for (IScriptBackend* b : rt.backends()) {
        const BackendInfo& i = b->info();
        std::string ext;
        for (const auto& e : i.extensions) {
            ext += (ext.empty() ? "" : " ") + e;
        }
        std::cout << i.name << "\t" << i.language << " " << i.version << "\t[" << ext << "]\t" << i.license << "\n";
    }
    return 0;
}

int cmdCapabilities(const Args& a) {
    if (a.positional.empty()) {
        return usage();
    }
    Runtime rt;
    registerBuiltinBackends(rt);
    IScriptBackend* b = rt.backend(a.positional[0]);
    if (b == nullptr) {
        std::cerr << "error: backend '" << a.positional[0] << "' is not available in this build\n";
        return 1;
    }
    const BackendCapabilities caps = b->capabilities();
    for (u32 i = 0; i < kCapabilityCount; ++i) {
        const auto c = static_cast<Capability>(i);
        std::cout << (caps.has(c) ? "  yes  " : "  no   ") << capabilityName(c) << "\n";
    }
    return 0;
}

int cmdInspect(const Args& a) {
    if (a.positional.empty()) {
        return usage();
    }
    const std::filesystem::path file = a.positional[0];
    auto code = readFile(file);
    if (!code) {
        std::cerr << "error: cannot read " << file.string() << "\n";
        return 1;
    }
    Runtime rt;
    registerBuiltinBackends(rt);
    IScriptBackend* b = pickBackend(rt, a, file);
    std::cout << "file:     " << file.filename().string() << "\n"
              << "bytes:    " << code->size() << "\n"
              << "sha256:   " << axiontela::toHex(axiontela::sha256(*code)) << "\n"
              << "backend:  " << (b != nullptr ? b->info().name + " (" + b->info().language + ")" : "none") << "\n";
    if (b == nullptr) {
        return 1;
    }
    auto ctx = rt.createContext(makeConfig(a, *b, file));
    if (!ctx) {
        return printError(ctx.error());
    }
    auto id = (*ctx)->loadFile(file);
    std::cout << "compile:  " << (id ? "ok" : id.error().describe()) << "\n";
    return id ? 0 : 1;
}

int cmdGenerate(const Args& a, bool docs) {
    Runtime rt;
    registerBuiltinBackends(rt);
    reflection::GeneratorOptions o;
    auto r = reflection::generate(docs ? "markdown" : a.format, rt.bindings(), o);
    if (!r) {
        std::cerr << "formats:";
        for (auto f : reflection::generatorFormats()) {
            std::cerr << " " << f;
        }
        std::cerr << "\n";
        return printError(r.error());
    }
    return writeOut(a, *r);
}

int cmdIsolation() {
    const auto s = isolation::isolationSupport();
    auto yn = [](bool b) { return b ? "yes" : "no"; };
    std::cout << "platform:                  " << s.platform << "\n"
              << "process isolation:         " << yn(s.processIsolation) << "\n"
              << "memory limit:              " << yn(s.memoryLimit) << "\n"
              << "cpu time limit:            " << yn(s.cpuTimeLimit) << "\n"
              << "no child processes:        " << yn(s.noChildProcesses) << "\n"
              << "file system write limit:   " << yn(s.filesystemWriteRestriction) << "\n"
              << "file system read limit:    " << yn(s.filesystemReadRestriction) << "\n"
              << "network restriction:       " << yn(s.networkRestriction) << "\n"
              << "privilege drop:            " << yn(s.privilegeDrop) << "\n"
              << "notes: " << s.notes << "\n";
    return 0;
}

int cmdVersion() {
    const BuildInfo& b = buildInfo();
    std::cout << "semantoryta " << b.version << " (" << b.platform << "-" << b.architecture << ", " << b.compiler
              << ", commit " << b.gitCommit << ")\nC ABI " << b.abiVersion << ", plugin ABI " << b.pluginAbiVersion
              << "\nbackends:";
    for (const auto& n : builtinBackendNames()) {
        std::cout << " " << n;
    }
    std::cout << "\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    Args a;
    try {
        if (!parse(argc, argv, a)) {
            return usage();
        }
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 2;
    }
    const std::string& c = a.command;
    if (c == "run") {
        return cmdRun(a, false);
    }
    if (c == "profile") {
        return cmdRun(a, true);
    }
    if (c == "compile") {
        return cmdCompile(a, false);
    }
    if (c == "validate") {
        return cmdCompile(a, true);
    }
    if (c == "backends") {
        return cmdBackends();
    }
    if (c == "capabilities") {
        return cmdCapabilities(a);
    }
    if (c == "inspect") {
        return cmdInspect(a);
    }
    if (c == "generate-bindings") {
        return cmdGenerate(a, false);
    }
    if (c == "generate-docs") {
        return cmdGenerate(a, true);
    }
    if (c == "isolation") {
        return cmdIsolation();
    }
    if (c == "version" || c == "--version") {
        return cmdVersion();
    }
    return usage();
}
