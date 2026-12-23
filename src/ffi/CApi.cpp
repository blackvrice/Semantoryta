// Semantoryta C ABI 구현. 모든 진입점은 예외를 잡아 상태 코드로 바꾼다.
#include <semantoryta/ffi/semantoryta.h>

#include <cstdlib>
#include <cstring>
#include <format>
#include <memory>
#include <string>

#include <semantoryta/backend/BuiltinBackends.hpp>
#include <semantoryta/core/BuildInfo.hpp>
#include <semantoryta/plugin/BackendPlugin.hpp>
#include <semantoryta/runtime/Runtime.hpp>
#include <semantoryta/serialization/Json.hpp>

using namespace semantoryta;

struct semantoryta_value {
    Value v;
};

struct semantoryta_context {
    semantoryta_runtime* runtime = nullptr;
    ContextId id = 0;
};

struct semantoryta_runtime {
    std::unique_ptr<Runtime> rt;
    semantoryta_print_fn print = nullptr;
    void* printUser = nullptr;
    std::vector<std::string> backendNames; // backend_name 이 돌려줄 문자열 보관
};

static_assert(static_cast<int>(ErrorCode::InternalError) == SEMANTORYTA_ERROR_INTERNAL, "C ABI status codes out of sync");
static_assert(static_cast<int>(ValueType::ResourceHandle) == SEMANTORYTA_VALUE_RESOURCE_HANDLE, "C ABI value types out of sync");

namespace {

struct LastError {
    semantoryta_status code = SEMANTORYTA_OK;
    std::string message;
};
thread_local LastError t_error;

semantoryta_status fail(semantoryta_status code, std::string message) {
    t_error.code = code;
    t_error.message = std::move(message);
    return code;
}

semantoryta_status fail(const Error& e) {
    return fail(static_cast<semantoryta_status>(e.code), e.describe());
}

template <class F>
semantoryta_status guarded(F&& f) noexcept {
    try {
        return f();
    } catch (const std::bad_alloc&) {
        return fail(SEMANTORYTA_ERROR_MEMORY_LIMIT, "out of memory");
    } catch (const std::exception& e) {
        return fail(SEMANTORYTA_ERROR_INTERNAL, std::string("internal error: ") + e.what());
    } catch (...) {
        return fail(SEMANTORYTA_ERROR_INTERNAL, "internal error");
    }
}

template <class F>
semantoryta_value* guardedValue(F&& f) noexcept {
    try {
        return f();
    } catch (...) {
        fail(SEMANTORYTA_ERROR_INTERNAL, "internal error");
        return nullptr;
    }
}

semantoryta_value* wrap(Value v) {
    return new semantoryta_value{std::move(v)};
}

Context* resolve(semantoryta_context* c) {
    if (c == nullptr || c->runtime == nullptr || !c->runtime->rt) {
        return nullptr;
    }
    return c->runtime->rt->context(c->id);
}

#define SEMANTORYTA_REQUIRE(cond, msg)                                                                                 \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            return fail(SEMANTORYTA_ERROR_INVALID_ARGUMENT, msg);                                                      \
        }                                                                                                              \
    } while (0)

#define SEMANTORYTA_CONTEXT(var, handle)                                                                               \
    Context* var = resolve(handle);                                                                                    \
    if (var == nullptr) {                                                                                              \
        return fail(SEMANTORYTA_ERROR_INVALID_HANDLE, "invalid or destroyed context");                                 \
    }

bool utf8Ok(std::string_view s) {
    usize i = 0;
    while (i < s.size()) {
        const auto c = static_cast<unsigned char>(s[i]);
        usize n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        if (n == 0 || i + n > s.size()) {
            return false;
        }
        for (usize k = 1; k < n; ++k) {
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) {
                return false;
            }
        }
        if (n == 2 && c < 0xC2) {
            return false;
        }
        if (n == 3) {
            const auto c1 = static_cast<unsigned char>(s[i + 1]);
            if ((c == 0xE0 && c1 < 0xA0) || (c == 0xED && c1 >= 0xA0)) {
                return false;
            }
        }
        if (n == 4) {
            const auto c1 = static_cast<unsigned char>(s[i + 1]);
            if (c > 0xF4 || (c == 0xF0 && c1 < 0x90) || (c == 0xF4 && c1 >= 0x90)) {
                return false;
            }
        }
        i += n;
    }
    return true;
}

std::filesystem::path utf8Path(const char* s) {
    const std::string_view v(s);
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(v.data()), v.size()));
}

char* dupString(std::string_view s) {
    auto* p = static_cast<char*>(std::malloc(s.size() + 1));
    if (p == nullptr) {
        throw std::bad_alloc();
    }
    std::memcpy(p, s.data(), s.size());
    p[s.size()] = '\0';
    return p;
}

semantoryta_status setResult(semantoryta_value** out, Result<Value>&& r) {
    if (!r) {
        return fail(r.error());
    }
    if (out != nullptr) {
        *out = wrap(std::move(*r));
    }
    return SEMANTORYTA_OK;
}

template <class T>
semantoryta_status read(const T* in, T& out) {
    // struct_size 만큼만 읽는다 (옛 호출자 · 새 라이브러리 호환)
    if (in == nullptr || in->struct_size < sizeof(u32)) {
        return fail(SEMANTORYTA_ERROR_INVALID_ARGUMENT, "config is NULL or struct_size is not set");
    }
    std::memset(&out, 0, sizeof(T));
    std::memcpy(&out, in, std::min<usize>(in->struct_size, sizeof(T)));
    return SEMANTORYTA_OK;
}

} // namespace

extern "C" {

uint32_t semantoryta_abi_version(void) {
    return SEMANTORYTA_ABI_VERSION;
}

const char* semantoryta_version_string(void) {
    static const std::string v(buildInfo().version);
    return v.c_str();
}

void semantoryta_version_numbers(uint32_t* major, uint32_t* minor, uint32_t* patch) {
    const BuildInfo info = buildInfo();
    if (major != nullptr) {
        *major = info.major;
    }
    if (minor != nullptr) {
        *minor = info.minor;
    }
    if (patch != nullptr) {
        *patch = info.patch;
    }
}

const char* semantoryta_last_error(void) {
    return t_error.message.c_str();
}

semantoryta_status semantoryta_last_error_code(void) {
    return t_error.code;
}

void semantoryta_clear_error(void) {
    t_error = LastError{};
}

void semantoryta_set_error(semantoryta_status code, const char* message) {
    try {
        fail(code, message != nullptr ? message : "");
    } catch (...) {
    }
}

void semantoryta_string_free(char* text) {
    std::free(text);
}

// --- 런타임 ---------------------------------------------------------------------------------------------------

semantoryta_status semantoryta_runtime_create(const semantoryta_runtime_config* config, semantoryta_runtime** out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(out != nullptr, "out is NULL");
        *out = nullptr;
        semantoryta_runtime_config c{};
        if (auto st = read(config, c); st != SEMANTORYTA_OK) {
            return st;
        }
        auto h = std::make_unique<semantoryta_runtime>();
        RuntimeConfig rc;
        if (c.name != nullptr) {
            rc.name = c.name;
        }
        rc.profiling = c.profiling != 0;
        if (c.print != nullptr) {
            h->print = c.print;
            h->printUser = c.print_user;
            rc.printToLog = false;
            rc.printHandler = [raw = h.get()](const Context&, std::string_view text) {
                raw->print(raw->printUser, text.data(), text.size());
            };
        }
        h->rt = std::make_unique<Runtime>(std::move(rc));
        if (c.register_builtin_backends != 0) {
            registerBuiltinBackends(*h->rt);
        }
        *out = h.release();
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_runtime_create_default(semantoryta_runtime** out) {
    semantoryta_runtime_config c{};
    c.struct_size = sizeof(c);
    c.register_builtin_backends = 1;
    return semantoryta_runtime_create(&c, out);
}

void semantoryta_runtime_destroy(semantoryta_runtime* runtime) {
    try {
        delete runtime;
    } catch (...) {
    }
}

semantoryta_status semantoryta_runtime_update(semantoryta_runtime* runtime, double dt) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(runtime != nullptr && runtime->rt, "runtime is NULL");
        if (auto r = runtime->rt->update(dt); !r) {
            return fail(r.error());
        }
        return SEMANTORYTA_OK;
    });
}

void semantoryta_runtime_interrupt(semantoryta_runtime* runtime) {
    if (runtime != nullptr && runtime->rt) {
        runtime->rt->interruptAll();
    }
}

semantoryta_status semantoryta_runtime_get_statistics(semantoryta_runtime* runtime, semantoryta_runtime_statistics* out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(runtime != nullptr && runtime->rt, "runtime is NULL");
        SEMANTORYTA_REQUIRE(out != nullptr && out->struct_size >= sizeof(u32), "out is NULL or struct_size is not set");
        const RuntimeStats s = runtime->rt->statistics();
        semantoryta_runtime_statistics full{};
        full.struct_size = sizeof(full);
        full.backends = s.backends;
        full.contexts = s.contexts;
        full.instances = s.instances;
        full.live_objects = s.liveObjects;
        full.native_calls = s.nativeCalls;
        full.native_calls_denied = s.nativeCallsDenied;
        full.cross_context_calls = s.crossContextCalls;
        full.events_published = s.eventsPublished;
        full.total_heap_bytes = s.totalHeapBytes;
        full.peak_heap_bytes = s.peakHeapBytes;
        full.total_allocations = s.totalAllocations;
        full.total_deallocations = s.totalDeallocations;
        full.total_failed_allocations = s.totalFailedAllocations;
        full.total_gc_runs = s.totalGcRuns;
        full.total_gc_time_ns = s.totalGcTimeNs;
        const u32 callerSize = out->struct_size;
        std::memcpy(out, &full, std::min<usize>(callerSize, sizeof(full)));
        out->struct_size = callerSize;
        return SEMANTORYTA_OK;
    });
}

// --- 백엔드 ---------------------------------------------------------------------------------------------------

size_t semantoryta_backend_count(semantoryta_runtime* runtime) {
    if (runtime == nullptr || !runtime->rt) {
        return 0;
    }
    return runtime->rt->backends().size();
}

const char* semantoryta_backend_name(semantoryta_runtime* runtime, size_t index) {
    try {
        if (runtime == nullptr || !runtime->rt) {
            fail(SEMANTORYTA_ERROR_INVALID_ARGUMENT, "runtime is NULL");
            return nullptr;
        }
        const auto list = runtime->rt->backends();
        if (index >= list.size()) {
            fail(SEMANTORYTA_ERROR_NOT_FOUND, "backend index out of range");
            return nullptr;
        }
        return list[index]->info().name.c_str(); // 백엔드는 런타임이 사는 동안 산다
    } catch (...) {
        fail(SEMANTORYTA_ERROR_INTERNAL, "internal error");
        return nullptr;
    }
}

semantoryta_status semantoryta_backend_get_capabilities(semantoryta_runtime* runtime, const char* backend, uint64_t* out_bits) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(runtime != nullptr && runtime->rt && backend != nullptr && out_bits != nullptr,
                            "NULL argument");
        const IScriptBackend* b = runtime->rt->backend(backend);
        if (b == nullptr) {
            return fail(SEMANTORYTA_ERROR_NOT_FOUND, std::format("backend '{}' is not registered", backend));
        }
        *out_bits = b->capabilities().bits();
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_backend_register_plugin(semantoryta_runtime* runtime, const char* library_path) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(runtime != nullptr && runtime->rt && library_path != nullptr, "NULL argument");
        auto b = loadBackendPlugin(utf8Path(library_path));
        if (!b) {
            return fail(b.error());
        }
        if (auto r = runtime->rt->registerBackend(std::move(*b)); !r) {
            return fail(r.error());
        }
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_backend_validate_bytecode(semantoryta_runtime* runtime, const char* backend,
                                                         const uint8_t* data, size_t length) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(runtime != nullptr && runtime->rt && backend != nullptr, "NULL argument");
        SEMANTORYTA_REQUIRE(data != nullptr || length == 0, "data is NULL");
        const IScriptBackend* b = runtime->rt->backend(backend);
        if (b == nullptr) {
            return fail(SEMANTORYTA_ERROR_NOT_FOUND, std::format("backend '{}' is not registered", backend));
        }
        const std::string_view view(reinterpret_cast<const char*>(data), length);
        if (auto r = b->validateBytecode(view); !r) {
            return fail(r.error());
        }
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_function_register(semantoryta_runtime* runtime, const char* module, const char* name,
                                                 semantoryta_native_fn fn, void* user, const char* permission) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(runtime != nullptr && runtime->rt && module != nullptr && name != nullptr && fn != nullptr,
                            "NULL argument");
        if (runtime->rt->bindings().frozen()) {
            return fail(SEMANTORYTA_ERROR_INVALID_STATE, "native functions must be registered before the first context");
        }
        FunctionInfo info;
        info.name = name;
        info.qualified = std::string(module) + "." + name;
        info.variadic = true;
        info.returnType = "Any";
        info.doc = "C ABI function";
        if (permission != nullptr && permission[0] != '\0') {
            info.permission = permission;
        }
        runtime->rt->registerModule(module).rawFunction(
            name,
            [fn, user, qualified = info.qualified](CallContext&, std::span<const Value> args) -> Result<Value> {
                std::vector<semantoryta_value> holders;
                holders.reserve(args.size());
                for (const Value& a : args) {
                    holders.push_back(semantoryta_value{a});
                }
                std::vector<semantoryta_value*> ptrs;
                ptrs.reserve(holders.size());
                for (auto& h : holders) {
                    ptrs.push_back(&h);
                }
                semantoryta_value* result = nullptr;
                semantoryta_clear_error();
                const semantoryta_status st = fn(user, ptrs.data(), ptrs.size(), &result);
                std::unique_ptr<semantoryta_value> owned(result);
                if (st != SEMANTORYTA_OK) {
                    const auto code = st > 0 && st <= SEMANTORYTA_ERROR_INTERNAL ? static_cast<ErrorCode>(st)
                                                                                  : ErrorCode::NativeBindingError;
                    std::string msg = t_error.message.empty() ? std::format("{} failed ({})", qualified, st) : t_error.message;
                    return makeError(code, std::move(msg));
                }
                return owned ? std::move(owned->v) : Value();
            },
            std::move(info));
        return SEMANTORYTA_OK;
    });
}

// --- 컨텍스트 -------------------------------------------------------------------------------------------------

semantoryta_status semantoryta_context_create(semantoryta_runtime* runtime, const semantoryta_context_config* config,
                                              semantoryta_context** out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(runtime != nullptr && runtime->rt && out != nullptr, "NULL argument");
        *out = nullptr;
        semantoryta_context_config c{};
        if (auto st = read(config, c); st != SEMANTORYTA_OK) {
            return st;
        }
        SEMANTORYTA_REQUIRE(c.backend != nullptr, "config.backend is NULL");
        SEMANTORYTA_REQUIRE(c.trust <= SEMANTORYTA_TRUST_ISOLATED, "invalid trust level");
        const std::string name = c.name != nullptr ? c.name : "context";
        ContextConfig cfg = c.trust == SEMANTORYTA_TRUST_TRUSTED ? ContextConfig::trusted(name, c.backend)
                                                                 : ContextConfig::restricted(name, c.backend);
        cfg.trust = static_cast<TrustLevel>(c.trust);
        if (c.instruction_limit != 0) {
            cfg.limits.instructions = c.instruction_limit;
        }
        if (c.memory_limit != 0) {
            cfg.limits.memoryBytes = c.memory_limit;
        }
        if (c.wall_time_ms != 0) {
            cfg.limits.wallTimeMs = c.wall_time_ms;
        }
        if (c.stack_depth != 0) {
            cfg.limits.stackDepth = c.stack_depth;
        }
        cfg.deterministic = c.deterministic != 0;
        cfg.seed = c.seed;
        if (c.trust != SEMANTORYTA_TRUST_TRUSTED) {
            cfg.permissions = PermissionSet{};
        }
        for (size_t i = 0; i < c.permission_count; ++i) {
            SEMANTORYTA_REQUIRE(c.permissions != nullptr && c.permissions[i] != nullptr, "NULL permission");
            if (auto r = cfg.permissions.allow(c.permissions[i]); !r) {
                return fail(r.error());
            }
        }
        for (size_t i = 0; i < c.native_module_count; ++i) {
            SEMANTORYTA_REQUIRE(c.native_modules != nullptr && c.native_modules[i] != nullptr, "NULL module name");
            cfg.modules.nativeAllowlist.emplace_back(c.native_modules[i]);
        }
        if (c.module_root != nullptr) {
            cfg.modules.roots.push_back(ModuleRoot{"", utf8Path(c.module_root)});
        }
        auto ctx = runtime->rt->createContext(std::move(cfg));
        if (!ctx) {
            return fail(ctx.error());
        }
        *out = new semantoryta_context{runtime, (*ctx)->id()};
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_context_create_simple(semantoryta_runtime* runtime, const char* name, const char* backend,
                                                     uint32_t trust, semantoryta_context** out) {
    semantoryta_context_config c{};
    c.struct_size = sizeof(c);
    c.name = name;
    c.backend = backend;
    c.trust = trust;
    return semantoryta_context_create(runtime, &c, out);
}

void semantoryta_context_destroy(semantoryta_context* context) {
    try {
        if (context == nullptr) {
            return;
        }
        if (context->runtime != nullptr && context->runtime->rt) {
            (void)context->runtime->rt->destroyContext(context->id);
        }
        delete context;
    } catch (...) {
    }
}

void semantoryta_context_interrupt(semantoryta_context* context) {
    try {
        if (Context* c = resolve(context)) {
            c->interrupt();
        }
    } catch (...) {
    }
}

semantoryta_status semantoryta_context_collect_garbage(semantoryta_context* context) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(c, context);
        c->collectGarbage();
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_context_pause(semantoryta_context* context) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(c, context);
        if (auto r = c->pause(); !r) {
            return fail(r.error());
        }
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_context_resume(semantoryta_context* context) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(c, context);
        if (auto r = c->resumeExecution(); !r) {
            return fail(r.error());
        }
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_context_reset(semantoryta_context* context) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(c, context);
        if (auto r = c->reset(); !r) {
            return fail(r.error());
        }
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_context_get_memory_stats(semantoryta_context* context, semantoryta_memory_stats* out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(c, context);
        SEMANTORYTA_REQUIRE(out != nullptr && out->struct_size >= sizeof(u32), "out is NULL or struct_size is not set");
        const MemoryStats s = c->memoryStats();
        semantoryta_memory_stats full{};
        full.struct_size = sizeof(full);
        full.heap_bytes = s.heapBytes;
        full.peak_heap_bytes = s.peakHeapBytes;
        full.limit_bytes = s.limitBytes;
        full.allocations = s.allocations;
        full.deallocations = s.deallocations;
        full.failed_allocations = s.failedAllocations;
        full.gc_runs = s.gcRuns;
        full.gc_time_ns = s.gcTimeNs;
        const u32 callerSize = out->struct_size;
        std::memcpy(out, &full, std::min<usize>(callerSize, sizeof(full)));
        out->struct_size = callerSize;
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_context_get_execution_stats(semantoryta_context* context,
                                                           semantoryta_execution_stats* out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(c, context);
        SEMANTORYTA_REQUIRE(out != nullptr && out->struct_size >= sizeof(u32), "out is NULL or struct_size is not set");
        const ExecutionStats s = c->executionStats();
        semantoryta_execution_stats full{};
        full.struct_size = sizeof(full);
        full.calls = s.calls;
        full.instructions = s.instructions;
        full.last_instructions = s.lastInstructions;
        full.errors = s.errors;
        full.interrupts = s.interrupts;
        full.limit_violations = s.limitViolations;
        const u32 callerSize = out->struct_size;
        std::memcpy(out, &full, std::min<usize>(callerSize, sizeof(full)));
        out->struct_size = callerSize;
        return SEMANTORYTA_OK;
    });
}

// --- 스크립트 -------------------------------------------------------------------------------------------------

semantoryta_status semantoryta_script_load(semantoryta_context* context, const char* name, const char* code, size_t length,
                                           uint64_t* out_script) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(ctx, context);
        SEMANTORYTA_REQUIRE(name != nullptr && (code != nullptr || length == 0) && out_script != nullptr, "NULL argument");
        const std::string_view text(code != nullptr ? code : "", length);
        SEMANTORYTA_REQUIRE(utf8Ok(text), "script text is not valid UTF-8");
        auto r = ctx->load(ScriptSource::text(name, std::string(text)));
        if (!r) {
            return fail(r.error());
        }
        *out_script = *r;
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_script_load_file(semantoryta_context* context, const char* path, uint64_t* out_script) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(ctx, context);
        SEMANTORYTA_REQUIRE(path != nullptr && out_script != nullptr, "NULL argument");
        auto r = ctx->loadFile(utf8Path(path));
        if (!r) {
            return fail(r.error());
        }
        *out_script = *r;
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_script_compile(semantoryta_context* context, const char* name, const char* code, size_t length) {
    uint64_t id = 0;
    const semantoryta_status st = semantoryta_script_load(context, name, code, length, &id);
    if (st == SEMANTORYTA_OK) {
        (void)semantoryta_script_unload(context, id);
    }
    return st;
}

semantoryta_status semantoryta_script_execute(semantoryta_context* context, uint64_t script, semantoryta_value** result) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(ctx, context);
        return setResult(result, ctx->execute(script));
    });
}

semantoryta_status semantoryta_script_unload(semantoryta_context* context, uint64_t script) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(ctx, context);
        if (auto r = ctx->unload(script); !r) {
            return fail(r.error());
        }
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_script_reload(semantoryta_context* context, uint64_t script, const char* code, size_t length,
                                             uint64_t* out_new_script) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(ctx, context);
        SEMANTORYTA_REQUIRE(code != nullptr || length == 0, "NULL code");
        const ScriptSource* old = ctx->source(script);
        if (old == nullptr) {
            return fail(SEMANTORYTA_ERROR_INVALID_HANDLE, "unknown script id");
        }
        const std::string_view text(code != nullptr ? code : "", length);
        SEMANTORYTA_REQUIRE(utf8Ok(text), "script text is not valid UTF-8");
        ScriptSource next = *old;
        next.code = std::string(text);
        auto r = ctx->reload(script, next);
        if (!r) {
            return fail(r.error());
        }
        if (out_new_script != nullptr) {
            *out_new_script = r->newScript;
        }
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_function_invoke(semantoryta_context* context, const char* path, semantoryta_value* const* args,
                                               size_t count, semantoryta_value** result) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(ctx, context);
        SEMANTORYTA_REQUIRE(path != nullptr && (args != nullptr || count == 0), "NULL argument");
        std::vector<Value> argv;
        argv.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            argv.push_back(args[i] != nullptr ? args[i]->v : Value());
        }
        return setResult(result, ctx->call(path, argv));
    });
}

semantoryta_status semantoryta_global_get(semantoryta_context* context, const char* name, semantoryta_value** out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(ctx, context);
        SEMANTORYTA_REQUIRE(name != nullptr && out != nullptr, "NULL argument");
        return setResult(out, ctx->global(name));
    });
}

semantoryta_status semantoryta_global_set(semantoryta_context* context, const char* name, const semantoryta_value* value) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_CONTEXT(ctx, context);
        SEMANTORYTA_REQUIRE(name != nullptr, "NULL name");
        if (auto r = ctx->setGlobal(name, value != nullptr ? value->v : Value()); !r) {
            return fail(r.error());
        }
        return SEMANTORYTA_OK;
    });
}

// --- 값 -------------------------------------------------------------------------------------------------------

semantoryta_value* semantoryta_value_create_null(void) {
    return guardedValue([] { return wrap(Value()); });
}
semantoryta_value* semantoryta_value_create(void) {
    return semantoryta_value_create_null();
}
semantoryta_value* semantoryta_value_create_bool(int32_t value) {
    return guardedValue([&] { return wrap(Value(value != 0)); });
}
semantoryta_value* semantoryta_value_create_int(int64_t value) {
    return guardedValue([&] { return wrap(Value(static_cast<i64>(value))); });
}
semantoryta_value* semantoryta_value_create_uint(uint64_t value) {
    return guardedValue([&] { return wrap(Value(static_cast<u64>(value))); });
}
semantoryta_value* semantoryta_value_create_double(double value) {
    return guardedValue([&] { return wrap(Value(static_cast<f64>(value))); });
}
semantoryta_value* semantoryta_value_create_string(const char* text, size_t length) {
    return guardedValue([&]() -> semantoryta_value* {
        if (text == nullptr && length != 0) {
            fail(SEMANTORYTA_ERROR_INVALID_ARGUMENT, "NULL text");
            return nullptr;
        }
        const std::string_view s(text != nullptr ? text : "", length);
        if (!utf8Ok(s)) {
            fail(SEMANTORYTA_ERROR_INVALID_ARGUMENT, "string is not valid UTF-8");
            return nullptr;
        }
        return wrap(Value(s));
    });
}
semantoryta_value* semantoryta_value_create_bytes(const uint8_t* data, size_t length) {
    return guardedValue([&]() -> semantoryta_value* {
        if (data == nullptr && length != 0) {
            fail(SEMANTORYTA_ERROR_INVALID_ARGUMENT, "NULL data");
            return nullptr;
        }
        return wrap(Value::bytes(std::span<const u8>(data, length)));
    });
}
semantoryta_value* semantoryta_value_create_array(void) {
    return guardedValue([] { return wrap(Value::array()); });
}
semantoryta_value* semantoryta_value_create_map(void) {
    return guardedValue([] { return wrap(Value::map()); });
}
semantoryta_value* semantoryta_value_clone(const semantoryta_value* value) {
    return guardedValue([&] { return wrap(value != nullptr ? value->v : Value()); });
}
void semantoryta_value_destroy(semantoryta_value* value) {
    delete value;
}

uint32_t semantoryta_value_type(const semantoryta_value* value) {
    return value != nullptr ? static_cast<uint32_t>(value->v.type()) : static_cast<uint32_t>(SEMANTORYTA_VALUE_NULL);
}

semantoryta_status semantoryta_value_as_bool(const semantoryta_value* value, int32_t* out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(value != nullptr && out != nullptr, "NULL argument");
        auto r = value->v.toBool();
        if (!r) {
            return fail(r.error());
        }
        *out = *r ? 1 : 0;
        return SEMANTORYTA_OK;
    });
}
semantoryta_status semantoryta_value_as_int(const semantoryta_value* value, int64_t* out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(value != nullptr && out != nullptr, "NULL argument");
        auto r = value->v.toInt64();
        if (!r) {
            return fail(r.error());
        }
        *out = *r;
        return SEMANTORYTA_OK;
    });
}
semantoryta_status semantoryta_value_as_uint(const semantoryta_value* value, uint64_t* out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(value != nullptr && out != nullptr, "NULL argument");
        auto r = value->v.toUInt64();
        if (!r) {
            return fail(r.error());
        }
        *out = *r;
        return SEMANTORYTA_OK;
    });
}
semantoryta_status semantoryta_value_as_double(const semantoryta_value* value, double* out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(value != nullptr && out != nullptr, "NULL argument");
        auto r = value->v.toDouble();
        if (!r) {
            return fail(r.error());
        }
        *out = *r;
        return SEMANTORYTA_OK;
    });
}
semantoryta_status semantoryta_value_as_string(const semantoryta_value* value, const char** out_data, size_t* out_length) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(value != nullptr && out_data != nullptr, "NULL argument");
        const std::string* s = value->v.string();
        if (s == nullptr) {
            return fail(SEMANTORYTA_ERROR_TYPE, std::format("expected String, got {}", value->v.typeName()));
        }
        *out_data = s->c_str();
        if (out_length != nullptr) {
            *out_length = s->size();
        }
        return SEMANTORYTA_OK;
    });
}
semantoryta_status semantoryta_value_as_bytes(const semantoryta_value* value, const uint8_t** out_data, size_t* out_length) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(value != nullptr && out_data != nullptr && out_length != nullptr, "NULL argument");
        const std::vector<u8>* b = value->v.byteBuffer();
        if (b == nullptr) {
            return fail(SEMANTORYTA_ERROR_TYPE, std::format("expected Bytes, got {}", value->v.typeName()));
        }
        *out_data = b->data();
        *out_length = b->size();
        return SEMANTORYTA_OK;
    });
}

size_t semantoryta_value_size(const semantoryta_value* value) {
    return value != nullptr ? value->v.size() : 0;
}

semantoryta_status semantoryta_value_array_get(const semantoryta_value* array, size_t index, semantoryta_value** out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(array != nullptr && out != nullptr, "NULL argument");
        const Value::Array* a = array->v.arrayItems();
        if (a == nullptr) {
            return fail(SEMANTORYTA_ERROR_TYPE, std::format("expected Array, got {}", array->v.typeName()));
        }
        if (index >= a->size()) {
            return fail(SEMANTORYTA_ERROR_NOT_FOUND, "array index out of range");
        }
        *out = wrap((*a)[index]);
        return SEMANTORYTA_OK;
    });
}
semantoryta_status semantoryta_value_array_push(semantoryta_value* array, const semantoryta_value* item) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(array != nullptr, "NULL array");
        if (auto r = array->v.push(item != nullptr ? item->v : Value()); !r) {
            return fail(r.error());
        }
        return SEMANTORYTA_OK;
    });
}
semantoryta_status semantoryta_value_map_get(const semantoryta_value* map, const char* key, semantoryta_value** out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(map != nullptr && key != nullptr && out != nullptr, "NULL argument");
        if (!map->v.isMap()) {
            return fail(SEMANTORYTA_ERROR_TYPE, std::format("expected Map, got {}", map->v.typeName()));
        }
        const Value* v = map->v.get(std::string_view(key));
        if (v == nullptr) {
            return fail(SEMANTORYTA_ERROR_NOT_FOUND, std::format("key '{}' not found", key));
        }
        *out = wrap(*v);
        return SEMANTORYTA_OK;
    });
}
semantoryta_status semantoryta_value_map_set(semantoryta_value* map, const char* key, const semantoryta_value* value) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(map != nullptr && key != nullptr, "NULL argument");
        SEMANTORYTA_REQUIRE(utf8Ok(key), "key is not valid UTF-8");
        if (auto r = map->v.set(Value(key), value != nullptr ? value->v : Value()); !r) {
            return fail(r.error());
        }
        return SEMANTORYTA_OK;
    });
}

semantoryta_status semantoryta_value_to_json(const semantoryta_value* value, char** out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(value != nullptr && out != nullptr, "NULL argument");
        auto r = toJson(value->v);
        if (!r) {
            return fail(r.error());
        }
        *out = dupString(*r);
        return SEMANTORYTA_OK;
    });
}
semantoryta_status semantoryta_value_from_json(const char* json, size_t length, semantoryta_value** out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE((json != nullptr || length == 0) && out != nullptr, "NULL argument");
        return setResult(out, parseJson(std::string_view(json != nullptr ? json : "", length)));
    });
}
semantoryta_status semantoryta_value_to_display_string(const semantoryta_value* value, char** out) {
    return guarded([&]() -> semantoryta_status {
        SEMANTORYTA_REQUIRE(out != nullptr, "NULL argument");
        *out = dupString(value != nullptr ? value->v.toDisplayString() : "null");
        return SEMANTORYTA_OK;
    });
}

} // extern "C"
