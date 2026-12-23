#pragma once
// 스크립트 실행 컨텍스트 (Context 모듈). docs/API.md "Context", docs/SECURITY.md.
//
// 컨텍스트 = 독립된 실행 환경 하나 (게임 월드 · 서버 Room · 플레이어 · UI · 플러그인 · 시험마다). 컨텍스트마다
// 전역 상태 · 권한 · 메모리 · 실행 예산 · 모듈 캐시 · 인스턴스가 따로 있다.
//
// ⚠ 논리적 분리 ≠ 보안 격리. 같은 프로세스의 Restricted 컨텍스트는 백엔드 (Lua VM 등) 의 한도 · 허락 목록에 기대며,
// 백엔드 자체의 결함에서 프로세스를 지키지 못한다. 신뢰되지 않은 외부 코드는 TrustLevel::Isolated — 별도 Worker
// 프로세스 (isolation/Worker.hpp) 에서만 돈다 (Runtime::createContext 는 같은 프로세스 Isolated 를 거부한다).
//
// 컨텍스트는 IHostBridge 를 구현한다 — 백엔드가 네이티브 함수를 부를 때 여기서 권한 · 도메인 · 스레드를 검사한다.
//
// 스레드 안전: 컨텍스트 하나는 한 번에 한 스레드만 쓴다. interrupt() 는 어느 스레드에서나.

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <semantoryta/backend/Backend.hpp>
#include <semantoryta/diagnostics/Diagnostic.hpp>
#include <semantoryta/lifecycle/Lifecycle.hpp>
#include <semantoryta/module/ModuleResolver.hpp>
#include <semantoryta/runtime/ScriptInstance.hpp>

namespace semantoryta {

class Runtime;
class ResourceTracker;

// 서버 · 클라이언트 실행 분리 (docs/SECURITY.md 7장). Client 컨텍스트는 permissions 에 무엇이 있든
// server.authority 권한이 필요한 API 를 부를 수 없다.

// 컨텍스트 실행 상태
enum class ContextState : u8 { Created, Ready, Running, Paused, Closed };

[[nodiscard]] std::string_view executionDomainName(ExecutionDomain d) noexcept;
[[nodiscard]] std::string_view contextStateName(ContextState s) noexcept;

struct ContextConfig {
    std::string name;
    std::string backend; // 등록 이름 ("lua")
    TrustLevel trust = TrustLevel::Restricted;
    ResourceLimits limits = ResourceLimits::restrictedDefaults();
    PermissionSet permissions; // Default Deny
    ModulePolicy modules;      // 스크립트 모듈 뿌리 · 네이티브 모듈 허락 목록 · 별칭 · 내장 모듈
    ExecutionDomain domain = ExecutionDomain::Any;
    bool deterministic = false;
    u64 seed = 0;
    bool allowBytecode = false; // Trusted 만
    bool debugging = false;     // Restricted 는 system.debug 권한도 필요
    bool exposeGlobalModule = true;
    LifecycleNames lifecycle = LifecycleNames::semantoryta();
    CustomAllocator allocator;  // 사용자 정의 메모리 할당자 (선택)
    GcPolicy gcPolicy;          // 가비지 컬렉션 정책 (선택)

    // 편의: 신뢰된 애플리케이션 코드 (모든 권한 · 한도 없음 · 모든 네이티브 모듈)
    [[nodiscard]] static ContextConfig trusted(std::string name, std::string backend);
    // 편의: 제한형 사용자 스크립트 (권한 없음 · 보수적 한도)
    [[nodiscard]] static ContextConfig restricted(std::string name, std::string backend);
};

struct ReloadOptions {
    // 인스턴스마다 이전 상태 → 새 상태. 없으면: onSave → (새 인스턴스) onReload(state) 또는 onRestore(state)
    std::function<Result<Value>(const Value& oldState, ScriptInstance& instance)> migrate;
    bool restartInstances = true; // 새 인스턴스에 onCreate/onStart 를 다시 부를까 (false = onReload 만)
};

struct ReloadReport {
    ScriptId oldScript = 0;
    ScriptId newScript = 0;
    u32 instancesMigrated = 0;
    bool rolledBack = false;
    std::optional<Error> error;
};

class Context final : public IHostBridge {
public:
    Context(Runtime& runtime, ContextId id, ContextConfig config, IScriptBackend& backend);
    ~Context() override;
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;

    Result<> open(); // 백엔드 컨텍스트 만들기 (Runtime::createContext 가 부른다)

    [[nodiscard]] ContextId id() const noexcept { return m_id; }
    [[nodiscard]] const std::string& name() const noexcept { return m_config.name; }
    [[nodiscard]] const ContextConfig& config() const noexcept { return m_config; }
    [[nodiscard]] IScriptBackend& backend() const noexcept { return m_backend; }
    [[nodiscard]] IBackendContext& backendContext() const noexcept { return *m_impl; }
    [[nodiscard]] Runtime& runtime() const noexcept { return m_runtime; }
    [[nodiscard]] ResourceTracker& resources() const noexcept { return *m_resources; }
    [[nodiscard]] const ModuleResolver& resolver() const noexcept { return *m_resolver; }

    // --- 스크립트 ---
    Result<ScriptId> load(const ScriptSource& source);
    Result<ScriptId> loadFile(const std::filesystem::path& file); // 가상 이름 = 모듈 뿌리 기준 경로, 없으면 파일 이름
    Result<Value> execute(ScriptId script);
    Result<Value> run(const ScriptSource& source); // load + execute
    Result<> unload(ScriptId script);
    [[nodiscard]] const ScriptSource* source(ScriptId script) const;

    Result<FunctionRef> function(std::string_view path);
    Result<Value> call(std::string_view function, std::span<const Value> args = {});
    Result<Value> invoke(const FunctionRef& fn, std::span<const Value> args = {});
    Result<Value> global(std::string_view name);
    Result<> setGlobal(std::string_view name, const Value& value);

    // --- 인스턴스 ---
    // Loaded 상태로 만든다 — initialize() · start() 는 부른 쪽이 (또는 spawn)
    Result<std::shared_ptr<ScriptInstance>> createInstance(ScriptId script, const Value& args = {});
    // create + initialize + start + 스케줄러에 붙이기
    Result<std::shared_ptr<ScriptInstance>> spawn(ScriptId script, const Value& args = {}, i32 priority = 0);
    [[nodiscard]] std::vector<std::shared_ptr<ScriptInstance>> instances() const;
    [[nodiscard]] std::shared_ptr<ScriptInstance> instance(InstanceId id) const;
    void forgetInstance(InstanceId id); // ScriptInstance::destroy 가 부른다

    // --- 핫 리로드 (스크립트 하나 교체 — 실패하면 이전 상태 유지) ---
    Result<ReloadReport> reload(ScriptId script, const ScriptSource& newSource, const ReloadOptions& options = {});

    // --- 코루틴 ---
    Result<CoroutineId> createCoroutine(const FunctionRef& fn);
    Result<CoroutineStep> resume(CoroutineId co, std::span<const Value> args = {});
    void destroyCoroutine(CoroutineId co);

    void interrupt() noexcept;
    void collectGarbage();
    Result<> setGcPolicy(const GcPolicy& policy);
    Result<> gcStep(u32 stepKb = 64);
    [[nodiscard]] MemoryStats memoryStats() const;
    [[nodiscard]] ExecutionStats executionStats() const;
    Result<> attachDebugger(DebugSession* session);

    // --- 실행 상태 제어 · 재사용 · 취소 ---
    [[nodiscard]] ContextState state() const noexcept { return m_state; }
    Result<> pause();
    Result<> resumeExecution();
    Result<> reset(); // 기존 스크립트 · 인스턴스 · 상태를 정리하고 동일 설정으로 재사용
    void setCancellationToken(std::optional<CancellationToken> token);
    void clearCancellationToken() noexcept { m_cancelToken.reset(); }
    [[nodiscard]] bool isCancelled() const noexcept { return m_cancelToken && m_cancelToken->cancelled(); }

    // --- 모듈 캐시 · 바이트코드 · 스냅샷 · 결정론 ---
    Result<> clearModuleCache(std::string_view canonicalName = {});
    Result<std::string> dumpBytecode(ScriptId script, bool stripDebugInfo = false);
    Result<> validateBytecode(std::string_view bytes) const;
    Result<std::string> disassembleBytecode(std::string_view bytes) const;
    Result<std::string> saveSnapshot();
    Result<> restoreSnapshot(std::string_view blob);
    Result<> resetDeterministicState(u64 seed);
    void setDeterministicTime(f64 seconds) noexcept;
    [[nodiscard]] f64 deterministicTime() const noexcept { return m_deterministicTime; }

    // 지금 유효한 권한 (다른 컨텍스트에서 불린 동안은 교집합)
    [[nodiscard]] const PermissionSet& effectivePermissions() const noexcept;
    // 오류를 진단으로 (컨텍스트 · 스크립트 · 인스턴스 정보 + 신뢰되지 않은 컨텍스트면 경로 가림)
    void report(const Error& e, Severity severity = Severity::Error, ScriptId script = 0, InstanceId instance = 0);

    // --- IHostBridge ---
    [[nodiscard]] const ContextPolicy& policy() const noexcept override { return m_policy; }
    Result<Value> callNative(const NativeFunction& fn, std::span<const Value> args) override;
    Result<ResolvedModule> resolveModule(std::string_view specifier, std::string_view importer) override;
    [[nodiscard]] std::vector<const NativeModule*> globalModules() override;
    Result<Value> callFunction(const FunctionRef& fn, std::span<const Value> args) override;
    ObjectRegistry& objects() override;
    TypeRegistry& types() override;
    [[nodiscard]] const BindingRegistry& bindings() override;
    void print(std::string_view text) override;
    Result<> publishEvent(std::string_view name, const Value& payload, bool deferred) override;
    Result<SubscriptionId> subscribeEvent(std::string_view name, const FunctionRef& handler, i32 priority) override;
    Result<> unsubscribeEvent(SubscriptionId id) override;
    [[nodiscard]] Profiler* profiler() noexcept override;

private:
    friend class Runtime;
    void close(); // 인스턴스 · 구독 · 작업 · 객체 정리 (Runtime::destroyContext)
    Error decorate(Error e) const;

    Runtime& m_runtime;
    ContextId m_id;
    ContextConfig m_config;
    ContextPolicy m_policy;
    IScriptBackend& m_backend;
    std::unique_ptr<IBackendContext> m_impl;
    std::unique_ptr<ResourceTracker> m_resources;
    std::unique_ptr<ModuleResolver> m_resolver;
    std::map<ScriptId, ScriptSource> m_sources;
    std::map<InstanceId, std::shared_ptr<ScriptInstance>> m_instances;
    std::vector<SubscriptionId> m_subscriptions;
    std::vector<PermissionSet> m_permissionStack; // 다른 컨텍스트에서 불린 동안의 유효 권한
    std::optional<CancellationToken> m_cancelToken;
    f64 m_deterministicTime = 0.0;
    ContextState m_state = ContextState::Created;
    bool m_closed = false;
};

} // namespace semantoryta
