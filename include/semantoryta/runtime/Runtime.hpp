#pragma once
// Semantoryta 런타임 (Runtime 모듈). docs/ARCHITECTURE.md 3장, docs/API.md "Runtime".
//
// 런타임 하나가 갖는 것: 등록된 백엔드 · 네이티브 바인딩 (모든 백엔드가 같은 정의를 쓴다) · 타입 · 네이티브 객체 ·
// 이벤트 버스 · 스케줄러 · 진단 · 프로파일러 · 컨텍스트들.
//
// 컨텍스트를 만들 때 검사 (docs/SECURITY.md 3장):
//   - Restricted: 백엔드가 InstructionLimit · MemoryLimit · ExecutionInterrupt · StackDepthLimit 를 실제로 강제해야 한다.
//                 한도 (명령 · 메모리 · 시간 · 깊이) 가 모두 있어야 한다. 바이트코드 로드 · system.native_ffi ·
//                 system.dynamic_library · system.process 권한 금지. nativeAllowlist "*" 금지.
//   - Isolated:   같은 프로세스에서는 만들지 않는다 (IsolationUnavailable) — isolation::WorkerProcess 를 쓴다.
//   - deterministic: 백엔드가 Capability::Deterministic 이어야 한다. system.time 권한을 지운다.
//   - debugging (Trusted 아님): system.debug 권한이 있어야 한다.
//   - 바인딩은 첫 컨텍스트를 만들 때 검증 · 동결된다 (그 뒤 등록 = 오류).
//
// 스레드: Runtime 을 만든 스레드가 소유 스레드다. createContext · update · 바인딩 등록은 소유 스레드에서.
// interruptAll · Context::interrupt 는 어느 스레드에서나.

#include <memory>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <semantoryta/backend/Backend.hpp>
#include <semantoryta/binding/Binding.hpp>
#include <semantoryta/binding/ObjectRegistry.hpp>
#include <semantoryta/diagnostics/Diagnostic.hpp>
#include <semantoryta/event/EventBus.hpp>
#include <semantoryta/profiler/Profiler.hpp>
#include <semantoryta/runtime/Context.hpp>
#include <semantoryta/scheduler/Scheduler.hpp>
#include <semantoryta/type/TypeRegistry.hpp>

namespace semantoryta {

struct RuntimeConfig {
    std::string name = "semantoryta";
    bool profiling = false;
    EventBusLimits events;
    SchedulerConfig scheduler;
    bool printToLog = true; // 스크립트 print → Axiontela 로그 (false 면 printHandler 만)
    std::function<void(const Context&, std::string_view)> printHandler;
};

struct RuntimeStats {
    usize backends = 0;
    usize contexts = 0;
    usize instances = 0;
    usize liveObjects = 0;
    u64 nativeCalls = 0;
    u64 nativeCallsDenied = 0;
    u64 crossContextCalls = 0;
    u64 eventsPublished = 0;
    u64 totalHeapBytes = 0;
    u64 peakHeapBytes = 0;
    u64 totalAllocations = 0;
    u64 totalDeallocations = 0;
    u64 totalFailedAllocations = 0;
    u64 totalGcRuns = 0;
    u64 totalGcTimeNs = 0;
    SchedulerStats scheduler;
};

class Runtime {
public:
    explicit Runtime(RuntimeConfig config = {});
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    // --- 백엔드 ---
    Result<> registerBackend(std::unique_ptr<IScriptBackend> backend);
    [[nodiscard]] IScriptBackend* backend(std::string_view name) const;
    [[nodiscard]] IScriptBackend* backendForFile(std::string_view fileName) const; // 확장자로
    [[nodiscard]] std::vector<IScriptBackend*> backends() const;

    // --- 바인딩 (모든 백엔드 공통) ---
    ModuleBuilder registerModule(std::string name) { return m_bindings.module(std::move(name)); }
    template <class T>
    ClassBuilder<T> registerClass(std::string name, std::string module = {}) {
        return m_bindings.registerClass<T>(std::move(name), std::move(module));
    }
    [[nodiscard]] BindingRegistry& bindings() noexcept { return m_bindings; }
    [[nodiscard]] TypeRegistry& types() noexcept { return m_types; }
    [[nodiscard]] ObjectRegistry& objects() noexcept { return m_objects; }
    [[nodiscard]] EventBus& events() noexcept { return m_events; }
    [[nodiscard]] Scheduler& scheduler() noexcept { return *m_scheduler; }
    [[nodiscard]] Profiler& profilerRef() noexcept { return m_profiler; }
    [[nodiscard]] DiagnosticSink& diagnostics() noexcept { return m_diagnostics; }
    [[nodiscard]] const RuntimeConfig& config() const noexcept { return m_config; }

    // --- 컨텍스트 ---
    Result<Context*> createContext(ContextConfig config);
    Result<> destroyContext(ContextId id);
    [[nodiscard]] Context* context(ContextId id) const;
    [[nodiscard]] Context* findContext(std::string_view name) const;
    [[nodiscard]] std::vector<Context*> contexts() const;

    // 다른 컨텍스트의 함수 호출. 호출자 (caller == nullptr 이면 호스트) 의 유효 권한과 대상 컨텍스트 권한의 교집합으로
    // 실행한다 (권한 우회 방지). 다른 컨텍스트면 호출자에게 context.call 권한이 필요하다 (Trusted 제외).
    Result<Value> callFunction(Context* caller, const FunctionRef& fn, std::span<const Value> args);

    // 호스트 → 이벤트 (source = 0)
    Result<> publish(std::string_view name, const Value& payload = {}, bool deferred = false);

    // 한 프레임: 스케줄러 (작업 · 고정 틱 · update · late update) + 지연 이벤트 배달
    Result<> update(f64 dt);
    void interruptAll() noexcept;

    [[nodiscard]] std::thread::id ownerThread() const noexcept { return m_owner; }
    [[nodiscard]] bool onOwnerThread() const noexcept { return std::this_thread::get_id() == m_owner; }
    [[nodiscard]] RuntimeStats statistics() const;

    // --- 내부 (Context 용) ---
    void countNativeCall(bool denied) noexcept;
    void countCrossContextCall() noexcept { ++m_crossCalls; }
    void countEvent() noexcept { ++m_eventsPublished; }
    void deliverPrint(const Context& c, std::string_view text);

private:
    Result<> validateConfig(ContextConfig& config, const IScriptBackend& backend) const;

    RuntimeConfig m_config;
    std::thread::id m_owner;
    TypeRegistry m_types;
    BindingRegistry m_bindings;
    ObjectRegistry m_objects;
    EventBus m_events;
    Profiler m_profiler;
    DiagnosticSink m_diagnostics;
    std::vector<std::unique_ptr<IScriptBackend>> m_backends;
    std::unordered_map<ContextId, std::unique_ptr<Context>> m_contexts;
    std::unique_ptr<Scheduler> m_scheduler;
    ContextId m_nextContext = 1;
    std::atomic<u64> m_nativeCalls{0};
    std::atomic<u64> m_nativeDenied{0};
    std::atomic<u64> m_crossCalls{0};
    std::atomic<u64> m_eventsPublished{0};
    SubscriptionId m_schedulerHook = 0;
};

} // namespace semantoryta
