#include "sdk_hle.hpp"
#include "gx.hpp"

#include "ax_hle.hpp"
#include "freecam.hpp"
#include "gx_gl.hpp"
#include "os_sched.hpp"
#include "rso_runtime.hpp"
#include "ui_graphics_menu.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#ifndef _WIN32
#include <sys/mman.h>
#endif
#include <thread>
#include <unordered_map>
#include <mutex>
#include <unordered_set>
#include <utility>

namespace swa {

namespace {
const DvdFst* g_dvd_fst = nullptr;

bool trace_enabled() {
    static const bool enabled = []() {
        const char* env = std::getenv("SWA_TRACE");
        return env && env[0] == '1';
    }();
    return enabled;
}

uint32_t env_u32(const char* name, uint32_t fallback) {
    const char* env = std::getenv(name);
    return env ? static_cast<uint32_t>(std::strtoul(env, nullptr, 0)) : fallback;
}

std::unordered_map<uint32_t, RecompFunc>& dispatch_table() {
    static std::unordered_map<uint32_t, RecompFunc> tbl;
    return tbl;
}

// Reports libm results that are NaN although the inputs were finite (domain errors)
[[gnu::noinline]] void report_math_nan(const char* name, double in1, double in2) {
    static int reported = 0;
    if (reported++ < 40) {
        const PPCContext* c = g_current_ctx;
        std::printf("  [NaN] %s(%.9g, %.9g) -> NaN (lr=0x%08X)\n", name, in1, in2, c ? c->lr : 0u);
    }
}

inline void check_math(const char* name, double in1, double in2, double out) {
    if (__builtin_expect(out == out || in1 != in1 || in2 != in2, 1)) return;
    report_math_nan(name, in1, in2);
}

[[gnu::hot]] void hle_cosf(PPCContext& ctx, WiiMemory&) {
    ctx.f[1] = static_cast<double>(std::cos(static_cast<float>(ctx.f[1])));
}

[[gnu::hot]] void hle_sinf(PPCContext& ctx, WiiMemory&) {
    ctx.f[1] = static_cast<double>(std::sin(static_cast<float>(ctx.f[1])));
}

[[gnu::hot]] void hle_tanf(PPCContext& ctx, WiiMemory&) {
    ctx.f[1] = static_cast<double>(std::tan(static_cast<float>(ctx.f[1])));
}

[[gnu::hot]] void hle_acosf(PPCContext& ctx, WiiMemory&) {
    const double in1 = ctx.f[1], in2 = ctx.f[2];
    ctx.f[1] = static_cast<double>(std::acos(static_cast<float>(ctx.f[1])));
    check_math("acosf", in1, in2, ctx.f[1]);
}

[[gnu::hot]] void hle_atan2f(PPCContext& ctx, WiiMemory&) {
    const double in1 = ctx.f[1], in2 = ctx.f[2];
    ctx.f[1] = static_cast<double>(std::atan2(static_cast<float>(ctx.f[1]),
                                              static_cast<float>(ctx.f[2])));
    check_math("atan2f", in1, in2, ctx.f[1]);
}

[[gnu::hot]] void hle_fabsf(PPCContext& ctx, WiiMemory&) {
    ctx.f[1] = static_cast<double>(std::fabs(static_cast<float>(ctx.f[1])));
}

[[gnu::hot]] void hle_sqrtf(PPCContext& ctx, WiiMemory&) {
    const double in1 = ctx.f[1], in2 = ctx.f[2];
    ctx.f[1] = static_cast<double>(std::sqrt(static_cast<float>(ctx.f[1])));
    check_math("sqrtf", in1, in2, ctx.f[1]);
}

[[gnu::hot]] void hle_hypotf(PPCContext& ctx, WiiMemory&) {
    ctx.f[1] = static_cast<double>(std::hypot(static_cast<float>(ctx.f[1]),
                                              static_cast<float>(ctx.f[2])));
}

[[gnu::hot]] void hle_powf(PPCContext& ctx, WiiMemory&) {
    const double in1 = ctx.f[1], in2 = ctx.f[2];
    ctx.f[1] = static_cast<double>(std::pow(static_cast<float>(ctx.f[1]),
                                            static_cast<float>(ctx.f[2])));
    check_math("powf", in1, in2, ctx.f[1]);
}

void hle_rand(PPCContext& ctx, WiiMemory&) {
    ctx.r[3] = static_cast<uint32_t>(std::rand() & 0x7FFF);
}

RecompFunc g_lifted_os_init = nullptr;

// OSInit runs as lifted code; the scheduler then adopts the DefaultThread it set up
void hle_os_init(PPCContext& ctx, WiiMemory& mem) {
    g_lifted_os_init(ctx, mem);
    swa::sched_adopt_current_thread(mem);
    std::cout << "  [HLE] OSInit() done: ArenaLo=0x" << std::hex << mem.read32(0x80000030u)
              << " ArenaHi=0x" << mem.read32(0x80000034u) << std::dec << "\n";
}

// --- Non-finite physics guards: the game must never freeze on an inf/NaN (disable with SWA_NO_NAN_GUARD) ---
RecompFunc g_lifted_castray = nullptr;              // 0x805CCF7C hkp3AxisSweep::castRay(this=r3, input=r4, ...)
RecompFunc g_lifted_set_velocity = nullptr;         // 0x800B00A0 player velocity setter (player=r3, const CVector*=r4)
RecompFunc g_lifted_proxy_set_velocity = nullptr;   // 0x8015569C CCharacterProxy::SetVelocity(this=r3, const CVector&=r4)
RecompFunc g_lifted_airdrag_up = nullptr;           // 0x800AFAC8 AirDrag coef param(2)/param(0x63)^2*[952]
RecompFunc g_lifted_airdrag_down = nullptr;         // 0x800AFA60 AirDrag coef param(2)/param(0x62)^2*[952]

bool guest_vec3_finite(WiiMemory& mem, uint32_t a) {
    const uint8_t* p = mem.translate(a, 12);
    if (!p) return false;
    for (uint32_t k = 0; k < 12; k += 4) {
        if ((p[k] & 0x7Fu) == 0x7Fu && (p[k + 1] & 0x80u) != 0u) return false;
    }
    return true;
}

// A NaN ray makes the 3-axis DDA loop (exit test fcmpo f2,f28 @0x805CDA84 / bgt @0x805CDA90) never exit:
// drop such casts (= no broadphase hit) instead of hanging. A real Wii would hang too, the guard only hides it.
void hle_castray_guard(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t in = ctx.r[4];
    bool ok = guest_vec3_finite(mem, in);
    const int32_t n = int32_t(mem.read32(in + 16));
    const uint32_t to = mem.read32(in + 20), stride = mem.read32(in + 24);
    ok = ok && n >= 0 && n <= 4096;
    for (int32_t i = 0; ok && i < n; ++i) ok = guest_vec3_finite(mem, to + uint32_t(i) * stride);
    if (ok) {
        g_lifted_castray(ctx, mem);
        return;
    }
    static int warned = 0;
    if (warned++ < 8) std::printf("  [GUARD] castRay 0x805CCF7C with non-finite ray skipped (lr=0x%08X)\n", ctx.lr);
}

// Calls `orig` with r4 replaced by a zero vector in a temporary guest stack frame (r4 may point to a global)
void call_with_zero_vec(PPCContext& ctx, WiiMemory& mem, RecompFunc orig) {
    const uint32_t sp = ctx.r[1], frame = sp - 32u;
    mem.write32(frame, sp);
    for (uint32_t k = 0; k < 16; k += 4) mem.write_f32(frame + 16u + k, 0.0f);
    ctx.r[1] = frame;
    ctx.r[4] = frame + 16u;
    orig(ctx, mem);
    ctx.r[1] = sp;
}

template <RecompFunc* Orig, uint32_t Addr>
void hle_vec_arg_guard(PPCContext& ctx, WiiMemory& mem) {
    if (guest_vec3_finite(mem, ctx.r[4])) {
        (*Orig)(ctx, mem);
        return;
    }
    static int warned = 0;
    if (warned++ < 8)
        std::printf("  [GUARD] 0x%08X non-finite vector (%g %g %g) -> zero (lr=0x%08X)\n", Addr, mem.read_f32(ctx.r[4]),
                    mem.read_f32(ctx.r[4] + 4), mem.read_f32(ctx.r[4] + 8), ctx.lr);
    call_with_zero_vec(ctx, mem, *Orig);
}

// AirDrag vertical coefficients divide by a parameter with no zero check (the sibling 0x800AFA18 has one)
template <RecompFunc* Orig, uint32_t Addr>
void hle_airdrag_guard(PPCContext& ctx, WiiMemory& mem) {
    (*Orig)(ctx, mem);
    if (std::isfinite(ctx.f[1])) return;
    static int warned = 0;
    if (warned++ < 8) std::printf("  [GUARD] AirDrag 0x%08X coef %g -> 0\n", Addr, ctx.f[1]);
    ctx.f[1] = 0.0;
    ctx.ps1[1] = 0.0f;
}

// 0x80020868 Daytime Sonic eKEYATTACH constructor:
// Classic Controller table at 0x80705BA0 + 616 maps PC/controller bindings cleanly with no Boost/Drift overlap.
RecompFunc g_lifted_day_sonic_key_attach = nullptr;
RecompFunc g_lifted_system_key_attach = nullptr;
RecompFunc g_lifted_werehog_key_attach = nullptr;
RecompFunc g_lifted_werehog_qte = nullptr;

void hle_day_sonic_key_attach(PPCContext& ctx, WiiMemory& mem) {
    constexpr uint32_t kTable = 0x80705BA0u + 616u;  // Classic Controller table for Daytime Sonic
    constexpr uint32_t kA = 0x0010u, kB = 0x0020u, kX = 0x0040u, kY = 0x0080u;
    constexpr uint32_t kZL = 0x0400u, kZR = 0x0800u;
    const auto set1 = [&](uint32_t idx, uint32_t b1) {
        const uint32_t e = kTable + idx * 28u;
        mem.write32(e + 8u, 0x01000000u);
        mem.write32(e + 12u, b1);
        mem.write32(e + 16u, 0u);
    };
    set1(0, kZL);        // Drift (0x4000, sub_80110F6C): LT ONLY (separate from B Slide)
    set1(1, kA);         // Jump (0x0001): A (Space)
    set1(2, kX);         // Boost ground (0x0008, sub_80112D8C): RT ONLY (separate from X Homing Attack)
    set1(3, kZR);        // Homing Attack (0x0010, sub_80112DF4): X ONLY (separate from RT Boost)
    set1(4, kZR);        // Homing Attack air (0x8000, sub_80112DF4): X ONLY
    set1(5, kY);         // Light Speed Dash (0x0400, sub_8011CD14): Y (E)
    set1(6, kB);         // Slide / Squat (0x1000, sub_8011113C): B ONLY (separate from LT Drift)
    set1(7, kB);         // Stomp (0x0200, sub_8011B114): B (C)
    // [8]=LB Quick Step Left, [9]=RB Quick Step Right
    set1(14, kX);        // Air Boost / Special Boost (0x0800, sub_802DF1D0): RT ONLY
    set1(16, kB);        // Secondary slide/stomp (0x800000): B
    // [17..20] QTE face buttons kept intact
    set1(21, kY);        // Context Action (0x1000000): Y (E)
    g_lifted_day_sonic_key_attach(ctx, mem);
}

// 0x80020690 CPadInfoSystem eKEYATTACH constructor (table 0x80705350 + 592):
// ensure no system/menu action requires Wii Remote motion/shake.
void hle_system_key_attach(PPCContext& ctx, WiiMemory& mem) {
    constexpr uint32_t kTable = 0x80705350u + 592u;
    constexpr uint32_t kA = 0x0010u, kB = 0x0020u;
    const auto set1 = [&](uint32_t idx, uint32_t b1) {
        const uint32_t e = kTable + idx * 28u;
        mem.write32(e + 8u, 0x01000000u);
        mem.write32(e + 12u, b1);
        mem.write32(e + 16u, 0u);
    };
    set1(17, kB);  // replace motion shake bit 0x00100000 with B
    set1(18, kA);  // replace empty/mode-5 entry with A
    g_lifted_system_key_attach(ctx, mem);
}

// 0x803BA038 CPadInfoWerehog (CEvilSonic) eKEYATTACH constructor (Classic table 0x8072A0F0 + 308):
// [0]=Y Heavy Attack, [1]=X Light Attack, [2]=A Jump, [3]=B Grab/Finish,
// [4]=RB Unleashed Mode (fixes broken b1=0/b2=0x0c00 and avoids RT Sprint conflict),
// [5]=B Contextual Grab/Pole/Carry, [6]=LB Guard/Shield. Zero motion/shake required.
void hle_werehog_key_attach(PPCContext& ctx, WiiMemory& mem) {
    constexpr uint32_t kTable = 0x8072A0F0u + 308u;
    constexpr uint32_t kA = 0x0010u, kB = 0x0020u, kX = 0x0040u, kY = 0x0080u;
    constexpr uint32_t kL = 0x0100u, kR = 0x0200u;
    const auto set1 = [&](uint32_t idx, uint32_t b1) {
        const uint32_t e = kTable + idx * 28u;
        mem.write32(e + 8u, 0x01000000u);
        mem.write32(e + 12u, b1);
        mem.write32(e + 16u, 0u);
    };
    set1(0, kY);  // Heavy Attack: Y / K
    set1(1, kX);  // Light Attack: X / J
    set1(2, kA);  // Jump / Double Jump: A / Space
    set1(3, kB);  // Grab / Finish / Interact: B / E
    set1(4, kR);  // Unleashed Mode: RB / Q
    set1(5, kB);  // Grab Pole / Ledge / Carry: B / E
    set1(6, kL);  // Guard / Shield: LB / LShift
    g_lifted_werehog_key_attach(ctx, mem);
}

// 0x801A0D0C Werehog QTE / Finish prompt check:
// Classic Controller maps prompts 1..4 to A/B/X/Y; if any motion prompt (7..9) is ever queried,
// allow any face button (A/B/X/Y) to pass cleanly with zero shake.
// Note: sub_801A0D0C writes 2u (FAIL) to qte_state+20 whenever a face button (pad+8 & 0x00F0) is
// pressed on a motion prompt (7..9) because r30 is 0x20/0x40/0x80 while Classic mode only sets
// r31 bits 0x02..0x10; so we must accept face-button presses even when g_lifted_werehog_qte set 2u.
void hle_werehog_qte_check(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t player = ctx.r[3];
    const uint32_t qte_state = ctx.r[4];
    g_lifted_werehog_qte(ctx, mem);
    if (!qte_state) return;
    const uint32_t prompt = mem.read32(qte_state + 16u);
    if (prompt >= 7u && prompt <= 9u && mem.read32(qte_state + 20u) != 1u) {
        const PPCContext saved = ctx;
        swa_call(ctx, mem, 0x80008860u);  // CPadManager::GetInstance
        ctx.r[4] = 0u;
        swa_call(ctx, mem, 0x8001EE9Cu);  // GetPadInfo(0)
        const uint32_t pad = ctx.r[3];
        ctx = saved;
        const uint32_t trig = pad ? mem.read32(pad + 8u) : 0u;
        const bool wiimote_mode = player && mem.read8(player + 1062u) == 1u;
        if ((trig & 0x00F0u) != 0u && (!wiimote_mode || (trig & 0x1800u) == 0u)) {
            mem.write32(qte_state + 20u, 1u);
        }
    }
}

// 0x801BC78C Werehog input / double-tap detector(blk, ...):
// Drives native DashRun (state 2, mode 1) directly from RT/LShift without hijacking the left stick.
RecompFunc g_lifted_werehog_input = nullptr;

void hle_werehog_input(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t blk = ctx.r[3];
    g_lifted_werehog_input(ctx, mem);
    gxgl::set_werehog(true, "EvilSonic");
    // Guard against out-of-bounds reads past the 8-entry blk+144 angle history in L_801BE148
    // when r30 > 8 (e.g. high frame-scale): blk+176[8..31] must stay >= 0x10000 to be skipped.
    for (uint32_t i = 8u; i < 32u; ++i) {
        mem.write32(blk + 176u + i * 4u, 0x00020000u);
    }
    static bool rt_dashing = false;
    const bool dash_held = gxgl::werehog_dash_held();
    const uint32_t state = mem.read32(blk + 4u);
    uint32_t tilted = mem.read32(blk + 44u);
    const uint8_t mode = mem.read8(blk + 79u);
    // Lower the stick threshold while holding RT (0.30 vs native DoubleClickLen 0.60);
    // sub_801BC78C zeroes blk+92 when input is locked.
    if (dash_held && tilted == 0u && mem.read_f32(blk + 92u) > 0.09f) {
        mem.write32(blk + 44u, 1u);
        tilted = 1u;
    }
    if (dash_held && tilted != 0u) {
        if (state != 2u || mode != 1u) {
            mem.write32(blk + 48u, 1u);  // native double_tap flag -> sub_801CA360 enters DashRun
        }
        rt_dashing = true;
    } else if (rt_dashing) {
        // Releasing RT while still running drops smoothly from all-fours DashRun back to upright run
        if (!dash_held && state == 2u && mode == 1u && mem.read32(blk + 8u) != 10u) {
            mem.write8(blk + 79u, 0u);
        }
        rt_dashing = false;
    }
}

// --- SWA_ANIM_PROBE=1: once per second, ranges of the scale / quaternion values the nn animation code
// builds bone matrices from (diagnosis of broken Werehog animations) ---
// SWA_DASH_PROBE: Werehog dash state block at player+2800 (see etat.md): +4 state (2 = dash),
// +8 substate (10 = brake), +0x14 neutral frames, +0x2C tilted, +0x30 double tap, +0x4F mode
RecompFunc g_lifted_player_input = nullptr;  // 0x80199390 player input update(player)
float g_fed_lx = 0.0f, g_fed_ly = 0.0f;      // left stick last given to the game

void hle_probe_player_input(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t blk = ctx.r[3] + 2800u;
    g_lifted_player_input(ctx, mem);
    static uint32_t last_state = ~0u, last_sub = ~0u, last_mode = ~0u;
    const uint32_t state = mem.read32(blk + 4u), sub = mem.read32(blk + 8u), mode = mem.read8(blk + 0x4Fu);
    if (state == last_state && sub == last_sub && mode == last_mode) return;
    last_state = state;
    last_sub = sub;
    last_mode = mode;
    std::printf("[Dash] state %u sub %u mode %u neutral %u tilted %u tap %u | stick (%.2f, %.2f) len %.2f\n", state, sub, mode,
                mem.read32(blk + 0x14u), mem.read8(blk + 0x2Cu), mem.read8(blk + 0x30u), g_fed_lx, g_fed_ly,
                std::sqrt(g_fed_lx * g_fed_lx + g_fed_ly * g_fed_ly));
    std::fflush(stdout);
}

// 0x801BDAC8 dash update(state, player): for DashRun (state+0x4F = 1) it brakes (state+8 = 10) when
// player+1040 != 0 and *(player+10000+84) < 0, or when player+5508 < 0, player+5504 < 0.1 and state+324 < 0
RecompFunc g_lifted_dash_update = nullptr;
bool g_dash_probe = false;

void hle_werehog_dash_update(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t st = ctx.r[3], pl = ctx.r[4];
    const uint32_t before = mem.read32(st + 8u);
    const bool dash_held = gxgl::werehog_dash_held();
    const uint8_t mode = mem.read8(st + 79u);
    const uint32_t tilted = mem.read32(st + 44u);

    bool suppress_reversal = false;
    uint32_t saved_frames = 0;
    if (dash_held && mode == 1u && tilted != 0u) {
        if (before == 10u) {
            mem.write32(st + 8u, 0u);
            mem.write32(st + 20u, 0u);
        }
        saved_frames = mem.read32(st + 12u);
        mem.write32(st + 12u, 0u);  // suppress L_801BE0EC reversal check while holding RT + stick
        suppress_reversal = true;
    }

    // Per-frame trail before the call: neutral counter st+20 (brake when > 5), tilted flag st+44
    struct Frame { uint32_t sub, counter, tilted, frames; float lx, ly; };
    static Frame trail[12];
    static uint32_t trail_n = 0;
    if (g_dash_probe) {
        trail[trail_n++ % 12] = {before, mem.read32(st + 20u), mem.read32(st + 44u),
                                 suppress_reversal ? saved_frames : mem.read32(st + 12u), g_fed_lx, g_fed_ly};
    }

    g_lifted_dash_update(ctx, mem);

    if (suppress_reversal && mem.read32(st + 4u) == 2u) {
        mem.write32(st + 12u, saved_frames);
    }

    if (!g_dash_probe || before == 10u || mem.read32(st + 8u) != 10u) return;
    for (uint32_t k = trail_n > 12u ? trail_n - 12u : 0u; k < trail_n; ++k) {
        const Frame& f = trail[k % 12];
        std::printf("[Dash]   before: sub %u counter %u tilted %u frames %u stick (%.2f, %.2f)\n", f.sub, f.counter, f.tilted,
                    f.frames, f.lx, f.ly);
    }
    std::printf("[Dash]   after:  counter %u tilted %u\n", mem.read32(st + 20u), mem.read32(st + 44u));
    const uint8_t flag = mem.read8(pl + 1040u);
    std::printf("[Dash] BRAKE mode %u | p+1040 %u p+10084 %d | p+5508 %d p+5504 %.3f st+324 %.3f | stick (%.2f, %.2f)\n",
                mem.read8(st + 0x4Fu), flag, flag ? int32_t(mem.read32(pl + 10084u)) : 0, int32_t(mem.read32(pl + 5508u)),
                mem.read_f32(pl + 5504u), mem.read_f32(st + 324u), g_fed_lx, g_fed_ly);
    // Reversal test (0x801BE0EC): frames st+12 >= 8, current angle st+140 vs history st+144[i] where
    // st+176[i] >= 0x10000, brake if the difference is within 180 deg +- DashToBrakeAngle
    std::printf("[Dash]   frames %d angle %04X history", int32_t(mem.read32(st + 12u)), mem.read32(st + 140u) & 0xFFFFu);
    for (uint32_t i = 0; i < 8u; ++i)
        std::printf(" %04X/%X", mem.read32(st + 144u + i * 4u) & 0xFFFFu, mem.read32(st + 176u + i * 4u));
    std::printf("\n");
    std::fflush(stdout);
}

RecompFunc g_lifted_nn_scale = nullptr;       // 0x804ABC94 nnScaleMatrix(dst, src, sx, sy, sz)
RecompFunc g_lifted_nn_make_scale = nullptr;  // 0x804AB8EC nnMakeScaleMatrix(dst, sx, sy, sz)
RecompFunc g_lifted_nn_quat_mtx = nullptr;    // 0x804ABB6C nnMakeQuaternionMatrix(dst, quat)

struct ProbeStat {
    const char* name;
    uint64_t n = 0, bad = 0;
    double lo = 1e30, hi = -1e30;
    void add(double v) {
        ++n;
        if (!std::isfinite(v)) { ++bad; return; }
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
};
ProbeStat g_probe_scale{"nnScaleMatrix s"}, g_probe_make_scale{"nnMakeScaleMatrix s"}, g_probe_quat{"quat |q|"};

void probe_report() {
    using clk = std::chrono::steady_clock;
    static clk::time_point last = clk::now();
    if (clk::now() - last < std::chrono::seconds(1)) return;
    last = clk::now();
    std::printf("[probe] frame %llu", gx::frame_count());
    for (ProbeStat* p : {&g_probe_scale, &g_probe_make_scale, &g_probe_quat}) {
        if (p->n) std::printf(" | %s n=%llu [%.4g .. %.4g] nonfinite=%llu", p->name, (unsigned long long)p->n, p->lo, p->hi,
                              (unsigned long long)p->bad);
        *p = ProbeStat{p->name};
    }
    std::printf("\n");
}

void hle_probe_nn_scale(PPCContext& ctx, WiiMemory& mem) {
    for (int k = 1; k <= 3; ++k) g_probe_scale.add(ctx.f[k]);
    probe_report();
    g_lifted_nn_scale(ctx, mem);
}

void hle_probe_nn_make_scale(PPCContext& ctx, WiiMemory& mem) {
    for (int k = 1; k <= 3; ++k) g_probe_make_scale.add(ctx.f[k]);
    probe_report();
    g_lifted_nn_make_scale(ctx, mem);
}

void hle_probe_nn_quat_mtx(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t q = ctx.r[4];
    if (mem.translate(q, 16)) {
        double n2 = 0;
        for (uint32_t k = 0; k < 16; k += 4) n2 += double(mem.read_f32(q + k)) * mem.read_f32(q + k);
        g_probe_quat.add(std::sqrt(n2));
    }
    probe_report();
    g_lifted_nn_quat_mtx(ctx, mem);
}

// --- 60 FPS: the game asks for 30 FPS in gameplay (refresh / 2) and PAL refresh is 50 Hz ---
RecompFunc g_lifted_set_frame_rate = nullptr;  // 0x80013A8C (this=r3, fps=r4: 30 -> refresh/2, 60 -> refresh)

bool fps30_mode() {
    static const bool on = std::getenv("SWA_FPS30") != nullptr;
    return on;
}

void hle_set_frame_rate(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t req = ctx.r[4];
    const uint32_t caller = ctx.lr;
    if (req == 30u) {
        ctx.r[4] = 60u;
    }
    static uint32_t last_caller = 0;
    static uint32_t last_actual = 0;
    if (caller != last_caller || ctx.r[4] != last_actual) {
        last_caller = caller;
        last_actual = ctx.r[4];
        std::cout << "[FPS] SetFrameRate(" << req << " -> " << ctx.r[4]
                  << ") lr=0x" << std::hex << caller << std::dec << "\n";
    }
    g_lifted_set_frame_rate(ctx, mem);
}

// CameraMotion::SetSpeed (0x801F22C8): sub_802D4F3C passes cmd->Speed * frame_scale, and
// sub_801F1A28 multiplies by clamp(frame_scale * 0.5, 0, 1) again, halving camera speed at 60 FPS.
RecompFunc g_lifted_cam_motion_speed = nullptr;

void hle_cam_motion_speed(PPCContext& ctx, WiiMemory& mem) {
    const float fs = mem.read_f32(ctx.r[13] + uint32_t(-32496));
    if (fs > 0.0f && fs < 1.99f) {
        ctx.f[1] = float(ctx.f[1] * (2.0 / double(fs)));
        ctx.ps1[1] = float(ctx.f[1]);
    }
    g_lifted_cam_motion_speed(ctx, mem);
}

// CONF_GetEuRGB60: PAL60 enabled, so the game uses a 60 Hz refresh instead of 50 Hz
void hle_conf_get_eurgb60(PPCContext& ctx, WiiMemory&) { ctx.r[3] = 1u; }

// 0x8043C8D4 CONFGetAspectRatio(): 0 = 4:3, 1 = 16:9 (native Wii widescreen)
void hle_conf_get_aspect_ratio(PPCContext& ctx, WiiMemory&) {
    ctx.r[3] = (gfx::get().aspect_ratio != 0) ? 1u : 0u;
}

// 0x802217C4 SoundStreamManager::PlayStart_SonicBattleBGM() and 0x80221254 PlayBGM():
// Optional toggle in Gameplay settings to keep Night stage BGM during Werehog fights.
RecompFunc g_lifted_battle_bgm_start = nullptr;
RecompFunc g_lifted_evil_battle_bgm_start = nullptr;
RecompFunc g_lifted_play_bgm = nullptr;

void hle_werehog_battle_bgm_start(PPCContext& ctx, WiiMemory& mem) {
    if (gfx::get().werehog_battle_music == 0) return;
    g_lifted_battle_bgm_start(ctx, mem);
}

void hle_werehog_evil_battle_bgm_start(PPCContext& ctx, WiiMemory& mem) {
    if (gfx::get().werehog_battle_music == 0) {
        static bool logged = false;
        if (!logged) {
            std::cout << "[Gameplay] Werehog night battle music blocked (PlayStart_EvilBattleBGM)\n";
            logged = true;
        }
        return;
    }
    g_lifted_evil_battle_bgm_start(ctx, mem);
}

void hle_sound_play_bgm(PPCContext& ctx, WiiMemory& mem) {
    if (gfx::get().werehog_battle_music == 0 && ctx.r[4] >= 0x80000000u && ctx.r[4] < 0x93FFF000u) {
        const uint32_t bgm_id = mem.read32(ctx.r[4]);
        if ((bgm_id >= 0x0Du && bgm_id <= 0x11u) || bgm_id == 0x21u) {
            static bool logged = false;
            if (!logged) {
                std::cout << "[Gameplay] Werehog battle music blocked (BGM 0x" << std::hex << bgm_id << std::dec << ")\n";
                logged = true;
            }
            return;
        }
    }
    g_lifted_play_bgm(ctx, mem);
}

// 0x803374B0 CheckSkipMovie():
// Allows skipping pre-rendered cutscenes anytime (mode 1) or automatically (mode 2).
RecompFunc g_lifted_check_skip_movie = nullptr;

void hle_check_skip_movie(PPCContext& ctx, WiiMemory& mem) {
    const int mode = gfx::get().skip_cutscenes;
    if (mode == 0) {
        g_lifted_check_skip_movie(ctx, mem);
        return;
    }
    const uint32_t self = ctx.r[3];
    PPCContext qctx = ctx;
    qctx.r[3] = self;
    swa_call(qctx, mem, 0x80337624u);
    if (qctx.r[3] != 0u || mem.read8(self + 92u) == 0u) {
        ctx.r[3] = 0u;
        return;
    }
    if (mode == 2) {  // Auto Skip
        ctx.r[3] = 1u;
        return;
    }
    // Always Allow: Start/+ on controller, or Enter / Escape / Space on keyboard
    swa_call(qctx, mem, 0x80008860u);
    swa_call(qctx, mem, 0x8001F054u);
    const bool pad_skip = (qctx.r[3] != 0u) && ((mem.read32(qctx.r[3] + 8u) & 4u) != 0u);
    const bool key_skip = !gxgl::input_captured() &&
                          (gxgl::key_held(40) || gxgl::key_held(41) || gxgl::key_held(44));
    ctx.r[3] = (pad_skip || key_skip) ? 1u : 0u;
}

void hle_vi_get_tv_format(PPCContext& ctx, WiiMemory&) {
    ctx.r[3] = 1u;  // VI_PAL (matching RSVP8P PAL disc)
    if (trace_enabled()) {
        std::cout << "  [HLE] VIGetTvFormat() -> 1 (VI_PAL)\n";
    }
}

void hle_vi_configure(PPCContext& ctx, WiiMemory&) {
    if (trace_enabled()) std::cout << "  [HLE] VIConfigure(rmode=0x" << std::hex << ctx.r[3] << std::dec << ")\n";
}

void hle_vi_set_next_fb(PPCContext& ctx, WiiMemory&) {
    if (trace_enabled()) std::cout << "  [HLE] VISetNextFrameBuffer(0x" << std::hex << ctx.r[3] << std::dec << ")\n";
}

void hle_vi_set_black(PPCContext&, WiiMemory&) {}
void hle_vi_flush(PPCContext&, WiiMemory&) {}

void hle_dvd_get_drive_status(PPCContext& ctx, WiiMemory&) {
    ctx.r[3] = 0u;  // DVD_STATE_END (ready)
}

// Host memory is coherent: cache flush/invalidate loops are no-ops; DCZeroRange zeros 32-byte lines in bulk
[[gnu::hot]] void hle_cache_nop(PPCContext&, WiiMemory&) {}

[[gnu::hot]] void hle_dc_zero_range(PPCContext& ctx, WiiMemory& mem) {
    if (ctx.r[4] == 0u) return;
    const uint32_t start = ctx.r[3] & ~31u;
    const uint32_t lines = (ctx.r[4] + (ctx.r[3] & 31u) + 31u) >> 5;
    mem.zero_bytes(start, lines * 32u);
}

void hle_construct_array(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t ptr = ctx.r[3];
    const uint32_t ctor = ctx.r[4];
    const uint32_t elem_size = ctx.r[6];
    const uint32_t count = ctx.r[7];
    for (uint32_t i = 0; i < count; ++i) {
        if (ctor) {
            ctx.r[3] = ptr + i * elem_size;
            ctx.r[4] = 1u;
            swa_call(ctx, mem, ctor);
        }
    }
    ctx.r[3] = ptr;
}

static void ensure_wpad_cbs(WiiMemory& mem) {
    if (mem.read32(0x8080F050u) != 0u) return;
    for (uint32_t ch = 0; ch < 4u; ++ch) {
        const uint32_t cb = swa::swa_arena_alloc(mem, 4096u, 32u);
        mem.zero_bytes(cb, 4096u);
        mem.write32(cb + 2236u, ch == 0u ? 0u : 0xFFFFFFFFu);  // status
        mem.write8(cb + 2241u, ch == 0u ? (gxgl::classic_mode() ? 2u : 1u) : 253u);  // devType (CLASSIC / FREESTYLE vs NOT_FOUND)
        mem.write32(cb + 2268u, ch == 0u ? 1u : 0u);           // handshakeFinished
        mem.write32(0x8080F050u + ch * 4u, cb);
    }
}

void hle_wpad_init(PPCContext& ctx, WiiMemory& mem) {
    ensure_wpad_cbs(mem);
    ctx.r[3] = 0;
    if (trace_enabled()) std::cout << "  [HLE] WPADInit()\n";
}

// 0x803718D0 SystemData::GetController():
// Keep the game's HUD/QTE/athletic controller type in sync with Classic Controller mode
// so native Classic Controller prompts (cp_ev__ath_cla, Classic QTEs, etc.) are loaded
// instead of Wii Remote + Nunchuk prompts (cp_ev_ath_wii).
void hle_system_get_controller(PPCContext& ctx, WiiMemory& mem) {
    if (gxgl::classic_mode()) {
        if (ctx.r[3]) mem.write8(ctx.r[3] + 5u, 1u);
        ctx.r[3] = 1u;  // Classic Controller
        return;
    }
    ctx.r[3] = ctx.r[3] ? uint32_t(int32_t(int8_t(mem.read8(ctx.r[3] + 5u)))) : 0u;
}

// WPADControl* (0x8046F9DC, speaker/DPD command): no Bluetooth stack, report success via callback
void hle_wpad_control(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t chan = ctx.r[3];
    const uint32_t cb = ctx.r[5];
    const uint32_t result = chan == 0u ? 0u : 0xFFFFFFFFu;
    if (trace_enabled()) {
        std::cout << "  [HLE] WPADControl(chan=" << chan << ", cmd=" << ctx.r[4] << ")\n";
    }
    if (cb) {
        ctx.r[3] = chan;
        ctx.r[4] = result;
        swa_call(ctx, mem, cb);
    }
    ctx.r[3] = result;
}

// 0x803AF020 / 0x803AF208 / 0x803AEF50 Controller caution & disconnect popups: suppressed for native PC launch
void hle_nop_warn(PPCContext&, WiiMemory&) {}

// 0x8001F564 CPadManager::PadMotorStart / 0x8001F62C PadMotorStop -> SDL2 Rumble
RecompFunc g_lifted_pad_motor_start = nullptr;
RecompFunc g_lifted_pad_motor_stop = nullptr;
void hle_pad_motor_start(PPCContext& ctx, WiiMemory& mem) {
    gxgl::set_rumble(true);
    if (g_lifted_pad_motor_start) g_lifted_pad_motor_start(ctx, mem);
}
void hle_pad_motor_stop(PPCContext& ctx, WiiMemory& mem) {
    gxgl::set_rumble(false);
    if (g_lifted_pad_motor_stop) g_lifted_pad_motor_stop(ctx, mem);
}

// 0x800142A0 NNRender::SetCamera -> FreeCam / Photo Mode override
RecompFunc g_lifted_nn_set_camera = nullptr;
void hle_nn_set_camera(PPCContext& ctx, WiiMemory& mem) {
    freecam::on_set_camera(ctx, mem);
    if (g_lifted_nn_set_camera) g_lifted_nn_set_camera(ctx, mem);
}

// KPADRead(chan, KPADStatus* bufs, u32 length) (0x8048084C): the Bluetooth stack is not emulated,
// so the newest sample is synthesized from the keyboard (Wii Remote + Nunchuk on channel 0).
void hle_kpad_read(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t chan = ctx.r[3], buf = ctx.r[4], length = ctx.r[5];
    if (chan != 0u || buf == 0u || length == 0u) {
        ctx.r[3] = 0u;
        return;
    }
    static uint32_t prev = 0;
    static uint32_t frame = 0;
    ++frame;
    if (gfx::get().werehog_battle_music == 0) {
        const uint32_t ssm = mem.read32(0x8086F0C0u);  // SoundStreamManager::s_pInstance
        if (ssm >= 0x80000000u && ssm < 0x93FFF000u) {
            if (mem.read32(ssm + 400u) != 0u) {
                const PPCContext saved = ctx;
                ctx.r[3] = ssm;
                swa_call(ctx, mem, 0x802216A4u);  // PlayFinish_EvilBattleBGM
                ctx = saved;
                std::cout << "[Gameplay] Stopped active Werehog night battle music\n";
            }
            if (mem.read32(ssm + 412u) != 0u) {
                const PPCContext saved = ctx;
                ctx.r[3] = ssm;
                swa_call(ctx, mem, 0x80221880u);  // PlayFinish_SonicBattleBGM
                ctx = saved;
                std::cout << "[Gameplay] Stopped active Werehog battle music\n";
            }
        }
    }
    // SWA_INPUT_SCRIPT=start-end:hexbuttons,...: scripted presses (KPAD sample counter), for testing
    static const std::vector<std::array<uint32_t, 3>> script = [] {
        std::vector<std::array<uint32_t, 3>> v;
        if (const char* e = std::getenv("SWA_INPUT_SCRIPT")) {
            unsigned a = 0, b = 0, bits = 0;
            int n = 0;
            for (const char* p = e; *p && std::sscanf(p, "%u-%u:%x%n", &a, &b, &bits, &n) == 3; p += n) {
                v.push_back({a, b, bits});
                if (p[n] == ',') ++n;
            }
        }
        return v;
    }();
    uint32_t hold = gxgl::wpad_buttons();
    if (!script.empty()) {
        for (const auto& s : script)
            if (frame >= s[0] && frame <= s[1]) hold |= s[2];
    }
    // SWA_INPUT_FILE: "hexbuttons [stickx sticky]" read continuously (remote control for testing)
    static const char* input_file = std::getenv("SWA_INPUT_FILE");
    static uint32_t file_hold = 0;
    static float file_sx = 0, file_sy = 0, file_px = 0, file_py = 0;
    static bool file_ptr = false;
    if (input_file && (frame & 3u) == 0u) {
        if (FILE* f = std::fopen(input_file, "r")) {
            unsigned bits = 0;
            float fx = 0, fy = 0, fpx = 0, fpy = 0;
            const int n = std::fscanf(f, "%x %f %f %f %f", &bits, &fx, &fy, &fpx, &fpy);
            file_ptr = n >= 5;
            file_px = fpx;
            file_py = fpy;
            std::fclose(f);
            if (n >= 1) file_hold = bits & 0xFFFFu;
            if (n >= 1) gxgl::set_remote_turbo((bits & 0x10000u) != 0);  // 1xxxx = fast-forward
            file_sx = n >= 3 ? fx : 0.0f;
            file_sy = n >= 3 ? fy : 0.0f;
        }
    }
    hold |= file_hold;
    float sx = 0, sy = 0;
    gxgl::wpad_stick(sx, sy);
    if (input_file && (file_sx != 0 || file_sy != 0)) {
        sx = file_sx;
        sy = file_sy;
    }
    // Graphics Settings menu open (F1 / L3+R3): the game sees nothing pressed
    const bool menu = gxgl::input_captured();
    if (menu) {
        hold = 0;
        sx = sy = 0;
    }
    // A gamepad is offered as a Classic Controller: every action has a real button, no motion needed
    const bool classic = gxgl::classic_mode();
    const bool shake = !classic && !menu && gxgl::wpad_shake();
    const bool nshake = !classic && !menu && gxgl::wpad_nunchuk_shake();
    const gxgl::ClassicState cl = classic && !menu ? gxgl::wpad_classic() : gxgl::ClassicState{};
    if (classic && !input_file && script.empty()) hold = 0;  // keep scripted/file test input intact
    // Block WPAD_BUTTON_HOME (0x8000) and WPAD_CL_HOME (0x0800) so the HomeButton2 Wii HOME Menu can never open
    hold &= ~0x8000u;
    const uint32_t cl_raw_hold = cl.hold & ~0x0800u;
    ensure_wpad_cbs(mem);
    mem.write8(mem.read32(0x8080F050u) + 2241u, classic ? 2u : 1u);  // devType

    // Edges are computed once per video frame so every KPADRead of that frame sees the same press
    static uint32_t edge_frame = ~0u, trig = 0, release = 0, frame_hold = 0;
    static uint32_t cl_prev = 0, cl_trig = 0, cl_release = 0, cl_hold = 0;
    const uint32_t vi_frame = mem.read32(0x8086F90Cu);  // __VIRetraceCount (r13 - 4212)
    if (vi_frame != edge_frame) {
        edge_frame = vi_frame;
        trig = hold & ~prev;
        release = prev & ~hold;
        prev = hold;
        frame_hold = hold;
        cl_trig = cl_raw_hold & ~cl_prev;
        cl_release = cl_prev & ~cl_raw_hold;
        cl_prev = cl_hold = cl_raw_hold;
    }
    float px = 0, py = 0;
    bool aimed = false;
    if (input_file && file_ptr) {
        px = file_px;
        py = file_py;
        aimed = true;
    } else {
        aimed = !menu && gxgl::wpad_pointer(px, py);
    }
    if (!aimed) px = py = 2.0f;  // off screen

    // Pre-build one zeroed, pre-swapped BE KPADStatus template (avoids redundant zeroed guest memory writes)
    alignas(4) uint8_t be_buf[0x84u]{};
    const auto put_be32 = [&](uint32_t off, uint32_t v) {
        const uint32_t be = __builtin_bswap32(v);
        std::memcpy(be_buf + off, &be, 4u);
    };
    const auto put_bef32 = [&](uint32_t off, float f) { put_be32(off, std::bit_cast<uint32_t>(f)); };

    put_be32(0x00u, frame_hold);
    put_be32(0x04u, trig);
    put_be32(0x08u, release);
    put_bef32(0x10u, -1.0f);  // acc.y resting
    put_bef32(0x18u, 1.0f);   // acc_value resting
    put_bef32(0x20u, px);
    put_bef32(0x24u, py);
    put_bef32(0x34u, 1.0f);   // horizon
    put_bef32(0x48u, 1.0f);   // dist
    put_bef32(0x54u, 1.0f);   // acc_vertical
    be_buf[0x5Eu] = aimed ? 2u : 0u;  // dpd_valid_fg (wpad_err at 0x5D is already 0)
    if (classic) {
        be_buf[0x5Cu] = 2u;  // WPAD_DEV_CLASSIC
        be_buf[0x5Fu] = 7u;  // WPAD_FMT_CLASSIC_ACC
        put_be32(0x60u, cl_hold);
        put_be32(0x64u, cl_trig);
        put_be32(0x68u, cl_release);
        put_bef32(0x6Cu, cl.lx);
        put_bef32(0x70u, cl.ly);
        g_fed_lx = cl.lx;
        g_fed_ly = cl.ly;
        put_bef32(0x74u, cl.rx);
        put_bef32(0x78u, cl.ry);
        put_bef32(0x7Cu, cl.lt);
        put_bef32(0x80u, cl.rt);
    } else {
        be_buf[0x5Cu] = 1u;  // WPAD_DEV_FREESTYLE
        be_buf[0x5Fu] = 4u;  // WPAD_FMT_FREESTYLE_ACC
        put_bef32(0x60u, sx);
        put_bef32(0x64u, sy);
        put_bef32(0x6Cu, -1.0f);
        put_bef32(0x74u, 1.0f);
    }

    // Avoid steady_clock::now() on repeated same-frame polls unless shake synthesis is active.
    using clk = std::chrono::steady_clock;
    static clk::time_point last_read = clk::now();
    static uint32_t last_clock_vi = ~0u;
    static uint64_t sample_no = 0;
    static float prev_mag = 1.0f;
    uint32_t n = 1u;
    if (shake || nshake || vi_frame != last_clock_vi) {
        const clk::time_point now = clk::now();
        const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(now - last_read).count();
        last_read = now;
        last_clock_vi = vi_frame;
        if (shake || nshake) {
            n = std::clamp<uint32_t>(uint32_t(elapsed_us / 5000), 1u, std::min<uint32_t>(length, 16u));
        } else if (elapsed_us > 5000 && length > 1u) {
            n = std::min<uint32_t>(uint32_t(elapsed_us / 5000), std::min<uint32_t>(length, 4u));
        }
    }
    sample_no += n;

    uint8_t* dst = mem.translate(buf, n * 0x84u);
    if (__builtin_expect(dst != nullptr, 1) && !shake && !nshake) {
        prev_mag = 1.0f;
        std::memcpy(dst, be_buf, 0x84u);
        for (uint32_t k = 1u; k < n; ++k) {
            uint8_t* sb = dst + k * 0x84u;
            std::memcpy(sb, be_buf, 0x84u);
            std::memset(sb + 0x04u, 0, 8u);  // clear trig/release on older samples
            if (classic) std::memset(sb + 0x64u, 0, 8u);
        }
        ctx.r[3] = n;
        return;
    }

    for (uint32_t k = 0; k < n; ++k) {
        const uint32_t sb = buf + k * 0x84u;
        mem.write_bytes(sb, be_buf, 0x84u);
        if (k > 0) {
            mem.write32(sb + 0x04u, 0u);  // a press/release edge belongs to the newest sample only
            mem.write32(sb + 0x08u, 0u);
            if (classic) {
                mem.write32(sb + 0x64u, 0u);
                mem.write32(sb + 0x68u, 0u);
            }
        }
        if (!shake && !nshake) {
            if (k == 0) prev_mag = 1.0f;
            continue;
        }
        const float t = float(sample_no - k) / 200.0f;
        const float w = 2.0f * 3.14159265f * 6.0f * t;
        const float ax = shake ? 3.5f * std::sin(w) : 0.0f;
        const float ay = shake ? -1.0f + 3.0f * std::sin(w + 0.8f) : -1.0f;
        const float az = shake ? 2.5f * std::sin(w + 1.6f) : 0.0f;
        const float mag = std::sqrt(ax * ax + ay * ay + az * az);
        mem.write_f32(sb + 0x0Cu, ax);
        mem.write_f32(sb + 0x10u, ay);
        mem.write_f32(sb + 0x14u, az);
        mem.write_f32(sb + 0x18u, mag);                       // acc_value
        mem.write_f32(sb + 0x1Cu, std::fabs(mag - prev_mag));  // acc_speed
        if (k == 0) prev_mag = mag;
        if (classic) continue;
        const float nx = nshake ? 3.0f * std::sin(w + 0.4f) : 0.0f;
        const float ny = nshake ? -1.0f + 2.5f * std::sin(w + 1.2f) : -1.0f;
        const float nz = nshake ? 2.0f * std::sin(w + 2.0f) : 0.0f;
        const float nmag = std::sqrt(nx * nx + ny * ny + nz * nz);
        mem.write_f32(sb + 0x68u, nx);
        mem.write_f32(sb + 0x6Cu, ny);
        mem.write_f32(sb + 0x70u, nz);
        mem.write_f32(sb + 0x74u, nmag);
        mem.write_f32(sb + 0x78u, nshake ? 1.5f : 0.0f);
    }
    ctx.r[3] = n;
}

void hle_wpad_get_status(PPCContext& ctx, WiiMemory&) {
    ctx.r[3] = 3u;  // WPAD_STATE_ENABLED
}

void hle_wpad_probe(PPCContext& ctx, WiiMemory& mem) {
    ensure_wpad_cbs(mem);
    const uint32_t chan = ctx.r[3];
    const uint32_t type_ptr = ctx.r[4];
    if (chan == 0u) {
        if (type_ptr) mem.write32(type_ptr, gxgl::classic_mode() ? 2u : 1u);  // WPAD_DEV_CLASSIC / FREESTYLE
        ctx.r[3] = 0u;  // WPAD_ERR_NONE
    } else {
        if (type_ptr) mem.write32(type_ptr, 0xFDu);  // WPAD_DEV_NOT_FOUND
        ctx.r[3] = 0xFFFFFFFFu;  // WPAD_ERR_NO_CONTROLLER
    }
}

void hle_wpad_get_info_async(PPCContext& ctx, WiiMemory& mem) {
    ensure_wpad_cbs(mem);
    const uint32_t chan = ctx.r[3];
    const uint32_t info = ctx.r[4];
    const uint32_t cb = ctx.r[5];
    if (chan == 0u) {
        if (info) {
            mem.zero_bytes(info, 24u);
            mem.write32(info + 0u, 1u);   // dpd
            mem.write32(info + 8u, 1u);   // attach (Nunchuk)
            mem.write8(info + 20u, 4u);   // battery (full)
            mem.write8(info + 21u, 1u);   // led (player 1)
        }
        if (cb) {
            ctx.r[3] = chan;
            ctx.r[4] = 0u;  // WPAD_ERR_NONE
            swa_call(ctx, mem, cb);
        }
        ctx.r[3] = 0u;
    } else {
        if (cb) {
            ctx.r[3] = chan;
            ctx.r[4] = 0xFFFFFFFFu;
            swa_call(ctx, mem, cb);
        }
        ctx.r[3] = 0xFFFFFFFFu;
    }
}

void hle_gx_get_yscale_factor(PPCContext& ctx, WiiMemory&) {
    const uint32_t efb = ctx.r[3] & 0xFFFFu;
    const uint32_t xfb = ctx.r[4] & 0xFFFFu;
    ctx.f[1] = (efb > 0 && xfb > 0) ? static_cast<double>(float(xfb) / float(efb)) : 1.0;
}

// __OSInitAudioSystem (0x803E6004): boots the DSP through its registers; no DSP is emulated
void hle_os_init_audio_system(PPCContext&, WiiMemory&) {}

void hle_ai_src_init(PPCContext&, WiiMemory&) {
    if (trace_enabled()) std::cout << "  [HLE] __AI_SRC_INIT()\n";
}

void hle_dsp_check_mail_to(PPCContext& ctx, WiiMemory&) {
    ctx.r[3] = 0u;  // Ready to receive mail
}

void hle_dsp_check_mail_from(PPCContext& ctx, WiiMemory&) {
    ctx.r[3] = 1u;  // Mail available
}

void hle_dsp_read_mail_from(PPCContext& ctx, WiiMemory&) {
    ctx.r[3] = 0x8071FEEDu;  // DSP boot ready mail
}

void hle_dsp_send_mail_to(PPCContext&, WiiMemory&) {
    // No-op
}

void hle_dsp_add_task(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t task = ctx.r[3];
    if (task) {
        mem.write32(task + 0u, 1u);  // DSP_TASK_STATE_RUN
        const uint32_t init_cb = mem.read32(task + 40u);
        if (init_cb) {
            ctx.r[3] = task;
            swa_call(ctx, mem, init_cb);
        }
    }
    ctx.r[3] = task;
    if (trace_enabled()) std::cout << "  [HLE] DSPAddTask(0x" << std::hex << task << std::dec << ")\n";
}

void hle_os_init_syscall(PPCContext&, WiiMemory&) {
    std::cout << "  [HLE] __OSInitSystemCall / DBInit()\n";
}

void hle_os_report(PPCContext& ctx, WiiMemory& mem) {
    const char* fmt = reinterpret_cast<const char*>(mem.translate(ctx.r[3]));
    if (!fmt) {
        std::cout << "  [OSReport] <null>\n";
        return;
    }
    std::string out;
    int arg_idx = 4;
    auto next_arg = [&]() -> uint32_t {
        return (arg_idx <= 10) ? ctx.r[arg_idx++] : 0u;
    };
    for (const char* p = fmt; *p; ++p) {
        if (*p != '%') {
            out.push_back(*p);
            continue;
        }
        ++p;
        while (*p == '0' || *p == '-' || (*p >= '1' && *p <= '9')) ++p;
        if (*p == 'l') ++p;
        if (*p == 's') {
            const uint32_t ptr = next_arg();
            const char* s = reinterpret_cast<const char*>(mem.translate(ptr));
            out += s ? s : "<null>";
        } else if (*p == 'd' || *p == 'i') {
            out += std::to_string(static_cast<int32_t>(next_arg()));
        } else if (*p == 'u') {
            out += std::to_string(next_arg());
        } else if (*p == 'x' || *p == 'X' || *p == 'p') {
            char buf[16];
            std::snprintf(buf, sizeof(buf), "%08x", next_arg());
            out += buf;
        } else if (*p == '%') {
            out.push_back('%');
        } else if (*p) {
            out.push_back('%');
            out.push_back(*p);
        } else {
            break;
        }
    }
    std::cout << "  [OSReport] " << out;
    if (trace_enabled()) std::cout << "    (from lr=0x" << std::hex << ctx.lr << std::dec << ")\n";
    if (out.empty() || out.back() != '\n') std::cout << "\n";
}
}  // namespace

void swa_init_low_memory(WiiMemory& mem) {
    // Standard Wii OS low-memory globals (MEM1/MEM2 sizes, arenas, clocks)
    mem.write32(0x80000028u, 0x01800000u);  // Physical MEM1 size (24 MB)
    mem.write32(0x8000002Cu, 0x00000023u);  // Console type (Retail Wii)
    mem.write32(0x80000030u, 0x80890000u);  // ArenaLo (after 64KB boot stack ending at 0x80884368)
    // ArenaHi == FST_VADDR: the FST window [FST_VADDR, 0x81800000) lives *above* the OS arena, exactly
    // like the real apploader layout, so nothing the OS/game allocates can ever clobber fst.bin.
    mem.write32(0x80000034u, FST_VADDR);    // ArenaHi (FST sits above)
    mem.write32(0x80000038u, FST_VADDR);    // FST location
    mem.write32(0x8000003Cu, FST_MAX_SIZE); // FST max size
    mem.write32(0x800000F0u, 0x01800000u);  // Simulated MEM1 size
    mem.write32(0x800000F8u, 243000000u);   // Bus clock (243 MHz)
    mem.write32(0x800000FCu, 729000000u);   // CPU clock (729 MHz)
    mem.write32(0x80003100u, 0x80890000u);  // MEM1 ArenaLo
    mem.write32(0x80003104u, FST_VADDR);    // MEM1 ArenaHi
    mem.write32(0x80003118u, 0x04000000u);  // Physical MEM2 size (64 MB)
    mem.write32(0x8000311Cu, 0x04000000u);  // Simulated MEM2 size
    mem.write32(0x80003124u, 0x90000000u);  // MEM2 ArenaLo
    mem.write32(0x80003120u, 0x93400000u);  // MEM2 end usable by PPC
    mem.write32(0x80003128u, 0x933E0000u);  // MEM2 ArenaHi
    mem.write32(0x80003130u, 0x933E0000u);  // IPC buffer lo
    mem.write32(0x80003134u, 0x93400000u);  // IPC buffer hi
    mem.write32(0x80003138u, 0x00000011u);  // Hollywood revision
}

void swa_set_dvd_fst(const DvdFst* fst) { g_dvd_fst = fst; }

uint32_t swa_arena_alloc(WiiMemory& mem, uint32_t size, uint32_t align) {
    if (align == 0u || (align & (align - 1u)) != 0u) align = 32u;
    uint32_t lo = mem.read32(0x80003100u);
    lo = (lo + align - 1u) & ~(align - 1u);
    // Never hand out memory inside/above the FST window pinned at the top of MEM1.
    const uint32_t hi = mem.read32(0x80003104u);
    if (size == 0u || lo > hi || size > hi - lo) {
        std::cerr << "[HLE] swa_arena_alloc: MEM1 arena exhausted (lo=0x" << std::hex << lo << ", size=0x"
                  << size << ", ArenaHi=0x" << hi << ")" << std::dec << " -> falling back to MEM2\n";
        uint32_t lo2 = mem.read32(0x80003124u);  // MEM2 ArenaLo
        lo2 = (lo2 + align - 1u) & ~(align - 1u);
        mem.write32(0x80003124u, lo2 + size);
        return lo2;
    }
    mem.write32(0x80003100u, lo + size);
    mem.write32(0x80000030u, lo + size);
    return lo;
}

namespace {
uint64_t get_tb_ticks() {
    static const auto t0 = sched_clock();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(sched_clock() - t0).count();
    // Wii bus clock / 4 = 243 MHz / 4 = 60.75 MHz (~16.46 ns per tick)
    return static_cast<uint64_t>(ns) * 6075ULL / 100000ULL;
}
}  // namespace

uint32_t swa_mftbl() {
    return static_cast<uint32_t>(get_tb_ticks() & 0xFFFFFFFFULL);
}

uint32_t swa_mftbu() {
    return static_cast<uint32_t>(get_tb_ticks() >> 32);
}

// Direct-indexed dispatch for MEM1 (main.dol) and MEM2 (dynamically linked RSO modules, demand-paged)
constexpr uint32_t kFlatBase = 0x80000000u, kFlatSize = 0x01800000u;
constexpr uint32_t kFlat2Base = 0x90000000u, kFlat2Size = 0x04000000u;
RecompFunc* alloc_flat_table(uint32_t size) {
#ifndef _WIN32
    const size_t bytes = size_t(size / 4u) * sizeof(RecompFunc);
    void* p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p != MAP_FAILED) return static_cast<RecompFunc*>(p);
#endif
    return static_cast<RecompFunc*>(std::calloc(size / 4u, sizeof(RecompFunc)));
}
RecompFunc* const g_flat = alloc_flat_table(kFlatSize);
RecompFunc* const g_flat2 = alloc_flat_table(kFlat2Size);

void swa_register_func(uint32_t vaddr, RecompFunc fn) {
    if ((vaddr & 3u) == 0u) {
        if (vaddr - kFlatBase < kFlatSize) {
            g_flat[(vaddr - kFlatBase) >> 2] = fn;
            return;
        }
        if (vaddr - kFlat2Base < kFlat2Size) {
            g_flat2[(vaddr - kFlat2Base) >> 2] = fn;
            return;
        }
    }
    dispatch_table()[vaddr] = fn;
}

RecompFunc swa_get_func(uint32_t vaddr) {
    if ((vaddr & 3u) == 0u) {
        if (vaddr - kFlatBase < kFlatSize) return g_flat[(vaddr - kFlatBase) >> 2];
        if (vaddr - kFlat2Base < kFlat2Size) return g_flat2[(vaddr - kFlat2Base) >> 2];
    }
    auto& tbl = dispatch_table();
    auto it = tbl.find(vaddr);
    return it != tbl.end() ? it->second : nullptr;
}

// Native HLE for hot libc memory/string functions (with lifted fallback for MMIO/gather-pipe/cross-region)
RecompFunc g_lifted_memcpy = nullptr;
RecompFunc g_lifted_memset = nullptr;
RecompFunc g_lifted_memmove = nullptr;
RecompFunc g_lifted_memcmp = nullptr;
RecompFunc g_lifted_strlen = nullptr;
RecompFunc g_lifted_strcmp = nullptr;
RecompFunc g_lifted_strncmp = nullptr;
RecompFunc g_lifted_strcpy = nullptr;
RecompFunc g_lifted_dvd_convert_path = nullptr;

inline bool mem_span(const WiiMemory& mem, uint32_t vaddr, const uint8_t*& ptr, uint32_t& avail) {
    if (vaddr >= WiiMemory::MEM1_BASE && vaddr < WiiMemory::MEM1_BASE + WiiMemory::MEM1_SIZE) {
        avail = (WiiMemory::MEM1_BASE + WiiMemory::MEM1_SIZE) - vaddr;
        ptr = mem.translate(vaddr, 1);
        return ptr != nullptr;
    }
    if (vaddr >= WiiMemory::MEM2_BASE && vaddr < WiiMemory::MEM2_BASE + WiiMemory::MEM2_SIZE) {
        avail = (WiiMemory::MEM2_BASE + WiiMemory::MEM2_SIZE) - vaddr;
        ptr = mem.translate(vaddr, 1);
        return ptr != nullptr;
    }
    return false;
}

[[gnu::hot]] void hle_memcpy(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t dst = ctx.r[3], src = ctx.r[4], n = ctx.r[5];
    if (n == 0u) return;
    if (__builtin_expect((dst & ~31u) != WiiMemory::kGatherPipe, 1)) {
        uint8_t* d = mem.translate(dst, n);
        const uint8_t* s = mem.translate(src, n);
        if (__builtin_expect(d && s, 1)) {
            std::memmove(d, s, n);
            return;
        }
    }
    g_lifted_memcpy(ctx, mem);
}

[[gnu::hot]] void hle_memset(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t dst = ctx.r[3], n = ctx.r[5];
    if (n == 0u) return;
    if (__builtin_expect((dst & ~31u) != WiiMemory::kGatherPipe, 1)) {
        uint8_t* d = mem.translate(dst, n);
        if (__builtin_expect(d != nullptr, 1)) {
            std::memset(d, int(ctx.r[4] & 0xFFu), n);
            return;
        }
    }
    g_lifted_memset(ctx, mem);
}

[[gnu::hot]] void hle_memmove(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t dst = ctx.r[3], src = ctx.r[4], n = ctx.r[5];
    if (n == 0u) return;
    if (__builtin_expect((dst & ~31u) != WiiMemory::kGatherPipe, 1)) {
        uint8_t* d = mem.translate(dst, n);
        const uint8_t* s = mem.translate(src, n);
        if (__builtin_expect(d && s, 1)) {
            std::memmove(d, s, n);
            return;
        }
    }
    g_lifted_memmove(ctx, mem);
}

[[gnu::hot]] void hle_memcmp(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t a = ctx.r[3], b = ctx.r[4], n = ctx.r[5];
    if (n == 0u) {
        ctx.r[3] = 0u;
        return;
    }
    const uint8_t* pa = mem.translate(a, n);
    const uint8_t* pb = mem.translate(b, n);
    if (__builtin_expect(pa && pb, 1)) {
        ctx.r[3] = uint32_t(int32_t(std::memcmp(pa, pb, n)));
        return;
    }
    g_lifted_memcmp(ctx, mem);
}

[[gnu::hot]] void hle_strlen(PPCContext& ctx, WiiMemory& mem) {
    const uint8_t* p = nullptr;
    uint32_t avail = 0;
    if (mem_span(mem, ctx.r[3], p, avail)) {
        if (const void* z = std::memchr(p, 0, avail)) {
            ctx.r[3] = uint32_t(static_cast<const uint8_t*>(z) - p);
            return;
        }
    }
    g_lifted_strlen(ctx, mem);
}

[[gnu::hot]] void hle_strcmp(PPCContext& ctx, WiiMemory& mem) {
    const uint8_t *pa = nullptr, *pb = nullptr;
    uint32_t avail_a = 0, avail_b = 0;
    if (mem_span(mem, ctx.r[3], pa, avail_a) && mem_span(mem, ctx.r[4], pb, avail_b)) {
        const uint32_t n = std::min(avail_a, avail_b);
        if (n > 0) {
            const int r = std::strncmp(reinterpret_cast<const char*>(pa), reinterpret_cast<const char*>(pb), n);
            if (r != 0 || std::memchr(pa, 0, n) != nullptr) {
                ctx.r[3] = uint32_t(int32_t(r));
                return;
            }
        }
    }
    g_lifted_strcmp(ctx, mem);
}

[[gnu::hot]] void hle_strncmp(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t n = ctx.r[5];
    if (n == 0u) {
        ctx.r[3] = 0u;
        return;
    }
    const uint8_t *pa = nullptr, *pb = nullptr;
    uint32_t avail_a = 0, avail_b = 0;
    if (mem_span(mem, ctx.r[3], pa, avail_a) && mem_span(mem, ctx.r[4], pb, avail_b) &&
        (n <= avail_a || std::memchr(pa, 0, avail_a)) &&
        (n <= avail_b || std::memchr(pb, 0, avail_b))) {
        ctx.r[3] = uint32_t(int32_t(std::strncmp(reinterpret_cast<const char*>(pa), reinterpret_cast<const char*>(pb), n)));
        return;
    }
    g_lifted_strncmp(ctx, mem);
}

[[gnu::hot]] void hle_strcpy(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t dst = ctx.r[3], src = ctx.r[4];
    const uint8_t* ps = nullptr;
    uint32_t avail_s = 0;
    if (mem_span(mem, src, ps, avail_s)) {
        if (const void* z = std::memchr(ps, 0, avail_s)) {
            const uint32_t len = uint32_t(static_cast<const uint8_t*>(z) - ps) + 1u;
            if (__builtin_expect((dst & ~31u) != WiiMemory::kGatherPipe, 1)) {
                if (uint8_t* pd = mem.translate(dst, len)) {
                    std::memmove(pd, ps, len);
                    return;
                }
            }
        }
    }
    g_lifted_strcpy(ctx, mem);
}

template <uint32_t First>
[[gnu::hot]] void hle_savefpr(PPCContext& ctx, WiiMemory& mem) {
    constexpr uint32_t count = 32u - First;
    const uint32_t base = ctx.r[11] - count * 8u;
    if (uint8_t* p = mem.translate(base, count * 8u); __builtin_expect(p != nullptr, 1)) {
        for (uint32_t i = 0; i < count; ++i) {
            const uint64_t be = __builtin_bswap64(std::bit_cast<uint64_t>(ctx.f[First + i]));
            std::memcpy(p + i * 8u, &be, 8u);
        }
        return;
    }
    for (uint32_t i = 0; i < count; ++i) mem.write_f64(base + i * 8u, ctx.f[First + i]);
}

template <uint32_t First>
[[gnu::hot]] void hle_restfpr(PPCContext& ctx, WiiMemory& mem) {
    constexpr uint32_t count = 32u - First;
    const uint32_t base = ctx.r[11] - count * 8u;
    if (const uint8_t* p = mem.translate(base, count * 8u); __builtin_expect(p != nullptr, 1)) {
        for (uint32_t i = 0; i < count; ++i) {
            uint64_t v;
            std::memcpy(&v, p + i * 8u, 8u);
            ctx.f[First + i] = std::bit_cast<double>(__builtin_bswap64(v));
        }
        return;
    }
    for (uint32_t i = 0; i < count; ++i) ctx.f[First + i] = mem.read_f64(base + i * 8u);
}

template <uint32_t First>
[[gnu::hot]] void hle_savegpr(PPCContext& ctx, WiiMemory& mem) {
    constexpr uint32_t count = 32u - First;
    const uint32_t base = ctx.r[11] - count * 4u;
    if (uint8_t* p = mem.translate(base, count * 4u); __builtin_expect(p != nullptr, 1)) {
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t be = __builtin_bswap32(ctx.r[First + i]);
            std::memcpy(p + i * 4u, &be, 4u);
        }
        return;
    }
    for (uint32_t i = 0; i < count; ++i) mem.write32(base + i * 4u, ctx.r[First + i]);
}

template <uint32_t First>
[[gnu::hot]] void hle_restgpr(PPCContext& ctx, WiiMemory& mem) {
    constexpr uint32_t count = 32u - First;
    const uint32_t base = ctx.r[11] - count * 4u;
    if (const uint8_t* p = mem.translate(base, count * 4u); __builtin_expect(p != nullptr, 1)) {
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t v;
            std::memcpy(&v, p + i * 4u, 4u);
            ctx.r[First + i] = __builtin_bswap32(v);
        }
        return;
    }
    for (uint32_t i = 0; i < count; ++i) ctx.r[First + i] = mem.read32(base + i * 4u);
}

template <size_t... Is>
void register_save_rest_helpers(std::index_sequence<Is...>) {
    (swa_register_func(0x80416444u + uint32_t(Is) * 4u, &hle_savefpr<14u + uint32_t(Is)>), ...);
    (swa_register_func(0x80416490u + uint32_t(Is) * 4u, &hle_restfpr<14u + uint32_t(Is)>), ...);
    (swa_register_func(0x804164DCu + uint32_t(Is) * 4u, &hle_savegpr<14u + uint32_t(Is)>), ...);
    (swa_register_func(0x80416528u + uint32_t(Is) * 4u, &hle_restgpr<14u + uint32_t(Is)>), ...);
}

void hle_dvd_convert_path(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t path_addr = ctx.r[3];
    g_lifted_dvd_convert_path(ctx, mem);
    if (int32_t(ctx.r[3]) >= 0 || !g_dvd_fst) return;

    const uint8_t* p = nullptr;
    uint32_t avail = 0;
    if (!mem_span(mem, path_addr, p, avail)) return;
    const void* z = std::memchr(p, 0, avail);
    if (!z) return;
    const std::string path(reinterpret_cast<const char*>(p), static_cast<const uint8_t*>(z) - p);

    const int32_t cur_dir = static_cast<int32_t>(mem.read32(ctx.r[13] + uint32_t(-4656)));
    const int32_t entry = g_dvd_fst->path_to_entrynum(path, cur_dir);
    if (entry < 0) return;

    const uint32_t fst_start = mem.read32(ctx.r[13] + uint32_t(-4632));
    const uint32_t fst_str = mem.read32(ctx.r[13] + uint32_t(-4636));
    const auto& raw = g_dvd_fst->raw_bytes();
    if (!raw.empty()) {
        const uint8_t* guest_fst = mem.translate(FST_VADDR, static_cast<uint32_t>(raw.size()));
        if (guest_fst) {
            for (size_t i = 0; i < raw.size(); ++i) {
                if (guest_fst[i] != raw[i]) {
                    std::cout << "  [DVD] FST memory corrupted at offset 0x" << std::hex << i
                              << " (addr=0x" << (FST_VADDR + i) << "), restoring " << std::dec
                              << raw.size() << " bytes\n";
                    mem.write_bytes(FST_VADDR, raw.data(), static_cast<uint32_t>(raw.size()));
                    break;
                }
            }
        }
        if (fst_start != FST_VADDR) {
            mem.write32(ctx.r[13] + uint32_t(-4632), FST_VADDR);
            mem.write32(ctx.r[13] + uint32_t(-4636), FST_VADDR + static_cast<uint32_t>(g_dvd_fst->entry_count() * 12u));
        }
    }

    std::cout << "  [DVD] lifted DVDConvertPathToEntrynum failed for '" << path
              << "' (curDir=" << cur_dir << ", FstStart=0x" << std::hex << fst_start
              << ", FstStr=0x" << fst_str << std::dec << ") -> host FST resolved entrynum=" << entry << "\n";
    ctx.r[3] = static_cast<uint32_t>(entry);
}

void swa_register_sdk_hle() {
    // Hot libc memory/string HLE
    g_lifted_memcpy = swa_get_func(0x80004338u);
    swa_register_func(0x80004338u, &hle_memcpy);
    g_lifted_memset = swa_get_func(0x8000443Cu);
    swa_register_func(0x8000443Cu, &hle_memset);
    g_lifted_memmove = swa_get_func(0x8041BCD0u);
    swa_register_func(0x8041BCD0u, &hle_memmove);
    g_lifted_memcmp = swa_get_func(0x8041BDF4u);
    swa_register_func(0x8041BDF4u, &hle_memcmp);
    g_lifted_strlen = swa_get_func(0x804158A4u);
    swa_register_func(0x804158A4u, &hle_strlen);
    g_lifted_strcmp = swa_get_func(0x8041FECCu);
    swa_register_func(0x8041FECCu, &hle_strcmp);
    g_lifted_strncmp = swa_get_func(0x8041FFE8u);
    swa_register_func(0x8041FFE8u, &hle_strncmp);
    g_lifted_strcpy = swa_get_func(0x8041FD50u);
    swa_register_func(0x8041FD50u, &hle_strcpy);
    register_save_rest_helpers(std::make_index_sequence<18>{});
    g_lifted_dvd_convert_path = swa_get_func(0x803F36F0u);
    swa_register_func(0x803F36F0u, &hle_dvd_convert_path);
    // Known libc/libm addresses from ProjectSWA_R.sel
    swa_register_func(0x804226D0u, &hle_cosf);
    swa_register_func(0x8042279Cu, &hle_sinf);
    swa_register_func(0x80422894u, &hle_tanf);
    swa_register_func(0x80422604u, &hle_acosf);
    swa_register_func(0x8042267Cu, &hle_atan2f);
    swa_register_func(0x804227C4u, &hle_fabsf);
    swa_register_func(0x8042286Cu, &hle_sqrtf);
    swa_register_func(0x804228BCu, &hle_hypotf);
    swa_register_func(0x80422770u, &hle_powf);
    swa_register_func(0x8041E70Cu, &hle_rand);
    // Revolution OS / VI HLE stubs
    g_lifted_os_init = swa_get_func(0x803E491Cu);
    swa_register_func(0x803E491Cu, &hle_os_init);
    swa_register_func(0x80430CE0u, &hle_os_init_syscall);
    swa_register_func(0x803E6F44u, &hle_os_report);
    swa_register_func(0x803FE710u, &hle_vi_get_tv_format);
    swa_register_func(0x803FDA48u, &hle_vi_configure);
    swa_register_func(0x803FE594u, &hle_vi_set_next_fb);
    swa_register_func(0x803FE600u, &hle_vi_set_black);
    swa_register_func(0x803FE480u, &hle_vi_flush);
    swa_register_func(0x80480F88u, &hle_wpad_init);  // actually KPADInit
    swa_register_func(0x8048084Cu, &hle_kpad_read);
    swa_register_func(0x8046D844u, &hle_wpad_get_status);
    swa_register_func(0x8046EB3Cu, &hle_wpad_probe);
    swa_register_func(0x8046EE50u, &hle_wpad_get_info_async);
    swa_register_func(0x803718D0u, &hle_system_get_controller);
    swa_register_func(0x8041177Cu, &hle_gx_get_yscale_factor);
    swa_register_func(0x80402B18u, &hle_ai_src_init);
    swa_register_func(0x803E6004u, &hle_os_init_audio_system);
    swa_register_func(0x8040D2F4u, &hle_dsp_check_mail_to);
    swa_register_func(0x8040D304u, &hle_dsp_check_mail_from);
    swa_register_func(0x8040D314u, &hle_dsp_read_mail_from);
    swa_register_func(0x8040D328u, &hle_dsp_send_mail_to);
    swa_register_func(0x8040D404u, &hle_dsp_add_task);
    swa_register_func(0x8043B010u, &hle_dvd_get_drive_status);
    swa_register_func(0x803E62ACu, &hle_cache_nop);  // DCInvalidateRange
    swa_register_func(0x803E62D8u, &hle_cache_nop);  // DCFlushRange
    swa_register_func(0x803E6308u, &hle_cache_nop);  // DCStoreRange
    swa_register_func(0x803E6338u, &hle_cache_nop);  // DCFlushRangeNoSync
    swa_register_func(0x803E6364u, &hle_cache_nop);  // DCStoreRangeNoSync
    swa_register_func(0x803E63BCu, &hle_cache_nop);  // ICInvalidateRange
    swa_register_func(0x803E6390u, &hle_dc_zero_range);  // DCZeroRange
    swa_register_func(0x80415E50u, &hle_construct_array);
    swa_register_func(0x8046F9DCu, &hle_wpad_control);
    swa_register_func(0x803AF020u, &hle_nop_warn);  // suppress runtime Wii controller disconnect/mismatch popup
    swa_register_func(0x803AF208u, &hle_nop_warn);  // suppress boot/save/options Classic Controller caution popup
    swa_register_func(0x803AEF50u, &hle_nop_warn);  // suppress GameCube/Wii pad disconnect caution popup
    g_lifted_pad_motor_start = swa_get_func(0x8001F564u);
    if (g_lifted_pad_motor_start) swa_register_func(0x8001F564u, &hle_pad_motor_start);
    g_lifted_pad_motor_stop = swa_get_func(0x8001F62Cu);
    if (g_lifted_pad_motor_stop) swa_register_func(0x8001F62Cu, &hle_pad_motor_stop);
    g_lifted_nn_set_camera = swa_get_func(0x800142A0u);
    if (g_lifted_nn_set_camera) swa_register_func(0x800142A0u, &hle_nn_set_camera);
    swa_register_func(0x8043C8D4u, &hle_conf_get_aspect_ratio);
    g_lifted_battle_bgm_start = swa_get_func(0x802217C4u);
    if (g_lifted_battle_bgm_start) swa_register_func(0x802217C4u, &hle_werehog_battle_bgm_start);
    g_lifted_evil_battle_bgm_start = swa_get_func(0x8022147Cu);
    if (g_lifted_evil_battle_bgm_start) swa_register_func(0x8022147Cu, &hle_werehog_evil_battle_bgm_start);
    g_lifted_play_bgm = swa_get_func(0x80221254u);
    if (g_lifted_play_bgm) swa_register_func(0x80221254u, &hle_sound_play_bgm);
    g_lifted_check_skip_movie = swa_get_func(0x803374B0u);
    if (g_lifted_check_skip_movie) swa_register_func(0x803374B0u, &hle_check_skip_movie);
    if (!fps30_mode()) {
        swa_register_func(0x8043C99Cu, &hle_conf_get_eurgb60);
        g_lifted_set_frame_rate = swa_get_func(0x80013A8Cu);
        swa_register_func(0x80013A8Cu, &hle_set_frame_rate);
        g_lifted_cam_motion_speed = swa_get_func(0x801F22C8u);
        swa_register_func(0x801F22C8u, &hle_cam_motion_speed);
    }
    if (std::getenv("SWA_NO_NAN_GUARD") == nullptr) {
        g_lifted_castray = swa_get_func(0x805CCF7Cu);
        swa_register_func(0x805CCF7Cu, &hle_castray_guard);
        g_lifted_set_velocity = swa_get_func(0x800B00A0u);
        swa_register_func(0x800B00A0u, &hle_vec_arg_guard<&g_lifted_set_velocity, 0x800B00A0u>);
        g_lifted_proxy_set_velocity = swa_get_func(0x8015569Cu);
        swa_register_func(0x8015569Cu, &hle_vec_arg_guard<&g_lifted_proxy_set_velocity, 0x8015569Cu>);
        g_lifted_airdrag_up = swa_get_func(0x800AFAC8u);
        swa_register_func(0x800AFAC8u, &hle_airdrag_guard<&g_lifted_airdrag_up, 0x800AFAC8u>);
        g_lifted_airdrag_down = swa_get_func(0x800AFA60u);
        swa_register_func(0x800AFA60u, &hle_airdrag_guard<&g_lifted_airdrag_down, 0x800AFA60u>);
    }
    g_lifted_day_sonic_key_attach = swa_get_func(0x80020868u);
    swa_register_func(0x80020868u, &hle_day_sonic_key_attach);
    g_lifted_system_key_attach = swa_get_func(0x80020690u);
    if (g_lifted_system_key_attach) swa_register_func(0x80020690u, &hle_system_key_attach);
    g_lifted_werehog_key_attach = swa_get_func(0x803BA038u);
    if (g_lifted_werehog_key_attach) swa_register_func(0x803BA038u, &hle_werehog_key_attach);
    g_lifted_werehog_qte = swa_get_func(0x801A0D0Cu);
    if (g_lifted_werehog_qte) swa_register_func(0x801A0D0Cu, &hle_werehog_qte_check);
    g_lifted_werehog_input = swa_get_func(0x801BC78Cu);
    swa_register_func(0x801BC78Cu, &hle_werehog_input);
    g_dash_probe = std::getenv("SWA_DASH_PROBE") != nullptr;
    g_lifted_dash_update = swa_get_func(0x801BDAC8u);
    swa_register_func(0x801BDAC8u, &hle_werehog_dash_update);
    if (g_dash_probe) {
        g_lifted_player_input = swa_get_func(0x80199390u);
        swa_register_func(0x80199390u, &hle_probe_player_input);
    }
    if (std::getenv("SWA_ANIM_PROBE")) {
        g_lifted_nn_scale = swa_get_func(0x804ABC94u);
        swa_register_func(0x804ABC94u, &hle_probe_nn_scale);
        g_lifted_nn_make_scale = swa_get_func(0x804AB8ECu);
        swa_register_func(0x804AB8ECu, &hle_probe_nn_make_scale);
        g_lifted_nn_quat_mtx = swa_get_func(0x804ABB6Cu);
        swa_register_func(0x804ABB6Cu, &hle_probe_nn_quat_mtx);
    }
    sched_register_hle();
    ax_register_hle();
    ui::register_option_entry();  // "Graphics Settings" row under the Options menu
}

thread_local PPCContext* g_current_ctx = nullptr;
thread_local WiiMemory* g_current_mem = nullptr;

void swa_nan_hit(uint32_t pc, double value) {
    // Reporting costs a lot (printf under a mutex) and the game produces benign NaN/inf every frame
    static const bool enabled = std::getenv("SWA_NAN_LOG") != nullptr;
    if (!enabled) return;
    static std::mutex m;
    static std::unordered_set<uint32_t> seen;
    static int reported = 0;
    std::lock_guard<std::mutex> lock(m);
    // First NaNs of every frame are reported even at known sites (the origin may be an old site)
    static unsigned long long frame = ~0ULL;
    static int in_frame = 0;
    const unsigned long long now = gx::frame_count();
    if (now != frame) {
        frame = now;
        in_frame = 0;
    }
    // Sites hit in many distinct frames are chronic/benign (fog 0/0...): they must not use up the per-frame budget
    static std::unordered_map<uint32_t, std::pair<unsigned long long, int>> site_frames;
    auto& sf = site_frames[pc];
    if (sf.first != now) {
        sf.first = now;
        ++sf.second;
    }
    if (sf.second > 8) return;
    const bool fresh = seen.insert(pc).second;
    if (reported >= 20000 || (!fresh && in_frame >= 64)) return;
    ++in_frame;
    ++reported;
    const PPCContext* c = g_current_ctx;
    std::printf("  [NaN] #%d frame %llu at 0x%08X (lr=0x%08X) value=%g\n", reported, gx::frame_count(), pc, c ? c->lr : 0u, value);
    static int detailed = 0;
    static std::unordered_map<uint32_t, int> site_details;
    WiiMemory* m2 = g_current_mem;
    if (detailed >= 3000 || !c || !m2 || site_details[pc]++ >= 3) return;
    ++detailed;
    std::printf("  [NaN-detail] chain:");
    uint32_t sp = c->r[1];
    for (int k = 0; k < 16 && m2->translate(sp, 8); ++k) {
        const uint32_t prev = m2->read32(sp);
        if (!m2->translate(prev + 4, 4) || prev <= sp) break;
        std::printf(" %08X", m2->read32(prev + 4));
        sp = prev;
    }
    std::printf("\n  [NaN-detail] r3..r12:");
    for (int k = 3; k <= 12; ++k) std::printf(" %08X", c->r[k]);
    std::printf("\n  [NaN-detail] f0..f13:");
    for (int k = 0; k <= 13; ++k) std::printf(" %g|%g", c->f[k], double(c->ps1[k]));
    std::printf("\n");
    for (int k = 3; k <= 6; ++k)
        if (c->r[k] >= 0x80000000u && m2->translate(c->r[k], 32)) {
            std::printf("  [NaN-detail] *r%d:", k);
            for (uint32_t w = 0; w < 32; w += 4) std::printf(" %g", m2->read_f32(c->r[k] + w));
            std::printf("\n");
        }
}

namespace {
void swa_call_slow(PPCContext& ctx, WiiMemory& mem, uint32_t vaddr);
uint64_t g_total_calls = 0;
// No debugging/tracing option set: guest calls go straight through the flat table
const bool g_fast_dispatch = [] {
    for (const char* v : {"SWA_TRACE", "SWA_TRACE_FUNCS", "SWA_WATCH", "SWA_CHECK_ABI", "SWA_MAX_CALLS"})
        if (std::getenv(v)) return false;
    return true;
}();
}  // namespace

void swa_set_thread_context(PPCContext* ctx, WiiMemory* mem) {
    g_current_ctx = ctx;
    g_current_mem = mem;
}

[[gnu::hot]] void swa_call(PPCContext& ctx, WiiMemory& mem, uint32_t vaddr) {
    if (__builtin_expect(g_fast_dispatch, 1)) {
        RecompFunc fn = nullptr;
        if (const uint32_t off = vaddr - kFlatBase; __builtin_expect(off < kFlatSize, 1)) {
            fn = g_flat[off >> 2];
        } else if (const uint32_t off2 = vaddr - kFlat2Base; __builtin_expect(off2 < kFlat2Size, 1)) {
            fn = g_flat2[off2 >> 2];
        }
        if (__builtin_expect(fn != nullptr, 1)) {
            if (__builtin_expect((++g_total_calls & 0xFFFu) == 0u, 0)) sched_poll(ctx, mem);
            fn(ctx, mem);
            return;
        }
    }
    swa_call_slow(ctx, mem, vaddr);
}

namespace {
void swa_call_slow(PPCContext& ctx, WiiMemory& mem, uint32_t vaddr) {
    static thread_local std::vector<uint32_t> call_stack;
    static std::unordered_set<uint32_t> logged_stubs;
    uint64_t& total_calls = g_total_calls;
    static const uint64_t max_calls = []() -> uint64_t {
        const char* env = std::getenv("SWA_MAX_CALLS");
        return env ? std::strtoull(env, nullptr, 10) : 0ULL;
    }();

    ++total_calls;
    if ((total_calls & 0x3FFu) == 0u) sched_poll(ctx, mem);
    if (max_calls && total_calls > max_calls) {
        std::cout << "  [SWA_MAX_CALLS] reached " << max_calls << " at 0x" << std::hex << vaddr
                  << " (r3=0x" << ctx.r[3] << ")\n" << std::dec;
        throw std::runtime_error("SWA_MAX_CALLS reached");
    }

    // Fast-path CodeWarrior _savefpr/_restfpr/_savegpr/_restgpr_14..31 helpers
    if (vaddr >= 0x80416444u && vaddr <= 0x8041656Cu && (vaddr & 3u) == 0u) {
        if (vaddr <= 0x80416488u) {
            uint32_t reg = 14u + (vaddr - 0x80416444u) / 4u;
            for (uint32_t r = reg; r < 32u; ++r) {
                mem.write_f64(ctx.r[11] - (32u - r) * 8u, ctx.f[r]);
            }
            return;
        }
        if (vaddr >= 0x80416490u && vaddr <= 0x804164D4u) {
            uint32_t reg = 14u + (vaddr - 0x80416490u) / 4u;
            for (uint32_t r = reg; r < 32u; ++r) {
                ctx.f[r] = mem.read_f64(ctx.r[11] - (32u - r) * 8u);
            }
            return;
        }
        if (vaddr >= 0x804164DCu && vaddr <= 0x80416520u) {
            uint32_t reg = 14u + (vaddr - 0x804164DCu) / 4u;
            for (uint32_t r = reg; r < 32u; ++r) {
                mem.write32(ctx.r[11] - (32u - r) * 4u, ctx.r[r]);
            }
            return;
        }
        if (vaddr >= 0x80416528u && vaddr <= 0x8041656Cu) {
            uint32_t reg = 14u + (vaddr - 0x80416528u) / 4u;
            for (uint32_t r = reg; r < 32u; ++r) {
                ctx.r[r] = mem.read32(ctx.r[11] - (32u - r) * 4u);
            }
            return;
        }
    }

    // SWA_TRACE_FUNCS=0x...,0x...: log arguments of selected functions
    static const std::unordered_set<uint32_t> traced = [] {
        std::unordered_set<uint32_t> set;
        if (const char* e = std::getenv("SWA_TRACE_FUNCS")) {
            for (const char* p = e; *p;) {
                char* end = nullptr;
                set.insert(static_cast<uint32_t>(std::strtoul(p, &end, 0)));
                p = (*end == ',') ? end + 1 : end;
                if (end == p && *p) break;
            }
        }
        return set;
    }();
    // SWA_TRACE_LIVE=1: only during the "trace_request" frame, with return values and pointed-to floats
    static const char* trace_live_env = std::getenv("SWA_TRACE_LIVE");
    static const bool trace_live = trace_live_env != nullptr;
    static const bool trace_always = trace_live && trace_live_env[0] == '2';  // =2: first 40 calls, then one in 20000
    static int trace_always_count = 0;
    if (!traced.empty() && traced.count(vaddr) && trace_live) {
        RecompFunc tf = nullptr;
        if (vaddr - kFlatBase < kFlatSize) tf = g_flat[(vaddr - kFlatBase) >> 2];
        else if (vaddr - kFlat2Base < kFlat2Size) tf = g_flat2[(vaddr - kFlat2Base) >> 2];
        // =3: only calls whose pointed-to floats (r3..r6) contain a NaN, with the guest back chain
        bool nan_arg = false;
        if (trace_live_env[0] == '3') {
            for (int k = 3; k <= 6 && !nan_arg; ++k)
                if (ctx.r[k] >= 0x80000000u && mem.translate(ctx.r[k], 16))
                    for (uint32_t w = 0; w < 16; w += 4) {
                        const float v = mem.read_f32(ctx.r[k] + w);
                        if (!std::isfinite(v)) nan_arg = true;
                    }
        }
        static int nan_arg_count = 0;
        if (nan_arg && nan_arg_count++ < 30) {
            std::printf("  [nan-arg %08X] chain:", vaddr);
            uint32_t sp = ctx.r[1];
            for (int k = 0; k < 12 && mem.translate(sp, 8); ++k) {
                const uint32_t prev = mem.read32(sp);
                if (!mem.translate(prev + 4, 4) || prev <= sp) break;
                std::printf(" %08X", mem.read32(prev + 4));
                sp = prev;
            }
            std::printf("\n");
        }
        if (tf && (nan_arg ? nan_arg_count <= 30
                           : trace_live_env[0] != '3' &&
                                 (trace_always ? (++trace_always_count < 40 || trace_always_count % 20000 == 0)
                                               : gx::live_trace_active()))) {
            std::printf("  [fn %08X] lr=%08X r3=%08X r4=%08X r5=%08X r6=%08X r7=%08X f1=%g f2=%g f3=%g f4=%g", vaddr, ctx.lr,
                        ctx.r[3], ctx.r[4], ctx.r[5], ctx.r[6], ctx.r[7], ctx.f[1], ctx.f[2], ctx.f[3], ctx.f[4]);
            for (int k = 3; k <= 6; ++k)
                if (mem.translate(ctx.r[k], 16) && ctx.r[k] >= 0x80000000u)
                    std::printf(" *r%d(%g %g %g %g)", k, mem.read_f32(ctx.r[k]), mem.read_f32(ctx.r[k] + 4),
                                mem.read_f32(ctx.r[k] + 8), mem.read_f32(ctx.r[k] + 12));
            std::printf("\n");
            const uint32_t out3 = ctx.r[3];
            tf(ctx, mem);
            std::printf("  [ret %08X] r3=%08X f1=%g", vaddr, ctx.r[3], ctx.f[1]);
            if (mem.translate(out3, 48) && out3 >= 0x80000000u) {
                std::printf(" out*r3:");
                for (int k = 0; k < 12; ++k) std::printf(" %.4g", mem.read_f32(out3 + uint32_t(k) * 4));
            }
            std::printf("\n");
            return;
        }
    } else if (!traced.empty() && traced.count(vaddr)) {
        std::printf("  [call 0x%08X] lr=0x%08X r3=0x%08X r4=0x%08X r5=0x%08X r6=0x%08X f1=%g f2=%g f3=%g f4=%g f5=%g f6=%g\n",
                    vaddr, ctx.lr, ctx.r[3], ctx.r[4], ctx.r[5], ctx.r[6], ctx.f[1], ctx.f[2], ctx.f[3], ctx.f[4],
                    ctx.f[5], ctx.f[6]);
        if (mem.translate(ctx.r[3], 4)) {
            const uint32_t vt = mem.read32(ctx.r[3]);
            std::printf("      *r3=0x%08X", vt);
            if (mem.translate(vt, 256)) std::printf(" vt[+28]=0x%08X vt[+72]=0x%08X vt[+208]=0x%08X", mem.read32(vt + 28),
                                                    mem.read32(vt + 72), mem.read32(vt + 208));
            std::printf("\n");
        }
        if (const char* str = reinterpret_cast<const char*>(mem.translate(ctx.r[3], 4)); str && str[0] >= 0x20 &&
            str[0] < 0x7F) {
            std::printf("      r3 -> \"%.80s\"\n", str);
        }
    }

    RecompFunc fn = nullptr;
    if (vaddr - kFlatBase < kFlatSize) {
        fn = g_flat[(vaddr - kFlatBase) >> 2];
    } else if (vaddr - kFlat2Base < kFlat2Size) {
        fn = g_flat2[(vaddr - kFlat2Base) >> 2];
    } else if (auto it = dispatch_table().find(vaddr); it != dispatch_table().end()) {
        fn = it->second;
    }
    // SWA_CHECK_ABI=1: report functions that return with a callee-saved register (r1, r14-r31) changed
    static const bool check_abi = std::getenv("SWA_CHECK_ABI") != nullptr;
    // SWA_WATCH=0xADDR: report the (innermost) function after which the word at ADDR changed
    static const uint32_t watch = env_u32("SWA_WATCH", 0u);
    static uint32_t watch_last = 0;
    if (fn && watch && !check_abi) {
        fn(ctx, mem);
        if (mem.translate(watch, 4)) {
            const uint32_t now = mem.read32(watch);
            if (now != watch_last) {
                std::printf("  [WATCH] 0x%08X: 0x%08X -> 0x%08X after 0x%08X (r3=0x%08X)\n", watch, watch_last, now, vaddr,
                            ctx.r[3]);
                watch_last = now;
            }
        }
        return;
    }
    if (fn && check_abi && !(vaddr >= 0x80416444u && vaddr <= 0x8041656Cu)) {
        std::array<uint32_t, 19> saved;
        saved[0] = ctx.r[1];
        for (int i = 14; i < 32; ++i) saved[size_t(i - 13)] = ctx.r[size_t(i)];
        try {
            fn(ctx, mem);
        } catch (...) {
            std::cerr << "  [Backtrace] at 0x" << std::hex << vaddr << " (lr=0x" << ctx.lr << ", r1=0x" << ctx.r[1]
                      << ", r3=0x" << ctx.r[3] << ", r12=0x" << ctx.r[12] << ", r30=0x" << ctx.r[30] << ", r31=0x"
                      << ctx.r[31] << ")\n" << std::dec;
            throw;
        }
        static std::unordered_set<uint32_t> reported;
        bool bad = ctx.r[1] != saved[0];
        for (int i = 14; i < 32 && !bad; ++i) bad = ctx.r[size_t(i)] != saved[size_t(i - 13)];
        if (bad && reported.insert(vaddr).second) {
            std::printf("  [ABI] 0x%08X (lr=0x%08X) clobbered:", vaddr, ctx.lr);
            if (ctx.r[1] != saved[0]) std::printf(" r1 %08X->%08X", saved[0], ctx.r[1]);
            for (int i = 14; i < 32; ++i)
                if (ctx.r[size_t(i)] != saved[size_t(i - 13)]) std::printf(" r%d %08X->%08X", i, saved[size_t(i - 13)], ctx.r[size_t(i)]);
            std::printf("\n");
        }
        return;
    }
    if (fn && !trace_enabled()) {
        try {
            fn(ctx, mem);
        } catch (...) {
            std::cerr << "  [Backtrace] at 0x" << std::hex << vaddr << " (lr=0x" << ctx.lr << ", r1=0x" << ctx.r[1]
                      << ", r3=0x" << ctx.r[3] << ", r12=0x" << ctx.r[12] << ", r30=0x" << ctx.r[30] << ", r31=0x"
                      << ctx.r[31] << ")\n" << std::dec;
            throw;
        }
        return;
    }
    if (fn) {
        static const uint32_t trace_lo = env_u32("SWA_TRACE_LO", 0x80026860u);
        static const uint32_t trace_hi = env_u32("SWA_TRACE_HI", 0x80028000u);
        if (trace_enabled() && vaddr == 0x803ED7C8u) {
            std::cout << "  [OSCreateThread] thread=0x" << std::hex << ctx.r[3] << " entry=0x" << ctx.r[4]
                      << " arg=0x" << ctx.r[5] << " stack=0x" << ctx.r[6] << " size=0x" << ctx.r[7]
                      << std::dec << " prio=" << ctx.r[8] << "\n";
        }
        if (trace_enabled() && vaddr >= trace_lo && vaddr <= trace_hi) {
            std::cout << std::string(call_stack.size() * 2, ' ') << "-> call 0x" << std::hex << vaddr
                      << " (r3=0x" << ctx.r[3] << ")\n" << std::dec;
        }
        call_stack.push_back(vaddr);
        const uint32_t saved_r1 = ctx.r[1];
        try {
            fn(ctx, mem);
        } catch (...) {
            std::cerr << "  [Backtrace] at 0x" << std::hex << vaddr << " (lr=0x" << ctx.lr
                      << ", r1=0x" << ctx.r[1] << ", r31=0x" << ctx.r[31] << ")\n" << std::dec;
            call_stack.pop_back();
            throw;
        }
        if (trace_enabled() && ctx.r[1] != saved_r1 && !(vaddr >= 0x80416444u && vaddr <= 0x8041656Cu)) {
            std::cout << "  [STACK MISMATCH] 0x" << std::hex << vaddr << " changed r1: 0x"
                      << saved_r1 << " -> 0x" << ctx.r[1] << std::dec << "\n";
        }
        call_stack.pop_back();
        return;
    }
    if (rso_try_register(mem, vaddr)) {
        swa_call(ctx, mem, vaddr);
        return;
    }
    const bool first_miss = logged_stubs.insert(vaddr).second;
    if (first_miss) {
        // Picked up by tools/ppc_lifter.py on the next lift
        const char* path = std::getenv("SWA_MISSING_LOG");
        std::ofstream(path ? path : "analysis/runtime_missing.txt", std::ios::app)
            << std::hex << "0x" << vaddr << "\n";
    }
    if (trace_enabled() || first_miss) {
        std::cout << "  [HLE stub] unimplemented call to 0x" << std::hex << std::setw(8)
                  << std::setfill('0') << vaddr << " (r3=0x" << ctx.r[3] << ", lr=0x" << ctx.lr << ")\n"
                  << std::dec;
    }
}
}  // namespace

}  // namespace swa
