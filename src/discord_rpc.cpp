#include "discord_rpc.hpp"

#include "gfx_config.hpp"

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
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

int g_sock = -1;
std::mutex g_mtx;
std::string g_stage = "Menu Principal";
bool g_last_werehog = false;
std::string g_last_stage;
bool g_last_enabled = false;
std::chrono::steady_clock::time_point g_last_send{};
std::time_t g_start_time = 0;

bool send_frame(int op, const std::string& json) {
    if (g_sock < 0) return false;
    uint32_t hdr[2] = {uint32_t(op), uint32_t(json.size())};
    ssize_t w1 = ::send(g_sock, hdr, sizeof(hdr), MSG_NOSIGNAL);
    ssize_t w2 = ::send(g_sock, json.data(), json.size(), MSG_NOSIGNAL);
    if (w1 != ssize_t(sizeof(hdr)) || w2 != ssize_t(json.size())) {
        ::close(g_sock);
        g_sock = -1;
        return false;
    }
    return true;
}

void try_connect() {
    if (g_sock >= 0) return;
    static bool logged_missing = false;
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
                if (!send_frame(0, hs)) continue;
                char drain[1024];
                (void)::recv(g_sock, drain, sizeof(drain), MSG_DONTWAIT);
                std::cout << "[Discord] Connected to " << addr.sun_path << "\n";
                return;
            }
            ::close(fd);
        }
    }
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
    if (gfx::get().discord_rpc) try_connect();
}

void shutdown() {
    std::lock_guard lk(g_mtx);
    if (g_sock >= 0) {
        ::close(g_sock);
        g_sock = -1;
    }
}

void note_archive(const std::string& path) {
    const std::string s = map_stage(path);
    if (s.empty()) return;
    std::lock_guard lk(g_mtx);
    g_stage = s;
}

void update(bool werehog, float fps) {
    std::lock_guard lk(g_mtx);
    if (!g_start_time) g_start_time = std::time(nullptr);
    const bool enabled = (gfx::get().discord_rpc != 0);
    if (!enabled) {
        if (g_sock >= 0) {
            ::close(g_sock);
            g_sock = -1;
        }
        g_last_enabled = false;
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const bool changed = (werehog != g_last_werehog || g_stage != g_last_stage || !g_last_enabled);
    if (!changed && now - g_last_send < std::chrono::seconds(5)) return;
    g_last_send = now;
    g_last_werehog = werehog;
    g_last_stage = g_stage;
    g_last_enabled = true;

    if (g_sock < 0) try_connect();
    if (g_sock < 0) return;

    char buf[768];
    const pid_t pid = ::getpid();
    const char* form = werehog ? "Werehog (Nuit)" : "Sonic (Jour)";
    std::snprintf(buf, sizeof(buf),
                  "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%d,\"activity\":{\"details\":\"Sonic Unleashed Wii "
                  "Recompiled - %s\",\"state\":\"%s | %.0f FPS\",\"timestamps\":{\"start\":%lld}}},\"nonce\":\"1\"}",
                  int(pid), g_stage.c_str(), form, double(fps), static_cast<long long>(g_start_time));
    send_frame(1, buf);
    char drain[1024];
    (void)::recv(g_sock, drain, sizeof(drain), MSG_DONTWAIT);
}

}  // namespace swa::discord
