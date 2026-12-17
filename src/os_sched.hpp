#pragma once

#include "memory.hpp"
#include "ppc_context.hpp"

#include <cstdint>
#include <chrono>
#include <functional>

namespace swa {

/// Guest OSThread scheduling on host threads. Every guest thread runs on its own host thread, but
/// only the one owning the baton executes; switches happen in the SDK's SelectThread, which is the
/// single place where the Wii OS saves/loads thread contexts. The SDK's run queues, wait queues
/// and priorities stay in guest memory and are handled by the lifted code.
using InterruptHandler = std::function<void(PPCContext&, WiiMemory&)>;
using InterruptFn = void (*)(PPCContext&, WiiMemory&, uint64_t);

void sched_register_hle();
/// Binds the calling host thread to the guest thread currently in *0x800000E4.
void sched_adopt_current_thread(WiiMemory& mem);
/// Delivers due interrupts if the guest has external interrupts enabled (MSR[EE]).
void sched_poll(PPCContext& ctx, WiiMemory& mem);
/// Queues an interrupt-context handler (e.g. an IOS reply) for the next delivery point.
void sched_post_interrupt(InterruptFn fn, uint64_t arg = 0);
void sched_post_interrupt(InterruptHandler handler);
bool sched_in_interrupt();
/// Called at scheduler sync points (idle waits, interrupt polls), e.g. to drain the GX FIFO.
void sched_set_sync_hook(void (*hook)(WiiMemory&));
/// Called on the outgoing host thread right before another guest thread takes over
/// (e.g. to release a GL context that may only be current on one thread).
void sched_set_switch_hook(void (*hook)());
/// Emulated console clock: follows the host clock, scaled by the speed the provider returns
/// (fast-forward). Drives VI/AI interrupts and the CPU time base.
std::chrono::steady_clock::time_point sched_clock();
void sched_set_speed_provider(int (*provider)());

}  // namespace swa
