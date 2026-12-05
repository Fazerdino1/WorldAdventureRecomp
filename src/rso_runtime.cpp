#include "rso_runtime.hpp"

#include <iostream>

namespace swa {

uint32_t g_rso_base = 0;
uint32_t g_rso_delta[32] = {};

bool rso_try_register(WiiMemory& mem, uint32_t vaddr) {
    static bool registered = false;
    if (registered || vaddr < rso::kRsoPrologOffset) return false;

    // The first call into the module is its prolog, made right after the game linked it
    const uint32_t base = vaddr - rso::kRsoPrologOffset;
    if (!mem.translate(base, 0x40u) || mem.read32(base + 0x08u) != rso::kRsoSectionCount) return false;
    uint32_t sections = mem.read32(base + 0x0Cu);
    if (sections < 0x80000000u) sections += base;  // still module-relative if not rewritten
    if (!mem.translate(sections, rso::kRsoSectionCount * 8u)) return false;
    const uint32_t bss = mem.read32(sections + rso::kRsoBssSection * 8u);

    g_rso_base = base;
    for (uint32_t s = 0; s < rso::kRsoSectionCount && s < 32u; ++s) g_rso_delta[s] = base;
    g_rso_delta[rso::kRsoBssSection] = bss - rso::kRsoFakeBssBase;
    for (uint32_t i = 0; i < rso::kRsoFunctionCount; ++i) {
        swa_register_func(base + rso::kRsoFunctions[i].offset, rso::kRsoFunctions[i].fn);
    }
    registered = true;
    std::cout << "  [RSO] moduleA linked at 0x" << std::hex << base << " (.bss 0x" << bss << "), "
              << std::dec << rso::kRsoFunctionCount << " recompiled functions registered\n";
    return true;
}

}  // namespace swa
