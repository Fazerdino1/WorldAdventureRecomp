#include "input_remap.hpp"

#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>

namespace swa::input {

namespace {

struct Binding {
    const char* label;
    int scancode;  // SDL_Scancode
    int pad_btn;   // SDL_GameControllerButton (0..14), or -1 = LT/L2, -2 = RT/R2
};

constexpr std::array<Binding, kActCount> kDefaultDay{{
    {"Jump", 44, 0},                     // Space, A / Cross
    {"Slide / Stomp", 6, 1},             // C, B / Circle
    {"Boost", 225, -2},                  // LShift, RT / R2
    {"Lightspeed Dash / Action", 8, 3},  // E, Y / Triangle
    {"Quick Step Left", 20, 9},          // Q, LB / L1
    {"Quick Step Right", 21, 10},        // R, RB / R1
    {"Drift", 9, -1},                    // F, LT / L2
    {"Homing Attack", 13, 2},            // J, X / Square
    {"Pause", 41, 6},                    // Esc, Start / Options
    {"Map / Select", 43, 4},             // Tab, Back / Create
}};

constexpr std::array<Binding, kActCount> kDefaultNight{{
    {"Jump / Double Jump", 44, 0},       // Space, A / Cross
    {"Grab / Finish / Interact", 8, 1},  // E, B / Circle
    {"Light Attack", 13, 2},             // J, X / Square
    {"Heavy Attack", 14, 3},             // K, Y / Triangle
    {"Guard / Shield", 225, 9},          // LShift, LB / L1
    {"Unleashed Mode", 20, 10},          // Q, RB / R1
    {"Evade / Camera Reset", 6, -1},     // C, LT / L2
    {"Werehog Dash / Sprint", 21, -2},   // R, RT / R2
    {"Pause", 41, 6},                    // Esc, Start / Options
    {"Map / Select", 43, 4},             // Tab, Back / Create
}};

std::mutex g_mu;
bool g_loaded = false;
std::array<std::array<Binding, kActCount>, 2> g_binds{{kDefaultDay, kDefaultNight}};

const char* kCfgPath = "swa_controls.cfg";

size_t profile_index(Profile prof) {
    return prof == Profile::kNight ? 1u : 0u;
}

std::string trim_copy(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

void save_locked() {
    std::ofstream f(kCfgPath);
    if (!f) return;
    f << "# Sonic Unleashed (Wii) Recompiled - custom keyboard & controller bindings\n";
    static const char* kSections[2] = {"[Day]", "[Night]"};
    for (size_t p = 0; p < 2; ++p) {
        f << kSections[p] << '\n';
        for (int i = 0; i < kActCount; ++i) {
            f << "key_" << i << '=' << g_binds[p][size_t(i)].scancode << '\n';
            f << "pad_" << i << '=' << g_binds[p][size_t(i)].pad_btn << '\n';
        }
    }
}

void ensure_loaded_locked() {
    if (g_loaded) return;
    g_loaded = true;
    std::ifstream f(kCfgPath);
    if (!f) return;

    int section = -1;  // -1 = legacy flat entries before any [Day]/[Night] header
    bool saw_legacy = false;
    std::string line;
    while (std::getline(f, line)) {
        const size_t hash = line.find('#');
        if (hash != std::string::npos) line.resize(hash);
        const std::string trimmed = trim_copy(line);
        if (trimmed.empty()) continue;
        if (trimmed == "[Day]") {
            section = 0;
            continue;
        }
        if (trimmed == "[Night]") {
            section = 1;
            continue;
        }
        if (trimmed.front() == '[' && trimmed.back() == ']') {
            section = -2;
            continue;
        }
        const size_t eq = trimmed.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim_copy(trimmed.substr(0, eq));
        const std::string val_str = trim_copy(trimmed.substr(eq + 1));
        int idx = 0;
        int val = 0;
        if (section == -2) continue;
        const size_t target = section == 1 ? 1u : 0u;
        if (std::sscanf(key.c_str(), "key_%d", &idx) == 1 && idx >= 0 && idx < kActCount) {
            try {
                val = std::stoi(val_str);
            } catch (...) {
                continue;
            }
            if (val >= 0 && val < 512) {
                g_binds[target][size_t(idx)].scancode = val;
                if (section < 0) saw_legacy = true;
            }
        } else if (std::sscanf(key.c_str(), "pad_%d", &idx) == 1 && idx >= 0 && idx < kActCount) {
            try {
                val = std::stoi(val_str);
            } catch (...) {
                continue;
            }
            if (val >= -2 && val <= 20) {
                g_binds[target][size_t(idx)].pad_btn = val;
                if (section < 0) saw_legacy = true;
            }
        }
    }
    if (saw_legacy) save_locked();
}

}  // namespace

const char* action_label(Profile prof, int action) {
    if (action < 0 || action >= kActCount) return "";
    return g_binds[profile_index(prof)][size_t(action)].label;
}

int key_code(Profile prof, int action) {
    if (action < 0 || action >= kActCount) return 0;
    std::lock_guard<std::mutex> lk(g_mu);
    ensure_loaded_locked();
    return g_binds[profile_index(prof)][size_t(action)].scancode;
}

int pad_code(Profile prof, int action) {
    if (action < 0 || action >= kActCount) return -99;
    std::lock_guard<std::mutex> lk(g_mu);
    ensure_loaded_locked();
    return g_binds[profile_index(prof)][size_t(action)].pad_btn;
}

void set_key(Profile prof, int action, int scancode) {
    if (action < 0 || action >= kActCount || scancode <= 0 || scancode >= 512) return;
    std::lock_guard<std::mutex> lk(g_mu);
    ensure_loaded_locked();
    g_binds[profile_index(prof)][size_t(action)].scancode = scancode;
    save_locked();
}

void set_pad(Profile prof, int action, int code) {
    if (action < 0 || action >= kActCount || code < -2 || code > 20) return;
    std::lock_guard<std::mutex> lk(g_mu);
    ensure_loaded_locked();
    g_binds[profile_index(prof)][size_t(action)].pad_btn = code;
    save_locked();
}

void reset_defaults(Profile prof) {
    std::lock_guard<std::mutex> lk(g_mu);
    ensure_loaded_locked();
    if (prof == Profile::kNight) {
        g_binds[1] = kDefaultNight;
    } else {
        g_binds[0] = kDefaultDay;
    }
    save_locked();
}

void reset_defaults() {
    std::lock_guard<std::mutex> lk(g_mu);
    g_loaded = true;
    g_binds[0] = kDefaultDay;
    g_binds[1] = kDefaultNight;
    save_locked();
}

const char* scancode_name(int sc) {
    static char buf[24];
    if (sc >= 4 && sc <= 29) {
        buf[0] = char('A' + (sc - 4));
        buf[1] = '\0';
        return buf;
    }
    if (sc >= 30 && sc <= 38) {
        buf[0] = char('1' + (sc - 30));
        buf[1] = '\0';
        return buf;
    }
    if (sc >= 58 && sc <= 69) {
        std::snprintf(buf, sizeof(buf), "F%d", sc - 57);
        return buf;
    }
    switch (sc) {
    case 39: return "0";
    case 40: return "Enter";
    case 41: return "Esc";
    case 42: return "Backspace";
    case 43: return "Tab";
    case 44: return "Space";
    case 45: return "-";
    case 46: return "=";
    case 76: return "Delete";
    case 79: return "Right";
    case 80: return "Left";
    case 81: return "Down";
    case 82: return "Up";
    case 224: return "LCtrl";
    case 225: return "LShift";
    case 226: return "LAlt";
    case 227: return "LSuper";
    case 228: return "RCtrl";
    case 229: return "RShift";
    case 230: return "RAlt";
    case 231: return "RSuper";
    default: std::snprintf(buf, sizeof(buf), "Key %d", sc); return buf;
    }
}

const char* pad_btn_name(int b, gxgl::PadType pt) {
    const bool ps = (pt == gxgl::PadType::PlayStation);
    switch (b) {
    case -2: return ps ? "R2" : "RT";
    case -1: return ps ? "L2" : "LT";
    case 0: return ps ? "Cross" : "A";
    case 1: return ps ? "Circle" : "B";
    case 2: return ps ? "Square" : "X";
    case 3: return ps ? "Triangle" : "Y";
    case 4: return ps ? "Create" : "Back";
    case 5: return ps ? "PS" : "Guide";
    case 6: return ps ? "Options" : "Start";
    case 7: return "L3";
    case 8: return "R3";
    case 9: return ps ? "L1" : "LB";
    case 10: return ps ? "R1" : "RB";
    case 11: return "D-Up";
    case 12: return "D-Down";
    case 13: return "D-Left";
    case 14: return "D-Right";
    default: return "None";
    }
}

}  // namespace swa::input
