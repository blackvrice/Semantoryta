#include <semantoryta/core/Error.hpp>

#include <array>
#include <format>

namespace semantoryta {

namespace {
constexpr std::array<std::string_view, static_cast<usize>(kLastErrorCode) + 1> kNames{
    "Ok",
    "Unknown",
    "InvalidArgument",
    "InvalidState",
    "InvalidHandle",
    "NotFound",
    "AlreadyExists",
    "Unsupported",
    "SyntaxError",
    "SemanticError",
    "TypeError",
    "CompileError",
    "RuntimeError",
    "NativeBindingError",
    "ModuleResolutionError",
    "PermissionDenied",
    "MemoryLimitExceeded",
    "InstructionLimitExceeded",
    "ExecutionTimeout",
    "StackOverflow",
    "Interrupted",
    "Cancelled",
    "BackendError",
    "IoError",
    "IntegrityError",
    "VersionMismatch",
    "IsolationUnavailable",
    "WorkerCrashed",
    "LimitExceeded",
    "InternalError",
};
} // namespace

std::string_view errorCodeName(ErrorCode code) noexcept {
    const auto i = static_cast<usize>(code);
    return i < kNames.size() ? kNames[i] : std::string_view("?");
}

std::string Error::describe() const {
    std::string s = std::format("{}: {}", errorCodeName(code), message);
    if (!location.empty()) {
        s += std::format(" [{}:{}:{}]", location.file, location.line, location.column);
    }
    return s;
}

} // namespace semantoryta
