// SWA_PROFILE=1: SIGPROF sampling profiler (1 kHz of process CPU time). Every 10 s the histogram of
// sampled host instruction pointers is written to swa_profile.txt with /proc/self/maps, so that the
// addresses can be resolved offline (nm / addr2line) without perf.
#ifndef _WIN32
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <thread>
#include <sys/time.h>
#include <ucontext.h>

namespace swa {
namespace {

constexpr uint32_t kSlots = 1u << 18;
std::atomic<uint64_t> g_keys[kSlots];
std::atomic<uint32_t> g_counts[kSlots];
std::atomic<uint64_t> g_dropped{0};

void on_sigprof(int, siginfo_t*, void* uc_raw) {
    const auto* uc = static_cast<const ucontext_t*>(uc_raw);
    const uint64_t ip = uint64_t(uc->uc_mcontext.gregs[REG_RIP]);
    uint32_t h = uint32_t((ip >> 2) * 0x9E3779B1u) & (kSlots - 1u);
    for (uint32_t probe = 0; probe < 64; ++probe, h = (h + 1u) & (kSlots - 1u)) {
        uint64_t k = g_keys[h].load(std::memory_order_relaxed);
        if (k == 0) {
            if (g_keys[h].compare_exchange_strong(k, ip, std::memory_order_relaxed)) k = ip;
        }
        if (k == ip) {
            g_counts[h].fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    g_dropped.fetch_add(1, std::memory_order_relaxed);
}

void dump() {
    std::FILE* f = std::fopen("swa_profile.txt", "w");
    if (!f) return;
    std::ifstream maps("/proc/self/maps");
    for (std::string line; std::getline(maps, line);) std::fprintf(f, "M %s\n", line.c_str());
    std::fprintf(f, "D %llu\n", static_cast<unsigned long long>(g_dropped.load()));
    for (uint32_t i = 0; i < kSlots; ++i) {
        const uint64_t k = g_keys[i].load(std::memory_order_relaxed);
        const uint32_t c = g_counts[i].load(std::memory_order_relaxed);
        if (k && c) std::fprintf(f, "S %llx %u\n", static_cast<unsigned long long>(k), c);
    }
    std::fclose(f);
}

struct ProfilerInit {
    ProfilerInit() {
        if (!std::getenv("SWA_PROFILE")) return;
        struct sigaction sa {};
        sa.sa_sigaction = on_sigprof;
        sa.sa_flags = SA_SIGINFO | SA_RESTART;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGPROF, &sa, nullptr);
        itimerval tv{};
        tv.it_interval.tv_usec = 1000;
        tv.it_value.tv_usec = 1000;
        setitimer(ITIMER_PROF, &tv, nullptr);
        std::thread([] {
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(10));
                dump();
            }
        }).detach();
        std::fprintf(stderr, "[Profile] sampling enabled, writing swa_profile.txt every 10 s\n");
    }
} g_profiler_init;

}  // namespace
}  // namespace swa
#endif
