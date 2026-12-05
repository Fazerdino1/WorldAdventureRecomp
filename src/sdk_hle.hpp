#pragma once

#include "dvd_hle.hpp"
#include "memory.hpp"
#include "ppc_context.hpp"
#include <cstdint>

namespace swa {

using RecompFunc = void (*)(PPCContext&, WiiMemory&);

void swa_register_func(uint32_t vaddr, RecompFunc fn);
RecompFunc swa_get_func(uint32_t vaddr);
void swa_set_thread_context(PPCContext* ctx, WiiMemory* mem);
void swa_register_sdk_hle();
// Raw fst.bin location in MEM1, just above ArenaHi (as laid out by the apploader)
constexpr uint32_t FST_VADDR = 0x816C0000u;
constexpr uint32_t FST_MAX_SIZE = 0x81700000u - FST_VADDR;

void swa_init_low_memory(WiiMemory& mem);
void swa_set_dvd_fst(const DvdFst* fst);
uint32_t swa_arena_alloc(WiiMemory& mem, uint32_t size, uint32_t align = 32);
uint32_t swa_mftbl();
uint32_t swa_mftbu();
void swa_call(PPCContext& ctx, WiiMemory& mem, uint32_t vaddr);
/// Context of the guest code currently running on this host thread (debugging aid).
extern thread_local PPCContext* g_current_ctx;

}  // namespace swa
