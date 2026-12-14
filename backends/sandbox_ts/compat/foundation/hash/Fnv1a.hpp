#pragma once
// Sandbox foundation/hash/Fnv1a.hpp 호환 shim → axiontela Fnv1a64
#include <axiontela/utility/Fnv1a.hpp>
#include "foundation/types/Types.hpp"
namespace sbx {
using axiontela::Fnv1a64;
using axiontela::fnv1a64;
using axiontela::kFnv1a64Offset;
using axiontela::kFnv1a64Prime;
} // namespace sbx
