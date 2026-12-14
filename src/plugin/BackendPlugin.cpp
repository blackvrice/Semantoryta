#include <semantoryta/plugin/BackendPlugin.hpp>

#include <format>
#include <unordered_map>

#include <axiontela/plugin/DynamicLibrary.hpp>

#include <semantoryta/binding/Binding.hpp>
#include <semantoryta/serialization/ValueSerializer.hpp>

namespace semantoryta {

namespace {

struct Buffer {
    std::vector<u8> bytes;
    semantoryta_plugin_sink sink() {
        return semantoryta_plugin_sink{this, [](void* user, const uint8_t* data, size_t size) {
                                           auto* b = static_cast<Buffer*>(user);
                                           if (data != nullptr && size != 0) {
                                               b->bytes.insert(b->bytes.end(), data, data + size);
                                           }
                                       }};
    }
    [[nodiscard]] std::string text() const { return std::string(bytes.begin(), bytes.end()); }
};

ValueCodecOptions pluginCodec() {
    ValueCodecOptions o;
    o.allowHandles = true;
    o.allowReferences = false; // 플러그인 경계는 참조 (Object · Function) 를 넘기지 않는다
    return o;
}

Error pluginError(std::string_view backend, i32 status, const Buffer& message) {
    const auto code = static_cast<ErrorCode>(status > 0 && status <= 0xFFFF ? status : static_cast<i32>(ErrorCode::BackendError));
    return Error{code, message.bytes.empty() ? std::format("plugin error {}", status) : message.text(), {}, {},
                 std::string(backend)};
}

class PluginBackend;

class PluginContext final : public IBackendContext {
public:
    PluginContext(const semantoryta_plugin_backend_v1& t, IHostBridge& host, std::shared_ptr<void> keepAlive)
        : m_t(t), m_hostBridge(host), m_keepAlive(std::move(keepAlive)) {
        m_host.struct_size = sizeof(semantoryta_plugin_host);
        m_host.abi_version = SEMANTORYTA_PLUGIN_ABI_VERSION_1;
        m_host.host_data = this;
        m_host.call_native = &PluginContext::callNative;
        m_host.print = [](void* hd, const char* text, size_t size) {
            static_cast<PluginContext*>(hd)->m_hostBridge.print(std::string_view(text, size));
        };
    }
    ~PluginContext() override {
        if (m_ctx != nullptr) {
            m_t.context_destroy(m_ctx);
        }
    }

    Result<> open() {
        const ContextPolicy& p = m_hostBridge.policy();
        semantoryta_plugin_policy pol{};
        pol.struct_size = sizeof(pol);
        pol.trust = static_cast<u32>(p.trust);
        pol.context_id = p.id;
        pol.instruction_limit = p.limits.instructions;
        pol.memory_limit = p.limits.memoryBytes;
        pol.wall_time_ms = p.limits.wallTimeMs;
        pol.stack_depth = p.limits.stackDepth;
        pol.deterministic = p.deterministic ? 1u : 0u;
        pol.seed = p.seed;
        pol.name = p.name.c_str();
        Buffer err;
        auto sink = err.sink();
        m_ctx = m_t.context_create(&m_host, &pol, &sink);
        if (m_ctx == nullptr) {
            return makeError(ErrorCode::BackendError,
                             std::format("plugin '{}' failed to create a context: {}", m_t.name, err.text()));
        }
        return {};
    }

    Result<ScriptId> load(const ScriptSource& source) override {
        if (source.kind == SourceKind::Bytecode) {
            return unsupported(m_t.name, "bytecode");
        }
        Buffer err;
        auto sink = err.sink();
        uint64_t id = 0;
        const i32 st = m_t.load(m_ctx, source.name.c_str(), reinterpret_cast<const uint8_t*>(source.code.data()),
                                source.code.size(), &id, &sink);
        if (st != 0) {
            return std::unexpected(pluginError(m_t.name, st, err));
        }
        return static_cast<ScriptId>(id);
    }
    Result<Value> execute(ScriptId script) override {
        Buffer out;
        auto sink = out.sink();
        const i32 st = m_t.execute(m_ctx, script, &sink);
        return decodeResult(st, out);
    }
    Result<> unload(ScriptId script) override {
        const i32 st = m_t.unload(m_ctx, script);
        if (st != 0) {
            return std::unexpected(pluginError(m_t.name, st, Buffer{}));
        }
        return {};
    }
    Result<FunctionRef> findFunction(std::string_view path) override {
        const std::string name(path);
        if (m_t.has_function == nullptr || m_t.has_function(m_ctx, name.c_str()) == 0) {
            return makeError(ErrorCode::NotFound, std::format("function '{}' not found", path));
        }
        const u64 id = m_nextFunction++;
        m_functions.emplace(id, name);
        return FunctionRef{m_hostBridge.policy().id, id};
    }
    Result<Value> invoke(const FunctionRef& fn, std::span<const Value> args) override {
        auto it = m_functions.find(fn.id);
        if (fn.context != m_hostBridge.policy().id || it == m_functions.end()) {
            return makeError(ErrorCode::InvalidHandle, "unknown function reference");
        }
        auto bytes = encodeValue(Value::array(Value::Array(args.begin(), args.end())), pluginCodec());
        if (!bytes) {
            return std::unexpected(bytes.error());
        }
        Buffer out;
        auto sink = out.sink();
        const i32 st = m_t.call(m_ctx, it->second.c_str(), bytes->data(), bytes->size(), &sink);
        return decodeResult(st, out);
    }
    void releaseFunction(const FunctionRef& fn) override { m_functions.erase(fn.id); }
    Result<Value> getGlobal(std::string_view) override { return unsupported(m_t.name, "globals"); }
    Result<> setGlobal(std::string_view, const Value&) override { return unsupported(m_t.name, "globals"); }
    void interrupt() noexcept override {
        if (m_t.interrupt != nullptr && m_ctx != nullptr) {
            m_t.interrupt(m_ctx);
        }
    }
    [[nodiscard]] MemoryStats memoryStats() const override { return {}; }
    [[nodiscard]] ExecutionStats executionStats() const override { return m_stats; }

private:
    Result<Value> decodeResult(i32 st, const Buffer& out) {
        ++m_stats.calls;
        if (st != 0) {
            ++m_stats.errors;
            return std::unexpected(pluginError(m_t.name, st, out));
        }
        if (out.bytes.empty()) {
            return Value();
        }
        auto v = decodeValue(out.bytes, pluginCodec());
        if (!v) {
            Error e = v.error();
            e.message = std::format("plugin '{}' returned a malformed value: {}", m_t.name, e.message);
            e.code = ErrorCode::BackendError;
            return std::unexpected(std::move(e));
        }
        return v;
    }

    static int32_t callNative(void* hd, const char* name, const uint8_t* args, size_t size, semantoryta_plugin_sink* result) {
        auto* self = static_cast<PluginContext*>(hd);
        auto writeText = [&](std::string_view s) {
            if (result != nullptr && result->write != nullptr) {
                result->write(result->user, reinterpret_cast<const uint8_t*>(s.data()), s.size());
            }
        };
        try {
            const std::string_view qualified = name != nullptr ? name : "";
            const auto dot = qualified.rfind('.');
            const std::string module(dot == std::string_view::npos ? std::string_view{} : qualified.substr(0, dot));
            const std::string fname(dot == std::string_view::npos ? qualified : qualified.substr(dot + 1));
            const NativeModule* m = self->m_hostBridge.bindings().findModule(module);
            const NativeFunction* fn = m != nullptr ? m->findFunction(fname) : nullptr;
            if (fn == nullptr) {
                writeText(std::format("native function '{}' not found", qualified));
                return static_cast<int32_t>(ErrorCode::NotFound);
            }
            auto decoded = decodeValue(std::span<const u8>(args, size), pluginCodec());
            if (!decoded || decoded->arrayItems() == nullptr) {
                writeText("malformed arguments");
                return static_cast<int32_t>(ErrorCode::InvalidArgument);
            }
            auto r = self->m_hostBridge.callNative(*fn, *decoded->arrayItems());
            if (!r) {
                writeText(r.error().message);
                return static_cast<int32_t>(r.error().code);
            }
            auto bytes = encodeValue(*r, pluginCodec());
            if (!bytes) {
                writeText(bytes.error().message);
                return static_cast<int32_t>(bytes.error().code);
            }
            if (result != nullptr && result->write != nullptr) {
                result->write(result->user, bytes->data(), bytes->size());
            }
            return 0;
        } catch (...) {
            writeText("internal error");
            return static_cast<int32_t>(ErrorCode::InternalError);
        }
    }

    const semantoryta_plugin_backend_v1& m_t;
    IHostBridge& m_hostBridge;
    std::shared_ptr<void> m_keepAlive; // 라이브러리가 컨텍스트보다 먼저 닫히지 않게
    semantoryta_plugin_host m_host{};
    void* m_ctx = nullptr;
    std::unordered_map<u64, std::string> m_functions;
    u64 m_nextFunction = 1;
    ExecutionStats m_stats;
};

std::vector<std::string> splitExtensions(const char* s) {
    std::vector<std::string> out;
    if (s == nullptr) {
        return out;
    }
    std::string cur;
    for (const char* p = s; *p != '\0'; ++p) {
        if (*p == ';') {
            if (!cur.empty()) {
                out.push_back(cur);
            }
            cur.clear();
        } else {
            cur += *p;
        }
    }
    if (!cur.empty()) {
        out.push_back(cur);
    }
    return out;
}

class PluginBackend final : public IScriptBackend {
public:
    PluginBackend(const semantoryta_plugin_backend_v1& t, std::shared_ptr<void> keepAlive)
        : m_t(t), m_keepAlive(std::move(keepAlive)) {
        m_info.name = t.name != nullptr ? t.name : "";
        m_info.language = t.language != nullptr ? t.language : "";
        m_info.version = t.version != nullptr ? t.version : "";
        m_info.extensions = splitExtensions(t.extensions);
        m_info.license = t.license != nullptr ? t.license : "";
        m_info.description = "native backend plugin (C ABI v1)";
        // 플러그인이 주장하는 capability — 프로세스 격리는 플러그인이 주장할 수 없다 (호스트만 보장 가능)
        m_caps = BackendCapabilities::fromBits(t.capabilities & ((u64{1} << kCapabilityCount) - 1));
        m_caps.set(Capability::ProcessIsolation, false);
    }
    [[nodiscard]] const BackendInfo& info() const noexcept override { return m_info; }
    [[nodiscard]] BackendCapabilities capabilities() const noexcept override { return m_caps; }
    Result<std::unique_ptr<IBackendContext>> createContext(IHostBridge& host) override {
        auto ctx = std::make_unique<PluginContext>(m_t, host, m_keepAlive);
        if (auto r = ctx->open(); !r) {
            return std::unexpected(r.error());
        }
        return std::unique_ptr<IBackendContext>(std::move(ctx));
    }

private:
    const semantoryta_plugin_backend_v1& m_t;
    std::shared_ptr<void> m_keepAlive;
    BackendInfo m_info;
    BackendCapabilities m_caps;
};

Result<> validateTable(const semantoryta_plugin_backend_v1* t) {
    if (t == nullptr) {
        return makeError(ErrorCode::InvalidArgument, "plugin returned no backend table");
    }
    if (t->abi_version != SEMANTORYTA_PLUGIN_ABI_VERSION_1) {
        return makeError(ErrorCode::VersionMismatch,
                         std::format("plugin ABI version {} is not supported (host supports {})", t->abi_version,
                                     SEMANTORYTA_PLUGIN_ABI_VERSION_1));
    }
    if (t->struct_size < sizeof(semantoryta_plugin_backend_v1)) {
        return makeError(ErrorCode::VersionMismatch, "plugin backend table is too small for ABI v1");
    }
    if (t->name == nullptr || t->name[0] == '\0' || t->context_create == nullptr || t->context_destroy == nullptr ||
        t->load == nullptr || t->execute == nullptr || t->unload == nullptr || t->call == nullptr) {
        return makeError(ErrorCode::InvalidArgument, "plugin backend table is missing required entries");
    }
    return {};
}

} // namespace

Result<std::unique_ptr<IScriptBackend>> wrapStaticPlugin(const semantoryta_plugin_backend_v1* table) {
    if (auto r = validateTable(table); !r) {
        return std::unexpected(r.error());
    }
    return std::unique_ptr<IScriptBackend>(std::make_unique<PluginBackend>(*table, nullptr));
}

Result<std::unique_ptr<IScriptBackend>> loadBackendPlugin(const std::filesystem::path& library) {
    auto lib = axiontela::DynamicLibrary::open(library);
    if (!lib) {
        return makeError(ErrorCode::NotFound, std::format("cannot load plugin '{}': {}", library.filename().string(),
                                                          lib.error().message));
    }
    auto entry = lib->function<const semantoryta_plugin_backend_v1*(uint32_t)>("semantoryta_plugin_entry");
    if (!entry) {
        return makeError(ErrorCode::NotFound,
                         std::format("'{}' does not export semantoryta_plugin_entry", library.filename().string()));
    }
    const semantoryta_plugin_backend_v1* table = (*entry)(SEMANTORYTA_PLUGIN_ABI_VERSION_1);
    if (auto r = validateTable(table); !r) {
        return std::unexpected(r.error());
    }
    // 라이브러리는 마지막 컨텍스트 · 백엔드가 사라질 때 닫힌다
    auto holder = std::make_shared<axiontela::DynamicLibrary>(std::move(*lib));
    return std::unique_ptr<IScriptBackend>(std::make_unique<PluginBackend>(*table, std::static_pointer_cast<void>(holder)));
}

} // namespace semantoryta
