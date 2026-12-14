#pragma once
// Sandbox foundation/assert/Assert.hpp 호환 shim → AXIONTELA_ASSERT · AXIONTELA_VERIFY
#include <axiontela/diagnostics/Assert.hpp>
#define SBX_ASSERT(cond, msg) AXIONTELA_ASSERT(cond, msg)
#define SBX_VERIFY(cond, msg) AXIONTELA_VERIFY(cond, msg)
