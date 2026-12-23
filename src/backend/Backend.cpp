#include <semantoryta/backend/Backend.hpp>

#include <array>
#include <format>

namespace semantoryta {

namespace {
constexpr std::array<std::string_view, kCapabilityCount> kNames{
    "interpreter",        "bytecode",       "jit",           "aot",          "garbage-collection",
    "coroutine",          "async",          "debugging",     "instruction-limit", "memory-limit",
    "execution-interrupt", "state-serialization", "deterministic", "native-binding", "module-import",
    "hot-reload",         "profiling",      "source-compile", "parallel-contexts", "instances",
    "process-isolation",  "stack-depth-limit"};
} // namespace

std::string_view capabilityName(Capability c) noexcept {
    const auto i = static_cast<usize>(c);
    return i < kNames.size() ? kNames[i] : std::string_view("?");
}

std::vector<std::string_view> BackendCapabilities::names() const {
    std::vector<std::string_view> out;
    for (u32 i = 0; i < kCapabilityCount; ++i) {
        if (has(static_cast<Capability>(i))) {
            out.push_back(kNames[i]);
        }
    }
    return out;
}

std::unexpected<Error> unsupported(std::string_view backend, std::string_view feature) {
    Error e;
    e.code = ErrorCode::Unsupported;
    e.message = std::format("backend '{}' does not support {}", backend, feature);
    e.backend = std::string(backend);
    return std::unexpected(std::move(e));
}

Result<InstanceHandle> IBackendContext::createInstance(ScriptId, const Value&) {
    return unsupported("?", "script instances");
}
bool IBackendContext::hasMethod(InstanceHandle, std::string_view) {
    return false;
}
Result<Value> IBackendContext::callMethod(InstanceHandle, std::string_view, std::span<const Value>) {
    return unsupported("?", "script instances");
}
void IBackendContext::destroyInstance(InstanceHandle) {}
Result<CoroutineId> IBackendContext::createCoroutine(const FunctionRef&) {
    return unsupported("?", "coroutines");
}
Result<CoroutineStep> IBackendContext::resumeCoroutine(CoroutineId, std::span<const Value>) {
    return unsupported("?", "coroutines");
}
void IBackendContext::destroyCoroutine(CoroutineId) {}
Result<> IBackendContext::attachDebugger(DebugSession*) {
    return unsupported("?", "debugging");
}
Result<std::string> IBackendContext::dumpBytecode(ScriptId, bool) {
    return unsupported("?", "bytecode");
}
Result<> IBackendContext::applyGcPolicy(const GcPolicy&) {
    return unsupported("?", "gc policy");
}
Result<> IBackendContext::gcStep(u32) {
    return unsupported("?", "incremental gc");
}
Result<> IBackendContext::clearModuleCache(std::string_view) {
    return {};
}
Result<std::string> IBackendContext::saveSnapshot() {
    return unsupported("?", "state serialization");
}
Result<> IBackendContext::restoreSnapshot(std::string_view) {
    return unsupported("?", "state serialization");
}
Result<> IBackendContext::resetDeterministicState(u64) {
    return unsupported("?", "deterministic state reset");
}
void IBackendContext::setDeterministicTime(f64) noexcept {}

Result<> IScriptBackend::validateBytecode(std::string_view) const {
    return unsupported(info().name, "bytecode validation");
}
Result<std::string> IScriptBackend::disassembleBytecode(std::string_view) const {
    return unsupported(info().name, "bytecode disassembler");
}

} // namespace semantoryta
