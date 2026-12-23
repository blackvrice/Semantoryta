#include <semantoryta/runtime/Runtime.hpp>

#include <algorithm>
#include <format>

#include <axiontela/diagnostics/Log.hpp>

namespace semantoryta {

namespace {

constexpr u32 kMaxCrossContextDepth = 32;
thread_local u32 t_crossDepth = 0;

std::string lowerExtension(std::string_view fileName) {
    const auto dot = fileName.rfind('.');
    if (dot == std::string_view::npos) {
        return {};
    }
    std::string ext(fileName.substr(dot));
    for (char& c : ext) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return ext;
}

} // namespace

Runtime::Runtime(RuntimeConfig config)
    : m_config(std::move(config)), m_owner(std::this_thread::get_id()), m_bindings(m_types), m_events(m_config.events) {
    m_profiler.setEnabled(m_config.profiling);
    m_scheduler = std::make_unique<Scheduler>(*this, m_config.scheduler);
    m_events.setObserver([this](const Event& e) { m_scheduler->notifyEvent(e); });
    m_events.setErrorHandler([this](const Event& e, SubscriptionId, const Error& err) {
        Diagnostic d = Diagnostic::fromError(err);
        d.message = std::format("event '{}' handler failed: {}", e.name, d.message);
        m_diagnostics.report(std::move(d));
    });
}

Runtime::~Runtime() {
    // 컨텍스트 → 스케줄러 → 백엔드 순 (컨텍스트가 백엔드 상태를 쥔다)
    std::vector<ContextId> ids;
    for (const auto& [id, c] : m_contexts) {
        ids.push_back(id);
    }
    std::sort(ids.begin(), ids.end(), std::greater<>());
    for (ContextId id : ids) {
        auto it = m_contexts.find(id);
        if (it != m_contexts.end()) {
            it->second->close();
        }
    }
    m_contexts.clear();
    m_events.setObserver(nullptr);
    m_scheduler.reset();
    for (auto& b : m_backends) {
        b->shutdown();
    }
    m_backends.clear();
}

Result<> Runtime::registerBackend(std::unique_ptr<IScriptBackend> backend) {
    if (!backend) {
        return makeError(ErrorCode::InvalidArgument, "null backend");
    }
    const std::string& name = backend->info().name;
    if (name.empty()) {
        return makeError(ErrorCode::InvalidArgument, "backend has no name");
    }
    if (this->backend(name) != nullptr) {
        return makeError(ErrorCode::AlreadyExists, std::format("backend '{}' is already registered", name));
    }
    if (auto r = backend->initialize(); !r) {
        return r;
    }
    m_backends.push_back(std::move(backend));
    return {};
}

IScriptBackend* Runtime::backend(std::string_view name) const {
    for (const auto& b : m_backends) {
        if (b->info().name == name) {
            return b.get();
        }
    }
    return nullptr;
}

IScriptBackend* Runtime::backendForFile(std::string_view fileName) const {
    // 긴 확장자부터 (".d.ts" 같은 것) — 지금은 마지막 점 기준
    const std::string ext = lowerExtension(fileName);
    if (ext.empty()) {
        return nullptr;
    }
    for (const auto& b : m_backends) {
        for (const std::string& e : b->info().extensions) {
            if (e == ext) {
                return b.get();
            }
        }
    }
    return nullptr;
}

std::vector<IScriptBackend*> Runtime::backends() const {
    std::vector<IScriptBackend*> out;
    for (const auto& b : m_backends) {
        out.push_back(b.get());
    }
    return out;
}

Result<> Runtime::validateConfig(ContextConfig& c, const IScriptBackend& backend) const {
    const BackendCapabilities caps = backend.capabilities();
    const std::string& bn = backend.info().name;
    if (c.name.empty()) {
        c.name = std::format("{}-{}", bn, m_nextContext);
    }
    if (findContext(c.name) != nullptr) {
        return makeError(ErrorCode::AlreadyExists, std::format("context '{}' already exists", c.name));
    }
    if (c.trust == TrustLevel::Isolated && !caps.has(Capability::ProcessIsolation)) {
        return makeError(ErrorCode::IsolationUnavailable,
                         std::format("context '{}': Isolated trust is never run in-process — use an isolation worker "
                                     "(semantoryta::isolation::WorkerProcess)",
                                     c.name));
    }
    if (auto r = validateLimitsForTrust(c.limits, c.trust); !r) {
        return r;
    }
    if (c.trust != TrustLevel::Trusted) {
        // 한도를 실제로 강제할 수 없는 백엔드는 제한형 실행에 쓰지 않는다
        for (Capability need : {Capability::InstructionLimit, Capability::MemoryLimit, Capability::StackDepthLimit}) {
            if (!caps.has(need)) {
                return makeError(ErrorCode::Unsupported,
                                 std::format("backend '{}' cannot enforce {} — not usable for {} contexts", bn,
                                             capabilityName(need), trustLevelName(c.trust)));
            }
        }
        // 벽시계 한도는 다른 스레드에서 멈출 수 있는 백엔드만 강제한다. 그렇지 않은 백엔드 (SandboxScript 등) 는 명령
        // (연료) 한도가 실행 종료를 보장한다 — 호스트 함수 안에서 막히는 시간은 묶지 못한다 (docs/SECURITY.md)
        if (c.limits.wallTimeMs != 0 && !caps.has(Capability::ExecutionInterrupt)) {
            axiontela::log::warn("semantoryta",
                                 "context '{}': backend '{}' cannot interrupt execution — wall-time limit {} ms is not "
                                 "enforced; the instruction limit bounds each call",
                                 c.name, bn, c.limits.wallTimeMs);
            c.limits.wallTimeMs = 0;
        }
        if (c.allowBytecode) {
            return makeError(ErrorCode::PermissionDenied,
                             std::format("context '{}': bytecode loading is only allowed in trusted contexts", c.name));
        }
        for (std::string_view p : {permissions::kNativeFfi, permissions::kDynamicLibrary, permissions::kProcess}) {
            if (c.permissions.allows(p)) {
                return makeError(ErrorCode::PermissionDenied,
                                 std::format("context '{}': permission '{}' cannot be granted to {} code", c.name, p,
                                             trustLevelName(c.trust)));
            }
        }
        for (const std::string& m : c.modules.nativeAllowlist) {
            if (m == "*") {
                return makeError(ErrorCode::PermissionDenied,
                                 std::format("context '{}': native module allowlist '*' is only allowed in trusted "
                                             "contexts — list modules explicitly",
                                             c.name));
            }
        }
        if (c.debugging && !c.permissions.allows(permissions::kDebug)) {
            return makeError(ErrorCode::PermissionDenied,
                             std::format("context '{}': debugging requires the '{}' permission", c.name,
                                         permissions::kDebug));
        }
    }
    if (c.deterministic) {
        if (!caps.has(Capability::Deterministic)) {
            return makeError(ErrorCode::Unsupported,
                             std::format("backend '{}' does not support deterministic execution", bn));
        }
        // 실제 시스템 시간은 결정적 실행에서 쓸 수 없다
        if (c.permissions.allows(permissions::kTime)) {
            (void)c.permissions.deny(permissions::kTime);
        }
    }
    return {};
}

Result<Context*> Runtime::createContext(ContextConfig config) {
    if (!onOwnerThread()) {
        return makeError(ErrorCode::InvalidState, "createContext must be called on the runtime owner thread");
    }
    IScriptBackend* b = backend(config.backend);
    if (b == nullptr) {
        return makeError(ErrorCode::NotFound, std::format("no backend named '{}'", config.backend));
    }
    if (auto r = validateConfig(config, *b); !r) {
        return std::unexpected(r.error());
    }
    if (!m_bindings.frozen()) {
        if (auto r = m_bindings.validate(); !r) {
            return std::unexpected(r.error());
        }
        m_bindings.freeze();
    }
    const ContextId id = m_nextContext++;
    auto ctx = std::make_unique<Context>(*this, id, std::move(config), *b);
    if (auto r = ctx->open(); !r) {
        return std::unexpected(r.error());
    }
    Context* raw = ctx.get();
    m_contexts.emplace(id, std::move(ctx));
    return raw;
}

Result<> Runtime::destroyContext(ContextId id) {
    auto it = m_contexts.find(id);
    if (it == m_contexts.end()) {
        return makeError(ErrorCode::InvalidHandle, std::format("unknown context {}", id));
    }
    it->second->close();
    m_contexts.erase(it);
    return {};
}

Context* Runtime::context(ContextId id) const {
    auto it = m_contexts.find(id);
    return it == m_contexts.end() ? nullptr : it->second.get();
}

Context* Runtime::findContext(std::string_view name) const {
    for (const auto& [id, c] : m_contexts) {
        if (c->name() == name) {
            return c.get();
        }
    }
    return nullptr;
}

std::vector<Context*> Runtime::contexts() const {
    std::vector<Context*> out;
    for (const auto& [id, c] : m_contexts) {
        out.push_back(c.get());
    }
    std::sort(out.begin(), out.end(), [](Context* a, Context* b) { return a->id() < b->id(); });
    return out;
}

Result<Value> Runtime::callFunction(Context* caller, const FunctionRef& fn, std::span<const Value> args) {
    Context* target = context(fn.context);
    if (target == nullptr || target->m_closed || !target->m_impl) {
        return makeError(ErrorCode::InvalidHandle, std::format("function reference to unknown context {}", fn.context));
    }
    if (caller == target) {
        return target->m_impl->invoke(fn, args);
    }
    if (!onOwnerThread()) {
        return makeError(ErrorCode::InvalidState, "cross-context calls must happen on the runtime owner thread");
    }
    if (caller != nullptr && caller->config().trust != TrustLevel::Trusted) {
        if (auto r = caller->effectivePermissions().require(permissions::kContextCall, "cross-context call"); !r) {
            return std::unexpected(r.error());
        }
    }
    if (t_crossDepth >= kMaxCrossContextDepth) {
        return makeError(ErrorCode::StackOverflow,
                         std::format("cross-context call depth exceeded ({})", kMaxCrossContextDepth));
    }
    // 유효 권한 = 대상 ∩ 호출자 (호출자보다 큰 권한으로 실행되지 않는다 — 권한 우회 방지)
    PermissionSet effective = caller != nullptr ? target->effectivePermissions().intersect(caller->effectivePermissions())
                                                : target->effectivePermissions();
    // 값은 깊은 복사로 건넌다 (백엔드 내부 객체가 컨텍스트를 넘지 않는다)
    std::vector<Value> copied;
    copied.reserve(args.size());
    for (const Value& v : args) {
        copied.push_back(v.deepCopy());
    }
    countCrossContextCall();
    Profiler::Scope scope(m_profiler.enabled() ? &m_profiler : nullptr, target->name(), ProfileCategory::CrossContext);
    target->m_permissionStack.push_back(std::move(effective));
    ++t_crossDepth;
    auto r = target->m_impl->invoke(fn, copied);
    --t_crossDepth;
    target->m_permissionStack.pop_back();
    if (!r) {
        return std::unexpected(target->decorate(r.error()));
    }
    return r->deepCopy();
}

Result<> Runtime::publish(std::string_view name, const Value& payload, bool deferred) {
    if (name.empty()) {
        return makeError(ErrorCode::InvalidArgument, "event name is empty");
    }
    countEvent();
    Event e{std::string(name), payload, 0, 0};
    if (deferred || !onOwnerThread()) {
        return m_events.enqueue(std::move(e));
    }
    auto r = m_events.publish(std::move(e));
    if (!r) {
        return std::unexpected(r.error());
    }
    return {};
}

Result<> Runtime::update(f64 dt) {
    if (!onOwnerThread()) {
        return makeError(ErrorCode::InvalidState, "update must be called on the runtime owner thread");
    }
    for (const auto& [id, c] : m_contexts) {
        c->resources().beginFrame();
    }
    auto r = m_scheduler->frame(dt);
    (void)m_events.dispatchQueued();
    return r;
}

void Runtime::interruptAll() noexcept {
    for (const auto& [id, c] : m_contexts) {
        c->interrupt();
    }
}

void Runtime::countNativeCall(bool denied) noexcept {
    if (denied) {
        m_nativeDenied.fetch_add(1, std::memory_order_relaxed);
    } else {
        m_nativeCalls.fetch_add(1, std::memory_order_relaxed);
    }
}

void Runtime::deliverPrint(const Context& c, std::string_view text) {
    if (m_config.printHandler) {
        m_config.printHandler(c, text);
    }
    if (m_config.printToLog) {
        axiontela::log::info("script", "[{}] {}", c.name(), text);
    }
}

RuntimeStats Runtime::statistics() const {
    RuntimeStats s;
    s.backends = m_backends.size();
    s.contexts = m_contexts.size();
    for (const auto& [id, c] : m_contexts) {
        s.instances += c->instances().size();
        const MemoryStats ms = c->memoryStats();
        s.totalHeapBytes += ms.heapBytes;
        s.peakHeapBytes += ms.peakHeapBytes;
        s.totalAllocations += ms.allocations;
        s.totalDeallocations += ms.deallocations;
        s.totalFailedAllocations += ms.failedAllocations;
        s.totalGcRuns += ms.gcRuns;
        s.totalGcTimeNs += ms.gcTimeNs;
    }
    s.liveObjects = m_objects.liveCount();
    s.nativeCalls = m_nativeCalls.load(std::memory_order_relaxed);
    s.nativeCallsDenied = m_nativeDenied.load(std::memory_order_relaxed);
    s.crossContextCalls = m_crossCalls.load(std::memory_order_relaxed);
    s.eventsPublished = m_eventsPublished.load(std::memory_order_relaxed);
    s.scheduler = m_scheduler->stats();
    return s;
}

} // namespace semantoryta
