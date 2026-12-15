#pragma once
// Sandbox foundation/text/Utf8.hpp 호환 shim → axiontela::utf8
#include <axiontela/text/Utf8.hpp>
#include "semantoryta/sbs/foundation/types/Types.hpp"
namespace semantoryta::sbs::utf8 {
using axiontela::utf8::append;
using axiontela::utf8::decodeNext;
using axiontela::utf8::kReplacement;
using axiontela::utf8::length;
using axiontela::utf8::tail;
using axiontela::utf8::validCodepoint;
} // namespace semantoryta::sbs::utf8
