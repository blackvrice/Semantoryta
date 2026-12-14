// SandboxScript 백엔드 어댑터. 머리말은 include/semantoryta/backends/sandboxscript/SandboxScriptBackend.hpp.
#include <semantoryta/backends/sandboxscript/SandboxScriptBackend.hpp>

#include <algorithm>
#include <format>
#include <limits>
#include <map>
#include <regex>
#include <unordered_map>

#include <semantoryta/binding/Binding.hpp>

#include "script/api/Callbacks.hpp"
#include "script/api/HostApi.hpp"
#include "script/api/SystemEvents.hpp"
#include "script/lang/Checker.hpp"
#include "script/lang/Codegen.hpp"
#include "script/vm/Bytecode.hpp"
#include "script/vm/Interpreter.hpp"
#include "script/vm/Verifier.hpp"

namespace semantoryta::backends::sandboxscript {

namespace {

namespace sbs = ::sbx::script;
namespace bc = ::sbx::script::bc;
namespace vm = ::sbx::script::vm;
namespace api = ::sbx::script::api;

constexpr std::string_view kName = "sandboxscript";
constexpr u32 kMaxImportFiles = 256;
constexpr u32 kMaxValueDepth = 32;

Error err(ErrorCode code, std::string message, SourceLocation loc = {}) {
    return Error{code, std::move(message), std::move(loc), {}, std::string(kName)};
}

ErrorCode diagnosticCode(std::string_view code) {
    // S1xx 낱말 · S2xx 문법 = SyntaxError, S3xx 부분집합 밖 · S4xx 검사 = TypeError/SemanticError, S5xx 생성 = CompileError
    if (code.size() >= 2 && (code[1] == '1' || code[1] == '2')) {
        return ErrorCode::SyntaxError;
    }
    if (code.size() >= 2 && code[1] == '5') {
        return ErrorCode::CompileError;
    }
    return ErrorCode::TypeError;
}

ErrorCode trapCode(vm::Trap t) {
    switch (t) {
    case vm::Trap::OutOfFuel:
        return ErrorCode::InstructionLimitExceeded;
    case vm::Trap::StackOverflow:
        return ErrorCode::StackOverflow;
    case vm::Trap::OutOfMemory:
        return ErrorCode::MemoryLimitExceeded;
    case vm::Trap::HostError:
        return ErrorCode::NativeBindingError;
    case vm::Trap::BadCall:
        return ErrorCode::InvalidArgument;
    default:
        return ErrorCode::RuntimeError;
    }
}

// 결과 칸 → Value (타입 표를 따라)
class Reader {
public:
    Reader(const bc::Module& m, const vm::Interpreter& vmi) : M(m), I(vmi) {}

    Result<Value> read(u32 type, vm::Value v, u32 depth = 0) const {
        if (depth > kMaxValueDepth) {
            return std::unexpected(err(ErrorCode::LimitExceeded, "result value nested too deeply"));
        }
        if (type >= M.types.size()) {
            return std::unexpected(err(ErrorCode::InternalError, "bad type index in module"));
        }
        const bc::TypeDesc& t = M.types[type];
        switch (t.kind) {
        case bc::TypeKind::Void:
            return Value();
        case bc::TypeKind::I32:
            return Value(v.asI32());
        case bc::TypeKind::F64:
            return Value(v.asF64());
        case bc::TypeKind::Bool:
            return Value(v.asBool());
        case bc::TypeKind::String:
            return Value(std::string(I.stringOf(v)));
        case bc::TypeKind::Opaque:
            if (t.abi == api::AbiType::Entity || t.abi == api::AbiType::EntityOrNull) {
                return Value(EntityHandle{v.bits, 0, 0});
            }
            return Value(static_cast<u64>(v.bits));
        case bc::TypeKind::Box:
            if (v.isNull()) {
                return Value();
            }
            return read(t.elem, I.unbox(v), depth + 1);
        case bc::TypeKind::Array: {
            Value::Array items;
            const usize n = I.arrayLength(v);
            items.reserve(n);
            for (usize i = 0; i < n; ++i) {
                auto e = read(t.elem, I.arrayAt(v, i), depth + 1);
                if (!e) {
                    return e;
                }
                items.push_back(std::move(*e));
            }
            return Value::array(std::move(items));
        }
        case bc::TypeKind::Struct: {
            Value::Map entries;
            for (usize i = 0; i < t.fieldNames.size(); ++i) {
                auto f = read(t.fieldTypes[i], I.fieldOf(v, i), depth + 1);
                if (!f) {
                    return f;
                }
                entries.push_back(MapEntry{Value(t.fieldNames[i]), std::move(*f)});
            }
            return Value::map(std::move(entries));
        }
        default:
            return std::unexpected(err(ErrorCode::Unsupported,
                                       std::format("result type '{}' cannot cross into Semantoryta values",
                                                   bc::typeName(M, type))));
        }
    }

private:
    const bc::Module& M;
    const vm::Interpreter& I;
};

Result<vm::Value> toSlot(const bc::Module& M, u32 type, const Value& v) {
    const bc::TypeDesc& t = M.types[type];
    switch (t.kind) {
    case bc::TypeKind::I32: {
        auto n = v.as<i32>();
        if (!n) {
            return std::unexpected(n.error());
        }
        return vm::Value::i32v(*n);
    }
    case bc::TypeKind::F64: {
        auto d = v.toDouble();
        if (!d) {
            return std::unexpected(d.error());
        }
        return vm::Value::f64v(*d);
    }
    case bc::TypeKind::Bool: {
        auto b = v.toBool();
        if (!b) {
            return std::unexpected(b.error());
        }
        return vm::Value::boolean(*b);
    }
    case bc::TypeKind::Opaque: {
        if (const auto* e = v.get_if<EntityHandle>()) {
            return vm::Value::opaque(e->id);
        }
        auto u = v.toUInt64();
        if (!u || *u == 0) {
            return std::unexpected(err(ErrorCode::TypeError, "expected a non-zero entity/opaque handle"));
        }
        return vm::Value::opaque(*u);
    }
    case bc::TypeKind::Box:
        if (v.isNull()) {
            return vm::Value::null();
        }
        if (M.types[t.elem].kind == bc::TypeKind::Opaque) {
            return toSlot(M, t.elem, v);
        }
        [[fallthrough]];
    default:
        return std::unexpected(err(ErrorCode::TypeError,
                                   std::format("parameter of type '{}' cannot be passed from the host (SandboxScript calls "
                                               "take numbers, booleans and handles)",
                                               bc::typeName(M, type))));
    }
}

bool isContextType(const bc::Module& M, u32 type) {
    const bc::TypeDesc* t = &M.types[type];
    if (t->kind == bc::TypeKind::Box) {
        t = &M.types[t->elem];
    }
    return t->kind == bc::TypeKind::Opaque &&
           (t->abi == api::AbiType::ServerContext || t->abi == api::AbiType::ClientContext);
}

// 구조체 매개변수 → Interpreter 의 칸 목록 (필드 이름 순, 중첩 구조체는 그 자리에서 펼침, 문자열 = structTexts 자리)
Result<> flattenStruct(const bc::Module& M, u32 type, const Value& v, std::vector<vm::Value>& out,
                       std::vector<std::string>& texts, u32 depth) {
    if (depth > 4) {
        return std::unexpected(err(ErrorCode::LimitExceeded, "event struct nested too deeply"));
    }
    const bc::TypeDesc& t = M.types[type];
    for (usize i = 0; i < t.fieldNames.size(); ++i) {
        const u32 ft = t.fieldTypes[i];
        const Value* fv = v.isMap() ? v.get(std::string_view(t.fieldNames[i])) : nullptr;
        const Value field = fv != nullptr ? *fv : Value();
        const bc::TypeDesc& fd = M.types[ft];
        if (fd.kind == bc::TypeKind::Struct) {
            if (auto r = flattenStruct(M, ft, field, out, texts, depth + 1); !r) {
                return r;
            }
        } else if (fd.kind == bc::TypeKind::String) {
            const std::string* s = field.string();
            texts.push_back(s != nullptr ? *s : std::string());
            out.push_back(vm::Value::i32v(static_cast<i32>(texts.size() - 1)));
        } else if (fd.kind == bc::TypeKind::Array) {
            const Value::Array* a = field.arrayItems();
            const usize n = a != nullptr ? a->size() : 0;
            out.push_back(vm::Value::i32v(static_cast<i32>(n)));
            for (usize k = 0; k < n; ++k) {
                auto s = toSlot(M, fd.elem, (*a)[k]);
                if (!s) {
                    return std::unexpected(s.error());
                }
                out.push_back(*s);
            }
        } else if (field.isNull() && (fd.kind == bc::TypeKind::I32 || fd.kind == bc::TypeKind::F64 ||
                                      fd.kind == bc::TypeKind::Bool || fd.kind == bc::TypeKind::Box)) {
            out.push_back(vm::Value::null()); // 없는 필드 = 0
        } else {
            auto s = toSlot(M, ft, field);
            if (!s) {
                Error e = s.error();
                e.message = std::format("field '{}': {}", t.fieldNames[i], e.message);
                return std::unexpected(std::move(e));
            }
            out.push_back(*s);
        }
    }
    return {};
}

const api::HostFunction* hostFunctionById(std::string_view id) {
    for (const api::HostFunction& f : api::kHostFunctions) {
        if (f.id == id) {
            return &f;
        }
    }
    return nullptr;
}

u32 callbackCaps(std::string_view name, bool client) {
    for (const api::CallbackInfo& c : api::kCallbacks) {
        if (c.name == name && c.client == client && c.status == api::CallbackStatus::Active) {
            return c.capabilities;
        }
    }
    return 0;
}

struct SystemCallback {
    std::string_view name;
    u32 bc::SystemDesc::*field;
};
constexpr SystemCallback kSystemCallbacks[] = {
    {"onStart", &bc::SystemDesc::onStart},           {"onTick", &bc::SystemDesc::onTick},
    {"onUpdate", &bc::SystemDesc::onUpdate},         {"onLateUpdate", &bc::SystemDesc::onLateUpdate},
    {"onEvent", &bc::SystemDesc::onEvent},           {"onAction", &bc::SystemDesc::onAction},
    {"onRender", &bc::SystemDesc::onRender},         {"onStop", &bc::SystemDesc::onStop},
    {"onMigrate", &bc::SystemDesc::onMigrate},       {"onPrePhysics", &bc::SystemDesc::onPrePhysics},
};

class SbsContext;

// 인터프리터의 Host 호출 → Semantoryta 네이티브 함수
class HostAdapter final : public vm::IHost {
public:
    explicit HostAdapter(SbsContext& owner) : m_owner(owner) {}
    vm::HostResult call(const api::HostFunction& fn, std::span<const vm::HostArg> args) override;

    u32 allowedCaps = 0xFFFF'FFFFu;
    bool clientCallback = false;
    bool inCallback = false;

private:
    SbsContext& m_owner;
};

struct Script {
    std::string name;
    std::vector<sbs::SourceFile> files;
    std::unique_ptr<bc::Module> module;
    std::unique_ptr<HostAdapter> host;
    std::unique_ptr<vm::Interpreter> vmi;
};

struct Instance {
    ScriptId script = 0;
    u32 system = 0;
};

class SbsContext final : public IBackendContext {
public:
    explicit SbsContext(IHostBridge& host) : m_host(host) {}

    IHostBridge& bridge() noexcept { return m_host; }

    Result<ScriptId> load(const ScriptSource& source) override {
        auto s = std::make_unique<Script>();
        s->name = source.name;
        if (source.kind == SourceKind::Bytecode) {
            if (!m_host.policy().allowBytecode) {
                return std::unexpected(err(ErrorCode::PermissionDenied, "bytecode is only accepted in trusted contexts"));
            }
            auto m = bc::deserialize(std::span<const u8>(reinterpret_cast<const u8*>(source.code.data()), source.code.size()));
            if (!m) {
                return std::unexpected(err(ErrorCode::IntegrityError, "malformed SandboxScript bytecode: " + m.error().message));
            }
            s->module = std::make_unique<bc::Module>(std::move(*m));
        } else {
            if (auto r = gatherSources(source, s->files); !r) {
                return std::unexpected(r.error());
            }
            sbs::DiagnosticList diags;
            auto m = sbs::compileScripts(s->files, diags);
            if (!m) {
                return std::unexpected(firstError(diags));
            }
            s->module = std::make_unique<bc::Module>(std::move(*m));
        }
        const bc::VerifyResult vr = bc::verify(*s->module);
        if (!vr.ok()) {
            return std::unexpected(err(vr.versionMismatch ? ErrorCode::VersionMismatch : ErrorCode::IntegrityError,
                                       "bytecode verification failed: " + vr.errors.front()));
        }
        s->host = std::make_unique<HostAdapter>(*this);
        s->vmi = std::make_unique<vm::Interpreter>(*s->module, s->host.get(), limits());
        const ScriptId id = m_nextScript++;
        m_scripts.emplace(id, std::move(s));
        return id;
    }

    Result<Value> execute(ScriptId script) override {
        Script* s = find(script);
        if (s == nullptr) {
            return std::unexpected(err(ErrorCode::InvalidHandle, "unknown script"));
        }
        ++m_stats.calls;
        Value::Array exports;
        for (const bc::Export& e : s->module->exports) {
            exports.push_back(Value::map({{Value("module"), Value(e.module)}, {Value("name"), Value(e.name)}}));
        }
        Value::Array systems;
        for (const bc::SystemDesc& d : s->module->systems) {
            Value::Array cbs;
            for (const SystemCallback& c : kSystemCallbacks) {
                if (d.*c.field != api::kNoCallback) {
                    cbs.push_back(Value(c.name));
                }
            }
            systems.push_back(Value::map({{Value("id"), Value(d.id)},
                                          {Value("module"), Value(d.module)},
                                          {Value("domain"), Value(d.domain == api::HostDomain::Client ? "client" : "server")},
                                          {Value("intervalTicks"), Value(d.intervalTicks)},
                                          {Value("callbacks"), Value::array(std::move(cbs))}}));
        }
        return Value::map({{Value("exports"), Value::array(std::move(exports))},
                           {Value("systems"), Value::array(std::move(systems))}});
    }

    Result<> unload(ScriptId script) override {
        std::erase_if(m_functions, [&](const auto& kv) { return kv.second.first == script; });
        std::erase_if(m_instances, [&](const auto& kv) { return kv.second.script == script; });
        if (m_scripts.erase(script) == 0) {
            return std::unexpected(err(ErrorCode::InvalidHandle, "unknown script"));
        }
        return {};
    }

    Result<FunctionRef> findFunction(std::string_view path) override {
        std::string_view file;
        std::string_view name = path;
        if (const auto colon = path.rfind(':'); colon != std::string_view::npos) {
            file = path.substr(0, colon);
            name = path.substr(colon + 1);
        }
        // 나중에 불러온 스크립트부터
        for (auto it = m_scripts.rbegin(); it != m_scripts.rend(); ++it) {
            for (const bc::Export& e : it->second->module->exports) {
                if (e.name == name && (file.empty() || e.module == file)) {
                    const u64 id = m_nextFunction++;
                    m_functions.emplace(id, std::make_pair(it->first, e.function));
                    return FunctionRef{m_host.policy().id, id};
                }
            }
        }
        return std::unexpected(err(ErrorCode::NotFound, std::format("exported function '{}' not found", path)));
    }

    Result<Value> invoke(const FunctionRef& fn, std::span<const Value> args) override {
        auto it = m_functions.find(fn.id);
        if (fn.context != m_host.policy().id || it == m_functions.end()) {
            return std::unexpected(err(ErrorCode::InvalidHandle, "unknown function reference"));
        }
        Script* s = find(it->second.first);
        if (s == nullptr) {
            return std::unexpected(err(ErrorCode::InvalidHandle, "function's script was unloaded"));
        }
        s->host->allowedCaps = 0xFFFF'FFFFu; // export 호출: 권한은 네이티브 함수 권한 (callNative) 이 지킨다
        s->host->clientCallback = m_host.policy().domain == ExecutionDomain::Client;
        return callFunction(*s, it->second.second, args, {});
    }

    void releaseFunction(const FunctionRef& fn) override { m_functions.erase(fn.id); }

    Result<Value> getGlobal(std::string_view) override { return unsupported(kName, "globals (module state lives in the host)"); }
    Result<> setGlobal(std::string_view, const Value&) override { return unsupported(kName, "globals"); }

    Result<InstanceHandle> createInstance(ScriptId script, const Value& args) override {
        Script* s = find(script);
        if (s == nullptr) {
            return std::unexpected(err(ErrorCode::InvalidHandle, "unknown script"));
        }
        const Value* want = args.isMap() ? args.get("system") : nullptr;
        const std::string* wantId = want != nullptr ? want->string() : nullptr;
        for (u32 i = 0; i < s->module->systems.size(); ++i) {
            const bc::SystemDesc& d = s->module->systems[i];
            if (wantId != nullptr ? d.id == *wantId : true) {
                const ExecutionDomain dom = m_host.policy().domain;
                const bool client = d.domain == api::HostDomain::Client;
                if ((dom == ExecutionDomain::Client && !client) || (dom == ExecutionDomain::Server && client)) {
                    return std::unexpected(err(ErrorCode::PermissionDenied,
                                               std::format("system '{}' is a {} system and cannot run in a {} context", d.id,
                                                           client ? "client" : "server", dom == ExecutionDomain::Client ? "client" : "server")));
                }
                const InstanceHandle h = m_nextInstance++;
                m_instances.emplace(h, Instance{script, i});
                return h;
            }
        }
        return std::unexpected(err(ErrorCode::NotFound,
                                   wantId != nullptr ? std::format("system '{}' not defined in '{}'", *wantId, s->name)
                                                     : std::format("'{}' does not define a system (export default "
                                                                   "defineSystem({{...}}))",
                                                                   s->name)));
    }

    bool hasMethod(InstanceHandle instance, std::string_view method) override {
        auto [s, d] = system(instance);
        return d != nullptr && callbackIndex(*d, method) != api::kNoCallback;
    }

    Result<Value> callMethod(InstanceHandle instance, std::string_view method, std::span<const Value> args) override {
        auto [s, d] = system(instance);
        if (d == nullptr) {
            return std::unexpected(err(ErrorCode::InvalidHandle, "unknown instance"));
        }
        const u32 fn = callbackIndex(*d, method);
        if (fn == api::kNoCallback) {
            return std::unexpected(err(ErrorCode::NotFound, std::format("system '{}' has no '{}'", d->id, method)));
        }
        const bool client = d->domain == api::HostDomain::Client;
        s->host->allowedCaps = callbackCaps(method, client);
        s->host->clientCallback = client;
        // 콜백 매개변수: 앞의 ctx 는 어댑터가 넣는다 — args 는 그 뒤의 것 (onEvent 의 event 등)
        return callFunction(*s, fn, args, method);
    }

    void destroyInstance(InstanceHandle instance) override { m_instances.erase(instance); }

    void interrupt() noexcept override {} // 지원하지 않는다 (연료가 종료를 보장 — capability 에 없다)

    [[nodiscard]] MemoryStats memoryStats() const override {
        MemoryStats m;
        for (const auto& [id, s] : m_scripts) {
            m.heapBytes += s->vmi->heapBytes();
        }
        m.peakHeapBytes = m_peakHeap;
        m.limitBytes = m_host.policy().limits.memoryBytes;
        return m;
    }
    [[nodiscard]] ExecutionStats executionStats() const override { return m_stats; }

    Result<std::string> dumpBytecode(ScriptId script, bool) override {
        if (!m_host.policy().allowBytecode) {
            return std::unexpected(err(ErrorCode::PermissionDenied, "bytecode is only available to trusted contexts"));
        }
        Script* s = find(script);
        if (s == nullptr) {
            return std::unexpected(err(ErrorCode::InvalidHandle, "unknown script"));
        }
        const std::vector<u8> b = bc::serialize(*s->module);
        return std::string(b.begin(), b.end());
    }

private:
    vm::Limits limits() const {
        const ResourceLimits& l = m_host.policy().limits;
        vm::Limits v;
        v.fuel = l.instructions != 0 ? l.instructions : (u64{1} << 62);
        v.maxDepth = l.stackDepth != 0 ? l.stackDepth : 1024;
        if (l.memoryBytes != 0) {
            v.maxHeapBytes = static_cast<usize>(l.memoryBytes);
        } else {
            v.maxHeapBytes = usize{1} << 30;
        }
        if (l.stringBytes != 0) {
            v.maxStringBytes = l.stringBytes;
        }
        if (l.arrayLength != 0) {
            v.maxArrayLength = l.arrayLength;
        }
        return v;
    }

    Script* find(ScriptId id) {
        auto it = m_scripts.find(id);
        return it != m_scripts.end() ? it->second.get() : nullptr;
    }

    std::pair<Script*, const bc::SystemDesc*> system(InstanceHandle h) {
        auto it = m_instances.find(h);
        if (it == m_instances.end()) {
            return {nullptr, nullptr};
        }
        Script* s = find(it->second.script);
        if (s == nullptr || it->second.system >= s->module->systems.size()) {
            return {nullptr, nullptr};
        }
        return {s, &s->module->systems[it->second.system]};
    }

    static u32 callbackIndex(const bc::SystemDesc& d, std::string_view method) {
        for (const SystemCallback& c : kSystemCallbacks) {
            if (c.name == method) {
                return d.*c.field;
            }
        }
        return api::kNoCallback;
    }

    Error firstError(const sbs::DiagnosticList& diags) {
        for (const sbs::Diagnostic& d : diags.items()) {
            if (d.severity == sbs::Diagnostic::Severity::Error) {
                SourceLocation loc{d.file, d.pos.line, d.pos.column, 0, 0};
                std::string msg = std::format("{}: {}", d.code, d.message);
                if (!d.help.empty()) {
                    msg += " (" + d.help + ")";
                }
                if (diags.errorCount() > 1) {
                    msg += std::format(" [+{} more]", diags.errorCount() - 1);
                }
                return err(diagnosticCode(d.code), std::move(msg), std::move(loc));
            }
        }
        return err(ErrorCode::CompileError, "compilation failed");
    }

    // 진입 파일 + 상대 import ("./b" · "../c") 를 호스트 모듈 해석기로 (경로 탈출 · 허락 목록은 해석기가 막는다)
    Result<> gatherSources(const ScriptSource& entry, std::vector<sbs::SourceFile>& files) {
        static const std::regex kImport(R"(\b(?:import|export)\b[^"'`;]*?\bfrom\s*"(\.{1,2}/[^"]*)\")");
        files.push_back(sbs::SourceFile{entry.name, entry.code});
        for (usize i = 0; i < files.size(); ++i) {
            const std::string text = files[i].text; // files 가 자라므로 사본
            const std::string from = files[i].path;
            for (auto it = std::sregex_iterator(text.begin(), text.end(), kImport); it != std::sregex_iterator(); ++it) {
                const std::string spec = (*it)[1].str();
                const std::string path = sbs::resolveImportPath(from, spec);
                if (path.empty()) {
                    continue; // 검사기가 S416 으로 알린다
                }
                if (std::any_of(files.begin(), files.end(), [&](const sbs::SourceFile& f) { return f.path == path; })) {
                    continue;
                }
                if (files.size() >= kMaxImportFiles) {
                    return std::unexpected(err(ErrorCode::LimitExceeded, "too many imported files"));
                }
                auto r = m_host.resolveModule(spec, from);
                if (!r) {
                    return std::unexpected(r.error());
                }
                if (r->native != nullptr) {
                    return std::unexpected(err(ErrorCode::ModuleResolutionError,
                                               std::format("'{}' is a native module; SandboxScript imports only script files", spec)));
                }
                files.push_back(sbs::SourceFile{path, r->source.code});
            }
        }
        return {};
    }

    Result<Value> callFunction(Script& s, u32 fn, std::span<const Value> args, std::string_view callback) {
        const bc::Module& M = *s.module;
        const bc::Function& f = M.functions[fn];
        std::vector<vm::Value> slots;
        std::vector<vm::Value> structFields;
        std::vector<std::string> texts;
        bool hasStruct = false;
        usize next = 0;
        for (u32 p : f.params) {
            if (isContextType(M, p)) {
                slots.push_back(vm::Value::opaque(m_host.policy().id + 1)); // 호출 토큰 (0 이 아니면 된다)
                continue;
            }
            const Value arg = next < args.size() ? args[next] : Value();
            ++next;
            if (M.types[p].kind == bc::TypeKind::Struct) {
                hasStruct = true;
                slots.push_back(vm::Value::null());
                if (auto r = flattenStruct(M, p, arg, structFields, texts, 0); !r) {
                    return std::unexpected(r.error());
                }
                continue;
            }
            auto v = toSlot(M, p, arg);
            if (!v) {
                Error e = v.error();
                e.message = std::format("argument {}: {}", next, e.message);
                e.backend = std::string(kName);
                return std::unexpected(std::move(e));
            }
            slots.push_back(*v);
        }
        if (next < args.size() && callback.empty()) {
            return std::unexpected(err(ErrorCode::InvalidArgument,
                                       std::format("{} takes {} argument(s), got {}", f.name, next, args.size())));
        }
        ++m_stats.calls;
        s.host->inCallback = true;
        s.vmi->setLimits(limits());
        const vm::CallResult r = hasStruct ? s.vmi->call(fn, slots, structFields, texts) : s.vmi->call(fn, slots);
        s.host->inCallback = false;
        m_stats.lastInstructions = r.fuelUsed;
        m_stats.instructions += r.fuelUsed;
        m_peakHeap = std::max<u64>(m_peakHeap, s.vmi->heapBytes());
        if (!r.ok()) {
            ++m_stats.errors;
            if (r.trap == vm::Trap::OutOfFuel || r.trap == vm::Trap::OutOfMemory || r.trap == vm::Trap::StackOverflow) {
                ++m_stats.limitViolations;
            }
            Error e = err(trapCode(r.trap), std::format("{}: {}", vm::trapName(r.trap), r.message));
            for (const vm::TrapFrame& tf : r.stack) {
                StackFrame sf;
                if (tf.function < M.functions.size()) {
                    const bc::Function& tfn = M.functions[tf.function];
                    sf.function = std::string(bc::functionShortName(tfn.name));
                    sf.location.file = std::string(bc::functionFile(tfn.name));
                    if (const bc::LineEntry* le = bc::findLine(tfn, tf.pc)) {
                        sf.location.line = le->line;
                        sf.location.column = le->column;
                    }
                }
                e.stack.push_back(std::move(sf));
            }
            if (!e.stack.empty()) {
                e.location = e.stack.front().location;
            }
            if (!m_pendingHostError.empty() && r.trap == vm::Trap::HostError) {
                e.code = m_pendingHostCode;
            }
            m_pendingHostError.clear();
            return std::unexpected(std::move(e));
        }
        m_pendingHostError.clear();
        return Reader(M, *s.vmi).read(f.result, r.value);
    }

    friend class HostAdapter;
    IHostBridge& m_host;
    std::map<ScriptId, std::unique_ptr<Script>> m_scripts;
    std::unordered_map<u64, std::pair<ScriptId, u32>> m_functions;
    std::unordered_map<InstanceHandle, Instance> m_instances;
    ScriptId m_nextScript = 1;
    u64 m_nextFunction = 1;
    InstanceHandle m_nextInstance = 1;
    ExecutionStats m_stats;
    u64 m_peakHeap = 0;
    std::string m_pendingHostError;
    ErrorCode m_pendingHostCode = ErrorCode::NativeBindingError;
};

vm::HostResult HostAdapter::call(const api::HostFunction& fn, std::span<const vm::HostArg> args) {
    vm::HostResult out;
    auto fail = [&](ErrorCode code, std::string msg) {
        out.ok = false;
        out.error = msg;
        m_owner.m_pendingHostError = std::move(msg);
        m_owner.m_pendingHostCode = code;
        return out;
    };
    // 콜백 허락 Capability (Sandbox ScriptHost 와 같은 검사 — 고친 .sbc · 위조 대비)
    if ((allowedCaps & api::capBit(fn.capability)) == 0) {
        return fail(ErrorCode::PermissionDenied,
                    std::format("host function '{}' needs capability {} which this callback does not grant", fn.id,
                                api::capabilityName(fn.capability)));
    }
    const ExecutionDomain dom = m_owner.bridge().policy().domain;
    const bool fnClient = fn.domain == api::HostDomain::Client;
    if ((dom == ExecutionDomain::Client && !fnClient) || (dom == ExecutionDomain::Server && fnClient)) {
        return fail(ErrorCode::PermissionDenied, std::format("host function '{}' is not available in this domain", fn.id));
    }
    const std::string_view id = fn.id;
    const auto dot = id.find('.');
    const std::string module(id.substr(0, dot));
    const std::string name(id.substr(dot + 1));
    const NativeModule* nm = m_owner.bridge().bindings().findModule(module);
    const NativeFunction* nf = nm != nullptr ? nm->findFunction(name) : nullptr;
    if (nf == nullptr) {
        return fail(ErrorCode::NotFound,
                    std::format("host function '{}' is not bound — register native module '{}' function '{}'", id, module, name));
    }
    Value::Array argv;
    for (const vm::HostArg& a : args) {
        switch (a.type) {
        case api::AbiType::ServerContext:
        case api::AbiType::ClientContext:
            break; // 주인 ctx — 호스트는 컨텍스트로 안다
        case api::AbiType::Bool:
            argv.push_back(Value(a.value.asBool()));
            break;
        case api::AbiType::I32:
            argv.push_back(Value(a.value.asI32()));
            break;
        case api::AbiType::Number:
            argv.push_back(Value(a.value.asF64()));
            break;
        case api::AbiType::String:
            argv.push_back(Value(std::string(a.text)));
            break;
        case api::AbiType::Entity:
        case api::AbiType::EntityOrNull:
            argv.push_back(a.value.isNull() ? Value() : Value(EntityHandle{a.value.bits, 0, 0}));
            break;
        case api::AbiType::Component:
            argv.push_back(Value(static_cast<u64>(a.value.bits))); // stableId = fnv1a64(컴포넌트 id)
            break;
        case api::AbiType::ComponentData:
        case api::AbiType::ComponentDataOrNull: {
            // 펼친 칸의 원시 비트 (필드 이름 순 — 컴포넌트 스키마로 해석한다: script/api/ComponentSchema)
            Value::Array raw;
            for (const vm::Value& f : a.fields) {
                raw.push_back(Value(static_cast<u64>(f.bits)));
            }
            argv.push_back(Value::array(std::move(raw)));
            break;
        }
        default:
            argv.push_back(Value(static_cast<u64>(a.value.bits)));
            break;
        }
    }
    auto r = m_owner.bridge().callNative(*nf, argv);
    if (!r) {
        return fail(r.error().code, std::format("{}: {}", id, r.error().message));
    }
    const Value& v = *r;
    auto slot = [&](const Value& x) -> std::optional<vm::Value> {
        if (const auto* e = x.get_if<EntityHandle>()) {
            return vm::Value::opaque(e->id);
        }
        if (x.isBool()) {
            return vm::Value::boolean(*x.toBool());
        }
        if (x.type() == ValueType::UInt64) {
            return vm::Value{*x.toUInt64()};
        }
        if (x.isInteger()) {
            if (auto n = x.as<i32>()) {
                return vm::Value::i32v(*n);
            }
            return std::nullopt;
        }
        if (x.isFloat()) {
            return vm::Value::f64v(*x.toDouble());
        }
        if (x.isNull()) {
            return vm::Value::null();
        }
        return std::nullopt;
    };
    switch (fn.result) {
    case api::AbiType::Void:
        break;
    case api::AbiType::Bool:
        out.value = vm::Value::boolean(v.toBool().value_or(false));
        break;
    case api::AbiType::I32: {
        auto n = v.as<i32>();
        if (!n) {
            return fail(ErrorCode::TypeError, std::format("{} must return an i32", id));
        }
        out.value = vm::Value::i32v(*n);
        break;
    }
    case api::AbiType::Number: {
        auto d = v.toDouble();
        if (!d) {
            return fail(ErrorCode::TypeError, std::format("{} must return a number", id));
        }
        out.value = vm::Value::f64v(*d);
        break;
    }
    case api::AbiType::String: {
        const std::string* s = v.string();
        if (s == nullptr) {
            return fail(ErrorCode::TypeError, std::format("{} must return a string", id));
        }
        out.text = *s;
        break;
    }
    case api::AbiType::Entity:
    case api::AbiType::EntityOrNull: {
        auto sv = slot(v);
        if (!sv) {
            return fail(ErrorCode::TypeError, std::format("{} must return an entity handle", id));
        }
        out.value = *sv;
        break;
    }
    case api::AbiType::ComponentDataOrNull:
    case api::AbiType::EntityList:
    case api::AbiType::NumberList: {
        if (v.isNull() && fn.result == api::AbiType::ComponentDataOrNull) {
            out.value = vm::Value::null();
            break;
        }
        const Value::Array* a = v.arrayItems();
        if (a == nullptr) {
            return fail(ErrorCode::TypeError, std::format("{} must return an array", id));
        }
        for (const Value& x : *a) {
            std::optional<vm::Value> sv = fn.result == api::AbiType::NumberList && x.isNumber()
                                              ? std::optional<vm::Value>(vm::Value::f64v(*x.toDouble()))
                                              : slot(x);
            if (!sv) {
                return fail(ErrorCode::TypeError, std::format("{} returned an element that is not a slot value", id));
            }
            out.values.push_back(*sv);
        }
        out.value = vm::Value::boolean(true);
        break;
    }
    default:
        return fail(ErrorCode::Unsupported, std::format("{}: result type is not supported by the adapter", id));
    }
    return out;
}

class SbsBackend final : public IScriptBackend {
public:
    SbsBackend() {
        m_info.name = std::string(kName);
        m_info.language = "SandboxScript (restricted TypeScript)";
        m_info.version = std::format("host API v{}", api::kHostApiVersion);
        m_info.extensions = {".ts"};
        m_info.license = "Sandbox project (blackvrice) — vendored, see backends/sandbox_ts/vendor/README.md";
        m_info.description = "Sandbox script compiler, verifier and interpreter (fuel-metered, arena per call)";
        for (Capability c : {Capability::Interpreter, Capability::Bytecode, Capability::InstructionLimit,
                             Capability::MemoryLimit, Capability::StackDepthLimit, Capability::Deterministic,
                             Capability::NativeBinding, Capability::ModuleImport, Capability::HotReload,
                             Capability::SourceCompile, Capability::Instances}) {
            m_caps.set(c, true);
        }
    }
    [[nodiscard]] const BackendInfo& info() const noexcept override { return m_info; }
    [[nodiscard]] BackendCapabilities capabilities() const noexcept override { return m_caps; }
    Result<std::unique_ptr<IBackendContext>> createContext(IHostBridge& host) override {
        return std::unique_ptr<IBackendContext>(std::make_unique<SbsContext>(host));
    }

private:
    BackendInfo m_info;
    BackendCapabilities m_caps;
};

} // namespace

std::unique_ptr<IScriptBackend> createBackend() {
    return std::make_unique<SbsBackend>();
}

} // namespace semantoryta::backends::sandboxscript
