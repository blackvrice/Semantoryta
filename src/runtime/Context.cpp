#include <semantoryta/runtime/Context.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <fstream>
#include <sstream>

#include <semantoryta/binding/Binding.hpp>
#include <semantoryta/profiler/Profiler.hpp>
#include <semantoryta/runtime/Runtime.hpp>

namespace semantoryta {

namespace {

std::atomic<InstanceId> g_nextInstance{1};

constexpr usize kMaxEventNameBytes = 128;

// 다른 컨텍스트에서 불린 동안 유효 권한을 쌓는다
struct PermissionGuard {
    std::vector<PermissionSet>& stack;
    PermissionGuard(std::vector<PermissionSet>& s, PermissionSet p) : stack(s) { stack.push_back(std::move(p)); }
    ~PermissionGuard() { stack.pop_back(); }
    PermissionGuard(const PermissionGuard&) = delete;
    PermissionGuard& operator=(const PermissionGuard&) = delete;
};

} // namespace

std::string_view contextStateName(ContextState s) noexcept {
    switch (s) {
    case ContextState::Created:
        return "created";
    case ContextState::Ready:
        return "ready";
    case ContextState::Running:
        return "running";
    case ContextState::Paused:
        return "paused";
    case ContextState::Closed:
        return "closed";
    }
    return "?";
}

struct RunningStateGuard {
    ContextState& state;
    ContextState prev;
    explicit RunningStateGuard(ContextState& s) noexcept : state(s), prev(s) {
        if (state == ContextState::Ready) {
            state = ContextState::Running;
        }
    }
    ~RunningStateGuard() {
        if (state == ContextState::Running) {
            state = prev == ContextState::Created ? ContextState::Ready : prev;
        }
    }
    RunningStateGuard(const RunningStateGuard&) = delete;
    RunningStateGuard& operator=(const RunningStateGuard&) = delete;
};

std::string_view executionDomainName(ExecutionDomain d) noexcept {
    switch (d) {
    case ExecutionDomain::Any:
        return "any";
    case ExecutionDomain::Server:
        return "server";
    case ExecutionDomain::Client:
        return "client";
    case ExecutionDomain::Shared:
        return "shared";
    }
    return "?";
}

ContextConfig ContextConfig::trusted(std::string name, std::string backend) {
    ContextConfig c;
    c.name = std::move(name);
    c.backend = std::move(backend);
    c.trust = TrustLevel::Trusted;
    c.limits = ResourceLimits{};
    c.permissions = PermissionSet::all();
    c.modules.nativeAllowlist = {"*"};
    c.debugging = true;
    return c;
}

ContextConfig ContextConfig::restricted(std::string name, std::string backend) {
    ContextConfig c;
    c.name = std::move(name);
    c.backend = std::move(backend);
    c.trust = TrustLevel::Restricted;
    c.limits = ResourceLimits::restrictedDefaults();
    return c;
}

Context::Context(Runtime& runtime, ContextId id, ContextConfig config, IScriptBackend& backend)
    : m_runtime(runtime), m_id(id), m_config(std::move(config)), m_backend(backend) {
    m_policy.name = m_config.name;
    m_policy.id = m_id;
    m_policy.trust = m_config.trust;
    m_policy.limits = m_config.limits;
    m_policy.permissions = m_config.permissions;
    m_policy.domain = m_config.domain;
    m_policy.deterministic = m_config.deterministic;
    m_policy.seed = m_config.seed;
    m_policy.allowBytecode = m_config.allowBytecode;
    m_policy.debugging = m_config.debugging;
    m_policy.exposeGlobalModule = m_config.exposeGlobalModule;
    m_policy.allocator = m_config.allocator;
    m_policy.gcPolicy = m_config.gcPolicy;
    if (m_config.modules.extensions.empty()) {
        m_config.modules.extensions = backend.info().extensions;
    }
    m_resources = std::make_unique<ResourceTracker>(m_config.limits);
    m_resolver = std::make_unique<ModuleResolver>(m_config.modules);
}

Context::~Context() {
    if (!m_closed) {
        close();
    }
}

Result<> Context::open() {
    auto impl = m_backend.createContext(*this);
    if (!impl) {
        return std::unexpected(decorate(impl.error()));
    }
    m_impl = std::move(*impl);
    m_closed = false;
    m_state = ContextState::Ready;
    if (m_config.gcPolicy.mode != GcMode::Auto && m_backend.capabilities().has(Capability::GarbageCollection)) {
        (void)m_impl->applyGcPolicy(m_config.gcPolicy);
    }
    return {};
}

void Context::close() {
    if (m_closed) {
        return;
    }
    // 인스턴스: 살아 있는 것은 정지 · 파괴 (onStop · onDestroy 를 부른다)
    std::vector<std::shared_ptr<ScriptInstance>> live;
    live.reserve(m_instances.size());
    for (auto& [id, inst] : m_instances) {
        live.push_back(inst);
    }
    for (auto& inst : live) {
        if (inst->state() != LifecycleState::Destroyed) {
            (void)inst->destroy();
        }
    }
    for (auto& inst : live) {
        inst->detachFromContext();
    }
    m_instances.clear();
    m_runtime.events().unsubscribeOwner(m_id);
    m_subscriptions.clear();
    m_runtime.scheduler().removeContext(m_id);
    m_runtime.objects().destroyOwnedBy(m_id);
    m_sources.clear();
    m_impl.reset();
    m_closed = true;
    m_state = ContextState::Closed;
}

Error Context::decorate(Error e) const {
    if (e.backend.empty()) {
        e.backend = m_backend.info().name;
    }
    return e;
}

const PermissionSet& Context::effectivePermissions() const noexcept {
    return m_permissionStack.empty() ? m_config.permissions : m_permissionStack.back();
}

void Context::report(const Error& e, Severity severity, ScriptId script, InstanceId instance) {
    Diagnostic d = Diagnostic::fromError(decorate(e), severity);
    d.context = m_id;
    d.script = script;
    d.instance = instance;
    d.backend = m_backend.info().name;
    d.language = m_backend.info().language;
    m_runtime.diagnostics().report(std::move(d));
}

// ---------------------------------------------------------------------------------------------------------------
// 스크립트

Result<ScriptId> Context::load(const ScriptSource& source) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (source.kind == SourceKind::Bytecode) {
        if (!m_config.allowBytecode || m_config.trust != TrustLevel::Trusted) {
            return makeError(ErrorCode::PermissionDenied,
                             std::format("context '{}' does not accept bytecode (trusted contexts with allowBytecode only)",
                                         m_config.name));
        }
        // 외부 바이트코드는 실행 전 반드시 검증한다
        auto vr = m_backend.validateBytecode(source.code);
        if (!vr && vr.error().code != ErrorCode::Unsupported) {
            return std::unexpected(decorate(vr.error()));
        }
    }
    if (m_config.modules.maxModuleBytes != 0 && source.code.size() > m_config.modules.maxModuleBytes) {
        return makeError(ErrorCode::LimitExceeded, std::format("script '{}' is {} bytes (limit {})", source.name,
                                                               source.code.size(), m_config.modules.maxModuleBytes));
    }
    Profiler::Scope scope(profiler(), source.name, ProfileCategory::Compile);
    auto id = m_impl->load(source);
    if (!id) {
        return std::unexpected(decorate(id.error()));
    }
    m_sources[*id] = source;
    return id;
}

Result<ScriptId> Context::loadFile(const std::filesystem::path& file) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        return makeError(ErrorCode::NotFound, std::format("script file not found: {}", file.filename().string()));
    }
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        return makeError(ErrorCode::IoError, std::format("cannot open script file: {}", file.filename().string()));
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    ScriptSource src;
    if (auto v = m_resolver->virtualPathOf(file)) {
        src.name = *v;
    } else {
        src.name = file.filename().generic_string();
    }
    src.code = std::move(ss).str();
    src.hostPath = file;
    return load(src);
}

Result<Value> Context::execute(ScriptId script) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (m_state == ContextState::Paused) {
        return makeError(ErrorCode::InvalidState, std::format("context '{}' is paused", m_config.name));
    }
    if (isCancelled()) {
        return makeError(ErrorCode::Cancelled, std::format("context '{}' execution cancelled", m_config.name));
    }
    auto it = m_sources.find(script);
    Profiler::Scope scope(profiler(), it != m_sources.end() ? std::string_view(it->second.name) : "<script>",
                          ProfileCategory::ScriptFunction);
    RunningStateGuard guard(m_state);
    auto r = m_impl->execute(script);
    if (!r) {
        return std::unexpected(decorate(r.error()));
    }
    return r;
}

Result<Value> Context::run(const ScriptSource& source) {
    auto id = load(source);
    if (!id) {
        return std::unexpected(id.error());
    }
    return execute(*id);
}

Result<> Context::unload(ScriptId script) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    for (const auto& [id, inst] : m_instances) {
        if (inst->script() == script && inst->state() != LifecycleState::Destroyed) {
            return makeError(ErrorCode::InvalidState,
                             std::format("script {} still has live instance {} — destroy it first", script, id));
        }
    }
    auto r = m_impl->unload(script);
    if (r) {
        m_sources.erase(script);
    }
    return r;
}

const ScriptSource* Context::source(ScriptId script) const {
    auto it = m_sources.find(script);
    return it == m_sources.end() ? nullptr : &it->second;
}

Result<FunctionRef> Context::function(std::string_view path) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    return m_impl->findFunction(path);
}

Result<Value> Context::call(std::string_view function, std::span<const Value> args) {
    auto fn = this->function(function);
    if (!fn) {
        return std::unexpected(fn.error());
    }
    auto r = invoke(*fn, args);
    m_impl->releaseFunction(*fn);
    return r;
}

Result<Value> Context::invoke(const FunctionRef& fn, std::span<const Value> args) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (m_state == ContextState::Paused) {
        return makeError(ErrorCode::InvalidState, std::format("context '{}' is paused", m_config.name));
    }
    if (isCancelled()) {
        return makeError(ErrorCode::Cancelled, std::format("context '{}' execution cancelled", m_config.name));
    }
    if (fn.context != m_id) {
        // 다른 컨텍스트의 함수 — 호스트가 부르는 것으로 (권한 교집합 = 대상 권한)
        return m_runtime.callFunction(nullptr, fn, args);
    }
    RunningStateGuard guard(m_state);
    auto r = m_impl->invoke(fn, args);
    if (!r) {
        return std::unexpected(decorate(r.error()));
    }
    return r;
}

Result<Value> Context::global(std::string_view name) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    return m_impl->getGlobal(name);
}

Result<> Context::setGlobal(std::string_view name, const Value& value) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    return m_impl->setGlobal(name, value);
}

// ---------------------------------------------------------------------------------------------------------------
// 인스턴스

Result<std::shared_ptr<ScriptInstance>> Context::createInstance(ScriptId script, const Value& args) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (!m_backend.capabilities().has(Capability::Instances)) {
        return unsupported(m_backend.info().name, "script instances");
    }
    if (!m_sources.contains(script)) {
        return makeError(ErrorCode::InvalidHandle, std::format("unknown script id {}", script));
    }
    auto handle = m_impl->createInstance(script, args);
    if (!handle) {
        return std::unexpected(decorate(handle.error()));
    }
    const InstanceId id = g_nextInstance.fetch_add(1, std::memory_order_relaxed);
    auto inst = std::make_shared<ScriptInstance>(*this, id, script, *handle, args);
    m_instances.emplace(id, inst);
    return inst;
}

Result<std::shared_ptr<ScriptInstance>> Context::spawn(ScriptId script, const Value& args, i32 priority) {
    auto inst = createInstance(script, args);
    if (!inst) {
        return inst;
    }
    std::shared_ptr<ScriptInstance> p = *inst;
    Result<> r = p->initialize();
    if (r) {
        r = p->start();
    }
    if (!r) {
        (void)p->destroy();
        return std::unexpected(r.error());
    }
    m_runtime.scheduler().attach(p, priority);
    return p;
}

std::vector<std::shared_ptr<ScriptInstance>> Context::instances() const {
    std::vector<std::shared_ptr<ScriptInstance>> out;
    out.reserve(m_instances.size());
    for (const auto& [id, inst] : m_instances) {
        out.push_back(inst);
    }
    return out;
}

std::shared_ptr<ScriptInstance> Context::instance(InstanceId id) const {
    auto it = m_instances.find(id);
    return it == m_instances.end() ? nullptr : it->second;
}

void Context::forgetInstance(InstanceId id) {
    m_runtime.scheduler().detach(id);
    auto it = m_instances.find(id);
    if (it != m_instances.end()) {
        std::shared_ptr<ScriptInstance> keep = std::move(it->second); // 부른 쪽 (destroy) 이 끝날 때까지
        m_instances.erase(it);
        (void)keep;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// 핫 리로드: 컴파일 → 검증 (실행) → 새 상태 준비 (인스턴스) → 상태 이전 → 커밋. 어느 단계든 실패하면 새 것을 버리고
// 이전 것을 그대로 둔다. 이미 일어난 외부 부작용 (onSave · onCreate 가 한 일) 은 되돌리지 않는다.

Result<ReloadReport> Context::reload(ScriptId script, const ScriptSource& newSource, const ReloadOptions& options) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (!m_sources.contains(script)) {
        return makeError(ErrorCode::InvalidHandle, std::format("unknown script id {}", script));
    }
    if (!m_backend.capabilities().has(Capability::HotReload)) {
        return unsupported(m_backend.info().name, "hot reload");
    }
    ReloadReport rep;
    rep.oldScript = script;

    auto fail = [&](Error e, ScriptId newId) -> Result<ReloadReport> {
        if (newId != 0) {
            (void)m_impl->unload(newId);
        }
        report(e, Severity::Error, script, 0);
        e.message = std::format("hot reload of '{}' rolled back: {}", newSource.name, e.message);
        return std::unexpected(std::move(e));
    };

    // 1. 컴파일
    auto newId = m_impl->load(newSource);
    if (!newId) {
        return fail(decorate(newId.error()), 0);
    }
    // 2. 검증 — 최상위 실행 (정의 · 클래스 만들기)
    if (auto r = m_impl->execute(*newId); !r) {
        return fail(decorate(r.error()), *newId);
    }

    // 3. 새 인스턴스 준비 + 상태 이전 (아직 커밋하지 않는다)
    struct Pending {
        std::shared_ptr<ScriptInstance> instance;
        InstanceHandle handle = 0;
    };
    std::vector<Pending> pending;
    auto discard = [&]() {
        for (const Pending& p : pending) {
            if (p.handle != 0) {
                m_impl->destroyInstance(p.handle);
            }
        }
    };
    const LifecycleNames& names = m_config.lifecycle;
    for (auto& [id, inst] : m_instances) {
        if (inst->script() != script || inst->state() == LifecycleState::Destroyed) {
            continue;
        }
        auto oldState = inst->save();
        if (!oldState) {
            discard();
            return fail(oldState.error(), *newId);
        }
        Value args; // 원래 생성 인자는 인스턴스가 가진다 — 새 인스턴스에도 같은 인자
        auto handle = m_impl->createInstance(*newId, args);
        if (!handle) {
            discard();
            return fail(decorate(handle.error()), *newId);
        }
        pending.push_back(Pending{inst, *handle});
        Value state = *oldState;
        if (options.migrate) {
            auto migrated = options.migrate(*oldState, *inst);
            if (!migrated) {
                discard();
                return fail(migrated.error(), *newId);
            }
            state = std::move(*migrated);
        }
        if (options.restartInstances && m_impl->hasMethod(*handle, names[LifecycleEvent::Create])) {
            const std::array<Value, 1> a{args};
            if (auto r = m_impl->callMethod(*handle, names[LifecycleEvent::Create], a); !r) {
                discard();
                return fail(decorate(r.error()), *newId);
            }
        }
        const std::string* accept = nullptr;
        if (m_impl->hasMethod(*handle, names[LifecycleEvent::Reload])) {
            accept = &names[LifecycleEvent::Reload];
        } else if (m_impl->hasMethod(*handle, names[LifecycleEvent::Restore])) {
            accept = &names[LifecycleEvent::Restore];
        }
        if (accept != nullptr && !accept->empty()) {
            const std::array<Value, 1> a{state};
            if (auto r = m_impl->callMethod(*handle, *accept, a); !r) {
                discard();
                return fail(decorate(r.error()), *newId);
            }
        }
    }

    // 4. 커밋 — 여기서부터는 실패하지 않는다
    for (const Pending& p : pending) {
        const LifecycleState before = p.instance->state();
        const bool canMark = isValidTransition(before, LifecycleState::Reloading);
        if (canMark) {
            (void)p.instance->transition(LifecycleState::Reloading);
        }
        m_impl->destroyInstance(p.instance->handle());
        p.instance->rebind(*newId, p.handle);
        if (canMark) {
            // 오류 상태였던 인스턴스는 고친 스크립트로 다시 Running
            const LifecycleState back = before == LifecycleState::Error ? LifecycleState::Running : before;
            (void)p.instance->transition(back);
        }
        ++rep.instancesMigrated;
    }
    (void)m_impl->unload(script);
    m_sources.erase(script);
    m_sources[*newId] = newSource;
    // 리로드된 스크립트와 연결된 모듈 캐시가 있으면 무효화하여 의존 모듈도 새 정의를 보게 한다
    (void)m_impl->clearModuleCache(newSource.name);
    rep.newScript = *newId;
    return rep;
}

// ---------------------------------------------------------------------------------------------------------------
// 코루틴

Result<CoroutineId> Context::createCoroutine(const FunctionRef& fn) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (!m_backend.capabilities().has(Capability::Coroutine)) {
        return unsupported(m_backend.info().name, "coroutines");
    }
    if (auto r = m_resources->acquireCoroutine(); !r) {
        return std::unexpected(r.error());
    }
    auto co = m_impl->createCoroutine(fn);
    if (!co) {
        m_resources->releaseCoroutine();
        return std::unexpected(decorate(co.error()));
    }
    return co;
}

Result<CoroutineStep> Context::resume(CoroutineId co, std::span<const Value> args) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (m_state == ContextState::Paused) {
        return makeError(ErrorCode::InvalidState, std::format("context '{}' is paused", m_config.name));
    }
    if (isCancelled()) {
        return makeError(ErrorCode::Cancelled, std::format("context '{}' execution cancelled", m_config.name));
    }
    RunningStateGuard guard(m_state);
    auto r = m_impl->resumeCoroutine(co, args);
    if (!r) {
        return std::unexpected(decorate(r.error()));
    }
    return r;
}

void Context::destroyCoroutine(CoroutineId co) {
    if (m_impl) {
        m_impl->destroyCoroutine(co);
        m_resources->releaseCoroutine();
    }
}

void Context::interrupt() noexcept {
    if (m_impl) {
        m_impl->interrupt();
    }
}

void Context::collectGarbage() {
    if (m_impl) {
        m_impl->collectGarbage();
    }
}

Result<> Context::setGcPolicy(const GcPolicy& policy) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (!m_backend.capabilities().has(Capability::GarbageCollection)) {
        return unsupported(m_backend.info().name, "gc policy");
    }
    auto r = m_impl->applyGcPolicy(policy);
    if (!r) {
        return std::unexpected(decorate(r.error()));
    }
    m_config.gcPolicy = policy;
    m_policy.gcPolicy = policy;
    return {};
}

Result<> Context::gcStep(u32 stepKb) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (!m_backend.capabilities().has(Capability::GarbageCollection)) {
        return unsupported(m_backend.info().name, "incremental gc");
    }
    auto r = m_impl->gcStep(stepKb);
    if (!r) {
        return std::unexpected(decorate(r.error()));
    }
    return {};
}

MemoryStats Context::memoryStats() const {
    return m_impl ? m_impl->memoryStats() : MemoryStats{};
}

ExecutionStats Context::executionStats() const {
    return m_impl ? m_impl->executionStats() : ExecutionStats{};
}

Result<> Context::pause() {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (m_state == ContextState::Paused) {
        return {};
    }
    m_state = ContextState::Paused;
    return {};
}

Result<> Context::resumeExecution() {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (m_state == ContextState::Paused) {
        m_state = ContextState::Ready;
    }
    return {};
}

Result<> Context::reset() {
    if (!m_runtime.onOwnerThread()) {
        return makeError(ErrorCode::InvalidState, "reset must be called on the runtime owner thread");
    }
    if (m_state == ContextState::Running) {
        return makeError(ErrorCode::InvalidState, "cannot reset context while executing");
    }
    close();
    m_resources = std::make_unique<ResourceTracker>(m_config.limits);
    m_resolver = std::make_unique<ModuleResolver>(m_config.modules);
    m_cancelToken.reset();
    m_deterministicTime = 0.0;
    return open();
}

void Context::setCancellationToken(std::optional<CancellationToken> token) {
    m_cancelToken = std::move(token);
    if (m_cancelToken && m_cancelToken->cancelled()) {
        interrupt();
    }
}

Result<> Context::clearModuleCache(std::string_view canonicalName) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    auto r = m_impl->clearModuleCache(canonicalName);
    if (!r) {
        return std::unexpected(decorate(r.error()));
    }
    return {};
}

Result<std::string> Context::dumpBytecode(ScriptId script, bool stripDebugInfo) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (!m_backend.capabilities().has(Capability::Bytecode)) {
        return unsupported(m_backend.info().name, "bytecode");
    }
    auto r = m_impl->dumpBytecode(script, stripDebugInfo);
    if (!r) {
        return std::unexpected(decorate(r.error()));
    }
    return r;
}

Result<> Context::validateBytecode(std::string_view bytes) const {
    auto r = m_backend.validateBytecode(bytes);
    if (!r) {
        return std::unexpected(decorate(r.error()));
    }
    return {};
}

Result<std::string> Context::disassembleBytecode(std::string_view bytes) const {
    auto r = m_backend.disassembleBytecode(bytes);
    if (!r) {
        return std::unexpected(decorate(r.error()));
    }
    return r;
}

Result<std::string> Context::saveSnapshot() {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (!m_backend.capabilities().has(Capability::StateSerialization)) {
        return unsupported(m_backend.info().name, "state serialization");
    }
    auto r = m_impl->saveSnapshot();
    if (!r) {
        return std::unexpected(decorate(r.error()));
    }
    return r;
}

Result<> Context::restoreSnapshot(std::string_view blob) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (!m_backend.capabilities().has(Capability::StateSerialization)) {
        return unsupported(m_backend.info().name, "state serialization");
    }
    auto r = m_impl->restoreSnapshot(blob);
    if (!r) {
        return std::unexpected(decorate(r.error()));
    }
    return {};
}

Result<> Context::resetDeterministicState(u64 seed) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (!m_config.deterministic) {
        return makeError(ErrorCode::InvalidState,
                         std::format("context '{}' is not in deterministic mode", m_config.name));
    }
    auto r = m_impl->resetDeterministicState(seed);
    if (!r) {
        return std::unexpected(decorate(r.error()));
    }
    m_config.seed = seed;
    m_policy.seed = seed;
    return {};
}

void Context::setDeterministicTime(f64 seconds) noexcept {
    m_deterministicTime = seconds;
    if (m_impl) {
        m_impl->setDeterministicTime(seconds);
    }
}

Result<> Context::attachDebugger(DebugSession* session) {
    if (m_closed || !m_impl) {
        return makeError(ErrorCode::InvalidState, "context is closed");
    }
    if (session != nullptr) {
        if (!m_config.debugging) {
            return makeError(ErrorCode::PermissionDenied,
                             std::format("debugging is disabled for context '{}'", m_config.name));
        }
        if (m_config.trust != TrustLevel::Trusted) {
            if (auto r = m_config.permissions.require(permissions::kDebug, "debugger"); !r) {
                return r;
            }
        }
        if (!m_backend.capabilities().has(Capability::Debugging)) {
            return unsupported(m_backend.info().name, "debugging");
        }
    }
    return m_impl->attachDebugger(session);
}

// ---------------------------------------------------------------------------------------------------------------
// IHostBridge

Result<Value> Context::callNative(const NativeFunction& fn, std::span<const Value> args) {
    // 1. 권한 (유효 권한 — 다른 컨텍스트에서 불린 동안은 교집합)
    const PermissionSet& perms = effectivePermissions();
    for (const std::string& p : fn.requiredPermissions()) {
        if (p.empty()) {
            continue;
        }
        // 서버 권위 API 는 클라이언트 컨텍스트에서 권한 설정과 상관없이 거부
        if (p == permissions::kServerAuthority && m_config.domain == ExecutionDomain::Client) {
            m_runtime.countNativeCall(true);
            return makeError(ErrorCode::PermissionDenied,
                             std::format("'{}' requires server authority; client context '{}' cannot call it",
                                         fn.qualified, m_config.name));
        }
        if (auto r = perms.require(p, fn.qualified); !r) {
            m_runtime.countNativeCall(true);
            return std::unexpected(r.error());
        }
    }
    // 2. 스레드 요구 (오버로드는 같은 스레드 요구를 갖는다 — 등록 규칙)
    if (!fn.overloads.empty() && fn.overloads.front().info.thread == ThreadAffinity::OwnerThread &&
        !m_runtime.onOwnerThread()) {
        m_runtime.countNativeCall(true);
        return makeError(ErrorCode::InvalidState,
                         std::format("'{}' must be called on the runtime owner thread", fn.qualified));
    }
    m_runtime.countNativeCall(false);
    CallContext ctx;
    ctx.context = m_id;
    ctx.contextName = m_config.name;
    ctx.trust = m_config.trust;
    ctx.permissions = &perms;
    ctx.limits = &m_config.limits;
    ctx.objects = &m_runtime.objects();
    ctx.bindings = &m_runtime.bindings();
    ctx.resources = m_resources.get();
    ctx.ownerThread = m_runtime.ownerThread();
    ctx.function = fn.qualified;
    ctx.host = this;
    Profiler::Scope scope(profiler(), fn.qualified, ProfileCategory::NativeBinding);
    return fn.call(ctx, args);
}

Result<ResolvedModule> Context::resolveModule(std::string_view specifier, std::string_view importer) {
    const BindingRegistry& reg = m_runtime.bindings();
    auto loc = m_resolver->locate(specifier, importer,
                                  [&](const std::string& name) { return !name.empty() && reg.findModule(name) != nullptr; });
    if (!loc) {
        return std::unexpected(loc.error());
    }
    if (auto r = m_resources->acquireModule(); !r) {
        return std::unexpected(r.error());
    }
    ResolvedModule out;
    out.canonicalName = loc->canonicalName;
    if (loc->kind == ModuleKind::Native) {
        const NativeModule* m = reg.findModule(loc->canonicalName);
        if (!m->permission.empty()) {
            if (auto r = effectivePermissions().require(m->permission, "import " + m->name); !r) {
                return std::unexpected(r.error());
            }
        }
        out.native = m;
        return out;
    }
    auto code = m_resolver->readSource(*loc);
    if (!code) {
        return std::unexpected(code.error());
    }
    out.source.name = loc->canonicalName;
    out.source.code = std::move(*code);
    out.source.hostPath = loc->hostPath;
    return out;
}

std::vector<const NativeModule*> Context::globalModules() {
    std::vector<const NativeModule*> out;
    if (!m_config.exposeGlobalModule) {
        return out;
    }
    if (const NativeModule* m = m_runtime.bindings().findModule("")) {
        out.push_back(m);
    }
    return out;
}

Result<Value> Context::callFunction(const FunctionRef& fn, std::span<const Value> args) {
    return m_runtime.callFunction(this, fn, args);
}

ObjectRegistry& Context::objects() {
    return m_runtime.objects();
}

TypeRegistry& Context::types() {
    return m_runtime.types();
}

const BindingRegistry& Context::bindings() {
    return m_runtime.bindings();
}

void Context::print(std::string_view text) {
    m_runtime.deliverPrint(*this, text);
}

Result<> Context::publishEvent(std::string_view name, const Value& payload, bool deferred) {
    if (m_config.trust != TrustLevel::Trusted) {
        if (auto r = effectivePermissions().require(permissions::kEventPublish, "event publish"); !r) {
            return r;
        }
    }
    if (name.empty() || name.size() > kMaxEventNameBytes) {
        return makeError(ErrorCode::InvalidArgument, std::format("invalid event name (1..{} bytes)", kMaxEventNameBytes));
    }
    if (auto r = m_resources->countEvent(); !r) {
        return r;
    }
    EventBus& bus = m_runtime.events();
    if (m_config.limits.eventDepth != 0 && bus.depth() >= m_config.limits.eventDepth) {
        return makeError(ErrorCode::LimitExceeded,
                         std::format("event '{}' nested too deep for context '{}' (max {})", name, m_config.name,
                                     m_config.limits.eventDepth));
    }
    Event e{std::string(name), payload.deepCopy(), m_id, 0};
    m_runtime.countEvent();
    // 소유 스레드가 아니면 (병렬 갱신 중) 지연 큐로
    if (deferred || !m_runtime.onOwnerThread()) {
        return bus.enqueue(std::move(e));
    }
    auto r = bus.publish(std::move(e));
    if (!r) {
        return std::unexpected(r.error());
    }
    return {};
}

Result<SubscriptionId> Context::subscribeEvent(std::string_view name, const FunctionRef& handler, i32 priority) {
    if (m_config.trust != TrustLevel::Trusted) {
        if (auto r = effectivePermissions().require(permissions::kEventSubscribe, "event subscribe"); !r) {
            return std::unexpected(r.error());
        }
    }
    if (!m_runtime.onOwnerThread()) {
        return makeError(ErrorCode::InvalidState, "event subscribe must happen on the runtime owner thread");
    }
    if (handler.context != m_id) {
        return makeError(ErrorCode::InvalidHandle, "event handler belongs to another context");
    }
    if (m_config.limits.objects != 0 && m_subscriptions.size() >= m_config.limits.objects) {
        return makeError(ErrorCode::LimitExceeded, std::format("too many event subscriptions in '{}'", m_config.name));
    }
    SubscribeOptions o;
    o.priority = priority;
    o.owner = m_id;
    Context* self = this;
    auto id = m_runtime.events().subscribe(
        std::string(name),
        [self, handler](const Event& e) -> Result<> {
            if (self->m_closed || !self->m_impl) {
                return {};
            }
            const std::array<Value, 3> args{e.payload, Value(e.name), Value(e.source)};
            Profiler::Scope scope(self->profiler(), e.name, ProfileCategory::Event);
            auto r = self->m_impl->invoke(handler, args);
            if (!r) {
                Error err = self->decorate(r.error());
                self->report(err);
                return std::unexpected(std::move(err));
            }
            return {};
        },
        std::move(o));
    if (!id) {
        return std::unexpected(id.error());
    }
    m_subscriptions.push_back(*id);
    return id;
}

Result<> Context::unsubscribeEvent(SubscriptionId id) {
    auto it = std::find(m_subscriptions.begin(), m_subscriptions.end(), id);
    if (it == m_subscriptions.end()) {
        return makeError(ErrorCode::InvalidHandle, std::format("subscription {} does not belong to this context", id));
    }
    m_subscriptions.erase(it);
    m_runtime.events().unsubscribe(id);
    return {};
}

Profiler* Context::profiler() noexcept {
    Profiler& p = m_runtime.profilerRef();
    return p.enabled() ? &p : nullptr;
}

} // namespace semantoryta
