#pragma once

#include <cstdint>
#include <string>

namespace swa::log {

/// Rotates any existing log.txt to log(YYYYMMDD_HHMMSS_mmm).txt, tees stdout+stderr
/// to a fresh log.txt, logs system/session info, and installs crash signal handlers.
void init(int argc, char** argv);

/// Flushes stdio and waits briefly for the pipe tee thread to drain into log.txt.
void flush();

/// Lock-free telemetry hook called by DVD/IOS layer on every extent read.
void note_dvd_read(uint32_t bytes, bool disk_miss, const char* path);

struct DvdStats {
    uint32_t reads = 0;
    uint32_t disk_misses = 0;
    uint64_t bytes = 0;
};

/// Atomically reads and resets the per-frame DVD counters (used by [Spike] diagnostics).
DvdStats take_frame_dvd_stats();

/// Atomically reads and resets the per-second DVD counters (used by [Perf] lines).
DvdStats take_sec_dvd_stats();

/// Cumulative DVD totals for the end-of-session [Summary].
DvdStats total_dvd_stats();

/// Short relative path of the most recently read DVD archive/file (thread-safe).
std::string last_dvd_path();

}  // namespace swa::log
