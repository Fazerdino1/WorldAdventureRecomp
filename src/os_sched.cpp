#include "os_sched.hpp"

#include "gfx_config.hpp"
#include "gx_gl.hpp"
#include "logger.hpp"
#include "sdk_hle.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

namespace swa {

namespace {

// Lowmem / SDA (r13 = 0x80870980) globals of the SDK thread module
constexpr uint32_t kCurrentContextAddr = 0x800000D4u;
constexpr uint32_t kCurrentContextPhysAddr = 0x800000C0u;
constexpr uint32_t kCurrentThreadAddr = 0x800000E4u;
constexpr uint32_t kRescheduleAddr = 0x8086F6B0u;      // r13 - 4816: Reschedule (scheduler lock count)
constexpr uint32_t kRunQueueHintAddr = 0x8086F6B4u;    // r13 - 4812
constexpr uint32_t kRunQueueBitsAddr = 0x8086F6B8u;    // r13 - 4808
constexpr uint32_t kSwitchCallbackAddr = 0x8086E470u;  // r13 - 9488: SwitchThreadCallback
constexpr uint32_t kRunQueueAddr = 0x807AE690u;        // OSThreadQueue RunQueue[32]

// OSThread / OSContext field offsets
constexpr uint32_t kCtxLr = 0x84, kCtxCtr = 0x88, kCtxXer = 0x8C, kCtxFpr = 0x90, kCtxSrr0 = 0x198,
                   kCtxSrr1 = 0x19C, kCtxGqr = 0x1A4;
constexpr uint32_t kThState = 712, kThPriority = 720, kThQueue = 732, kThLinkNext = 736, kThLinkPrev = 740;
constexpr uint16_t kStateReady = 1, kStateRunning = 2;

// SDK functions
constexpr uint32_t kSelectThread = 0x803ED588u;
constexpr uint32_t kOSExitThread = 0x803EDA34u;
constexpr uint32_t kInterruptTableAddr = 0x8086F690u;  // r13 - 4848: __OSInterruptHandlerTable
constexpr uint32_t kIntrPIVI = 24u;  // __OS_INTERRUPT_PI_VI
constexpr uint32_t kIntrDSPAI = 5u;  // __OS_INTERRUPT_DSP_AI (AI DMA done)

constexpr uint32_t kMsrEE = 0x8000u;
constexpr auto kAudioPeriod = std::chrono::nanoseconds(3'000'000);  // one AX frame: 96 samples at 32 kHz

inline std::chrono::nanoseconds retrace_period() {
    return std::chrono::nanoseconds(1'000'000'000 / 60);
}

struct ThreadWaiter {
    std::condition_variable cv;
};

std::mutex g_mutex;
uint32_t g_running = 0;  // guest OSThread owning the baton
std::unordered_map<uint32_t, std::unique_ptr<ThreadWaiter>> g_threads;
thread_local uint32_t t_self = 0;
thread_local ThreadWaiter* t_waiter = nullptr;

bool g_in_interrupt = false;
void (*g_sync_hook)(WiiMemory&) = nullptr;
void (*g_switch_hook)() = nullptr;
int (*g_speed_provider)() = nullptr;
std::mutex g_clock_mutex;
struct PendingItem {
    InterruptFn fn = nullptr;
    uint64_t arg = 0;
    InterruptHandler fallback;
};

struct PendingRing {
    static constexpr size_t kCap = 256;
    std::array<PendingItem, kCap> buf{};
    size_t head = 0;
    size_t tail = 0;
    size_t count = 0;
    std::vector<PendingItem> overflow;

    bool empty() const { return count == 0 && overflow.empty(); }

    void push(PendingItem&& item) {
        if (count < kCap) {
            buf[tail] = std::move(item);
            tail = (tail + 1) & (kCap - 1);
            ++count;
        } else {
            overflow.push_back(std::move(item));
        }
    }

    bool pop(PendingItem& out) {
        if (count == 0) return false;
        out = std::move(buf[head]);
        buf[head].fn = nullptr;
        buf[head].arg = 0;
        buf[head].fallback = nullptr;
        head = (head + 1) & (kCap - 1);
        --count;
        if (!overflow.empty()) {
            buf[tail] = std::move(overflow.front());
            overflow.erase(overflow.begin());
            tail = (tail + 1) & (kCap - 1);
            ++count;
        }
        return true;
    }
};

PendingRing g_pending;  // posted by any host thread (the GX thread too), run by the baton holder
std::mutex g_pending_mutex;
std::atomic<bool> g_has_pending{false};
std::condition_variable g_pending_cv;  // wakes the idle loop as soon as an interrupt is posted
std::chrono::steady_clock::time_point g_next_retrace;
std::chrono::steady_clock::time_point g_next_audio;
std::chrono::steady_clock::time_point g_next_due;

bool trace() {
    static const bool enabled = [] {
        const char* env = std::getenv("SWA_TRACE");
        return env && env[0] == '1';
    }();
    return enabled;
}

void set_run(WiiMemory& mem, uint32_t thread) {
    const uint32_t prio = mem.read32(thread + kThPriority) & 31u;
    const uint32_t queue = kRunQueueAddr + prio * 8u;
    const uint32_t tail = mem.read32(queue + 4u);
    if (tail == 0u) mem.write32(queue, thread);
    else mem.write32(tail + kThLinkNext, thread);
    mem.write32(thread + kThLinkPrev, tail);
    mem.write32(thread + kThLinkNext, 0u);
    mem.write32(queue + 4u, thread);
    mem.write32(thread + kThQueue, queue);
    mem.write32(kRunQueueBitsAddr, mem.read32(kRunQueueBitsAddr) | (1u << (31u - prio)));
    mem.write32(kRunQueueHintAddr, 1u);
}

uint32_t pop_highest(WiiMemory& mem) {
    const uint32_t bits = mem.read32(kRunQueueBitsAddr);
    const uint32_t prio = static_cast<uint32_t>(std::countl_zero(bits));
    const uint32_t queue = kRunQueueAddr + prio * 8u;
    const uint32_t thread = mem.read32(queue);
    const uint32_t next = mem.read32(thread + kThLinkNext);
    mem.write32(queue, next);
    if (next == 0u) mem.write32(queue + 4u, 0u);
    else mem.write32(next + kThLinkPrev, 0u);
    if (next == 0u) mem.write32(kRunQueueBitsAddr, bits & ~(1u << (31u - prio)));
    mem.write32(thread + kThQueue, 0u);
    return thread;
}

void select_thread(PPCContext& ctx, WiiMemory& mem, bool yield);

// Runs an interrupt handler on the current host thread, as the CPU would on the interrupted
// thread's stack, then lets the scheduler preempt if the handler readied a thread.
template <typename Fn>
void run_in_interrupt(PPCContext& ctx, WiiMemory& mem, Fn&& fn) {
    PPCContext ictx = ctx;
    ictx.r[1] = (ctx.r[1] - 0x800u) & ~0xFu;
    ictx.msr &= ~kMsrEE;
    PPCContext* const prev_ctx = g_current_ctx;
    swa_set_thread_context(&ictx, &mem);
    g_in_interrupt = true;
    fn(ictx, mem);
    g_in_interrupt = false;
    swa_set_thread_context(prev_ctx, &mem);
}

void run_pending_item(PPCContext& ctx, WiiMemory& mem, const PendingItem& item) {
    if (item.fn) {
        run_in_interrupt(ctx, mem, [&](PPCContext& ictx, WiiMemory& m) { item.fn(ictx, m, item.arg); });
    } else if (item.fallback) {
        run_in_interrupt(ctx, mem, [&](PPCContext& ictx, WiiMemory& m) { item.fallback(ictx, m); });
    }
}

// Raises a hardware interrupt through the handler the guest installed with __OSSetInterruptHandler
void raise_interrupt(PPCContext& ctx, WiiMemory& mem, uint32_t interrupt) {
    const uint32_t table = mem.read32(kInterruptTableAddr);
    const uint32_t handler = table ? mem.read32(table + interrupt * 4u) : 0u;
    if (!handler) return;
    run_in_interrupt(ctx, mem, [interrupt, handler](PPCContext& ictx, WiiMemory& m) {
        ictx.r[3] = interrupt;
        ictx.r[4] = m.read32(kCurrentContextAddr);
        swa_call(ictx, m, handler);
    });
}

// Delivers every interrupt that is due; returns true if any was delivered.
bool deliver_due(PPCContext& ctx, WiiMemory& mem, std::chrono::steady_clock::time_point now) {
    bool delivered = false;
    if (g_has_pending.load(std::memory_order_acquire)) {
        std::array<PendingItem, 32> batch;
        for (;;) {
            size_t count = 0;
            {
                std::lock_guard lk(g_pending_mutex);
                while (count < batch.size() && g_pending.pop(batch[count])) ++count;
                if (g_pending.empty()) g_has_pending.store(false, std::memory_order_relaxed);
            }
            if (count == 0) break;
            for (size_t i = 0; i < count; ++i) {
                run_pending_item(ctx, mem, batch[i]);
                delivered = true;
            }
        }
    }
    if (now < g_next_due) return delivered;
    if (now >= g_next_retrace) {
        const auto rp = retrace_period();
        g_next_retrace += rp;
        if (now >= g_next_retrace) g_next_retrace = now + rp;  // don't replay missed frames
        raise_interrupt(ctx, mem, kIntrPIVI);
        delivered = true;
    }
    if (now >= g_next_audio) {
        g_next_audio += kAudioPeriod;
        if (now >= g_next_audio + 10 * kAudioPeriod) g_next_audio = now + kAudioPeriod;
        raise_interrupt(ctx, mem, kIntrDSPAI);
        delivered = true;
    }
    g_next_due = std::min(g_next_retrace, g_next_audio);
    return delivered;
}

[[noreturn]] void guest_thread_main(WiiMemory* mem, uint32_t thread, ThreadWaiter* waiter) {
    swa_enable_non_ieee_mode();
    t_self = thread;
    t_waiter = waiter;
    {
        std::unique_lock lk(g_mutex);
        waiter->cv.wait(lk, [] { return g_running == t_self; });
    }
    PPCContext ctx;
    for (uint32_t i = 0; i < 32u; ++i) {
        ctx.r[i] = mem->read32(thread + i * 4u);
        ctx.f[i] = mem->read_f64(thread + kCtxFpr + i * 8u);
    }
    for (uint32_t i = 0; i < 8u; ++i) ctx.gqr[i] = mem->read32(thread + kCtxGqr + i * 4u);
    ctx.lr = mem->read32(thread + kCtxLr);
    ctx.ctr = mem->read32(thread + kCtxCtr);
    ctx.xer = mem->read32(thread + kCtxXer);
    ctx.msr = mem->read32(thread + kCtxSrr1) | kMsrEE;
    const uint32_t entry = mem->read32(thread + kCtxSrr0);
    swa_set_thread_context(&ctx, mem);
    if (trace()) {
        std::cout << "  [Sched] start thread 0x" << std::hex << thread << " at 0x" << entry << std::dec << "\n";
    }
    try {
        swa_call(ctx, *mem, entry);
        // Returning from the entry point is OSExitThread(result); it never comes back
        swa_call(ctx, *mem, kOSExitThread);
    } catch (const std::exception& e) {
        std::cout << "  [Stopped at unmapped access] (thread 0x" << std::hex << thread << std::dec << ") "
                  << e.what() << std::endl;
        swa::log::flush();
        std::_Exit(1);
    }
    std::cout << "  [Sched] thread 0x" << std::hex << thread << std::dec << " returned from OSExitThread\n";
    swa::log::flush();
    std::_Exit(1);
}

// Hands the baton to `next` and blocks until this host thread's guest thread runs again.
void switch_to(WiiMemory& mem, uint32_t next) {
    if (next == t_self) return;
    if (g_switch_hook) g_switch_hook();
    std::unique_lock lk(g_mutex);
    g_running = next;
    auto [it, inserted] = g_threads.try_emplace(next);
    if (inserted) {
        it->second = std::make_unique<ThreadWaiter>();
        std::thread(guest_thread_main, &mem, next, it->second.get()).detach();
    }
    it->second->cv.notify_one();
    t_waiter->cv.wait(lk, [] { return g_running == t_self; });
}

void select_thread(PPCContext& ctx, WiiMemory& mem, bool yield) {
    if (g_in_interrupt || static_cast<int32_t>(mem.read32(kRescheduleAddr)) > 0) return;

    const uint32_t cur = mem.read32(kCurrentThreadAddr);
    if (cur != 0u && mem.read16(cur + kThState) == kStateRunning) {
        if (!yield) {
            const uint32_t best = static_cast<uint32_t>(std::countl_zero(mem.read32(kRunQueueBitsAddr)));
            if (static_cast<int32_t>(mem.read32(cur + kThPriority)) <= static_cast<int32_t>(best)) return;
        }
        mem.write16(cur + kThState, kStateReady);
        set_run(mem, cur);
    }

    mem.write32(kCurrentThreadAddr, 0u);
    // Idle: no thread ready, wait for the next interrupt to make one runnable
    while (mem.read32(kRunQueueBitsAddr) == 0u) {
        if (g_sync_hook) g_sync_hook(mem);  // kick staged GX commands immediately before sleeping
        const auto now = sched_clock();
        if (!deliver_due(ctx, mem, now)) {
            // Sleep (in host time) until the next emulated event
            const auto wait = g_next_due - now;
            const int speed = g_speed_provider ? std::max(1, g_speed_provider()) : 1;
            const auto scaled = wait / speed;
            if (scaled > std::chrono::microseconds(600)) {
                std::unique_lock lk(g_pending_mutex);
                g_pending_cv.wait_for(lk, scaled - std::chrono::microseconds(300), [] { return !g_pending.empty(); });
            } else if (scaled > std::chrono::microseconds(50)) {
                std::this_thread::yield();
            } else if (scaled.count() > 0) {
#if defined(__x86_64__) || defined(__i386__)
                _mm_pause();
#else
                std::this_thread::yield();
#endif
            }
        }
    }
    mem.write32(kRunQueueHintAddr, 0u);
    const uint32_t next = pop_highest(mem);
    mem.write16(next + kThState, kStateRunning);

    if (const uint32_t cb = mem.read32(kSwitchCallbackAddr); cb != 0u) {
        PPCContext cctx = ctx;
        cctx.r[3] = cur;
        cctx.r[4] = next;
        PPCContext* const prev_ctx = g_current_ctx;
        swa_set_thread_context(&cctx, &mem);
        swa_call(cctx, mem, cb);
        swa_set_thread_context(prev_ctx, &mem);
    }
    mem.write32(kCurrentThreadAddr, next);
    mem.write32(kCurrentContextAddr, next);
    mem.write32(kCurrentContextPhysAddr, next & 0x3FFFFFFFu);
    if (trace() && next != cur) {
        std::cout << "  [Sched] 0x" << std::hex << cur << " -> 0x" << next << std::dec << "\n";
    }
    switch_to(mem, next);
}

void hle_select_thread(PPCContext& ctx, WiiMemory& mem) {
    if (t_self == 0u) sched_adopt_current_thread(mem);
    const bool yield = ctx.r[3] != 0u;
    select_thread(ctx, mem, yield);
    ctx.r[3] = 0u;
}

}  // namespace

void sched_register_hle() {
    swa_register_func(kSelectThread, &hle_select_thread);
}

void sched_adopt_current_thread(WiiMemory& mem) {
    std::lock_guard lk(g_mutex);
    if (t_self != 0u) return;
    t_self = mem.read32(kCurrentThreadAddr);
    g_running = t_self;
    auto& waiter = g_threads[t_self];
    if (!waiter) waiter = std::make_unique<ThreadWaiter>();
    t_waiter = waiter.get();
    const auto now = sched_clock();
    g_next_retrace = now + retrace_period();
    g_next_audio = now + kAudioPeriod;
    g_next_due = std::min(g_next_retrace, g_next_audio);
}

void sched_poll(PPCContext& ctx, WiiMemory& mem) {
    if (g_in_interrupt || !(ctx.msr & kMsrEE)) return;
    if (t_self == 0u) {
        if (mem.read32(kCurrentThreadAddr) == 0u) return;
        sched_adopt_current_thread(mem);
    }
    static uint32_t poll_cnt = 0;
    if (g_sync_hook && (++poll_cnt & 3u) == 0u) g_sync_hook(mem);
    const bool has_pending = g_has_pending.load(std::memory_order_acquire);
    const auto now = sched_clock();
    if (!has_pending && now < g_next_due) return;
    if (!deliver_due(ctx, mem, now)) return;
    if (mem.read32(kRunQueueHintAddr) != 0u) {
        PPCContext sctx = ctx;  // the interrupted code's registers must survive the switch untouched
        select_thread(sctx, mem, false);
    }
}

void sched_post_interrupt(InterruptFn fn, uint64_t arg) {
    if (!fn) return;
    {
        std::lock_guard lk(g_pending_mutex);
        g_pending.push(PendingItem{fn, arg, nullptr});
        g_has_pending.store(true, std::memory_order_release);
    }
    g_pending_cv.notify_one();
}

void sched_post_interrupt(InterruptHandler handler) {
    if (!handler) return;
    {
        std::lock_guard lk(g_pending_mutex);
        g_pending.push(PendingItem{nullptr, 0, std::move(handler)});
        g_has_pending.store(true, std::memory_order_release);
    }
    g_pending_cv.notify_one();
}

bool sched_in_interrupt() { return g_in_interrupt; }

void sched_set_sync_hook(void (*hook)(WiiMemory&)) { g_sync_hook = hook; }

void sched_set_switch_hook(void (*hook)()) { g_switch_hook = hook; }

std::chrono::steady_clock::time_point sched_clock() {
    static std::atomic<int64_t> offset_ns{0};
    static std::atomic<bool> turbo_active{false};
    const int speed = g_speed_provider ? std::max(1, g_speed_provider()) : 1;
    if (__builtin_expect(speed == 1 && !turbo_active.load(std::memory_order_acquire), 1)) {
        return std::chrono::steady_clock::now() + std::chrono::nanoseconds(offset_ns.load(std::memory_order_relaxed));
    }
    std::lock_guard lk(g_clock_mutex);
    static auto real_last = std::chrono::steady_clock::now();
    static auto virt = real_last;
    static bool prev_turbo = false;
    const auto real = std::chrono::steady_clock::now();
    const int cur_speed = g_speed_provider ? std::max(1, g_speed_provider()) : 1;
    // Elapsed time since real_last was spent at 1x if we were in the fast path, preventing a huge forward jump
    // when loading-boost / turbo turns back on after minutes of normal 1x gameplay.
    const int mult = prev_turbo ? cur_speed : 1;
    virt += (real - real_last) * mult;
    real_last = real;
    prev_turbo = (cur_speed > 1);
    offset_ns.store(std::chrono::duration_cast<std::chrono::nanoseconds>(virt - real).count(), std::memory_order_relaxed);
    turbo_active.store(prev_turbo, std::memory_order_release);
    return virt;
}

void sched_set_speed_provider(int (*provider)()) { g_speed_provider = provider; }

}  // namespace swa
