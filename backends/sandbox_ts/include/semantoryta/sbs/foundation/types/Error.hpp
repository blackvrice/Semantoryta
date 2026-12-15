#pragma once
// Sandbox foundation/types/Error.hpp 호환 shim → axiontela::Error (Sandbox 의 12 코드는 Axiontela 의 앞 12 코드와 같다).
#include <axiontela/base/Error.hpp>
#include "semantoryta/sbs/foundation/types/Types.hpp"
namespace semantoryta::sbs {
using axiontela::Error;
using axiontela::ErrorCode;
using axiontela::errorCodeName;
using axiontela::makeError;
using axiontela::Expected; // using 선언 — Sandbox 의 sbx::Expected 와 같은 개체 (둘을 함께 using 해도 모호하지 않다)
} // namespace semantoryta::sbs
