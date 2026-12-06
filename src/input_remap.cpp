#include "input_remap.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>

namespace swa::input {

namespace {

constexpr const char* kPath = "swa_controls.cfg";

struct Binding {
    const char* label;
    int def_key;
    int def_pad;
    int key;
    int pad;
};

std::array<Binding, kActCount> g_binds = {{
    {"Jump (A)", 44, 0, 44, 0},              // Space, A / Cross
    {"Attack / Slide (B)", 224, 1, 224, 1},  // LCtrl, B / Circle
    {"Boost / R.Punch (X)", 21, 2, 21, 2},   // R, X / Square
    {"Action / L.Punch (Y)", 9, 3, 9, 3},    // F, Y / Triangle
    {"Quick Step L / Guard (LB)", 20, 9, 20, 9},   // Q, LB / L1
    {"Quick Step R / Grab (RB)", 8, 10, 8, 10},    // E, RB / R1
    {"Drift / Power L (LT)", 24, -1, 24, -1},      // U, LT / L2
    {"Drift / Dash R (RT)", 25, -2, 25, -2},       // V, RT / R2
    {"Pause (+)", 40, 6, 40, 6},                   // Enter, Start
    {"Select (-)", 42, 4, 42, 4},                  // Backspace, Back
}};

std::mutex g_mutex;
std::once_flag g_loaded;

void save_locked() {
    std::ofstream f(kPath);
    if (!f) return;
    f << "# Sonic Unleashed (Wii) Recompiled - custom keyboard & controller bindings\n";
    for (int i = 0; i < kActCount; ++i) {
        f << "key_" << i << " = " << g_binds[i].key << "\n";
        f << "pad_" << i << " = " << g_binds[i].pad << "\n";
    }
}

void load() {
    std::lock_guard lk(g_mutex);
    std::ifstream f(kPath);
    if (!f) return;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        int idx = -1, val = 0;
        if (std::sscanf(line.c_str(), "key_%d = %d", &idx, &val) == 2 && idx >= 0 && idx < kActCount) {
            g_binds[idx].key = val;
        } else if (std::sscanf(line.c_str(), "pad_%d = %d", &idx, &val) == 2 && idx >= 0 && idx < kActCount) {
            g_binds[idx].pad = val;
        }
    }
}

void ensure() { std::call_once(g_loaded, load); }

}  // namespace

const char* action_label(int action) {
    return (action >= 0 && action < kActCount) ? g_binds[action].label : "";
}

int key_code(int action) {
    ensure();
    std::lock_guard lk(g_mutex);
    return (action >= 0 && action < kActCount) ? g_binds[action].key : 0;
}

int pad_code(int action) {
    ensure();
    std::lock_guard lk(g_mutex);
    return (action >= 0 && action < kActCount) ? g_binds[action].pad : -99;
}

void set_key(int action, int scancode) {
    ensure();
    if (action < 0 || action >= kActCount) return;
    std::lock_guard lk(g_mutex);
    g_binds[action].key = scancode;
    save_locked();
}

void set_pad(int action, int pad_code) {
    ensure();
    if (action < 0 || action >= kActCount) return;
    std::lock_guard lk(g_mutex);
    g_binds[action].pad = pad_code;
    save_locked();
}

void reset_defaults() {
    ensure();
    std::lock_guard lk(g_mutex);
    for (auto& b : g_binds) {
        b.key = b.def_key;
        b.pad = b.def_pad;
    }
    save_locked();
}

const char* scancode_name(int sc) {
    if (sc >= 4 && sc <= 29) {
        static const char* const letters[26] = {"A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
                                                "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z"};
        return letters[sc - 4];
    }
    if (sc >= 30 && sc <= 39) {
        static const char* const nums[10] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"};
        return nums[sc - 30];
    }
    switch (sc) {
        case 40: return "Enter";
        case 41: return "Esc";
        case 42: return "Backsp";
        case 43: return "Tab";
        case 44: return "Space";
        case 79: return "Right";
        case 80: return "Left";
        case 81: return "Down";
        case 82: return "Up";
        case 224: return "LCtrl";
        case 225: return "LShift";
        case 226: return "LAlt";
        case 228: return "RCtrl";
        case 229: return "RShift";
        default: {
            static char buf[16];
            std::snprintf(buf, sizeof(buf), "Key#%d", sc);
            return buf;
        }
    }
}

const char* pad_btn_name(int b, gxgl::PadType pt) {
    const bool ps = (pt == gxgl::PadType::PlayStation);
    switch (b) {
        case 0: return ps ? "Cross" : "A";
        case 1: return ps ? "Circle" : "B";
        case 2: return ps ? "Square" : "X";
        case 3: return ps ? "Triangle" : "Y";
        case 4: return ps ? "Share" : "Back";
        case 5: return "Guide";
        case 6: return ps ? "Options" : "Start";
        case 7: return "L3";
        case 8: return "R3";
        case 9: return ps ? "L1" : "LB";
        case 10: return ps ? "R1" : "RB";
        case 11: return "Up";
        case 12: return "Down";
        case 13: return "Left";
        case 14: return "Right";
        case -1: return ps ? "L2" : "LT";
        case -2: return ps ? "R2" : "RT";
        default: return "?";
    }
}

}  // namespace swa::input
