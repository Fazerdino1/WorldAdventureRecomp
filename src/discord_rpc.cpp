#include "discord_rpc.hpp"

#include "gfx_config.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

namespace swa::discord {

namespace {

#ifdef _WIN32
HANDLE g_pipe = INVALID_HANDLE_VALUE;
#else
int g_sock = -1;
#endif
std::mutex g_mtx;
std::string g_stage = "Menu Principal";
bool g_last_werehog = false;
std::string g_last_stage;
std::atomic<bool> g_last_enabled{false};
std::atomic<bool> g_rejected{false};
bool g_handshake_ready = false;
bool g_logged_connected = false;
bool g_logged_rejected = false;
int g_consecutive_hs_drops = 0;
int g_backoff_sec = 5;
std::chrono::steady_clock::time_point g_last_send{};
std::chrono::steady_clock::time_point g_last_drain{};
std::chrono::steady_clock::time_point g_handshake_sent{};
std::chrono::steady_clock::time_point g_next_connect_try{};
std::time_t g_start_time = 0;

void close_ipc() {
#ifdef _WIN32
    if (g_pipe != INVALID_HANDLE_VALUE) {
        ::CloseHandle(g_pipe);
        g_pipe = INVALID_HANDLE_VALUE;
    }
#else
    if (g_sock >= 0) {
        ::close(g_sock);
        g_sock = -1;
    }
#endif
    g_handshake_ready = false;
}

bool ipc_connected() {
#ifdef _WIN32
    return g_pipe != INVALID_HANDLE_VALUE;
#else
    return g_sock >= 0;
#endif
}

void schedule_backoff(std::chrono::steady_clock::time_point now) {
    g_next_connect_try = now + std::chrono::seconds(g_backoff_sec);
    g_backoff_sec = std::min(g_backoff_sec * 2, 120);
}

bool send_frame(int op, const std::string& json) {
    if (!ipc_connected()) return false;
    uint32_t hdr[2] = {uint32_t(op), uint32_t(json.size())};
    std::string pkt;
    pkt.resize(sizeof(hdr) + json.size());
    std::memcpy(pkt.data(), hdr, sizeof(hdr));
    if (!json.empty()) std::memcpy(pkt.data() + sizeof(hdr), json.data(), json.size());
#ifdef _WIN32
    DWORD written = 0;
    if (!::WriteFile(g_pipe, pkt.data(), static_cast<DWORD>(pkt.size()), &written, nullptr) ||
        written != static_cast<DWORD>(pkt.size())) {
        close_ipc();
        schedule_backoff(std::chrono::steady_clock::now());
        return false;
    }
    return true;
#else
    const ssize_t w = ::send(g_sock, pkt.data(), pkt.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
    if (w == ssize_t(pkt.size())) return true;
    if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return false;
    close_ipc();
    schedule_backoff(std::chrono::steady_clock::now());
    return false;
#endif
}

void handle_ipc_bytes(const uint8_t* data, size_t n, std::chrono::steady_clock::time_point now) {
    size_t off = 0;
    while (off + 8u <= n) {
        uint32_t op = 0, len = 0;
        std::memcpy(&op, data + off, 4);
        std::memcpy(&len, data + off + 4, 4);
        off += 8u;
        const size_t avail = n - off;
        const size_t plen = std::min<size_t>(len, avail);
        const char* payload = reinterpret_cast<const char*>(data + off);
        off += plen;

        if (op == 1u) {  // FRAME (e.g. READY / SET_ACTIVITY response)
            g_handshake_ready = true;
            g_consecutive_hs_drops = 0;
            g_backoff_sec = 5;
        } else if (op == 3u) {  // PING -> reply PONG to keep connection alive
            send_frame(4, std::string(payload, plen));
        } else if (op == 2u) {  // CLOSE from Discord
            const std::string msg(payload, plen);
            const bool bad_id = !g_handshake_ready || msg.find("4000") != std::string::npos ||
                                msg.find("Invalid Client ID") != std::string::npos;
            if (bad_id) {
                g_rejected.store(true, std::memory_order_release);
                if (!g_logged_rejected) {
                    std::cout << "[Discord] IPC closed by Discord during handshake (set SWA_DISCORD_APP_ID to a "
                                 "valid Discord Application ID); disabling reconnects\n";
                    g_logged_rejected = true;
                }
            }
            close_ipc();
            schedule_backoff(now);
            return;
        }
    }
}

void drain_ipc(std::chrono::steady_clock::time_point now) {
    if (!ipc_connected()) return;
    uint8_t drain[2048];
#ifdef _WIN32
    for (int iter = 0; iter < 8 && ipc_connected(); ++iter) {
        DWORD avail = 0;
        if (!::PeekNamedPipe(g_pipe, nullptr, 0, nullptr, &avail, nullptr)) {
            close_ipc();
            schedule_backoff(now);
            break;
        }
        if (avail == 0) break;
        DWORD got = 0;
        if (!::ReadFile(g_pipe, drain, sizeof(drain), &got, nullptr) || got == 0) {
            close_ipc();
            schedule_backoff(now);
            break;
        }
        handle_ipc_bytes(drain, size_t(got), now);
    }
#else
    for (int iter = 0; iter < 8 && ipc_connected(); ++iter) {
        const ssize_t got = ::recv(g_sock, drain, sizeof(drain), MSG_DONTWAIT);
        if (got > 0) {
            handle_ipc_bytes(drain, size_t(got), now);
        } else if (got == 0) {
            if (!g_handshake_ready && ++g_consecutive_hs_drops >= 2) {
                g_rejected.store(true, std::memory_order_release);
                if (!g_logged_rejected) {
                    std::cout << "[Discord] IPC closed during handshake (set SWA_DISCORD_APP_ID to a valid Discord "
                                 "Application ID); disabling reconnects\n";
                    g_logged_rejected = true;
                }
            }
            close_ipc();
            schedule_backoff(now);
            break;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            close_ipc();
            schedule_backoff(now);
            break;
        }
    }
#endif
}

void try_connect(std::chrono::steady_clock::time_point now) {
    if (ipc_connected() || g_rejected.load(std::memory_order_relaxed)) return;
    if (now < g_next_connect_try) return;
    static bool logged_missing = false;
#ifdef _WIN32
    for (int i = 0; i < 10; ++i) {
        char path[64];
        std::snprintf(path, sizeof(path), "\\\\.\\pipe\\discord-ipc-%d", i);
        HANDLE h = ::CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            g_pipe = h;
            const char* app_id = std::getenv("SWA_DISCORD_APP_ID");
            if (!app_id || !*app_id) app_id = "1346901234567890123";
            char hs[256];
            std::snprintf(hs, sizeof(hs), "{\"v\":1,\"client_id\":\"%s\"}", app_id);
            g_handshake_ready = false;
            g_handshake_sent = now;
            if (!send_frame(0, hs)) continue;
            drain_ipc(now);
            if (ipc_connected() && !g_logged_connected) {
                std::cout << "[Discord] Connected to " << path << "\n";
                g_logged_connected = true;
            }
            return;
        }
    }
#else
    const char* xdg = std::getenv("XDG_RUNTIME_DIR");
    std::vector<std::string> dirs;
    if (xdg && *xdg) {
        dirs.emplace_back(xdg);
        dirs.emplace_back(std::string(xdg) + "/app/com.discordapp.Discord");
        dirs.emplace_back(std::string(xdg) + "/snap.discord");
    }
    dirs.emplace_back("/tmp");
    for (const std::string& dir : dirs) {
        for (int i = 0; i < 10; ++i) {
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            const int n = std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/discord-ipc-%d", dir.c_str(), i);
            if (n < 0 || size_t(n) >= sizeof(addr.sun_path)) continue;
            int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
            if (fd < 0) continue;
            if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
                g_sock = fd;
                const char* app_id = std::getenv("SWA_DISCORD_APP_ID");
                if (!app_id || !*app_id) app_id = "1346901234567890123";
                char hs[256];
                std::snprintf(hs, sizeof(hs), "{\"v\":1,\"client_id\":\"%s\"}", app_id);
                g_handshake_ready = false;
                g_handshake_sent = now;
                if (!send_frame(0, hs)) continue;
                drain_ipc(now);
                if (ipc_connected() && !g_logged_connected) {
                    std::cout << "[Discord] Connected to " << addr.sun_path << "\n";
                    g_logged_connected = true;
                }
                return;
            }
            ::close(fd);
        }
    }
#endif
    schedule_backoff(now);
    if (!logged_missing) {
        std::cout << "[Discord] No Discord IPC socket found\n";
        logged_missing = true;
    }
}

std::string map_stage(const std::string& path) {
    if (path.find("ui_title") != std::string::npos) return "Écran Titre";
    if (path.find("ui_option") != std::string::npos) return "Menu Options";
    if (path.find("stage010") != std::string::npos || path.find("stage110") != std::string::npos ||
        path.find("stage111") != std::string::npos)
        return "Apotos";
    if (path.find("stage020") != std::string::npos || path.find("stage120") != std::string::npos) return "Spagonia";
    if (path.find("stage030") != std::string::npos || path.find("stage130") != std::string::npos) return "Chun-nan";
    if (path.find("stage040") != std::string::npos || path.find("stage140") != std::string::npos) return "Mazuri";
    if (path.find("stage050") != std::string::npos || path.find("stage150") != std::string::npos) return "Holoska";
    if (path.find("stage060") != std::string::npos || path.find("stage160") != std::string::npos) return "Shamar";
    if (path.find("stage070") != std::string::npos || path.find("stage170") != std::string::npos) return "Empire City";
    if (path.find("stage080") != std::string::npos || path.find("stage180") != std::string::npos) return "Adabat";
    if (path.find("stage090") != std::string::npos || path.find("stage190") != std::string::npos) return "Eggmanland";
    return {};
}

}  // namespace

void init() {
    std::lock_guard lk(g_mtx);
    if (!g_start_time) g_start_time = std::time(nullptr);
    if (gfx::get().discord_rpc) try_connect(std::chrono::steady_clock::now());
}

void shutdown() {
    std::lock_guard lk(g_mtx);
    close_ipc();
}

void note_archive(const std::string& path) {
    const std::string s = map_stage(path);
    if (s.empty()) return;
    std::lock_guard lk(g_mtx);
    g_stage = s;
}

void update(bool werehog, float fps) {
    const bool enabled = (gfx::get().discord_rpc != 0);
    if (!enabled) {
        if (!g_last_enabled.load(std::memory_order_relaxed)) return;
        std::lock_guard lk(g_mtx);
        close_ipc();
        g_last_enabled.store(false, std::memory_order_relaxed);
        g_rejected.store(false, std::memory_order_relaxed);
        g_consecutive_hs_drops = 0;
        g_backoff_sec = 5;
        g_next_connect_try = {};
        return;
    }
    if (g_rejected.load(std::memory_order_acquire)) return;

    std::lock_guard lk(g_mtx);
    if (!g_start_time) g_start_time = std::time(nullptr);
    const auto now = std::chrono::steady_clock::now();

    if (ipc_connected()) {
        if (!g_handshake_ready || now - g_last_drain >= std::chrono::seconds(1)) {
            g_last_drain = now;
            drain_ipc(now);
        }
    }
    if (g_rejected.load(std::memory_order_relaxed)) return;

    if (!ipc_connected()) {
        if (now < g_next_connect_try) return;
        try_connect(now);
        return;  // wait for READY on subsequent ticks before sending SET_ACTIVITY
    }
    if (!g_handshake_ready) {
        if (now - g_handshake_sent < std::chrono::seconds(2)) return;
        g_handshake_ready = true;
    }

    const bool changed = (werehog != g_last_werehog || g_stage != g_last_stage ||
                          !g_last_enabled.load(std::memory_order_relaxed));
    const auto min_interval = changed ? std::chrono::seconds(2) : std::chrono::seconds(15);
    if (g_last_send.time_since_epoch().count() != 0 && now - g_last_send < min_interval) return;

    g_last_send = now;
    g_last_werehog = werehog;
    g_last_stage = g_stage;
    g_last_enabled.store(true, std::memory_order_relaxed);

    char buf[768];
#ifdef _WIN32
    const int pid = int(::GetCurrentProcessId());
#else
    const int pid = int(::getpid());
#endif
    const char* form = werehog ? "Werehog (Nuit)" : "Sonic (Jour)";
    std::snprintf(buf, sizeof(buf),
                  "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%d,\"activity\":{\"details\":\"Sonic Unleashed "
                  "Recompiled - %s\",\"state\":\"%s | %.0f FPS\",\"timestamps\":{\"start\":%lld}}},\"nonce\":\"1\"}",
                  pid, g_stage.c_str(), form, double(fps), static_cast<long long>(g_start_time));
    send_frame(1, buf);
    drain_ipc(now);
}

}  // namespace swa::discord
