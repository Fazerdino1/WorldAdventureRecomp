#pragma once

#include "memory.hpp"
#include "ppc_context.hpp"
#include "sdk_hle.hpp"

#include <cstdint>

namespace swa {

// Load-address dependent values used by the recompiled moduleA.rso (tools/rso_lifter.py):
// g_rso_base is where the game loaded the module file, g_rso_delta[s] the difference between
// section s's run-time address and the address it was lifted at.
extern uint32_t g_rso_base;
extern uint32_t g_rso_delta[32];

/// Called when swa_call misses: if `vaddr` is the prolog of the module the game just linked,
/// records its load address and registers every recompiled module function. Returns true then.
bool rso_try_register(WiiMemory& mem, uint32_t vaddr);

namespace rso {

struct RsoFunc {
    uint32_t offset;
    RecompFunc fn;
};

extern const RsoFunc kRsoFunctions[];
extern const uint32_t kRsoFunctionCount;
extern const uint32_t kRsoBssSection;
extern const uint32_t kRsoFakeBssBase;
extern const uint32_t kRsoPrologOffset;
extern const uint32_t kRsoSectionCount;

}  // namespace rso

}  // namespace swa
