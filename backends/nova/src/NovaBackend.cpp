#include <semantoryta/backends/nova/NovaBackend.hpp>

#include <atomic>
#include <cstdlib>
#include <format>
#include <fstream>
#include <map>
#include <random>
#include <sstream>

#include <semantoryta/serialization/Json.hpp>

#include "ChildProcess.hpp"

namespace semantoryta::backends::nova {

namespace {

constexpr std::string_view kName = "nova";

Error err(ErrorCode code, std::string message, SourceLocation loc = {}) {
    return Error{code, std::move(message), std::move(loc), {}, std::string(kName)};
}

std::string sanitizeFileName(std::string_view virtualName) {
    std::string base(virtualName.substr(virtualName.find_last_of("/\\") == std::string_view::npos
                                            ? 0
                                            : virtualName.find_last_of("/\\") + 1));
    std::string out;
    for (char c : base) {
        out += (std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '-' || c == '.') ? c : '_';
    }
    if (out.empty() || out == "." || out == "..") {
        out = "script";
    }
    if (!out.ends_with(".nova")) {
        out += ".nova";
    }
    return out;
}

// "nova check --diagnostic-format json" 은 진단 하나에 JSON 한 줄
std::optional<Error> firstDiagnostic(const std::string& text, std::string_view virtualName) {
    std::istringstream in(text);
    std::string line;
    usize count = 0;
    std::optional<Error> first;
    while (std::getline(in, line)) {
        if (line.empty() || line.front() != '{') {
            continue;
        }
        auto v = parseJson(line);
        if (!v) {
            continue;
        }
        const Value* sev = v->get("severity");
        if (sev == nullptr || sev->string() == nullptr || *sev->string() != "error") {
            continue;
        }
        ++count;
        if (first) {
            continue;
        }
        const std::string code = v->get("code") != nullptr && v->get("code")->string() != nullptr ? *v->get("code")->string() : "";
        const std::string msg = v->get("message") != nullptr && v->get("message")->string() != nullptr
                                    ? *v->get("message")->string()
                                    : "error";
        SourceLocation loc;
        loc.file = std::string(virtualName); // 호스트 임시 경로를 내보내지 않는다
        if (const Value* p = v->get("primary"); p != nullptr) {
            if (const Value* sp = p->get("span"); sp != nullptr) {
                auto num = [&](const char* k) {
                    const Value* x = sp->get(k);
                    return x != nullptr ? static_cast<u32>(x->toUInt64().value_or(0)) : 0u;
                };
                loc.line = num("line");
                loc.column = num("column");
                loc.endLine = num("end_line");
                loc.endColumn = num("end_column");
            }
        }
        // N1xxx = 낱말 · 문법, 그 밖 = 의미 · 타입 (Nova 진단 코드 표)
        const ErrorCode ec = code.starts_with("N1") || code.starts_with("N0") ? ErrorCode::SyntaxError : ErrorCode::CompileError;
        first = err(ec, std::format("{}: {}", code, msg), std::move(loc));
    }
    if (first && count > 1) {
        first->message += std::format(" [+{} more]", count - 1);
    }
    return first;
}

class NovaContext final : public IBackendContext {
public:
    NovaContext(IHostBridge& host, std::filesystem::path nova, NovaBackendConfig cfg)
        : m_host(host), m_nova(std::move(nova)), m_cfg(std::move(cfg)) {}
    ~NovaContext() override {
        if (!m_dir.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(m_dir, ec);
        }
    }

    Result<ScriptId> load(const ScriptSource& source) override {
        if (source.kind == SourceKind::Bytecode) {
            return unsupported(kName, "bytecode (Nova has no bytecode format)");
        }
        if (m_nova.empty()) {
            return std::unexpected(err(ErrorCode::Unsupported,
                                       "Nova compiler not found — set SEMANTORYTA_NOVA or put nova on PATH"));
        }
        if (auto r = ensureDir(); !r) {
            return std::unexpected(r.error());
        }
        const ScriptId id = m_next++;
        const auto dir = m_dir / std::to_string(id);
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        const auto file = dir / sanitizeFileName(source.name);
        {
            std::ofstream o(file, std::ios::binary | std::ios::trunc);
            o.write(source.code.data(), static_cast<std::streamsize>(source.code.size()));
            if (!o) {
                return std::unexpected(err(ErrorCode::IoError, "cannot write Nova source to the work directory"));
            }
        }
        auto r = runProcess(m_nova, {"check", file.filename().string(), "--diagnostic-format", "json"}, dir,
                            m_cfg.checkTimeoutMs, &m_cancel);
        ++m_stats.calls;
        if (!r) {
            return std::unexpected(r.error());
        }
        if (r->timedOut) {
            return std::unexpected(err(ErrorCode::ExecutionTimeout, "nova check timed out"));
        }
        if (r->exitCode != 0) {
            ++m_stats.errors;
            if (auto e = firstDiagnostic(r->out + "\n" + r->err, source.name)) {
                std::filesystem::remove_all(dir, ec);
                return std::unexpected(std::move(*e));
            }
            std::filesystem::remove_all(dir, ec);
            return std::unexpected(err(ErrorCode::CompileError, "nova check failed: " + r->err.substr(0, 2000)));
        }
        m_scripts.emplace(id, Entry{source.name, file});
        return id;
    }

    Result<Value> execute(ScriptId script) override {
        auto it = m_scripts.find(script);
        if (it == m_scripts.end()) {
            return std::unexpected(err(ErrorCode::InvalidHandle, "unknown script"));
        }
        if (m_host.policy().trust != TrustLevel::Trusted) {
            return std::unexpected(err(ErrorCode::PermissionDenied, "Nova programs run as native code — trusted contexts only"));
        }
        const u64 timeout = m_host.policy().limits.wallTimeMs != 0 ? m_host.policy().limits.wallTimeMs : m_cfg.runTimeoutMs;
        m_cancel = false;
        auto r = runProcess(m_nova, {"run", it->second.file.filename().string(), "--diagnostic-format", "json"},
                            it->second.file.parent_path(), timeout, &m_cancel);
        ++m_stats.calls;
        if (!r) {
            return std::unexpected(r.error());
        }
        if (r->cancelled) {
            ++m_stats.interrupts;
            return std::unexpected(err(ErrorCode::Interrupted, "Nova program interrupted"));
        }
        if (r->timedOut) {
            ++m_stats.limitViolations;
            return std::unexpected(err(ErrorCode::ExecutionTimeout, std::format("Nova program exceeded {} ms", timeout)));
        }
        if (r->err.find("tool not found") != std::string::npos) {
            return std::unexpected(err(ErrorCode::Unsupported,
                                       "nova run needs the LLVM toolchain (clang) — set NOVA_CLANG or install LLVM 21: " +
                                           r->err.substr(0, 500)));
        }
        if (auto e = firstDiagnostic(r->err, it->second.name); e && r->exitCode != 0 && r->out.empty()) {
            return std::unexpected(std::move(*e));
        }
        std::istringstream lines(r->out);
        std::string line;
        while (std::getline(lines, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            m_host.print(line);
        }
        return Value(static_cast<i32>(r->exitCode));
    }

    Result<> unload(ScriptId script) override {
        auto it = m_scripts.find(script);
        if (it == m_scripts.end()) {
            return std::unexpected(err(ErrorCode::InvalidHandle, "unknown script"));
        }
        std::error_code ec;
        std::filesystem::remove_all(it->second.file.parent_path(), ec);
        m_scripts.erase(it);
        return {};
    }

    // 임베딩 API 가 없다 — docs/NOVA_INTEGRATION.md N-1 · N-2
    Result<FunctionRef> findFunction(std::string_view) override {
        return unsupported(kName, "function lookup (Nova has no embedding API yet — requirement N-1)");
    }
    Result<Value> invoke(const FunctionRef&, std::span<const Value>) override {
        return unsupported(kName, "function invocation (requirement N-1)");
    }
    void releaseFunction(const FunctionRef&) override {}
    Result<Value> getGlobal(std::string_view) override { return unsupported(kName, "globals (requirement N-1)"); }
    Result<> setGlobal(std::string_view, const Value&) override { return unsupported(kName, "globals (requirement N-1)"); }
    void interrupt() noexcept override { m_cancel = true; }
    [[nodiscard]] MemoryStats memoryStats() const override { return {}; }
    [[nodiscard]] ExecutionStats executionStats() const override { return m_stats; }

private:
    struct Entry {
        std::string name;
        std::filesystem::path file;
    };

    Result<> ensureDir() {
        if (!m_dir.empty()) {
            return {};
        }
        std::error_code ec;
        std::random_device rd;
        const auto base = std::filesystem::temp_directory_path(ec);
        if (ec) {
            return std::unexpected(err(ErrorCode::IoError, "no temporary directory"));
        }
        m_dir = base / std::format("semantoryta-nova-{:08x}{:08x}", rd(), rd());
        std::filesystem::create_directories(m_dir, ec);
        if (ec) {
            m_dir.clear();
            return std::unexpected(err(ErrorCode::IoError, "cannot create the Nova work directory"));
        }
        return {};
    }

    IHostBridge& m_host;
    std::filesystem::path m_nova;
    NovaBackendConfig m_cfg;
    std::filesystem::path m_dir;
    std::map<ScriptId, Entry> m_scripts;
    ScriptId m_next = 1;
    std::atomic<bool> m_cancel{false};
    ExecutionStats m_stats;
};

class NovaBackend final : public IScriptBackend {
public:
    explicit NovaBackend(NovaBackendConfig cfg) : m_cfg(std::move(cfg)), m_nova(findNovaExecutable(m_cfg)) {
        m_info.name = std::string(kName);
        m_info.language = "Nova";
        m_info.version = m_nova.empty() ? "compiler not found" : "CLI";
        m_info.extensions = {".nova"};
        m_info.license = "Nova project (blackvrice/nova)";
        m_info.description = "Nova compiler CLI integration (check → diagnostics, run → native process; trusted only)";
        // Aot: nova 가 LLVM 으로 네이티브 코드를 만든다 (nova run · build). 함수 호출 · 한도 · 인스턴스는 없다
        for (Capability c : {Capability::SourceCompile, Capability::Aot, Capability::ExecutionInterrupt}) {
            m_caps.set(c, true);
        }
    }
    [[nodiscard]] const BackendInfo& info() const noexcept override { return m_info; }
    [[nodiscard]] BackendCapabilities capabilities() const noexcept override { return m_caps; }
    Result<std::unique_ptr<IBackendContext>> createContext(IHostBridge& host) override {
        return std::unique_ptr<IBackendContext>(std::make_unique<NovaContext>(host, m_nova, m_cfg));
    }

private:
    NovaBackendConfig m_cfg;
    std::filesystem::path m_nova;
    BackendInfo m_info;
    BackendCapabilities m_caps;
};

} // namespace

std::filesystem::path findNovaExecutable(const NovaBackendConfig& config) {
    std::error_code ec;
    if (!config.executable.empty()) {
        return std::filesystem::is_regular_file(config.executable, ec) ? config.executable : std::filesystem::path{};
    }
#if defined(_WIN32)
    const char* exeName = "nova.exe";
    const char sep = ';';
    char* env = nullptr;
    size_t len = 0;
    std::string fromEnv;
    if (_dupenv_s(&env, &len, "SEMANTORYTA_NOVA") == 0 && env != nullptr) {
        fromEnv = env;
        std::free(env);
    }
    std::string pathVar;
    if (_dupenv_s(&env, &len, "PATH") == 0 && env != nullptr) {
        pathVar = env;
        std::free(env);
    }
#else
    const char* exeName = "nova";
    const char sep = ':';
    const char* e1 = std::getenv("SEMANTORYTA_NOVA");
    const std::string fromEnv = e1 != nullptr ? e1 : "";
    const char* e2 = std::getenv("PATH");
    const std::string pathVar = e2 != nullptr ? e2 : "";
#endif
    if (!fromEnv.empty()) {
        const std::filesystem::path p(fromEnv);
        return std::filesystem::is_regular_file(p, ec) ? p : std::filesystem::path{};
    }
    usize start = 0;
    while (start <= pathVar.size()) {
        const usize end = pathVar.find(sep, start);
        const std::string dir = pathVar.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!dir.empty()) {
            const auto p = std::filesystem::path(dir) / exeName;
            if (std::filesystem::is_regular_file(p, ec)) {
                return p;
            }
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return {};
}

std::unique_ptr<IScriptBackend> createBackend(NovaBackendConfig config) {
    return std::make_unique<NovaBackend>(std::move(config));
}

} // namespace semantoryta::backends::nova
