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
// Top of MEM1 (24 MB: 0x80000000..0x81800000). The real apploader copies fst.bin to the very
// top of MEM1, *outside* the OS arena, so it can never be overwritten by ArenaHi allocations,
// the 0x817FF000 boot stack, XFB buffers or heap growth.
constexpr uint32_t MEM1_END = 0x81800000u;
// fst.bin window: keep a 256 KB reservation at the top of MEM1 (fst.bin is ~192 KB / 0x2F188).
// FST_VADDR = 0x817C0000 -> this also lifts ArenaHi from 0x816C0000 to 0x817C0000, giving the
// game +1 MB of usable MEM1 arena.
constexpr uint32_t FST_MAX_SIZE = 0x40000u;                    // 256 KB
constexpr uint32_t FST_VADDR = MEM1_END - FST_MAX_SIZE;        // 0x817C0000
static_assert(FST_VADDR + FST_MAX_SIZE == MEM1_END, "FST window must end exactly at top of MEM1");
static_assert(FST_VADDR == 0x817C0000u, "FST_VADDR must be the top-of-MEM1 window");

void swa_init_low_memory(WiiMemory& mem);
void swa_set_dvd_fst(const DvdFst* fst);
uint32_t swa_arena_alloc(WiiMemory& mem, uint32_t size, uint32_t align = 32);
uint32_t swa_mftbl();
uint32_t swa_mftbu();
void swa_call(PPCContext& ctx, WiiMemory& mem, uint32_t vaddr);
/// Context of the guest code currently running on this host thread (debugging aid).
extern thread_local PPCContext* g_current_ctx;

}  // namespace swa
