// Lua 5.4 백엔드 구현. 공개 설명은 include/semantoryta/backends/lua/LuaBackend.hpp, docs/BACKENDS.md.
//
// 구조:
//   LuaBackend  — IScriptBackend (정보 · Capability)
//   LuaContext  — IBackendContext + IDebugInspector. lua_State 하나 (전용 할당자 · 훅)
//
// lua_State 의 extra space (LUA_EXTRASPACE = 포인터 크기) 에 LuaContext* 를 둔다 — 새 스레드 (코루틴) 는 주 스레드의
// extra space 를 복사하므로 어느 스레드에서든 컨텍스트를 찾는다.
//
// 오류 처리: Lua 는 C++ 로 컴파일되어 lua_error 가 C++ 예외를 던진다. 이 파일의 C 함수 (트램펄린) 안에서 lua_error 를
// 부르면 그 함수의 C++ 지역 객체 소멸자가 실행된다. 이 파일 밖으로 C++ 예외를 내보내지 않는다 (모든 진입이 lua_pcall ·
// lua_resume 아래에서 일어난다).

#include <semantoryta/backends/lua/LuaBackend.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <format>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include <semantoryta/binding/Binding.hpp>
#include <semantoryta/binding/ObjectRegistry.hpp>
#include <semantoryta/debugger/Debugger.hpp>
#include <semantoryta/profiler/Profiler.hpp>
#include <semantoryta/serialization/Json.hpp>
#include <semantoryta/serialization/ValueSerializer.hpp>
#include <semantoryta/type/TypeRegistry.hpp>
#include <array>
#include <unordered_set>

#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"

namespace semantoryta::backends::lua {
namespace {

constexpr const char* kBackendName = "lua";
constexpr const char* kObjectMetaPrefix = "semantoryta.class:";
constexpr const char* kOpaqueMeta = "semantoryta.value";
constexpr const char* kForeignMeta = "semantoryta.foreign_function";
constexpr int kDefaultHookCount = 1000;

static_assert(LUA_EXTRASPACE >= sizeof(void*), "LuaContext pointer must fit in LUA_EXTRASPACE");

enum class Trip : u8 { None, Instructions, Timeout, Interrupt, Depth, DebuggerStop };

struct ObjectBox {
    ObjectRef ref;
};
struct OpaqueBox {
    Value value;
};
struct ForeignBox {
    FunctionRef fn;
};

std::string chunkNameOf(std::string_view source) {
    if (!source.empty() && (source.front() == '@' || source.front() == '=')) {
        return std::string(source.substr(1));
    }
    return std::string(source);
}

// "name:12: message" → 위치 + 메시지
SourceLocation parseLocation(std::string_view msg, std::string* rest) {
    SourceLocation loc;
    for (usize i = 0; i < msg.size(); ++i) {
        if (msg[i] != ':') {
            continue;
        }
        usize j = i + 1;
        u32 line = 0;
        while (j < msg.size() && msg[j] >= '0' && msg[j] <= '9' && line < 100000000u) {
            line = line * 10u + static_cast<u32>(msg[j] - '0');
            ++j;
        }
        if (j > i + 1 && j < msg.size() && msg[j] == ':') {
            loc.file = std::string(msg.substr(0, i));
            loc.line = line;
            if (rest != nullptr) {
                usize k = j + 1;
                while (k < msg.size() && msg[k] == ' ') {
                    ++k;
                }
                *rest = std::string(msg.substr(k));
            }
            return loc;
        }
    }
    if (rest != nullptr) {
        *rest = std::string(msg);
    }
    return loc;
}

class LuaContext;

LuaContext* contextOf(lua_State* L) noexcept {
    LuaContext* p = nullptr;
    std::memcpy(&p, lua_getextraspace(L), sizeof(p));
    return p;
}

// ---------------------------------------------------------------------------------------------------------------

class LuaContext final : public IBackendContext, public IDebugInspector {
public:
    LuaContext(IHostBridge& host, const BackendInfo& info) : m_host(host), m_info(info) {}
    ~LuaContext() override {
        if (m_L != nullptr) {
            lua_close(m_L);
            m_L = nullptr;
        }
    }
    LuaContext(const LuaContext&) = delete;
    LuaContext& operator=(const LuaContext&) = delete;

    Result<> open();

    // --- IBackendContext ---
    Result<ScriptId> load(const ScriptSource& source) override;
    Result<Value> execute(ScriptId script) override;
    Result<> unload(ScriptId script) override;
    Result<FunctionRef> findFunction(std::string_view path) override;
    Result<Value> invoke(const FunctionRef& fn, std::span<const Value> args) override;
    void releaseFunction(const FunctionRef& fn) override;
    Result<Value> getGlobal(std::string_view name) override;
    Result<> setGlobal(std::string_view name, const Value& value) override;
    Result<InstanceHandle> createInstance(ScriptId script, const Value& args) override;
    bool hasMethod(InstanceHandle instance, std::string_view method) override;
    Result<Value> callMethod(InstanceHandle instance, std::string_view method, std::span<const Value> args) override;
    void destroyInstance(InstanceHandle instance) override;
    Result<CoroutineId> createCoroutine(const FunctionRef& fn) override;
    Result<CoroutineStep> resumeCoroutine(CoroutineId co, std::span<const Value> args) override;
    void destroyCoroutine(CoroutineId co) override;
    void interrupt() noexcept override { m_interrupt.store(true, std::memory_order_release); }
    void collectGarbage() override {
        if (m_L != nullptr && m_entryDepth == 0) {
            const auto t0 = std::chrono::steady_clock::now();
            lua_gc(m_L, LUA_GCCOLLECT);
            const auto dt = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0);
            ++m_gcRuns;
            m_gcTimeNs += static_cast<u64>(dt.count());
        }
    }
    Result<> applyGcPolicy(const GcPolicy& policy) override {
        if (m_L == nullptr) {
            return makeError(ErrorCode::InvalidState, "Lua state is not open");
        }
        switch (policy.mode) {
        case GcMode::Manual:
            lua_gc(m_L, LUA_GCSTOP);
            break;
        case GcMode::Incremental:
            lua_gc(m_L, LUA_GCRESTART);
            lua_gc(m_L, LUA_GCINC, static_cast<int>(policy.pause), static_cast<int>(policy.stepMultiplier),
                   static_cast<int>(policy.stepSizeLog2));
            break;
        case GcMode::Generational:
            lua_gc(m_L, LUA_GCRESTART);
            lua_gc(m_L, LUA_GCGEN, 20, 100);
            break;
        case GcMode::Auto:
            lua_gc(m_L, LUA_GCRESTART);
            break;
        }
        return {};
    }
    Result<> gcStep(u32 stepKb) override {
        if (m_L == nullptr) {
            return makeError(ErrorCode::InvalidState, "Lua state is not open");
        }
        if (m_entryDepth != 0) {
            return makeError(ErrorCode::InvalidState, "cannot run gcStep while Lua is executing");
        }
        const auto t0 = std::chrono::steady_clock::now();
        lua_gc(m_L, LUA_GCSTEP, static_cast<int>(stepKb));
        const auto dt = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0);
        ++m_gcRuns;
        m_gcTimeNs += static_cast<u64>(dt.count());
        return {};
    }
    [[nodiscard]] MemoryStats memoryStats() const override {
        MemoryStats s;
        s.heapBytes = m_heap;
        s.peakHeapBytes = m_peak;
        s.limitBytes = m_memLimit;
        s.allocations = m_allocations;
        s.failedAllocations = m_failedAllocations;
        s.deallocations = m_deallocations;
        s.gcRuns = m_gcRuns;
        s.gcTimeNs = m_gcTimeNs;
        return s;
    }
    [[nodiscard]] ExecutionStats executionStats() const override { return m_stats; }
    Result<> attachDebugger(DebugSession* session) override {
        m_debug = session;
        return {};
    }
    Result<std::string> dumpBytecode(ScriptId script, bool stripDebugInfo) override;
    Result<> clearModuleCache(std::string_view canonicalName) override;
    Result<std::string> saveSnapshot() override;
    Result<> restoreSnapshot(std::string_view blob) override;
    Result<> resetDeterministicState(u64 seed) override;
    void setDeterministicTime(f64 seconds) noexcept override { m_deterministicTime = seconds; }

    // --- IDebugInspector (멈춘 동안만 유효) ---
    [[nodiscard]] std::vector<DebugFrame> callStack() const override;
    [[nodiscard]] std::vector<DebugVariable> locals(u32 level) const override;
    [[nodiscard]] std::vector<DebugVariable> upvalues(u32 level) const override;
    [[nodiscard]] Result<Value> global(std::string_view name) const override;
    Result<Value> evaluate(u32 level, std::string_view expression) override;
    [[nodiscard]] std::string_view errorMessage() const override { return m_stopError; }

    // --- Lua 쪽 진입점 (static 트램펄린이 부른다) ---
    static void* allocate(void* ud, void* ptr, size_t osize, size_t nsize) noexcept;
    static void hook(lua_State* L, lua_Debug* ar);
    static int nativeTrampoline(lua_State* L);
    static int foreignCall(lua_State* L);
    static int messageHandler(lua_State* L);
    static int luaPrint(lua_State* L);
    static int luaRequire(lua_State* L);
    static int luaPublish(lua_State* L);
    static int luaSubscribe(lua_State* L);
    static int luaUnsubscribe(lua_State* L);
    static int luaTime(lua_State* L);
    void raiseResult(lua_State* L, const Error& e);
    static int luaLoad(lua_State* L);
    static int luaCollectGarbage(lua_State* L);
    static int objectIndex(lua_State* L);
    static int objectNewIndex(lua_State* L);
    static int objectGc(lua_State* L);
    static int objectEq(lua_State* L);
    static int objectToString(lua_State* L);
    static int opaqueGc(lua_State* L);
    static int opaqueIndex(lua_State* L);
    static int opaqueEq(lua_State* L);
    static int opaqueToString(lua_State* L);
    static int foreignGc(lua_State* L);
    static int callMethodHelper(lua_State* L);
    static int hasMethodHelper(lua_State* L);
    static int newInstanceHelper(lua_State* L);

private:
    // --- 값 변환 ---
    struct ConvertState {
        std::vector<const void*> visiting;
        bool lenient = false; // 변환할 수 없는 값을 설명 문자열로 (실행 결과 · 디버거)
        u32 maxDepth = 64;
    };
    Result<Value> toValue(lua_State* L, int idx, ConvertState& st, u32 depth);
    Result<Value> toValue(lua_State* L, int idx, bool lenient = false) {
        ConvertState st;
        st.lenient = lenient;
        st.maxDepth = m_host.policy().limits.valueDepth == 0 ? 64u : m_host.policy().limits.valueDepth;
        return toValue(L, idx, st, 0);
    }
    Result<> push(lua_State* L, const Value& v, u32 depth = 0);
    void pushObject(lua_State* L, const ObjectRef& ref);
    void pushOpaque(lua_State* L, const Value& v);
    void pushModuleTable(lua_State* L, const NativeModule& m);
    void pushClassTable(lua_State* L, const ClassBinding& c);
    void pushEnumTable(lua_State* L, TypeId id);
    void pushNativeFunction(lua_State* L, const NativeFunction& fn);
    void ensureClassMeta(lua_State* L, const ClassBinding& c);
    u64 registerFunction(lua_State* L, int idx);

    // --- 진입 (명령 · 시간 한도, 훅, 오류 변환) ---
    void beginEntry(lua_State* T);
    void endEntry();
    void installHooks(lua_State* T);
    Error makeLuaError(lua_State* T, int status);
    Result<Value> collectResults(lua_State* L, int base, int count);
    // T 위 [함수, 인자...] (nargs 개) 를 보호 호출. 성공하면 결과들이 스택에 (nres = 개수)
    int protectedCall(lua_State* T, int nargs, int& nres);
    void raise(lua_State* L, std::string message);

    // 훅 처리
    void onCount(lua_State* L);
    void onCall(lua_State* L, lua_Debug* ar);
    void onReturn();
    void onLine(lua_State* L, lua_Debug* ar);
    void checkTripAndRaise(lua_State* L);
    [[noreturn]] void tripAndRaise(lua_State* L, Trip t);
    u32 stackDepth(lua_State* L) const;

    void openLibraries();
    void exposeGlobals();

    IHostBridge& m_host;
    const BackendInfo& m_info;
    lua_State* m_L = nullptr;

    // 메모리
    CustomAllocator m_allocator;
    u64 m_heap = 0;
    u64 m_peak = 0;
    u64 m_memLimit = 0;
    u64 m_allocations = 0;
    u64 m_deallocations = 0;
    u64 m_failedAllocations = 0;
    u64 m_gcRuns = 0;
    u64 m_gcTimeNs = 0;
    bool m_memoryRefused = false;

    // 실행
    std::atomic<bool> m_interrupt{false};
    Trip m_trip = Trip::None;
    u64 m_instructions = 0;
    u64 m_instrLimit = 0;
    u32 m_depthLimit = 0;
    u32 m_callDepth = 0;
    int m_hookCount = kDefaultHookCount;
    bool m_hasDeadline = false;
    std::chrono::steady_clock::time_point m_deadline{};
    u32 m_entryDepth = 0;
    f64 m_deterministicTime = 0.0;
    u64 m_seed = 0;
    std::chrono::steady_clock::time_point m_createdAt{std::chrono::steady_clock::now()};
    ExecutionStats m_stats;
    std::optional<Error> m_nativeError;
    std::vector<StackFrame> m_lastStack;

    // 프로파일러 (진입 동안)
    Profiler* m_profiler = nullptr;
    u32 m_profDepth = 0;

    // 디버거
    DebugSession* m_debug = nullptr;
    lua_State* m_stopL = nullptr;
    std::string m_stopError;
    bool m_inDebugStop = false;

    // 스크립트 · 참조
    struct Script {
        int chunk = LUA_NOREF;
        int result = LUA_NOREF;
        std::string name;
    };
    std::unordered_map<ScriptId, Script> m_scripts;
    ScriptId m_nextScript = 1;
    std::unordered_map<u64, int> m_functions;
    u64 m_nextFunction = 1;
    std::unordered_map<InstanceHandle, int> m_instances;
    InstanceHandle m_nextInstance = 1;
    struct Coroutine {
        lua_State* thread = nullptr;
        int ref = LUA_NOREF;
        bool dead = false;
    };
    std::unordered_map<CoroutineId, Coroutine> m_coroutines;
    CoroutineId m_nextCoroutine = 1;
    int m_loadedRef = LUA_NOREF; // require 캐시 (정규 이름 → 모듈 값)
};

// ---------------------------------------------------------------------------------------------------------------
// 할당자 · 훅

void* LuaContext::allocate(void* ud, void* ptr, size_t osize, size_t nsize) noexcept {
    auto* self = static_cast<LuaContext*>(ud);
    const u64 old = ptr != nullptr ? static_cast<u64>(osize) : 0;
    if (nsize == 0) {
        if (ptr != nullptr) {
            self->m_heap -= old;
            ++self->m_deallocations;
            if (self->m_allocator) {
                (void)self->m_allocator.reallocFn(self->m_allocator.userData, ptr, old, 0);
            } else {
                std::free(ptr);
            }
        }
        return nullptr;
    }
    if (self->m_memLimit != 0 && nsize > old && self->m_heap - old + nsize > self->m_memLimit) {
        // 거절 — Lua 는 비상 GC 후 한 번 더 시도하고, 그래도 실패하면 메모리 오류를 던진다
        ++self->m_failedAllocations;
        self->m_memoryRefused = true;
        return nullptr;
    }
    void* p = self->m_allocator
                  ? self->m_allocator.reallocFn(self->m_allocator.userData, ptr, old, nsize)
                  : std::realloc(ptr, nsize);
    if (p == nullptr) {
        ++self->m_failedAllocations;
        return nullptr;
    }
    self->m_heap = self->m_heap - old + nsize;
    self->m_peak = std::max(self->m_peak, self->m_heap);
    ++self->m_allocations;
    return p;
}

void LuaContext::hook(lua_State* L, lua_Debug* ar) {
    LuaContext* self = contextOf(L);
    switch (ar->event) {
    case LUA_HOOKCOUNT:
        self->onCount(L);
        break;
    case LUA_HOOKCALL:
    case LUA_HOOKTAILCALL:
        self->onCall(L, ar);
        break;
    case LUA_HOOKRET:
        self->onReturn();
        break;
    case LUA_HOOKLINE:
        self->onLine(L, ar);
        break;
    default:
        break;
    }
}

void LuaContext::tripAndRaise(lua_State* L, Trip t) {
    if (m_trip == Trip::None) {
        m_trip = t;
        ++m_stats.limitViolations;
        if (t == Trip::Interrupt || t == Trip::DebuggerStop) {
            ++m_stats.interrupts;
        }
    }
    // 이 호출이 끝날 때까지 매 명령 다시 던진다 (pcall 로 삼켜도 다음 명령에서 또)
    lua_sethook(L, &LuaContext::hook, lua_gethookmask(L) | LUA_MASKCOUNT, 1);
    const char* msg = "execution stopped";
    switch (m_trip) {
    case Trip::Instructions:
        msg = "instruction limit exceeded";
        break;
    case Trip::Timeout:
        msg = "execution time limit exceeded";
        break;
    case Trip::Interrupt:
        msg = "execution interrupted";
        break;
    case Trip::Depth:
        msg = "call depth limit exceeded";
        break;
    case Trip::DebuggerStop:
        msg = "execution stopped by debugger";
        break;
    case Trip::None:
        break;
    }
    luaL_error(L, "%s", msg);
    std::abort(); // luaL_error 는 돌아오지 않는다
}

void LuaContext::checkTripAndRaise(lua_State* L) {
    if (m_trip != Trip::None) {
        tripAndRaise(L, m_trip);
    }
}

void LuaContext::onCount(lua_State* L) {
    if (m_entryDepth == 0) {
        return;
    }
    checkTripAndRaise(L);
    m_instructions += static_cast<u64>(m_hookCount);
    if (m_interrupt.load(std::memory_order_acquire)) {
        tripAndRaise(L, Trip::Interrupt);
    }
    if (m_instrLimit != 0 && m_instructions > m_instrLimit) {
        tripAndRaise(L, Trip::Instructions);
    }
    if (m_hasDeadline && std::chrono::steady_clock::now() >= m_deadline) {
        tripAndRaise(L, Trip::Timeout);
    }
}

u32 LuaContext::stackDepth(lua_State* L) const {
    lua_Debug ar;
    u32 d = 0;
    while (lua_getstack(L, static_cast<int>(d), &ar) != 0) {
        ++d;
    }
    return d;
}

void LuaContext::onCall(lua_State* L, lua_Debug* ar) {
    if (m_entryDepth == 0) {
        return;
    }
    checkTripAndRaise(L);
    if (m_depthLimit != 0) {
        if (ar->event != LUA_HOOKTAILCALL) {
            ++m_callDepth;
        }
        if (m_callDepth > m_depthLimit) {
            // pcall 언와인드 후 드리프트 방지를 위해 한도 도달 시에만 실제 스택 깊이를 확인한다
            lua_Debug probe;
            if (lua_getstack(L, static_cast<int>(m_depthLimit), &probe) != 0) {
                tripAndRaise(L, Trip::Depth);
            }
            m_callDepth = stackDepth(L);
        }
    }
    if (m_profiler != nullptr) {
        if (ar->event == LUA_HOOKTAILCALL && m_profDepth > 0) {
            m_profiler->leave();
            --m_profDepth;
        }
        if (lua_getinfo(L, "nS", ar) != 0) {
            std::string name = ar->name != nullptr ? std::string(ar->name)
                                                   : (std::strcmp(ar->what, "main") == 0 ? "<main>" : "<anonymous>");
            if (std::strcmp(ar->what, "C") != 0) {
                name += std::format(" ({}:{})", chunkNameOf(ar->source), ar->linedefined);
            }
            m_profiler->enter(name, ProfileCategory::ScriptFunction);
            ++m_profDepth;
        }
    }
}

void LuaContext::onReturn() {
    if (m_callDepth > 0) {
        --m_callDepth;
    }
    if (m_profiler != nullptr && m_profDepth > 0) {
        m_profiler->leave();
        --m_profDepth;
    }
}

void LuaContext::onLine(lua_State* L, lua_Debug* ar) {
    if (m_debug == nullptr || m_entryDepth == 0 || m_inDebugStop) {
        return;
    }
    checkTripAndRaise(L);
    if (!m_debug->hasLineBreakpoints() && !m_debug->stepping()) {
        return;
    }
    if (lua_getinfo(L, "Sl", ar) == 0) {
        return;
    }
    const std::string file = chunkNameOf(ar->source);
    const u32 line = ar->currentline < 0 ? 0u : static_cast<u32>(ar->currentline);
    const u32 depth = stackDepth(L);
    DebugSession::StopDecision d = m_debug->shouldStop(file, line, depth);
    if (!d.stop) {
        return;
    }
    m_stopL = L;
    m_inDebugStop = true;
    const Breakpoint* bp = d.breakpoint ? &*d.breakpoint : nullptr;
    if (bp != nullptr) {
        if (!bp->condition.empty()) {
            auto cond = evaluate(0, bp->condition);
            if (!cond || cond->isNull() || (cond->type() == ValueType::Bool && !cond->toBool().value_or(false))) {
                m_inDebugStop = false;
                m_stopL = nullptr;
                return;
            }
        }
        if (!m_debug->registerHit(bp->id)) {
            m_inDebugStop = false;
            m_stopL = nullptr;
            return;
        }
        if (!bp->logMessage.empty()) {
            if (IDebugListener* l = m_debug->listener()) {
                l->onLog(*bp, bp->logMessage);
            }
            m_inDebugStop = false;
            m_stopL = nullptr;
            return;
        }
    }
    StepAction action = StepAction::Continue;
    if (IDebugListener* l = m_debug->listener()) {
        action = l->onStop(d.reason, bp, *this);
    }
    m_debug->applyAction(action, depth);
    m_inDebugStop = false;
    m_stopL = nullptr;
    if (action == StepAction::Stop) {
        tripAndRaise(L, Trip::DebuggerStop);
    }
}

void LuaContext::installHooks(lua_State* T) {
    int mask = LUA_MASKCOUNT;
    if (m_depthLimit != 0 || m_profiler != nullptr) {
        mask |= LUA_MASKCALL | LUA_MASKRET;
    }
    if (m_debug != nullptr) {
        mask |= LUA_MASKLINE;
    }
    lua_sethook(T, &LuaContext::hook, mask, m_hookCount);
}

void LuaContext::beginEntry(lua_State* T) {
    if (m_entryDepth == 0) {
        const ContextPolicy& p = m_host.policy();
        m_trip = Trip::None;
        m_interrupt.store(false, std::memory_order_release);
        m_instructions = 0;
        m_instrLimit = p.limits.instructions;
        m_depthLimit = p.limits.stackDepth;
        m_callDepth = 0;
        m_hookCount = kDefaultHookCount;
        if (m_instrLimit != 0 && m_instrLimit < static_cast<u64>(m_hookCount)) {
            m_hookCount = static_cast<int>(std::max<u64>(1, m_instrLimit));
        }
        m_hasDeadline = p.limits.wallTimeMs != 0;
        if (m_hasDeadline) {
            m_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(p.limits.wallTimeMs);
        }
        m_profiler = m_host.profiler();
        m_profDepth = 0;
        m_nativeError.reset();
        m_memoryRefused = false;
        m_lastStack.clear();
    }
    installHooks(T);
    ++m_entryDepth;
    ++m_stats.calls;
}

void LuaContext::endEntry() {
    --m_entryDepth;
    if (m_entryDepth == 0) {
        m_stats.instructions += m_instructions;
        m_stats.lastInstructions = m_instructions;
        if (m_profiler != nullptr) {
            while (m_profDepth > 0) { // 오류로 풀린 프레임 (return 훅이 불리지 않음)
                m_profiler->leave();
                --m_profDepth;
            }
        }
        m_profiler = nullptr;
        // 다음 진입까지 훅을 가볍게 (인터럽트 · 한도는 진입 때 다시 건다)
        lua_sethook(m_L, &LuaContext::hook, LUA_MASKCOUNT, kDefaultHookCount);
    }
}

int LuaContext::messageHandler(lua_State* L) {
    LuaContext* self = contextOf(L);
    // 스택 추적 (오류 자리부터)
    self->m_lastStack.clear();
    lua_Debug ar;
    for (int level = 1; level < 64 && lua_getstack(L, level, &ar) != 0; ++level) {
        if (lua_getinfo(L, "Snl", &ar) == 0) {
            break;
        }
        if (std::strcmp(ar.what, "C") == 0 && ar.name == nullptr) {
            continue;
        }
        StackFrame f;
        f.function = ar.name != nullptr ? ar.name : (std::strcmp(ar.what, "main") == 0 ? "<main>" : "");
        f.location.file = chunkNameOf(ar.source);
        f.location.line = ar.currentline < 0 ? 0u : static_cast<u32>(ar.currentline);
        self->m_lastStack.push_back(std::move(f));
    }
    if (lua_type(L, 1) != LUA_TSTRING) {
        luaL_tolstring(L, 1, nullptr); // 오류 객체를 문자열로
        lua_replace(L, 1);
    }
    // 예외 중단점
    if (self->m_debug != nullptr && self->m_debug->breakOnException() && !self->m_inDebugStop &&
        self->m_trip == Trip::None) {
        if (IDebugListener* l = self->m_debug->listener()) {
            self->m_stopL = L;
            self->m_stopError = lua_tostring(L, 1);
            self->m_inDebugStop = true;
            const StepAction a = l->onStop(StopReason::Exception, nullptr, *self);
            self->m_debug->applyAction(a, self->stackDepth(L));
            self->m_inDebugStop = false;
            self->m_stopL = nullptr;
        }
    }
    lua_settop(L, 1);
    return 1;
}

int LuaContext::protectedCall(lua_State* T, int nargs, int& nres) {
    const int fnIndex = lua_gettop(T) - nargs;
    lua_pushcfunction(T, &LuaContext::messageHandler);
    lua_insert(T, fnIndex);
    beginEntry(T);
    int status = lua_pcall(T, nargs, LUA_MULTRET, fnIndex);
    endEntry();
    if (status == LUA_OK && m_trip != Trip::None) {
        // 한도가 코루틴 안 (또는 pcall 안) 에서 걸리고 바깥 코드가 그 오류를 삼킨 채 끝났다 — 결과를 버리고 실패로
        lua_settop(T, fnIndex);
        lua_pushstring(T, "execution stopped (limit reached in a nested call)");
        status = LUA_ERRRUN;
    }
    lua_remove(T, fnIndex); // 메시지 처리기
    nres = status == LUA_OK ? lua_gettop(T) - fnIndex + 1 : 0;
    return status;
}

Error LuaContext::makeLuaError(lua_State* T, int status) {
    Error e;
    e.backend = kBackendName;
    std::string raw;
    if (lua_gettop(T) > 0) {
        size_t len = 0;
        const char* s = lua_tolstring(T, -1, &len);
        raw = s != nullptr ? std::string(s, len) : std::string("(error object is not a string)");
        lua_pop(T, 1);
    }
    std::string rest;
    e.location = parseLocation(raw, &rest);
    e.message = raw;
    e.stack = std::move(m_lastStack);
    m_lastStack.clear();
    ++m_stats.errors;
    switch (m_trip) {
    case Trip::Instructions:
        e.code = ErrorCode::InstructionLimitExceeded;
        e.message = std::format("instruction limit exceeded ({} instructions)", m_instrLimit);
        return e;
    case Trip::Timeout:
        e.code = ErrorCode::ExecutionTimeout;
        e.message = std::format("execution time limit exceeded ({} ms)", m_host.policy().limits.wallTimeMs);
        return e;
    case Trip::Interrupt:
        e.code = ErrorCode::Interrupted;
        e.message = "execution interrupted";
        return e;
    case Trip::Depth:
        e.code = ErrorCode::StackOverflow;
        e.message = std::format("call depth limit exceeded ({})", m_depthLimit);
        return e;
    case Trip::DebuggerStop:
        e.code = ErrorCode::Interrupted;
        e.message = "execution stopped by debugger";
        return e;
    case Trip::None:
        break;
    }
    if (status == LUA_ERRMEM) {
        // 한도로 거부했거나, 호스트 할당이 실패했다 (예: Worker 의 Job Object · rlimit 프로세스 메모리 한도)
        e.code = ErrorCode::MemoryLimitExceeded;
        e.message = m_memoryRefused ? std::format("memory limit exceeded ({} bytes)", m_memLimit)
                                    : "out of memory (host allocation failed — process memory limit?)";
        return e;
    }
    if (status == LUA_ERRSYNTAX) {
        e.code = ErrorCode::SyntaxError;
        return e;
    }
    if (rest.find("stack overflow") != std::string::npos) {
        e.code = ErrorCode::StackOverflow;
        return e;
    }
    // 네이티브 함수가 낸 오류면 그 코드 (권한 · 핸들 · 타입 …) 를 살린다
    if (m_nativeError && !m_nativeError->message.empty() && raw.ends_with(m_nativeError->message)) {
        e.code = m_nativeError->code;
        if (e.location.empty()) {
            e.location = m_nativeError->location;
        }
        m_nativeError.reset();
        return e;
    }
    e.code = ErrorCode::RuntimeError;
    return e;
}

void LuaContext::raise(lua_State* L, std::string message) {
    luaL_where(L, 1);
    lua_pushlstring(L, message.data(), message.size());
    message = std::string(); // 던지기 전에 놓는다 (예외로 풀려도 소멸자가 돌지만 명시적으로)
    lua_concat(L, 2);
    lua_error(L);
}

Result<Value> LuaContext::collectResults(lua_State* L, int base, int count) {
    if (count <= 0) {
        return Value();
    }
    if (count == 1) {
        auto v = toValue(L, base);
        lua_settop(L, base - 1);
        return v;
    }
    Value::Array items;
    items.reserve(static_cast<usize>(count));
    for (int i = 0; i < count; ++i) {
        auto v = toValue(L, base + i);
        if (!v) {
            lua_settop(L, base - 1);
            return v;
        }
        items.push_back(std::move(*v));
    }
    lua_settop(L, base - 1);
    return Value::array(std::move(items));
}

// ---------------------------------------------------------------------------------------------------------------
// 값 변환

Result<Value> LuaContext::toValue(lua_State* L, int idx, ConvertState& st, u32 depth) {
    idx = lua_absindex(L, idx);
    const ResourceLimits& lim = m_host.policy().limits;
    switch (lua_type(L, idx)) {
    case LUA_TNONE:
    case LUA_TNIL:
        return Value();
    case LUA_TBOOLEAN:
        return Value(lua_toboolean(L, idx) != 0);
    case LUA_TNUMBER:
        if (lua_isinteger(L, idx) != 0) {
            return Value(static_cast<i64>(lua_tointeger(L, idx)));
        }
        return Value(static_cast<f64>(lua_tonumber(L, idx)));
    case LUA_TSTRING: {
        size_t len = 0;
        const char* s = lua_tolstring(L, idx, &len);
        if (lim.stringBytes != 0 && len > lim.stringBytes) {
            return makeError(ErrorCode::LimitExceeded,
                             std::format("string of {} bytes exceeds the limit ({})", len, lim.stringBytes));
        }
        const std::string_view sv(s, len);
        if (isValidUtf8(sv)) {
            return Value(sv);
        }
        return Value::bytes(std::span<const u8>(reinterpret_cast<const u8*>(s), len));
    }
    case LUA_TTABLE: {
        if (depth >= st.maxDepth) {
            if (st.lenient) {
                return Value("<table: too deep>");
            }
            return makeError(ErrorCode::LimitExceeded, std::format("table nesting deeper than {}", st.maxDepth));
        }
        const void* ptr = lua_topointer(L, idx);
        if (std::find(st.visiting.begin(), st.visiting.end(), ptr) != st.visiting.end()) {
            if (st.lenient) {
                return Value("<table: cycle>");
            }
            return makeError(ErrorCode::TypeError, "cannot convert a cyclic table");
        }
        st.visiting.push_back(ptr);
        const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
        // 키 수를 센다 — 1..n 만 있으면 배열
        lua_Integer count = 0;
        bool onlySequence = true;
        lua_pushnil(L);
        while (lua_next(L, idx) != 0) {
            ++count;
            if (onlySequence) {
                if (lua_isinteger(L, -2) == 0) {
                    onlySequence = false;
                } else {
                    const lua_Integer k = lua_tointeger(L, -2);
                    onlySequence = k >= 1 && k <= n;
                }
            }
            lua_pop(L, 1);
            if (lim.arrayLength != 0 && static_cast<u64>(count) > lim.arrayLength) {
                lua_pop(L, 1);
                st.visiting.pop_back();
                return makeError(ErrorCode::LimitExceeded,
                                 std::format("table has more than {} entries", lim.arrayLength));
            }
        }
        Result<Value> out;
        if (onlySequence && count == n) {
            Value::Array items;
            items.reserve(static_cast<usize>(n));
            for (lua_Integer i = 1; i <= n; ++i) {
                lua_rawgeti(L, idx, i);
                auto v = toValue(L, -1, st, depth + 1);
                lua_pop(L, 1);
                if (!v) {
                    st.visiting.pop_back();
                    return v;
                }
                items.push_back(std::move(*v));
            }
            out = Value::array(std::move(items));
        } else {
            Value::Map entries;
            entries.reserve(static_cast<usize>(count));
            lua_pushnil(L);
            while (lua_next(L, idx) != 0) {
                auto k = toValue(L, -2, st, depth + 1);
                auto v = k ? toValue(L, -1, st, depth + 1) : Result<Value>(std::unexpected(k.error()));
                lua_pop(L, 1);
                if (!v) {
                    lua_pop(L, 1);
                    st.visiting.pop_back();
                    return v;
                }
                entries.push_back(MapEntry{std::move(*k), std::move(*v)});
            }
            // 결정적 순서: Lua 의 순회 순서 (해시 · 주소) 대신 키로 정렬 — 숫자 < 문자열 < 그 밖 (표시 문자열)
            std::stable_sort(entries.begin(), entries.end(), [](const MapEntry& a, const MapEntry& b) {
                const bool an = a.key.isNumber();
                const bool bn = b.key.isNumber();
                if (an != bn) {
                    return an;
                }
                if (an) {
                    return a.key.toDouble().value_or(0) < b.key.toDouble().value_or(0);
                }
                const std::string* as = a.key.string();
                const std::string* bs = b.key.string();
                if ((as != nullptr) != (bs != nullptr)) {
                    return as != nullptr;
                }
                if (as != nullptr) {
                    return *as < *bs;
                }
                return a.key.toDisplayString() < b.key.toDisplayString();
            });
            out = Value::map(std::move(entries));
        }
        st.visiting.pop_back();
        return out;
    }
    case LUA_TFUNCTION: {
        const u64 id = registerFunction(L, idx);
        return Value(FunctionRef{m_host.policy().id, id});
    }
    case LUA_TUSERDATA: {
        if (lua_getmetatable(L, idx) != 0) {
            lua_getfield(L, -1, "__name");
            const char* tn = lua_tostring(L, -1);
            const std::string name = tn != nullptr ? tn : "";
            lua_pop(L, 2);
            if (name.starts_with(kObjectMetaPrefix)) {
                return Value(static_cast<ObjectBox*>(lua_touserdata(L, idx))->ref);
            }
            if (name == kOpaqueMeta) {
                return static_cast<OpaqueBox*>(lua_touserdata(L, idx))->value;
            }
            if (name == kForeignMeta) {
                return Value(static_cast<ForeignBox*>(lua_touserdata(L, idx))->fn);
            }
        }
        if (st.lenient) {
            return Value("<userdata>");
        }
        return makeError(ErrorCode::TypeError, "cannot convert this userdata to a script value");
    }
    case LUA_TLIGHTUSERDATA:
    case LUA_TTHREAD:
    default:
        if (st.lenient) {
            return Value(std::format("<{}>", lua_typename(L, lua_type(L, idx))));
        }
        return makeError(ErrorCode::TypeError,
                         std::format("cannot convert a Lua {} to a script value", lua_typename(L, lua_type(L, idx))));
    }
}

u64 LuaContext::registerFunction(lua_State* L, int idx) {
    lua_pushvalue(L, idx);
    const int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    const u64 id = m_nextFunction++;
    m_functions.emplace(id, ref);
    return id;
}

namespace {
void pushNumberField(lua_State* L, const char* k, f64 v) {
    lua_pushnumber(L, static_cast<lua_Number>(v));
    lua_setfield(L, -2, k);
}
void pushVec(lua_State* L, std::initializer_list<std::pair<const char*, f32>> fields) {
    lua_createtable(L, 0, static_cast<int>(fields.size()));
    for (const auto& [k, v] : fields) {
        pushNumberField(L, k, static_cast<f64>(v));
    }
}
} // namespace

Result<> LuaContext::push(lua_State* L, const Value& v, u32 depth) {
    const u32 maxDepth = m_host.policy().limits.valueDepth == 0 ? 64u : m_host.policy().limits.valueDepth;
    if (depth > maxDepth) {
        return makeError(ErrorCode::LimitExceeded, std::format("value nesting deeper than {}", maxDepth));
    }
    if (!lua_checkstack(L, 4)) {
        return makeError(ErrorCode::StackOverflow, "Lua stack exhausted while converting a value");
    }
    switch (v.type()) {
    case ValueType::Null:
        lua_pushnil(L);
        return {};
    case ValueType::Bool:
        lua_pushboolean(L, *v.toBool() ? 1 : 0);
        return {};
    case ValueType::Int8:
    case ValueType::Int16:
    case ValueType::Int32:
    case ValueType::Int64:
    case ValueType::UInt8:
    case ValueType::UInt16:
    case ValueType::UInt32:
        lua_pushinteger(L, static_cast<lua_Integer>(*v.toInt64()));
        return {};
    case ValueType::UInt64: {
        auto i = v.toInt64();
        if (!i) {
            return makeError(ErrorCode::TypeError, "UInt64 value does not fit in a Lua integer (max 2^63-1)");
        }
        lua_pushinteger(L, static_cast<lua_Integer>(*i));
        return {};
    }
    case ValueType::Float32:
    case ValueType::Float64:
        lua_pushnumber(L, static_cast<lua_Number>(*v.toDouble()));
        return {};
    case ValueType::String: {
        const std::string* s = v.string();
        lua_pushlstring(L, s->data(), s->size());
        return {};
    }
    case ValueType::Bytes: {
        const std::vector<u8>* b = v.byteBuffer();
        lua_pushlstring(L, reinterpret_cast<const char*>(b->data()), b->size());
        return {};
    }
    case ValueType::Array: {
        const Value::Array* a = v.arrayItems();
        lua_createtable(L, static_cast<int>(std::min<usize>(a->size(), 1u << 20)), 0);
        lua_Integer i = 1;
        for (const Value& item : *a) {
            if (auto r = push(L, item, depth + 1); !r) {
                lua_pop(L, 1);
                return r;
            }
            lua_rawseti(L, -2, i++);
        }
        return {};
    }
    case ValueType::Map: {
        const Value::Map* m = v.mapEntries();
        lua_createtable(L, 0, static_cast<int>(std::min<usize>(m->size(), 1u << 20)));
        for (const MapEntry& e : *m) {
            if (e.key.isNull()) {
                lua_pop(L, 1);
                return makeError(ErrorCode::TypeError, "map key cannot be null in Lua");
            }
            if (auto r = push(L, e.key, depth + 1); !r) {
                lua_pop(L, 1);
                return r;
            }
            if (lua_type(L, -1) == LUA_TNUMBER && lua_isinteger(L, -1) == 0 && lua_tonumber(L, -1) != lua_tonumber(L, -1)) {
                lua_pop(L, 2);
                return makeError(ErrorCode::TypeError, "map key cannot be NaN in Lua");
            }
            if (auto r = push(L, e.value, depth + 1); !r) {
                lua_pop(L, 2);
                return r;
            }
            lua_rawset(L, -3);
        }
        return {};
    }
    case ValueType::Object:
        pushObject(L, *v.get_if<ObjectRef>());
        return {};
    case ValueType::Function: {
        const FunctionRef& fn = *v.get_if<FunctionRef>();
        if (fn.context == m_host.policy().id) {
            auto it = m_functions.find(fn.id);
            if (it == m_functions.end()) {
                return makeError(ErrorCode::InvalidHandle, std::format("function reference {} was released", fn.id));
            }
            lua_rawgeti(L, LUA_REGISTRYINDEX, it->second);
            return {};
        }
        auto* box = static_cast<ForeignBox*>(lua_newuserdatauv(L, sizeof(ForeignBox), 0));
        new (box) ForeignBox{fn};
        luaL_setmetatable(L, kForeignMeta);
        return {};
    }
    case ValueType::Enum:
        lua_pushinteger(L, static_cast<lua_Integer>(v.get_if<EnumValue>()->value));
        return {};
    case ValueType::Vector2: {
        const auto& x = *v.get_if<Vector2>();
        pushVec(L, {{"x", x.x}, {"y", x.y}});
        return {};
    }
    case ValueType::Vector3: {
        const auto& x = *v.get_if<Vector3>();
        pushVec(L, {{"x", x.x}, {"y", x.y}, {"z", x.z}});
        return {};
    }
    case ValueType::Vector4: {
        const auto& x = *v.get_if<Vector4>();
        pushVec(L, {{"x", x.x}, {"y", x.y}, {"z", x.z}, {"w", x.w}});
        return {};
    }
    case ValueType::Quaternion: {
        const auto& x = *v.get_if<Quaternion>();
        pushVec(L, {{"x", x.x}, {"y", x.y}, {"z", x.z}, {"w", x.w}});
        return {};
    }
    case ValueType::Color: {
        const auto& x = *v.get_if<Color>();
        pushVec(L, {{"r", x.r}, {"g", x.g}, {"b", x.b}, {"a", x.a}});
        return {};
    }
    case ValueType::Matrix4: {
        const auto& x = *v.get_if<Matrix4>();
        lua_createtable(L, 16, 0);
        for (int i = 0; i < 16; ++i) {
            lua_pushnumber(L, static_cast<lua_Number>(x.m[static_cast<usize>(i)]));
            lua_rawseti(L, -2, i + 1);
        }
        return {};
    }
    case ValueType::Transform: {
        const auto& t = *v.get_if<Transform>();
        lua_createtable(L, 0, 3);
        pushVec(L, {{"x", t.position.x}, {"y", t.position.y}, {"z", t.position.z}});
        lua_setfield(L, -2, "position");
        pushVec(L, {{"x", t.rotation.x}, {"y", t.rotation.y}, {"z", t.rotation.z}, {"w", t.rotation.w}});
        lua_setfield(L, -2, "rotation");
        pushVec(L, {{"x", t.scale.x}, {"y", t.scale.y}, {"z", t.scale.z}});
        lua_setfield(L, -2, "scale");
        return {};
    }
    case ValueType::Handle:
    case ValueType::EntityHandle:
    case ValueType::ResourceHandle:
    case ValueType::Custom:
        pushOpaque(L, v);
        return {};
    }
    return makeError(ErrorCode::TypeError, "unsupported value type");
}

void LuaContext::pushOpaque(lua_State* L, const Value& v) {
    auto* box = static_cast<OpaqueBox*>(lua_newuserdatauv(L, sizeof(OpaqueBox), 0));
    new (box) OpaqueBox{v};
    luaL_setmetatable(L, kOpaqueMeta);
}

void LuaContext::ensureClassMeta(lua_State* L, const ClassBinding& c) {
    const std::string metaName = std::format("{}{}", kObjectMetaPrefix, c.type);
    if (luaL_newmetatable(L, metaName.c_str()) == 0) {
        return; // 이미 있음 (스택에 메타테이블)
    }
    // __methods · __getters · __setters 를 upvalue 로 가진 __index / __newindex
    lua_createtable(L, 0, static_cast<int>(c.methods.size()));
    for (const NativeFunction& m : c.methods) {
        pushNativeFunction(L, m);
        lua_setfield(L, -2, m.name.c_str());
    }
    lua_createtable(L, 0, static_cast<int>(c.properties.size()));
    for (const PropertyBinding& p : c.properties) {
        pushNativeFunction(L, p.getter);
        lua_setfield(L, -2, p.name.c_str());
    }
    lua_pushvalue(L, -2);
    lua_pushvalue(L, -2);
    lua_pushcclosure(L, &LuaContext::objectIndex, 2);
    lua_setfield(L, -4, "__index");
    lua_pop(L, 2);
    lua_createtable(L, 0, static_cast<int>(c.properties.size()));
    for (const PropertyBinding& p : c.properties) {
        if (p.setter) {
            pushNativeFunction(L, *p.setter);
            lua_setfield(L, -2, p.name.c_str());
        }
    }
    lua_pushstring(L, c.name.c_str());
    lua_pushcclosure(L, &LuaContext::objectNewIndex, 2);
    lua_setfield(L, -2, "__newindex");
    lua_pushcfunction(L, &LuaContext::objectGc);
    lua_setfield(L, -2, "__gc");
    lua_pushcfunction(L, &LuaContext::objectEq);
    lua_setfield(L, -2, "__eq");
    lua_pushstring(L, c.name.c_str());
    lua_pushcclosure(L, &LuaContext::objectToString, 1);
    lua_setfield(L, -2, "__tostring");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable"); // 스크립트가 메타테이블을 바꾸지 못하게
}

void LuaContext::pushObject(lua_State* L, const ObjectRef& ref) {
    const ClassBinding* c = m_host.bindings().findClass(ref.type);
    auto* box = static_cast<ObjectBox*>(lua_newuserdatauv(L, sizeof(ObjectBox), 0));
    new (box) ObjectBox{ref};
    m_host.objects().retain(ref);
    if (c != nullptr) {
        ensureClassMeta(L, *c);
    } else {
        // 바인딩 없는 타입 — 메서드 없는 기본 메타테이블
        const std::string metaName = std::format("{}{}", kObjectMetaPrefix, ref.type);
        if (luaL_newmetatable(L, metaName.c_str()) != 0) {
            lua_pushcfunction(L, &LuaContext::objectGc);
            lua_setfield(L, -2, "__gc");
            lua_pushcfunction(L, &LuaContext::objectEq);
            lua_setfield(L, -2, "__eq");
            lua_pushboolean(L, 0);
            lua_setfield(L, -2, "__metatable");
        }
    }
    lua_setmetatable(L, -2);
}

void LuaContext::pushNativeFunction(lua_State* L, const NativeFunction& fn) {
    lua_pushlightuserdata(L, const_cast<NativeFunction*>(&fn));
    lua_pushcclosure(L, &LuaContext::nativeTrampoline, 1);
}

void LuaContext::pushEnumTable(lua_State* L, TypeId id) {
    auto info = m_host.types().find(id);
    lua_createtable(L, 0, info ? static_cast<int>(info->enumerators.size()) : 0);
    if (info) {
        for (const EnumeratorInfo& e : info->enumerators) {
            lua_pushinteger(L, static_cast<lua_Integer>(e.value));
            lua_setfield(L, -2, e.name.c_str());
        }
    }
}

void LuaContext::pushClassTable(lua_State* L, const ClassBinding& c) {
    lua_createtable(L, 0, static_cast<int>(c.staticMethods.size() + 1));
    if (c.constructor) {
        pushNativeFunction(L, *c.constructor);
        lua_setfield(L, -2, "new");
    }
    for (const NativeFunction& f : c.staticMethods) {
        pushNativeFunction(L, f);
        lua_setfield(L, -2, f.name.c_str());
    }
}

void LuaContext::pushModuleTable(lua_State* L, const NativeModule& m) {
    lua_createtable(L, 0, static_cast<int>(m.functions.size() + m.constants.size() + m.classes.size()));
    for (const NativeFunction& f : m.functions) {
        pushNativeFunction(L, f);
        lua_setfield(L, -2, f.name.c_str());
    }
    for (const ConstantBinding& c : m.constants) {
        if (push(L, c.value)) {
            lua_setfield(L, -2, c.name.c_str());
        }
    }
    const BindingRegistry& reg = m_host.bindings();
    for (TypeId id : m.classes) {
        if (const ClassBinding* c = reg.findClass(id)) {
            pushClassTable(L, *c);
            lua_setfield(L, -2, c->name.c_str());
        }
    }
    for (TypeId id : m.enums) {
        auto info = m_host.types().find(id);
        if (info) {
            pushEnumTable(L, id);
            const std::string& full = info->name;
            const auto dot = full.rfind('.');
            lua_setfield(L, -2, (dot == std::string::npos ? full : full.substr(dot + 1)).c_str());
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Lua 에서 부르는 C 함수

int LuaContext::nativeTrampoline(lua_State* L) {
    LuaContext* self = contextOf(L);
    const auto* fn = static_cast<const NativeFunction*>(lua_touserdata(L, lua_upvalueindex(1)));
    const int n = lua_gettop(L);
    // 인자가 8개 이하인 일반 경로에서는 스택 버퍼를 사용해 힙 할당을 제거한다
    constexpr int kSmallArgs = 8;
    std::array<Value, kSmallArgs> smallBuf;
    std::vector<Value> largeBuf;
    Value* argData = smallBuf.data();
    if (n > kSmallArgs) {
        largeBuf.resize(static_cast<usize>(n));
        argData = largeBuf.data();
    }
    for (int i = 1; i <= n; ++i) {
        auto v = self->toValue(L, i);
        if (!v) {
            self->m_nativeError = v.error();
            self->raise(L, std::format("{}: argument #{}: {}", fn->qualified, i, v.error().message));
        }
        argData[static_cast<usize>(i - 1)] = std::move(*v);
    }
    auto r = self->m_host.callNative(*fn, std::span<const Value>(argData, static_cast<usize>(n)));
    if (n > kSmallArgs) {
        largeBuf.clear();
    } else {
        for (int i = 0; i < n; ++i) {
            smallBuf[static_cast<usize>(i)] = Value();
        }
    }
    if (!r) {
        Error e = r.error();
        std::string msg = e.message;
        self->m_nativeError = std::move(e);
        self->raise(L, std::move(msg));
    }
    if (auto p = self->push(L, *r); !p) {
        self->m_nativeError = p.error();
        self->raise(L, std::format("{}: cannot return value to Lua: {}", fn->qualified, p.error().message));
    }
    return 1;
}

int LuaContext::foreignCall(lua_State* L) {
    LuaContext* self = contextOf(L);
    const auto* box = static_cast<ForeignBox*>(luaL_checkudata(L, 1, kForeignMeta));
    const int n = lua_gettop(L);
    std::vector<Value> args;
    for (int i = 2; i <= n; ++i) {
        auto v = self->toValue(L, i);
        if (!v) {
            self->raise(L, v.error().message);
        }
        args.push_back(std::move(*v));
    }
    auto r = self->m_host.callFunction(box->fn, args);
    args.clear();
    if (!r) {
        Error e = r.error();
        std::string msg = e.message;
        self->m_nativeError = std::move(e);
        self->raise(L, std::move(msg));
    }
    if (auto p = self->push(L, *r); !p) {
        self->raise(L, p.error().message);
    }
    return 1;
}

int LuaContext::luaPrint(lua_State* L) {
    LuaContext* self = contextOf(L);
    const int n = lua_gettop(L);
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (int i = 1; i <= n; ++i) {
        if (i > 1) {
            luaL_addchar(&b, '\t');
        }
        luaL_tolstring(L, i, nullptr);
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b);
    size_t len = 0;
    const char* s = lua_tolstring(L, -1, &len);
    self->m_host.print(std::string_view(s, len));
    return 0;
}

void LuaContext::raiseResult(lua_State* L, const Error& e) {
    m_nativeError = Error{e.code, e.message, e.location, {}, {}};
    raise(L, std::format("{}: {}", errorCodeName(e.code), e.message));
}

// semantoryta.publish(name, payload?, deferred?)
int LuaContext::luaPublish(lua_State* L) {
    LuaContext* self = contextOf(L);
    const std::string name = luaL_checkstring(L, 1);
    Value payload;
    if (lua_gettop(L) >= 2 && !lua_isnil(L, 2)) {
        auto v = self->toValue(L, 2);
        if (!v) {
            self->raiseResult(L, v.error());
        }
        payload = std::move(*v);
    }
    const bool deferred = lua_toboolean(L, 3) != 0;
    if (auto r = self->m_host.publishEvent(name, payload, deferred); !r) {
        self->raiseResult(L, r.error());
    }
    return 0;
}

// semantoryta.subscribe(name, handler, priority?) → id
int LuaContext::luaSubscribe(lua_State* L) {
    LuaContext* self = contextOf(L);
    const std::string name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    const i32 priority = static_cast<i32>(luaL_optinteger(L, 3, 0));
    auto v = self->toValue(L, 2);
    if (!v) {
        self->raiseResult(L, v.error());
    }
    const FunctionRef* fn = v->get_if<FunctionRef>();
    auto id = self->m_host.subscribeEvent(name, *fn, priority);
    if (!id) {
        self->releaseFunction(*fn);
        self->raiseResult(L, id.error());
    }
    lua_pushinteger(L, static_cast<lua_Integer>(*id));
    return 1;
}

int LuaContext::luaUnsubscribe(lua_State* L) {
    LuaContext* self = contextOf(L);
    const auto id = static_cast<SubscriptionId>(luaL_checkinteger(L, 1));
    if (auto r = self->m_host.unsubscribeEvent(id); !r) {
        self->raiseResult(L, r.error());
    }
    return 0;
}

int LuaContext::luaRequire(lua_State* L) {
    LuaContext* self = contextOf(L);
    const std::string name = luaL_checkstring(L, 1);
    std::string importer;
    lua_Debug ar;
    if (lua_getstack(L, 1, &ar) != 0 && lua_getinfo(L, "S", &ar) != 0) {
        importer = chunkNameOf(ar.source);
    }
    auto resolved = self->m_host.resolveModule(name, importer);
    if (!resolved && name.find('/') == std::string::npos && name.find('.') != std::string::npos &&
        (resolved.error().code == ErrorCode::ModuleResolutionError || resolved.error().code == ErrorCode::NotFound)) {
        std::string path = name; // Lua 관례: "a.b" → "a/b"
        std::replace(path.begin(), path.end(), '.', '/');
        resolved = self->m_host.resolveModule(path, importer);
    }
    if (!resolved) {
        Error e = resolved.error();
        std::string msg = std::format("module '{}' not found: {}", name, e.message);
        self->m_nativeError = Error{e.code, msg, e.location, {}, {}};
        self->raise(L, std::move(msg));
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, self->m_loadedRef);
    const int loaded = lua_gettop(L);
    lua_getfield(L, loaded, resolved->canonicalName.c_str());
    if (lua_type(L, -1) == LUA_TLIGHTUSERDATA) {
        self->raise(L, std::format("circular require of '{}'", resolved->canonicalName));
    }
    if (!lua_isnil(L, -1)) {
        return 1;
    }
    lua_pop(L, 1);
    if (resolved->native != nullptr) {
        self->pushModuleTable(L, *resolved->native);
        lua_pushvalue(L, -1);
        lua_setfield(L, loaded, resolved->canonicalName.c_str());
        return 1;
    }
    // 스크립트 모듈 — 텍스트 청크만
    lua_pushlightuserdata(L, self); // 불러오는 중 표시
    lua_setfield(L, loaded, resolved->canonicalName.c_str());
    const std::string chunk = "@" + resolved->canonicalName;
    const std::string& code = resolved->source.code;
    if (luaL_loadbufferx(L, code.data(), code.size(), chunk.c_str(), "t") != LUA_OK) {
        lua_pushnil(L);
        lua_setfield(L, loaded, resolved->canonicalName.c_str());
        lua_error(L);
    }
    lua_pushstring(L, resolved->canonicalName.c_str());
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
        lua_pushnil(L);
        lua_setfield(L, loaded, resolved->canonicalName.c_str());
        lua_error(L);
    }
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_pushboolean(L, 1);
    }
    lua_pushvalue(L, -1);
    lua_setfield(L, loaded, resolved->canonicalName.c_str());
    return 1;
}

// load(chunk [, chunkname [, mode [, env]]]) — 문자열만, 모드는 텍스트 ("t") 만 (바이트코드 금지)
int LuaContext::luaLoad(lua_State* L) {
    size_t len = 0;
    const char* s = luaL_checklstring(L, 1, &len);
    const char* name = luaL_optstring(L, 2, "=(load)");
    const char* mode = luaL_optstring(L, 3, "t");
    if (std::strchr(mode, 'b') != nullptr) {
        lua_pushnil(L);
        lua_pushstring(L, "binary chunks are not allowed in this context");
        return 2;
    }
    const bool hasEnv = !lua_isnone(L, 4);
    const int status = luaL_loadbufferx(L, s, len, name, "t");
    if (status != LUA_OK) {
        lua_pushnil(L);
        lua_insert(L, -2);
        return 2;
    }
    if (hasEnv) {
        lua_pushvalue(L, 4);
        if (lua_setupvalue(L, -2, 1) == nullptr) {
            lua_pop(L, 1);
        }
    }
    return 1;
}

int LuaContext::luaCollectGarbage(lua_State* L) {
    static const char* const opts[] = {"collect", "count", "step", "isrunning", nullptr};
    const int o = luaL_checkoption(L, 1, "collect", opts);
    switch (o) {
    case 0:
        lua_gc(L, LUA_GCCOLLECT);
        lua_pushinteger(L, 0);
        return 1;
    case 1: {
        const int k = lua_gc(L, LUA_GCCOUNT);
        const int b = lua_gc(L, LUA_GCCOUNTB);
        lua_pushnumber(L, static_cast<lua_Number>(k) + (static_cast<lua_Number>(b) / 1024));
        return 1;
    }
    case 2:
        lua_pushboolean(L, lua_gc(L, LUA_GCSTEP, 0));
        return 1;
    default:
        lua_pushboolean(L, lua_gc(L, LUA_GCISRUNNING));
        return 1;
    }
}

int LuaContext::objectIndex(lua_State* L) {
    // upvalue 1 = methods, 2 = getters
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(1));
    if (!lua_isnil(L, -1)) {
        return 1;
    }
    lua_pop(L, 1);
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(2));
    if (lua_isnil(L, -1)) {
        return 1;
    }
    lua_pushvalue(L, 1);
    lua_call(L, 1, 1);
    return 1;
}

int LuaContext::objectNewIndex(lua_State* L) {
    // upvalue 1 = setters, 2 = class name
    lua_pushvalue(L, 2);
    lua_rawget(L, lua_upvalueindex(1));
    if (lua_isnil(L, -1)) {
        const char* key = lua_tostring(L, 2);
        return luaL_error(L, "property '%s' of %s is read-only or does not exist", key != nullptr ? key : "?",
                          lua_tostring(L, lua_upvalueindex(2)));
    }
    lua_pushvalue(L, 1);
    lua_pushvalue(L, 3);
    lua_call(L, 2, 0);
    return 0;
}

int LuaContext::objectGc(lua_State* L) {
    LuaContext* self = contextOf(L);
    auto* box = static_cast<ObjectBox*>(lua_touserdata(L, 1));
    if (box != nullptr) {
        self->m_host.objects().release(box->ref);
        box->~ObjectBox();
    }
    return 0;
}

int LuaContext::objectEq(lua_State* L) {
    const auto* a = static_cast<ObjectBox*>(lua_touserdata(L, 1));
    const auto* b = static_cast<ObjectBox*>(lua_touserdata(L, 2));
    lua_pushboolean(L, a != nullptr && b != nullptr && a->ref.id == b->ref.id && a->ref.type == b->ref.type);
    return 1;
}

int LuaContext::objectToString(lua_State* L) {
    const auto* box = static_cast<ObjectBox*>(lua_touserdata(L, 1));
    lua_pushfstring(L, "%s: #%I", lua_tostring(L, lua_upvalueindex(1)),
                    static_cast<lua_Integer>(box != nullptr ? (box->ref.id & 0xFFFFFFFFu) : 0));
    return 1;
}

int LuaContext::opaqueGc(lua_State* L) {
    auto* box = static_cast<OpaqueBox*>(lua_touserdata(L, 1));
    if (box != nullptr) {
        box->~OpaqueBox();
    }
    return 0;
}

int LuaContext::opaqueIndex(lua_State* L) {
    const auto* box = static_cast<OpaqueBox*>(luaL_checkudata(L, 1, kOpaqueMeta));
    const char* key = luaL_checkstring(L, 2);
    const Value& v = box->value;
    auto field = [&](u64 x) {
        lua_pushinteger(L, static_cast<lua_Integer>(x));
        return 1;
    };
    if (std::strcmp(key, "kind") == 0) {
        lua_pushstring(L, std::string(valueTypeName(v.type())).c_str());
        return 1;
    }
    if (const auto* h = v.get_if<Handle>()) {
        if (std::strcmp(key, "id") == 0) {
            return field(h->id);
        }
        if (std::strcmp(key, "type") == 0) {
            return field(h->type);
        }
        if (std::strcmp(key, "generation") == 0) {
            return field(h->generation);
        }
    } else if (const auto* e = v.get_if<EntityHandle>()) {
        if (std::strcmp(key, "id") == 0) {
            return field(e->id);
        }
        if (std::strcmp(key, "generation") == 0) {
            return field(e->generation);
        }
        if (std::strcmp(key, "world") == 0) {
            return field(e->world);
        }
    } else if (const auto* r = v.get_if<ResourceHandle>()) {
        if (std::strcmp(key, "id") == 0) {
            return field(r->id);
        }
        if (std::strcmp(key, "type") == 0) {
            return field(r->type);
        }
        if (std::strcmp(key, "generation") == 0) {
            return field(r->generation);
        }
    }
    lua_pushnil(L);
    return 1;
}

int LuaContext::opaqueEq(lua_State* L) {
    const auto* a = static_cast<OpaqueBox*>(lua_touserdata(L, 1));
    const auto* b = static_cast<OpaqueBox*>(lua_touserdata(L, 2));
    lua_pushboolean(L, a != nullptr && b != nullptr && a->value == b->value);
    return 1;
}

int LuaContext::opaqueToString(lua_State* L) {
    const auto* box = static_cast<OpaqueBox*>(luaL_checkudata(L, 1, kOpaqueMeta));
    const std::string s = box->value.toDisplayString();
    lua_pushlstring(L, s.data(), s.size());
    return 1;
}

int LuaContext::foreignGc(lua_State* L) {
    auto* box = static_cast<ForeignBox*>(lua_touserdata(L, 1));
    if (box != nullptr) {
        box->~ForeignBox();
    }
    return 0;
}

// (instance, name, args...) → instance[name](instance, args...)
int LuaContext::callMethodHelper(lua_State* L) {
    const int n = lua_gettop(L);
    lua_pushvalue(L, 2);
    lua_gettable(L, 1);
    if (!lua_isfunction(L, -1)) {
        return luaL_error(L, "instance has no method '%s'", lua_tostring(L, 2));
    }
    lua_pushvalue(L, 1);
    for (int i = 3; i <= n; ++i) {
        lua_pushvalue(L, i);
    }
    const int base = n + 1; // 메서드 자리
    lua_call(L, n - 1, LUA_MULTRET);
    return lua_gettop(L) - base + 1;
}

// (instance, name) → type(instance[name]) == "function"
int LuaContext::hasMethodHelper(lua_State* L) {
    lua_pushvalue(L, 2);
    lua_gettable(L, 1);
    lua_pushboolean(L, lua_isfunction(L, -1));
    return 1;
}

// (definition, args) → definition.new(args) 또는 setmetatable({}, {__index = definition})
int LuaContext::newInstanceHelper(lua_State* L) {
    if (!lua_istable(L, 1)) {
        return luaL_error(L, "script did not return a table (class or definition) — cannot create instances");
    }
    lua_getfield(L, 1, "new");
    if (lua_isfunction(L, -1)) {
        lua_pushvalue(L, 2);
        lua_call(L, 1, 1);
        if (!lua_istable(L, -1)) {
            return luaL_error(L, "definition.new must return a table");
        }
        return 1;
    }
    lua_pop(L, 1);
    lua_newtable(L);           // instance
    lua_createtable(L, 0, 1);  // metatable
    lua_pushvalue(L, 1);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
    return 1;
}

// ---------------------------------------------------------------------------------------------------------------
// 열기

void LuaContext::openLibraries() {
    lua_State* L = m_L;
    const ContextPolicy& p = m_host.policy();
    const bool trusted = p.trust == TrustLevel::Trusted;
    if (trusted) {
        luaL_openlibs(L);
        if (!p.allowBytecode) {
            // 신뢰된 코드라도 allowBytecode 가 아니면 load 는 텍스트만
            lua_pushcfunction(L, &LuaContext::luaLoad);
            lua_setglobal(L, "load");
        }
    } else {
        luaL_requiref(L, LUA_GNAME, luaopen_base, 1);
        lua_pop(L, 1);
        for (const char* name : {"dofile", "loadfile", "collectgarbage", "load", "print"}) {
            lua_pushnil(L);
            lua_setglobal(L, name);
        }
        lua_pushcfunction(L, &LuaContext::luaLoad);
        lua_setglobal(L, "load");
        lua_pushcfunction(L, &LuaContext::luaCollectGarbage);
        lua_setglobal(L, "collectgarbage");
        luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
        lua_pushnil(L);
        lua_setfield(L, -2, "dump"); // 바이트코드 만들기 금지
        lua_pop(L, 1);
        luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1);
        lua_pop(L, 1);
        luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);
        lua_pop(L, 1);
        luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1);
        lua_pop(L, 1);
        luaL_requiref(L, LUA_COLIBNAME, luaopen_coroutine, 1);
        lua_pop(L, 1);
        if (!p.deterministic && p.permissions.allows(permissions::kTime)) {
            luaopen_os(L); // 임시 — 시간 함수 셋만 골라 옮긴다
            lua_createtable(L, 0, 3);
            for (const char* f : {"time", "clock", "date", "difftime"}) {
                lua_getfield(L, -2, f);
                lua_setfield(L, -2, f);
            }
            lua_setglobal(L, "os");
            lua_pop(L, 1);
        }
    }
    lua_pushcfunction(L, &LuaContext::luaPrint);
    lua_setglobal(L, "print");
    lua_pushcfunction(L, &LuaContext::luaRequire);
    lua_setglobal(L, "require");
    // semantoryta.publish · subscribe · unsubscribe · time — 권한 검사는 호스트 (Context) 가 한다
    lua_createtable(L, 0, 4);
    lua_pushcfunction(L, &LuaContext::luaPublish);
    lua_setfield(L, -2, "publish");
    lua_pushcfunction(L, &LuaContext::luaSubscribe);
    lua_setfield(L, -2, "subscribe");
    lua_pushcfunction(L, &LuaContext::luaUnsubscribe);
    lua_setfield(L, -2, "unsubscribe");
    lua_pushcfunction(L, &LuaContext::luaTime);
    lua_setfield(L, -2, "time");
    lua_setglobal(L, "semantoryta");
    // 결정적 난수
    if (p.deterministic) {
        lua_getglobal(L, LUA_MATHLIBNAME);
        lua_getfield(L, -1, "randomseed");
        lua_pushinteger(L, static_cast<lua_Integer>(p.seed & 0x7FFFFFFFFFFFFFFFull));
        lua_call(L, 1, 0);
        lua_pop(L, 1);
    }
    // 메타테이블
    luaL_newmetatable(L, kOpaqueMeta);
    lua_pushcfunction(L, &LuaContext::opaqueGc);
    lua_setfield(L, -2, "__gc");
    lua_pushcfunction(L, &LuaContext::opaqueIndex);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, &LuaContext::opaqueEq);
    lua_setfield(L, -2, "__eq");
    lua_pushcfunction(L, &LuaContext::opaqueToString);
    lua_setfield(L, -2, "__tostring");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);
    luaL_newmetatable(L, kForeignMeta);
    lua_pushcfunction(L, &LuaContext::foreignGc);
    lua_setfield(L, -2, "__gc");
    lua_pushcfunction(L, &LuaContext::foreignCall);
    lua_setfield(L, -2, "__call");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "__metatable");
    lua_pop(L, 1);
    // require 캐시
    lua_newtable(L);
    m_loadedRef = luaL_ref(L, LUA_REGISTRYINDEX);
}

void LuaContext::exposeGlobals() {
    lua_State* L = m_L;
    const BindingRegistry& reg = m_host.bindings();
    for (const NativeModule* m : m_host.globalModules()) {
        for (const NativeFunction& f : m->functions) {
            pushNativeFunction(L, f);
            lua_setglobal(L, f.name.c_str());
        }
        for (const ConstantBinding& c : m->constants) {
            if (push(L, c.value)) {
                lua_setglobal(L, c.name.c_str());
            }
        }
        for (TypeId id : m->classes) {
            if (const ClassBinding* c = reg.findClass(id)) {
                pushClassTable(L, *c);
                lua_setglobal(L, c->name.c_str());
            }
        }
        for (TypeId id : m->enums) {
            auto info = m_host.types().find(id);
            if (info) {
                pushEnumTable(L, id);
                lua_setglobal(L, info->name.c_str());
            }
        }
    }
}

Result<> LuaContext::open() {
    const ContextPolicy& p = m_host.policy();
    m_allocator = p.allocator;
    m_memLimit = p.limits.memoryBytes;
    m_seed = p.seed;
    if (p.deterministic) {
        semantoryta_lua_set_seed(static_cast<unsigned int>((p.seed ^ (p.seed >> 32)) & 0xFFFFFFFFu));
    } else {
        std::random_device rd;
        semantoryta_lua_set_seed(rd());
    }
    m_L = lua_newstate(&LuaContext::allocate, this);
    if (m_L == nullptr) {
        return makeError(ErrorCode::MemoryLimitExceeded, "cannot create Lua state (memory limit too small?)");
    }
    LuaContext* self = this;
    std::memcpy(lua_getextraspace(m_L), &self, sizeof(self));
    lua_atpanic(m_L, [](lua_State* L) -> int {
        // 보호되지 않은 오류 — 모든 진입이 pcall · lua_resume 아래이므로 일어나지 않아야 한다 (내부 오류)
        (void)L;
        std::abort();
    });
    // 라이브러리 열기는 할당을 한다 — 보호 호출로
    lua_pushcfunction(m_L, [](lua_State* L) -> int {
        LuaContext* c = contextOf(L);
        c->openLibraries();
        c->exposeGlobals();
        return 0;
    });
    if (lua_pcall(m_L, 0, 0, 0) != LUA_OK) {
        const char* msg = lua_tostring(m_L, -1);
        Error e{m_memoryRefused ? ErrorCode::MemoryLimitExceeded : ErrorCode::BackendError,
                std::format("cannot initialize Lua context: {}", msg != nullptr ? msg : "?"), {}, {}, kBackendName};
        return std::unexpected(std::move(e));
    }
    lua_sethook(m_L, &LuaContext::hook, LUA_MASKCOUNT, kDefaultHookCount);
    return {};
}

// ---------------------------------------------------------------------------------------------------------------
// IBackendContext

Result<ScriptId> LuaContext::load(const ScriptSource& source) {
    const ContextPolicy& p = m_host.policy();
    const char* mode = "t";
    if (source.kind == SourceKind::Bytecode) {
        if (!(p.trust == TrustLevel::Trusted && p.allowBytecode)) {
            return makeError(ErrorCode::PermissionDenied, "Lua bytecode can only be loaded by trusted contexts");
        }
        mode = "b";
    }
    m_memoryRefused = false;
    if (m_entryDepth == 0) {
        m_trip = Trip::None; // 이전 실행의 한도 상태가 컴파일 오류 분류에 섞이지 않게
        m_lastStack.clear();
        m_nativeError.reset();
    }
    const std::string chunk = "@" + source.name;
    const int status = luaL_loadbufferx(m_L, source.code.data(), source.code.size(), chunk.c_str(), mode);
    if (status != LUA_OK) {
        Error e = makeLuaError(m_L, status);
        if (status == LUA_ERRSYNTAX) {
            e.code = ErrorCode::SyntaxError;
        }
        return std::unexpected(std::move(e));
    }
    Script s;
    s.chunk = luaL_ref(m_L, LUA_REGISTRYINDEX);
    s.name = source.name;
    const ScriptId id = m_nextScript++;
    m_scripts.emplace(id, std::move(s));
    return id;
}

Result<Value> LuaContext::execute(ScriptId script) {
    auto it = m_scripts.find(script);
    if (it == m_scripts.end()) {
        return makeError(ErrorCode::InvalidHandle, std::format("unknown script id {}", script));
    }
    const int top = lua_gettop(m_L);
    lua_rawgeti(m_L, LUA_REGISTRYINDEX, it->second.chunk);
    lua_pushstring(m_L, it->second.name.c_str());
    int nres = 0;
    const int status = protectedCall(m_L, 1, nres);
    if (status != LUA_OK) {
        Error e = makeLuaError(m_L, status);
        lua_settop(m_L, top);
        return std::unexpected(std::move(e));
    }
    // 첫 반환값을 정의 (인스턴스용) 로 보관
    if (it->second.result != LUA_NOREF) {
        luaL_unref(m_L, LUA_REGISTRYINDEX, it->second.result);
        it->second.result = LUA_NOREF;
    }
    Value out;
    if (nres > 0) {
        lua_pushvalue(m_L, top + 1);
        it->second.result = luaL_ref(m_L, LUA_REGISTRYINDEX);
        auto v = toValue(m_L, top + 1, /*lenient=*/true);
        if (v) {
            out = std::move(*v);
        }
    }
    lua_settop(m_L, top);
    return out;
}

Result<> LuaContext::unload(ScriptId script) {
    auto it = m_scripts.find(script);
    if (it == m_scripts.end()) {
        return makeError(ErrorCode::InvalidHandle, std::format("unknown script id {}", script));
    }
    luaL_unref(m_L, LUA_REGISTRYINDEX, it->second.chunk);
    luaL_unref(m_L, LUA_REGISTRYINDEX, it->second.result);
    m_scripts.erase(it);
    return {};
}

Result<FunctionRef> LuaContext::findFunction(std::string_view path) {
    if (path.empty()) {
        return makeError(ErrorCode::InvalidArgument, "empty function path");
    }
    const int top = lua_gettop(m_L);
    lua_pushglobaltable(m_L);
    usize start = 0;
    while (true) {
        const usize dot = path.find('.', start);
        const std::string part(path.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start));
        if (!lua_istable(m_L, -1)) {
            lua_settop(m_L, top);
            return makeError(ErrorCode::NotFound, std::format("function '{}' not found", path));
        }
        lua_pushlstring(m_L, part.data(), part.size());
        lua_rawget(m_L, -2); // 메타메서드를 부르지 않는다 (보호되지 않은 스크립트 실행 방지)
        lua_remove(m_L, -2);
        if (dot == std::string_view::npos) {
            break;
        }
        start = dot + 1;
    }
    if (!lua_isfunction(m_L, -1)) {
        lua_settop(m_L, top);
        return makeError(ErrorCode::NotFound, std::format("'{}' is not a function", path));
    }
    const u64 id = registerFunction(m_L, -1);
    lua_settop(m_L, top);
    return FunctionRef{m_host.policy().id, id};
}

Result<Value> LuaContext::invoke(const FunctionRef& fn, std::span<const Value> args) {
    if (fn.context != m_host.policy().id) {
        return makeError(ErrorCode::InvalidHandle, "function reference belongs to another context");
    }
    auto it = m_functions.find(fn.id);
    if (it == m_functions.end()) {
        return makeError(ErrorCode::InvalidHandle, std::format("function reference {} was released", fn.id));
    }
    const int top = lua_gettop(m_L);
    if (!lua_checkstack(m_L, static_cast<int>(args.size()) + 8)) {
        return makeError(ErrorCode::StackOverflow, "too many arguments");
    }
    lua_rawgeti(m_L, LUA_REGISTRYINDEX, it->second);
    for (const Value& a : args) {
        if (auto r = push(m_L, a); !r) {
            lua_settop(m_L, top);
            return std::unexpected(r.error());
        }
    }
    int nres = 0;
    const int status = protectedCall(m_L, static_cast<int>(args.size()), nres);
    if (status != LUA_OK) {
        Error e = makeLuaError(m_L, status);
        lua_settop(m_L, top);
        return std::unexpected(std::move(e));
    }
    auto r = collectResults(m_L, top + 1, nres);
    lua_settop(m_L, top);
    return r;
}

void LuaContext::releaseFunction(const FunctionRef& fn) {
    if (fn.context != m_host.policy().id) {
        return;
    }
    auto it = m_functions.find(fn.id);
    if (it != m_functions.end()) {
        luaL_unref(m_L, LUA_REGISTRYINDEX, it->second);
        m_functions.erase(it);
    }
}

Result<Value> LuaContext::getGlobal(std::string_view name) {
    const int top = lua_gettop(m_L);
    lua_pushglobaltable(m_L);
    lua_pushlstring(m_L, name.data(), name.size());
    lua_rawget(m_L, -2);
    auto v = toValue(m_L, -1);
    lua_settop(m_L, top);
    return v;
}

Result<> LuaContext::setGlobal(std::string_view name, const Value& value) {
    const int top = lua_gettop(m_L);
    lua_pushglobaltable(m_L);
    lua_pushlstring(m_L, name.data(), name.size());
    if (auto r = push(m_L, value); !r) {
        lua_settop(m_L, top);
        return r;
    }
    lua_rawset(m_L, -3);
    lua_settop(m_L, top);
    return {};
}

Result<InstanceHandle> LuaContext::createInstance(ScriptId script, const Value& args) {
    auto it = m_scripts.find(script);
    if (it == m_scripts.end()) {
        return makeError(ErrorCode::InvalidHandle, std::format("unknown script id {}", script));
    }
    if (it->second.result == LUA_NOREF) {
        return makeError(ErrorCode::InvalidState,
                         std::format("script '{}' has not been executed or returned nothing", it->second.name));
    }
    const int top = lua_gettop(m_L);
    lua_pushcfunction(m_L, &LuaContext::newInstanceHelper);
    lua_rawgeti(m_L, LUA_REGISTRYINDEX, it->second.result);
    if (auto r = push(m_L, args); !r) {
        lua_settop(m_L, top);
        return std::unexpected(r.error());
    }
    int nres = 0;
    const int status = protectedCall(m_L, 2, nres);
    if (status != LUA_OK) {
        Error e = makeLuaError(m_L, status);
        lua_settop(m_L, top);
        return std::unexpected(std::move(e));
    }
    lua_settop(m_L, top + 1);
    const int ref = luaL_ref(m_L, LUA_REGISTRYINDEX);
    lua_settop(m_L, top);
    const InstanceHandle h = m_nextInstance++;
    m_instances.emplace(h, ref);
    return h;
}

bool LuaContext::hasMethod(InstanceHandle instance, std::string_view method) {
    auto it = m_instances.find(instance);
    if (it == m_instances.end() || method.empty()) {
        return false;
    }
    const int top = lua_gettop(m_L);
    lua_pushcfunction(m_L, &LuaContext::hasMethodHelper);
    lua_rawgeti(m_L, LUA_REGISTRYINDEX, it->second);
    lua_pushlstring(m_L, method.data(), method.size());
    int nres = 0;
    const int status = protectedCall(m_L, 2, nres);
    bool has = false;
    if (status == LUA_OK) {
        has = nres > 0 && lua_toboolean(m_L, top + 1) != 0;
    } else {
        (void)makeLuaError(m_L, status);
    }
    lua_settop(m_L, top);
    return has;
}

Result<Value> LuaContext::callMethod(InstanceHandle instance, std::string_view method, std::span<const Value> args) {
    auto it = m_instances.find(instance);
    if (it == m_instances.end()) {
        return makeError(ErrorCode::InvalidHandle, std::format("unknown instance {}", instance));
    }
    const int top = lua_gettop(m_L);
    if (!lua_checkstack(m_L, static_cast<int>(args.size()) + 8)) {
        return makeError(ErrorCode::StackOverflow, "too many arguments");
    }
    lua_pushcfunction(m_L, &LuaContext::callMethodHelper);
    lua_rawgeti(m_L, LUA_REGISTRYINDEX, it->second);
    lua_pushlstring(m_L, method.data(), method.size());
    for (const Value& a : args) {
        if (auto r = push(m_L, a); !r) {
            lua_settop(m_L, top);
            return std::unexpected(r.error());
        }
    }
    int nres = 0;
    const int status = protectedCall(m_L, static_cast<int>(args.size()) + 2, nres);
    if (status != LUA_OK) {
        Error e = makeLuaError(m_L, status);
        lua_settop(m_L, top);
        return std::unexpected(std::move(e));
    }
    auto r = collectResults(m_L, top + 1, nres);
    lua_settop(m_L, top);
    return r;
}

void LuaContext::destroyInstance(InstanceHandle instance) {
    auto it = m_instances.find(instance);
    if (it != m_instances.end()) {
        luaL_unref(m_L, LUA_REGISTRYINDEX, it->second);
        m_instances.erase(it);
    }
}

Result<CoroutineId> LuaContext::createCoroutine(const FunctionRef& fn) {
    if (fn.context != m_host.policy().id) {
        return makeError(ErrorCode::InvalidHandle, "function reference belongs to another context");
    }
    auto it = m_functions.find(fn.id);
    if (it == m_functions.end()) {
        return makeError(ErrorCode::InvalidHandle, std::format("function reference {} was released", fn.id));
    }
    lua_State* T = lua_newthread(m_L);
    const int ref = luaL_ref(m_L, LUA_REGISTRYINDEX);
    lua_rawgeti(m_L, LUA_REGISTRYINDEX, it->second);
    lua_xmove(m_L, T, 1);
    const CoroutineId id = m_nextCoroutine++;
    m_coroutines.emplace(id, Coroutine{T, ref, false});
    return id;
}

Result<CoroutineStep> LuaContext::resumeCoroutine(CoroutineId co, std::span<const Value> args) {
    auto it = m_coroutines.find(co);
    if (it == m_coroutines.end()) {
        return makeError(ErrorCode::InvalidHandle, std::format("unknown coroutine {}", co));
    }
    Coroutine& c = it->second;
    if (c.dead) {
        return makeError(ErrorCode::InvalidState, std::format("coroutine {} has finished", co));
    }
    lua_State* T = c.thread;
    if (!lua_checkstack(T, static_cast<int>(args.size()) + 8)) {
        return makeError(ErrorCode::StackOverflow, "too many arguments");
    }
    for (const Value& a : args) {
        if (auto r = push(T, a); !r) {
            return std::unexpected(r.error());
        }
    }
    int nres = 0;
    beginEntry(T);
    int status = lua_resume(T, m_L, static_cast<int>(args.size()), &nres);
    endEntry();
    if ((status == LUA_OK || status == LUA_YIELD) && m_trip != Trip::None) {
        lua_pop(T, nres);
        nres = 0;
        lua_pushstring(T, "execution stopped (limit reached in a nested call)");
        status = LUA_ERRRUN;
    }
    if (status != LUA_OK && status != LUA_YIELD) {
        // 스택 추적 (오류가 난 코루틴의 스택)
        m_lastStack.clear();
        lua_Debug ar;
        for (int level = 0; level < 64 && lua_getstack(T, level, &ar) != 0; ++level) {
            if (lua_getinfo(T, "Snl", &ar) != 0 && std::strcmp(ar.what, "C") != 0) {
                m_lastStack.push_back(StackFrame{ar.name != nullptr ? ar.name : "",
                                                 SourceLocation{chunkNameOf(ar.source),
                                                                ar.currentline < 0 ? 0u
                                                                                   : static_cast<u32>(ar.currentline),
                                                                0, 0, 0}});
            }
        }
        if (lua_type(T, -1) != LUA_TSTRING) {
            luaL_tolstring(T, -1, nullptr);
            lua_remove(T, -2);
        }
        Error e = makeLuaError(T, status);
        c.dead = true;
        return std::unexpected(std::move(e));
    }
    CoroutineStep step;
    step.state = status == LUA_YIELD ? CoroutineStep::State::Yielded : CoroutineStep::State::Finished;
    const int base = lua_gettop(T) - nres + 1;
    auto v = collectResults(T, base, nres);
    if (!v) {
        return std::unexpected(v.error());
    }
    step.value = std::move(*v);
    if (status == LUA_OK) {
        c.dead = true;
    }
    return step;
}

void LuaContext::destroyCoroutine(CoroutineId co) {
    auto it = m_coroutines.find(co);
    if (it != m_coroutines.end()) {
        luaL_unref(m_L, LUA_REGISTRYINDEX, it->second.ref);
        m_coroutines.erase(it);
    }
}

Result<std::string> LuaContext::dumpBytecode(ScriptId script, bool stripDebugInfo) {
    if (m_host.policy().trust != TrustLevel::Trusted) {
        return makeError(ErrorCode::PermissionDenied, "bytecode dump is only available to trusted contexts");
    }
    auto it = m_scripts.find(script);
    if (it == m_scripts.end()) {
        return makeError(ErrorCode::InvalidHandle, std::format("unknown script id {}", script));
    }
    std::string out;
    lua_rawgeti(m_L, LUA_REGISTRYINDEX, it->second.chunk);
    lua_dump(
        m_L,
        [](lua_State*, const void* p, size_t sz, void* ud) -> int {
            static_cast<std::string*>(ud)->append(static_cast<const char*>(p), sz);
            return 0;
        },
        &out, stripDebugInfo ? 1 : 0);
    lua_pop(m_L, 1);
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// IDebugInspector

std::vector<DebugFrame> LuaContext::callStack() const {
    std::vector<DebugFrame> out;
    if (m_stopL == nullptr) {
        return out;
    }
    lua_Debug ar;
    for (int level = 0; lua_getstack(m_stopL, level, &ar) != 0; ++level) {
        if (lua_getinfo(m_stopL, "Snl", &ar) == 0) {
            break;
        }
        DebugFrame f;
        f.level = static_cast<u32>(level);
        f.function = ar.name != nullptr ? ar.name : (std::strcmp(ar.what, "main") == 0 ? "<main>" : "<anonymous>");
        f.location.file = chunkNameOf(ar.source);
        f.location.line = ar.currentline < 0 ? 0u : static_cast<u32>(ar.currentline);
        out.push_back(std::move(f));
    }
    return out;
}

std::vector<DebugVariable> LuaContext::locals(u32 level) const {
    std::vector<DebugVariable> out;
    lua_Debug ar;
    if (m_stopL == nullptr || lua_getstack(m_stopL, static_cast<int>(level), &ar) == 0) {
        return out;
    }
    auto* self = const_cast<LuaContext*>(this);
    for (int i = 1;; ++i) {
        const char* name = lua_getlocal(m_stopL, &ar, i);
        if (name == nullptr) {
            break;
        }
        if (name[0] != '(') { // 내부 임시 변수 제외
            auto v = self->toValue(m_stopL, -1, true);
            out.push_back(DebugVariable{name, v ? *v : Value("<?>"), luaL_typename(m_stopL, -1)});
        }
        lua_pop(m_stopL, 1);
    }
    return out;
}

std::vector<DebugVariable> LuaContext::upvalues(u32 level) const {
    std::vector<DebugVariable> out;
    lua_Debug ar;
    if (m_stopL == nullptr || lua_getstack(m_stopL, static_cast<int>(level), &ar) == 0) {
        return out;
    }
    if (lua_getinfo(m_stopL, "f", &ar) == 0) {
        return out;
    }
    auto* self = const_cast<LuaContext*>(this);
    for (int i = 1;; ++i) {
        const char* name = lua_getupvalue(m_stopL, -1, i);
        if (name == nullptr) {
            break;
        }
        auto v = self->toValue(m_stopL, -1, true);
        out.push_back(DebugVariable{name[0] != '\0' ? name : "?", v ? *v : Value("<?>"), luaL_typename(m_stopL, -1)});
        lua_pop(m_stopL, 1);
    }
    lua_pop(m_stopL, 1);
    return out;
}

Result<Value> LuaContext::global(std::string_view name) const {
    return const_cast<LuaContext*>(this)->getGlobal(name);
}

Result<Value> LuaContext::evaluate(u32 level, std::string_view expression) {
    lua_State* L = m_stopL != nullptr ? m_stopL : m_L;
    const int top = lua_gettop(L);
    const std::string code = "return " + std::string(expression);
    if (luaL_loadbufferx(L, code.data(), code.size(), "=(watch)", "t") != LUA_OK) {
        Error e = makeLuaError(L, LUA_ERRSYNTAX);
        lua_settop(L, top);
        return std::unexpected(std::move(e));
    }
    // 환경: 그 프레임의 지역 변수 → upvalue → 전역
    lua_newtable(L); // env
    lua_Debug ar;
    if (m_stopL != nullptr && lua_getstack(L, static_cast<int>(level), &ar) != 0) {
        if (lua_getinfo(L, "f", &ar) != 0) {
            for (int i = 1;; ++i) {
                const char* n = lua_getupvalue(L, -1, i);
                if (n == nullptr) {
                    break;
                }
                if (n[0] != '\0' && std::strcmp(n, "_ENV") != 0) {
                    lua_setfield(L, -3, n);
                } else {
                    lua_pop(L, 1);
                }
            }
            lua_pop(L, 1);
        }
        for (int i = 1;; ++i) {
            const char* n = lua_getlocal(L, &ar, i);
            if (n == nullptr) {
                break;
            }
            if (n[0] != '(') {
                lua_setfield(L, -2, n);
            } else {
                lua_pop(L, 1);
            }
        }
    }
    lua_createtable(L, 0, 1);
    lua_pushglobaltable(L);
    lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
    lua_setupvalue(L, -2, 1);
    lua_pushcfunction(L, &LuaContext::messageHandler);
    lua_insert(L, -2);
    const int status = lua_pcall(L, 0, 1, -2);
    if (status != LUA_OK) {
        Error e = makeLuaError(L, status);
        lua_settop(L, top);
        return std::unexpected(std::move(e));
    }
    auto v = toValue(L, -1, true);
    lua_settop(L, top);
    return v;
}

// ---------------------------------------------------------------------------------------------------------------
// 시간 · 모듈 캐시 · 스냅샷 · 결정론적 상태 제어

int LuaContext::luaTime(lua_State* L) {
    LuaContext* self = contextOf(L);
    if (self->m_host.policy().deterministic) {
        lua_pushnumber(L, static_cast<lua_Number>(self->m_deterministicTime));
    } else {
        const auto dt = std::chrono::steady_clock::now() - self->m_createdAt;
        lua_pushnumber(L, static_cast<lua_Number>(std::chrono::duration<f64>(dt).count()));
    }
    return 1;
}

Result<> LuaContext::clearModuleCache(std::string_view canonicalName) {
    if (m_L == nullptr || m_loadedRef == LUA_NOREF) {
        return {};
    }
    lua_rawgeti(m_L, LUA_REGISTRYINDEX, m_loadedRef);
    if (canonicalName.empty()) {
        // 전체 캐시 테이블 교체
        lua_pop(m_L, 1);
        luaL_unref(m_L, LUA_REGISTRYINDEX, m_loadedRef);
        lua_newtable(m_L);
        m_loadedRef = luaL_ref(m_L, LUA_REGISTRYINDEX);
        return {};
    }
    lua_pushlstring(m_L, canonicalName.data(), canonicalName.size());
    lua_pushnil(m_L);
    lua_rawset(m_L, -3);
    // ".lua" 확장자를 뗀 모듈 이름으로도 캐시될 수 있으므로 함께 정리
    if (canonicalName.ends_with(".lua")) {
        const std::string_view stem = canonicalName.substr(0, canonicalName.size() - 4);
        lua_pushlstring(m_L, stem.data(), stem.size());
        lua_pushnil(m_L);
        lua_rawset(m_L, -3);
    }
    lua_pop(m_L, 1);
    return {};
}

Result<> LuaContext::resetDeterministicState(u64 seed) {
    if (m_L == nullptr) {
        return makeError(ErrorCode::InvalidState, "Lua state is not open");
    }
    m_seed = seed;
    lua_getglobal(m_L, LUA_MATHLIBNAME);
    if (lua_istable(m_L, -1)) {
        lua_getfield(m_L, -1, "randomseed");
        if (lua_isfunction(m_L, -1)) {
            lua_pushinteger(m_L, static_cast<lua_Integer>(seed & 0x7FFFFFFFFFFFFFFFull));
            if (lua_pcall(m_L, 1, 0, 0) != LUA_OK) {
                Error e = makeLuaError(m_L, LUA_ERRRUN);
                lua_pop(m_L, 1);
                return std::unexpected(std::move(e));
            }
        } else {
            lua_pop(m_L, 1);
        }
    }
    lua_pop(m_L, 1);
    return {};
}

namespace {

bool isBuiltinGlobalKey(std::string_view k) noexcept {
    static const std::unordered_set<std::string_view> kBuiltins{
        "_G",       "_VERSION", "assert",       "collectgarbage", "coroutine", "debug",    "dofile",
        "error",    "getmetatable", "io",       "ipairs",         "load",      "loadfile", "math",
        "next",     "os",       "package",      "pairs",          "pcall",     "print",    "rawequal",
        "rawget",   "rawlen",   "rawset",       "require",        "select",    "semantoryta",
        "setmetatable", "string", "table",      "tonumber",       "tostring",  "type",     "utf8",
        "warn",     "xpcall",
    };
    return kBuiltins.contains(k);
}

// Lua 5.4 바이트코드 헤더 · 청크 구조 사전 검증
Result<> validateLuaBytecodeImpl(std::string_view bytes) {
    constexpr usize kMaxBytecodeBytes = 32u * 1024u * 1024u;
    if (bytes.size() < 29) {
        return makeError(ErrorCode::IntegrityError, "Lua bytecode is truncated (header < 29 bytes)");
    }
    if (bytes.size() > kMaxBytecodeBytes) {
        return makeError(ErrorCode::LimitExceeded, "Lua bytecode exceeds maximum size (32 MiB)");
    }
    if (bytes.substr(0, 4) != std::string_view("\x1bLua", 4)) {
        return makeError(ErrorCode::IntegrityError, "invalid Lua bytecode signature");
    }
    const u8 version = static_cast<u8>(bytes[4]);
    if (version != 0x54) {
        return makeError(ErrorCode::VersionMismatch,
                         std::format("incompatible Lua bytecode version 0x{:02x} (expected 0x54 for Lua 5.4)", version));
    }
    if (static_cast<u8>(bytes[5]) != 0x00) {
        return makeError(ErrorCode::VersionMismatch, "unsupported Lua bytecode format (expected official format 0)");
    }
    if (bytes.substr(6, 6) != std::string_view("\x19\x93\r\n\x1a\n", 6)) {
        return makeError(ErrorCode::IntegrityError, "corrupted Lua bytecode LUAC_DATA header");
    }
    const u8 instSize = static_cast<u8>(bytes[12]);
    const u8 intSize = static_cast<u8>(bytes[13]);
    const u8 numSize = static_cast<u8>(bytes[14]);
    if (instSize != 4 || intSize != static_cast<u8>(sizeof(lua_Integer)) ||
        numSize != static_cast<u8>(sizeof(lua_Number))) {
        return makeError(ErrorCode::VersionMismatch,
                         std::format("incompatible Lua bytecode word sizes (inst={}, int={}, num={})", instSize,
                                     intSize, numSize));
    }
    lua_Integer checkInt = 0;
    std::memcpy(&checkInt, bytes.data() + 15, sizeof(lua_Integer));
    if (checkInt != 0x5678) {
        return makeError(ErrorCode::IntegrityError, "Lua bytecode endianness / integer check failed");
    }
    lua_Number checkNum = 0;
    std::memcpy(&checkNum, bytes.data() + 15 + sizeof(lua_Integer), sizeof(lua_Number));
    if (checkNum != static_cast<lua_Number>(370.5)) {
        return makeError(ErrorCode::IntegrityError, "Lua bytecode floating-point format check failed");
    }
    // 격리된 임시 Lua 상태에서 청크 파싱 검증 (실행하지 않는다)
    lua_State* L = luaL_newstate();
    if (L == nullptr) {
        return makeError(ErrorCode::MemoryLimitExceeded, "cannot allocate temporary Lua state for bytecode validation");
    }
    const int rc = luaL_loadbufferx(L, bytes.data(), bytes.size(), "=validate", "b");
    if (rc != LUA_OK) {
        const char* msg = lua_tostring(L, -1);
        std::string errMsg = msg != nullptr ? msg : "malformed Lua bytecode";
        lua_close(L);
        return makeError(ErrorCode::IntegrityError, std::move(errMsg));
    }
    lua_close(L);
    return {};
}

Result<std::string> disassembleLuaBytecodeImpl(std::string_view bytes) {
    if (auto vr = validateLuaBytecodeImpl(bytes); !vr) {
        return std::unexpected(vr.error());
    }
    lua_State* L = luaL_newstate();
    if (L == nullptr) {
        return makeError(ErrorCode::MemoryLimitExceeded, "cannot allocate temporary Lua state for disassembler");
    }
    if (luaL_loadbufferx(L, bytes.data(), bytes.size(), "=disasm", "b") != LUA_OK) {
        const char* msg = lua_tostring(L, -1);
        std::string errMsg = msg != nullptr ? msg : "malformed Lua bytecode";
        lua_close(L);
        return makeError(ErrorCode::IntegrityError, std::move(errMsg));
    }
    lua_Debug ar{};
    lua_pushvalue(L, -1);
    lua_getinfo(L, ">Su", &ar);
    std::string out = std::format("; Lua 5.4 bytecode ({} bytes)\n", bytes.size());
    out += std::format("; source={} lines={}-{} params={} vararg={} upvalues={}\n",
                       ar.short_src, ar.linedefined, ar.lastlinedefined, static_cast<int>(ar.nparams),
                       ar.isvararg != 0 ? "true" : "false", static_cast<int>(ar.nups));
    for (int i = 1; i <= ar.nups; ++i) {
        const char* name = lua_getupvalue(L, -1, i);
        if (name != nullptr) {
            out += std::format("  upvalue[{}] = {}\n", i - 1, name[0] != '\0' ? name : "<anon>");
            lua_pop(L, 1);
        }
    }
    lua_close(L);
    return out;
}

} // namespace

Result<std::string> LuaContext::saveSnapshot() {
    if (m_L == nullptr) {
        return makeError(ErrorCode::InvalidState, "Lua state is not open");
    }
    if (m_entryDepth != 0) {
        return makeError(ErrorCode::InvalidState, "cannot save snapshot while executing");
    }
    const int top = lua_gettop(m_L);
    Value::Map globals;
    lua_pushglobaltable(m_L);
    lua_pushnil(m_L);
    while (lua_next(m_L, -2) != 0) {
        if (lua_type(m_L, -2) == LUA_TSTRING) {
            size_t klen = 0;
            const char* kstr = lua_tolstring(m_L, -2, &klen);
            const std::string_view key(kstr, klen);
            const int vtype = lua_type(m_L, -1);
            if (!isBuiltinGlobalKey(key) &&
                (vtype == LUA_TBOOLEAN || vtype == LUA_TNUMBER || vtype == LUA_TSTRING || vtype == LUA_TTABLE)) {
                auto val = toValue(m_L, -1, false);
                if (val) {
                    globals.push_back(MapEntry{Value(std::string(key)), std::move(*val)});
                }
            }
        }
        lua_pop(m_L, 1);
    }
    lua_settop(m_L, top);
    // 키 이름 순으로 정렬하여 결정론적 직렬화를 보장한다
    std::sort(globals.begin(), globals.end(), [](const MapEntry& a, const MapEntry& b) {
        return a.key.toStringView().value_or("") < b.key.toStringView().value_or("");
    });
    Value::Map root;
    root.push_back(MapEntry{Value("format"), Value(std::string("semantoryta.lua.snapshot.v1"))});
    root.push_back(MapEntry{Value("seed"), Value(m_seed)});
    root.push_back(MapEntry{Value("time"), Value(m_deterministicTime)});
    root.push_back(MapEntry{Value("globals"), Value::map(std::move(globals))});
    auto encoded = encodeValue(Value::map(std::move(root)));
    if (!encoded) {
        return std::unexpected(encoded.error());
    }
    return std::string(reinterpret_cast<const char*>(encoded->data()), encoded->size());
}

Result<> LuaContext::restoreSnapshot(std::string_view blob) {
    if (m_L == nullptr) {
        return makeError(ErrorCode::InvalidState, "Lua state is not open");
    }
    if (m_entryDepth != 0) {
        return makeError(ErrorCode::InvalidState, "cannot restore snapshot while executing");
    }
    std::span<const u8> span(reinterpret_cast<const u8*>(blob.data()), blob.size());
    auto decoded = decodeValue(span);
    if (!decoded) {
        return std::unexpected(decoded.error());
    }
    const Value* fmt = decoded->get("format");
    if (fmt == nullptr || fmt->toStringView().value_or("") != "semantoryta.lua.snapshot.v1") {
        return makeError(ErrorCode::VersionMismatch, "invalid or incompatible Lua snapshot format");
    }
    if (const Value* seedVal = decoded->get("seed")) {
        if (auto s = seedVal->toUInt64()) {
            m_seed = *s;
            if (m_host.policy().deterministic) {
                (void)resetDeterministicState(*s);
            }
        }
    }
    if (const Value* timeVal = decoded->get("time")) {
        if (auto t = timeVal->toDouble()) {
            m_deterministicTime = *t;
        }
    }
    const Value* globals = decoded->get("globals");
    if (globals == nullptr || !globals->isMap()) {
        return makeError(ErrorCode::IntegrityError, "Lua snapshot missing globals map");
    }
    const int top = lua_gettop(m_L);
    for (const MapEntry& entry : *globals->mapEntries()) {
        auto key = entry.key.toStringView();
        if (!key || isBuiltinGlobalKey(*key)) {
            continue;
        }
        if (auto r = push(m_L, entry.value); !r) {
            lua_settop(m_L, top);
            return r;
        }
        lua_setglobal(m_L, std::string(*key).c_str());
    }
    lua_settop(m_L, top);
    return {};
}

// ---------------------------------------------------------------------------------------------------------------

class LuaBackend final : public IScriptBackend {
public:
    LuaBackend() {
        m_info.name = kBackendName;
        m_info.language = "Lua 5.4";
        m_info.version = SEMANTORYTA_LUA_VERSION_STRING;
        m_info.extensions = {".lua"};
        m_info.license = "MIT (Lua.org, PUC-Rio)";
        m_info.description = "Reference Lua 5.4 interpreter compiled as C++; restricted stdlib, instruction/memory/"
                             "time/depth limits, coroutines, snapshots, bytecode validation, debugging hooks";
        m_caps = BackendCapabilities{Capability::Interpreter,       Capability::Bytecode,
                                     Capability::GarbageCollection, Capability::Coroutine,
                                     Capability::Debugging,         Capability::InstructionLimit,
                                     Capability::MemoryLimit,       Capability::ExecutionInterrupt,
                                     Capability::StateSerialization, Capability::Deterministic,
                                     Capability::NativeBinding,     Capability::ModuleImport,
                                     Capability::HotReload,         Capability::Profiling,
                                     Capability::SourceCompile,     Capability::ParallelContexts,
                                     Capability::Instances,         Capability::StackDepthLimit};
    }
    [[nodiscard]] const BackendInfo& info() const noexcept override { return m_info; }
    [[nodiscard]] BackendCapabilities capabilities() const noexcept override { return m_caps; }
    Result<std::unique_ptr<IBackendContext>> createContext(IHostBridge& host) override {
        auto ctx = std::make_unique<LuaContext>(host, m_info);
        if (auto r = ctx->open(); !r) {
            return std::unexpected(r.error());
        }
        return std::unique_ptr<IBackendContext>(std::move(ctx));
    }
    Result<> validateBytecode(std::string_view bytes) const override { return validateLuaBytecodeImpl(bytes); }
    Result<std::string> disassembleBytecode(std::string_view bytes) const override {
        return disassembleLuaBytecodeImpl(bytes);
    }

private:
    BackendInfo m_info;
    BackendCapabilities m_caps;
};

} // namespace

std::unique_ptr<IScriptBackend> createBackend() {
    return std::make_unique<LuaBackend>();
}

} // namespace semantoryta::backends::lua
