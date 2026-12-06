#include "freecam.hpp"

#include "gx_gl.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>

namespace swa::freecam {

namespace {

std::atomic<bool> g_active{false};
std::atomic<bool> g_frozen{false};
std::atomic<bool> g_need_init{false};

float g_px = 0.0f, g_py = 0.0f, g_pz = 0.0f;
float g_yaw = 0.0f, g_pitch = 0.0f;

}  // namespace

void toggle() {
    const bool on = !g_active.load();
    g_active = on;
    if (on) {
        g_need_init = true;
        std::cout << "[PhotoMode] FreeCam enabled (F2: exit, F3: pause, F12: screenshot)\n";
    } else {
        g_frozen = false;
        std::cout << "[PhotoMode] FreeCam disabled\n";
    }
}

void toggle_freeze() {
    if (!g_active.load()) return;
    const bool f = !g_frozen.load();
    g_frozen = f;
    std::cout << "[PhotoMode] Freeze " << (f ? "ON" : "OFF") << "\n";
}

bool active() { return g_active.load(); }
bool frozen() { return g_frozen.load(); }

void on_set_camera(PPCContext& ctx, WiiMemory& mem) {
    if (!g_active.load()) return;
    const uint32_t mtx = ctx.r[4];
    if (mtx < 0x80000000u || mtx >= 0x93FFF000u) return;

    if (g_need_init.exchange(false)) {
        // Read 3x4 view matrix V = [R | t], P = -R^T * t
        float m[3][4];
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c) m[r][c] = mem.read_f32(mtx + uint32_t((r * 4 + c) * 4));
        g_px = -(m[0][0] * m[0][3] + m[1][0] * m[1][3] + m[2][0] * m[2][3]);
        g_py = -(m[0][1] * m[0][3] + m[1][1] * m[1][3] + m[2][1] * m[2][3]);
        g_pz = -(m[0][2] * m[0][3] + m[1][2] * m[1][3] + m[2][2] * m[2][3]);
        const float fx = -m[2][0], fy = -m[2][1], fz = -m[2][2];
        g_yaw = std::atan2(fx, -fz);
        g_pitch = std::asin(std::clamp(fy, -0.99f, 0.99f));
    }

    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::clamp(std::chrono::duration<float>(now - last).count(), 0.0f, 0.05f);
    last = now;

    // Look via Right Stick or Arrow keys
    float rx = gxgl::pad_axis(2), ry = gxgl::pad_axis(3);
    if (std::fabs(rx) < 0.15f) rx = 0.0f;
    if (std::fabs(ry) < 0.15f) ry = 0.0f;
    if (gxgl::key_held(80)) rx -= 1.0f;  // Left
    if (gxgl::key_held(79)) rx += 1.0f;  // Right
    if (gxgl::key_held(82)) ry -= 1.0f;  // Up
    if (gxgl::key_held(81)) ry += 1.0f;  // Down
    g_yaw += rx * 2.2f * dt;
    g_pitch = std::clamp(g_pitch - ry * 1.8f * dt, -1.52f, 1.52f);

    const float cy = std::cos(g_yaw), sy = std::sin(g_yaw);
    const float cp = std::cos(g_pitch), sp = std::sin(g_pitch);
    const float fwd[3] = {sy * cp, sp, -cy * cp};
    const float right[3] = {cy, 0.0f, sy};
    const float up[3] = {right[1] * fwd[2] - right[2] * fwd[1],
                         right[2] * fwd[0] - right[0] * fwd[2],
                         right[0] * fwd[1] - right[1] * fwd[0]};

    // Move via WASD / Left Stick / Q & E
    float mx = gxgl::pad_axis(0), mz = -gxgl::pad_axis(1), my = 0.0f;
    if (std::fabs(mx) < 0.15f) mx = 0.0f;
    if (std::fabs(mz) < 0.15f) mz = 0.0f;
    if (gxgl::key_held(26)) mz += 1.0f;  // W
    if (gxgl::key_held(22)) mz -= 1.0f;  // S
    if (gxgl::key_held(4)) mx -= 1.0f;   // A
    if (gxgl::key_held(7)) mx += 1.0f;   // D
    if (gxgl::key_held(8)) my += 1.0f;   // E
    if (gxgl::key_held(20)) my -= 1.0f;  // Q

    const float speed = (gxgl::key_held(225) || gxgl::pad_button(0)) ? 60.0f : 20.0f;
    g_px += (fwd[0] * mz + right[0] * mx + up[0] * my) * speed * dt;
    g_py += (fwd[1] * mz + right[1] * mx + up[1] * my) * speed * dt;
    g_pz += (fwd[2] * mz + right[2] * mx + up[2] * my) * speed * dt;

    // Build 3x4 view matrix: row 0 = right, row 1 = up, row 2 = -fwd, col 3 = -R*P
    const float rows[3][3] = {
        {right[0], right[1], right[2]},
        {up[0], up[1], up[2]},
        {-fwd[0], -fwd[1], -fwd[2]},
    };
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) mem.write_f32(mtx + uint32_t((r * 4 + c) * 4), rows[r][c]);
        const float t = -(rows[r][0] * g_px + rows[r][1] * g_py + rows[r][2] * g_pz);
        mem.write_f32(mtx + uint32_t((r * 4 + 3) * 4), t);
    }
}

}  // namespace swa::freecam
