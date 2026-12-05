#include "logger.hpp"

#include "ppc_context.hpp"
#include "sdk_hle.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <execinfo.h>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace swa::log {
namespace {

int g_log_fd = -1;
int g_orig_stdout = -1;
int g_orig_stderr = -1;
std::atomic<bool> g_active{false};
std::atomic<uint64_t> g_last_write_ns{0};

void write_all_fd(int fd, const char* buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        const ssize_t w = ::write(fd, buf + off, len - off);
        if (w <= 0) break;
        off += static_cast<size_t>(w);
    }
}

void write_both_raw(const char* buf, size_t len) {
    if (g_orig_stderr >= 0) write_all_fd(g_orig_stderr, buf, len);
    if (g_log_fd >= 0) write_all_fd(g_log_fd, buf, len);
}

void append_hex32(char*& p, uint32_t v) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    *p++ = '0';
    *p++ = 'x';
    for (int i = 28; i >= 0; i -= 4) *p++ = kHex[(v >> i) & 0xFu];
}

void append_str(char*& p, const char* s) {
    while (*s) *p++ = *s++;
}

void crash_handler(int sig, siginfo_t* info, void*) {
    char msg[256];
    char* p = msg;
    append_str(p, "\n[CRASH] Signal ");
    if (sig >= 10) *p++ = char('0' + (sig / 10) % 10);
    *p++ = char('0' + sig % 10);
    if (info) {
        append_str(p, " addr=");
        const uintptr_t a = reinterpret_cast<uintptr_t>(info->si_addr);
        append_hex32(p, uint32_t(a >> 32));
        append_hex32(p, uint32_t(a));
    }
    if (const PPCContext* ctx = g_current_ctx) {
        append_str(p, " guest(ctr=");
        append_hex32(p, ctx->ctr);
        append_str(p, " lr=");
        append_hex32(p, ctx->lr);
        append_str(p, " sp=");
        append_hex32(p, ctx->r[1]);
        append_str(p, " r3=");
        append_hex32(p, ctx->r[3]);
        append_str(p, " r4=");
        append_hex32(p, ctx->r[4]);
        append_str(p, ")");
    }
    append_str(p, "\n");
    write_both_raw(msg, static_cast<size_t>(p - msg));

    void* frames[32];
    const int n = ::backtrace(frames, 32);
    if (n > 0) {
        if (g_orig_stderr >= 0) ::backtrace_symbols_fd(frames, n, g_orig_stderr);
        if (g_log_fd >= 0) ::backtrace_symbols_fd(frames, n, g_log_fd);
    }
    if (g_log_fd >= 0) ::fsync(g_log_fd);
    std::signal(sig, SIG_DFL);
    ::raise(sig);
}

std::string format_timestamp(time_t sec, long nsec) {
    struct tm tm_buf {};
    ::localtime_r(&sec, &tm_buf);
    const long ms = (nsec >= 0 && nsec < 1'000'000'000L) ? (nsec / 1'000'000L) : 0L;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d_%02d%02d%02d_%03ld",
                  tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                  tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec, ms);
    return buf;
}

void rotate_existing_log() {
    struct stat st {};
    if (::stat("log.txt", &st) != 0) return;
    const std::string stamp = format_timestamp(st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
    std::string target = "log(" + stamp + ").txt";
    struct stat chk {};
    for (int idx = 1; ::stat(target.c_str(), &chk) == 0; ++idx) {
        target = "log(" + stamp + "_" + std::to_string(idx) + ").txt";
    }
    if (::rename("log.txt", target.c_str()) != 0) {
        std::perror("[Log] rename log.txt");
    }
}

std::string read_cpu_model() {
    std::ifstream f("/proc/cpuinfo");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("model name", 0) == 0) {
            const size_t colon = line.find(':');
            if (colon != std::string::npos) {
                size_t s = colon + 1;
                while (s < line.size() && (line[s] == ' ' || line[s] == '\t')) ++s;
                return line.substr(s);
            }
        }
    }
    return "unknown";
}

void log_session_header(int argc, char** argv) {
    const auto now = std::chrono::system_clock::now();
    const time_t sec = std::chrono::system_clock::to_time_t(now);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    struct tm tm_buf {};
    ::localtime_r(&sec, &tm_buf);
    char tbuf[64];
    std::snprintf(tbuf, sizeof(tbuf), "%04d-%02d-%02d %02d:%02d:%02d.%03lld",
                  tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                  tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec, static_cast<long long>(ms));

    struct utsname uts {};
    ::uname(&uts);
    struct sysinfo si {};
    ::sysinfo(&si);
    const unsigned long long ram_mb = (static_cast<unsigned long long>(si.totalram) * si.mem_unit) / (1024ULL * 1024ULL);

    std::cout << "=== Sonic Unleashed Wii Recompiled Log (" << tbuf << ") ===\n";
    std::cout << "[Sys] OS: " << uts.sysname << " " << uts.release << " (" << uts.machine << ")"
              << " | CPU: " << read_cpu_model() << " | RAM: " << ram_mb << " MB\n";
    std::cout << "[Cmd]";
    for (int i = 0; i < argc; ++i) std::cout << " " << argv[i];
    std::cout << "\n";

    bool any_env = false;
    for (char** e = environ; e && *e; ++e) {
        if (std::strncmp(*e, "SWA_", 4) == 0) {
            if (!any_env) {
                std::cout << "[Env]";
                any_env = true;
            }
            std::cout << " " << *e;
        }
    }
    if (any_env) std::cout << "\n";
}

}  // namespace

void init(int argc, char** argv) {
    if (const char* no_log = std::getenv("SWA_NO_LOG"); no_log && no_log[0] == '1') return;

    rotate_existing_log();

    g_log_fd = ::open("log.txt", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (g_log_fd < 0) {
        std::perror("[Log] cannot open log.txt");
        return;
    }

    g_orig_stdout = ::dup(STDOUT_FILENO);
    g_orig_stderr = ::dup(STDERR_FILENO);

    int pfd[2]{-1, -1};
    if (::pipe(pfd) != 0) {
        std::perror("[Log] pipe failed");
        ::close(g_log_fd);
        g_log_fd = -1;
        return;
    }

    ::dup2(pfd[1], STDOUT_FILENO);
    ::dup2(pfd[1], STDERR_FILENO);
    ::close(pfd[1]);
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);

    g_active.store(true, std::memory_order_release);
    const int read_fd = pfd[0];
    std::thread([read_fd] {
        char buf[8192];
        for (;;) {
            const ssize_t n = ::read(read_fd, buf, sizeof(buf));
            if (n <= 0) break;
            if (g_orig_stdout >= 0) write_all_fd(g_orig_stdout, buf, static_cast<size_t>(n));
            if (g_log_fd >= 0) write_all_fd(g_log_fd, buf, static_cast<size_t>(n));
            const auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
            g_last_write_ns.store(static_cast<uint64_t>(ns), std::memory_order_release);
        }
        ::close(read_fd);
    }).detach();

    struct sigaction sa {};
    sa.sa_sigaction = &crash_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL}) ::sigaction(sig, &sa, nullptr);

    log_session_header(argc, argv);
}

void flush() {
    if (!g_active.load(std::memory_order_acquire)) return;
    std::cout.flush();
    std::cerr.flush();
    std::fflush(nullptr);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    if (g_log_fd >= 0) ::fsync(g_log_fd);
}

}  // namespace swa::log
