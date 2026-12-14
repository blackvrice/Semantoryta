#pragma once
// Sandbox foundation/types/Error.hpp 호환 shim → axiontela::Error (Sandbox 의 12 코드는 Axiontela 의 앞 12 코드와 같다).
#include <axiontela/base/Error.hpp>
#include "foundation/types/Types.hpp"
namespace sbx {
using axiontela::Error;
using axiontela::ErrorCode;
using axiontela::errorCodeName;
using axiontela::makeError;
template <class T>
using Expected = axiontela::Expected<T>;
inline constexpr ErrorCode kLastErrorCode = ErrorCode::RateLimited;
} // namespace sbx
