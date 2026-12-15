#pragma once
// Sandbox foundation/assert/Assert.hpp 호환 shim → AXIONTELA_ASSERT · AXIONTELA_VERIFY
#include <axiontela/diagnostics/Assert.hpp>
#define SEMANTORYTA_SBS_ASSERT(cond, msg) AXIONTELA_ASSERT(cond, msg)
#define SEMANTORYTA_SBS_VERIFY(cond, msg) AXIONTELA_VERIFY(cond, msg)
