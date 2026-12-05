#include "gx.hpp"

#include "gx_gl.hpp"
#include "os_sched.hpp"
#include "sdk_hle.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <mutex>
#include <thread>
#include <set>
#include <string>
#include <vector>

namespace swa::gx {

namespace {

constexpr uint32_t kPipeAddr = 0xCC008000u;
constexpr uint32_t kIrqPeToken = 18u, kIrqPeFinish = 19u;

std::vector<uint8_t> g_fifo;  // GP side: owned by the GX thread (or the guest in SWA_GX_SYNC mode)
size_t g_read = 0;
bool g_processing = false;

// The GP runs on its own host thread, like the real GPU: the guest appends gather-pipe bytes to
// g_stage and hands them over at scheduler sync points; the GX thread decodes and renders them.
std::vector<uint8_t> g_stage;  // CPU side: only the baton holder touches it
std::vector<uint8_t> g_queue;  // handed over, guarded by g_queue_mutex
std::mutex g_queue_mutex;
std::condition_variable g_queue_cv;
bool g_threaded = false;
constexpr size_t kStageKick = 64u << 10, kQueueMax = 4u << 20;  // the CPU stalls past kQueueMax, as on a full FIFO

uint32_t g_cp[256];
uint32_t g_bp[256];
uint32_t g_bp_mask = 0xFFFFFFu;
uint32_t g_xf[0x1100];  // XF memory 0x0000-0x0FFF and registers 0x1000-0x10FF
std::array<std::array<float, 4>, 4> g_tev_regs{};
std::array<std::array<float, 4>, 4> g_konst{};
uint64_t g_draws = 0;
uint64_t g_frames = 0;
uint64_t g_trace_live_frame = ~0ULL;  // frame selected through a "trace_request" file
bool tracing_frame(long env_frame) { return long(g_frames) == env_frame || g_frames == g_trace_live_frame; }
// Last commands/draws kept raw (formatted only when a desync is reported)
struct RecentCmd {
    size_t pos;
    int depth, len;
    uint8_t bytes[10];
};
struct RecentDraw {
    uint8_t cmd;
    int depth;
    uint32_t count, vsize, vcd_lo, vcd_hi, vat_a, vat_b, vat_c;
};
RecentCmd g_recent_cmds[12];
RecentDraw g_recent[6];

bool trace() {
    static const bool on = [] {
        const char* e = std::getenv("SWA_TRACE_GX");
        return e && e[0] == '1';
    }();
    return on;
}

void log_once(uint32_t key, const char* what) {
    static std::set<uint32_t> seen;
    if (seen.insert(key).second) std::cout << "  [GX] " << what << " 0x" << std::hex << (key & 0xFFFF) << std::dec << "\n";
}

inline uint32_t be16(const uint8_t* p) { return (uint32_t(p[0]) << 8) | p[1]; }
inline uint32_t be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }
inline float xf_float(uint32_t addr) { return std::bit_cast<float>(g_xf[addr]); }
inline uint32_t to_virtual(uint32_t phys) { return (phys & 0x3FFFFFFFu) | 0x80000000u; }

// ---------------------------------------------------------------------------------------------
// Register writes

void cp_write(uint8_t reg, uint32_t v) { g_cp[reg] = v; }

void xf_write(uint32_t addr, uint32_t v) {
    if (addr < 0x1100u) g_xf[addr] = v;
}

void raise(WiiMemory&, uint32_t irq) {
    sched_post_interrupt([irq](PPCContext& ctx, WiiMemory& m) {
        const uint32_t table = m.read32(0x8086F690u);
        const uint32_t handler = table ? m.read32(table + irq * 4u) : 0u;
        if (!handler) return;
        ctx.r[3] = irq;
        ctx.r[4] = m.read32(0x800000D4u);
        swa_call(ctx, m, handler);
    });
}

float s11(uint32_t v) {
    int32_t x = int32_t(v & 0x7FFu);
    if (x & 0x400) x -= 0x800;
    return float(x) / 255.0f;
}

void efb_copy(WiiMemory& mem, uint32_t cmd) {
    gxgl::CopyParams cp{};
    cp.src_x = int(g_bp[0x49] & 0x3FF);
    cp.src_y = int((g_bp[0x49] >> 10) & 0x3FF);
    cp.width = int(g_bp[0x4A] & 0x3FF) + 1;
    cp.height = int((g_bp[0x4A] >> 10) & 0x3FF) + 1;
    cp.dest_addr = to_virtual((g_bp[0x4B] & 0xFFFFFFu) << 5);
    cp.to_xfb = (cmd >> 14) & 1;
    cp.clear = (cmd >> 11) & 1;
    cp.half_scale = (cmd >> 9) & 1;
    cp.clear_ar = g_bp[0x4F];
    cp.clear_gb = g_bp[0x50];
    cp.clear_z = g_bp[0x51];
    cp.color_update = (g_bp[0x41] >> 3) & 1;
    cp.alpha_update = (g_bp[0x41] >> 4) & 1;
    cp.z_update = (g_bp[0x40] >> 4) & 1;
    if (trace()) {
        std::cout << "  [GX] EFB copy " << cp.width << "x" << cp.height << (cp.to_xfb ? " -> XFB" : " -> tex 0x")
                  << std::hex << (cp.to_xfb ? 0u : cp.dest_addr) << std::dec << (cp.clear ? " +clear" : "")
                  << " (" << g_draws << " draws)\n";
    }
    gxgl::efb_copy(mem, cp);
    if (cp.to_xfb) {
        if (g_frames == g_trace_live_frame) std::printf("  [trace] frame %llu: %llu draws\n", (unsigned long long)g_frames, (unsigned long long)g_draws);
        if (std::FILE* req = std::fopen("trace_request", "r")) {
            std::fclose(req);
            std::remove("trace_request");
            g_trace_live_frame = g_frames + 1;
        }
        g_draws = 0;
        ++g_frames;
        if (!gxgl::pump_events()) {
            std::cout << "[GX] window closed\n";
            // guest threads are still running: skip static destructors (std::exit aborts on them)
            std::fflush(nullptr);
            std::_Exit(0);
        }
    }
}

void bp_write(WiiMemory& mem, uint32_t v) {
    const uint8_t reg = uint8_t(v >> 24);
    uint32_t val = v & 0xFFFFFFu;
    if (reg != 0xFE) {
        val = (g_bp[reg] & ~g_bp_mask) | (val & g_bp_mask);
        g_bp_mask = 0xFFFFFFu;
    }
    g_bp[reg] = val;
    switch (reg) {
        case 0xFE:
            g_bp_mask = val;
            break;
        case 0x45:  // PE_DONE: draw done
            raise(mem, kIrqPeFinish);
            break;
        case 0x47:  // PE_TOKEN
        case 0x48:  // PE_TOKEN_INT
            mem.write16(0xCC00100Eu, uint16_t(val));
            if (reg == 0x48) raise(mem, kIrqPeToken);
            break;
        case 0x52:
            efb_copy(mem, val);
            break;
        case 0x65: {  // LOADTLUT1: tmem offset, count of 16-entry blocks
            const uint32_t src = to_virtual((g_bp[0x64] & 0xFFFFFFu) << 5);
            gxgl::load_tlut(mem, src, (val & 0x3FF) << 9, ((val >> 10) & 0x7FF) * 32u);
            break;
        }
        case 0xE0: case 0xE2: case 0xE4: case 0xE6: {  // TEV reg / konst: R, A
            auto& r = (val >> 23) & 1 ? g_konst[(reg - 0xE0) / 2] : g_tev_regs[(reg - 0xE0) / 2];
            if ((val >> 23) & 1) {
                r[0] = float(val & 0xFF) / 255.0f;
                r[3] = float((val >> 12) & 0xFF) / 255.0f;
            } else {
                r[0] = s11(val);
                r[3] = s11(val >> 12);
            }
            break;
        }
        case 0xE1: case 0xE3: case 0xE5: case 0xE7: {  // B, G
            auto& r = (val >> 23) & 1 ? g_konst[(reg - 0xE1) / 2] : g_tev_regs[(reg - 0xE1) / 2];
            if ((val >> 23) & 1) {
                r[2] = float(val & 0xFF) / 255.0f;
                r[1] = float((val >> 12) & 0xFF) / 255.0f;
            } else {
                r[2] = s11(val);
                r[1] = s11(val >> 12);
            }
            break;
        }
        default:
            break;
    }
}

// ---------------------------------------------------------------------------------------------
// Vertex decoding

enum Attr { kPnMtx, kTexMtx0, kPos = 9, kNrm, kCol0, kCol1, kTex0 };

uint32_t attr_mode(int attr) {
    const uint32_t lo = g_cp[0x50], hi = g_cp[0x60];
    if (attr == kPnMtx) return lo & 1;
    if (attr < kPos) return (lo >> attr) & 1;
    if (attr <= kCol1) return (lo >> (9 + (attr - kPos) * 2)) & 3;
    return (hi >> ((attr - kTex0) * 2)) & 3;
}

struct CompFmt {
    uint32_t cnt, fmt, shift;
};

CompFmt attr_fmt(int vat, int attr) {
    const uint32_t a = g_cp[0x70 + vat], b = g_cp[0x80 + vat], c = g_cp[0x90 + vat];
    switch (attr) {
        case kPos: return {a & 1, (a >> 1) & 7, (a >> 4) & 31};
        case kNrm: return {(a >> 9) & 1, (a >> 10) & 7, 0};
        case kCol0: return {(a >> 13) & 1, (a >> 14) & 7, 0};
        case kCol1: return {(a >> 17) & 1, (a >> 18) & 7, 0};
        case kTex0: return {(a >> 21) & 1, (a >> 22) & 7, (a >> 25) & 31};
        case kTex0 + 1: return {b & 1, (b >> 1) & 7, (b >> 4) & 31};
        case kTex0 + 2: return {(b >> 9) & 1, (b >> 10) & 7, (b >> 13) & 31};
        case kTex0 + 3: return {(b >> 18) & 1, (b >> 19) & 7, (b >> 22) & 31};
        case kTex0 + 4: return {(b >> 27) & 1, (b >> 28) & 7, c & 31};
        case kTex0 + 5: return {(c >> 5) & 1, (c >> 6) & 7, (c >> 9) & 31};
        case kTex0 + 6: return {(c >> 14) & 1, (c >> 15) & 7, (c >> 18) & 31};
        default: return {(c >> 23) & 1, (c >> 24) & 7, (c >> 27) & 31};
    }
}

uint32_t comp_size(uint32_t fmt) { return fmt <= 1 ? 1 : fmt <= 3 ? 2 : 4; }
uint32_t color_size(uint32_t fmt) {
    static const uint32_t sizes[8] = {2, 3, 4, 2, 3, 4, 4, 4};
    return sizes[fmt & 7];
}
uint32_t num_comps(int attr, const CompFmt& f) {
    if (attr == kPos) return f.cnt ? 3 : 2;
    if (attr == kNrm) return f.cnt ? 9 : 3;
    return f.cnt ? 2 : 1;  // texture coordinates
}

uint32_t direct_size(int vat, int attr) {
    const CompFmt f = attr_fmt(vat, attr);
    if (attr == kCol0 || attr == kCol1) return color_size(f.fmt);
    return num_comps(attr, f) * comp_size(f.fmt);
}

uint32_t vertex_size(int vat) {
    uint32_t size = 0;
    for (int a = kPnMtx; a < kPos; ++a) size += attr_mode(a);
    const bool nrm_idx3 = (g_cp[0x70 + vat] >> 31) & 1;
    for (int a = kPos; a <= kTex0 + 7; ++a) {
        const uint32_t m = attr_mode(a);
        if (m == 1) size += direct_size(vat, a);
        else if (m >= 2) {
            uint32_t n = m == 2 ? 1 : 2;
            if (a == kNrm && nrm_idx3 && attr_fmt(vat, kNrm).cnt) n *= 3;
            size += n;
        }
    }
    return size;
}

float read_comp(const uint8_t* p, uint32_t fmt, uint32_t shift) {
    const float scale = 1.0f / float(1u << shift);
    switch (fmt) {
        case 0: return float(p[0]) * scale;
        case 1: return float(int8_t(p[0])) * scale;
        case 2: return float(be16(p)) * scale;
        case 3: return float(int16_t(be16(p))) * scale;
        default: return std::bit_cast<float>(be32(p));
    }
}

void read_color(const uint8_t* p, uint32_t fmt, float out[4]) {
    uint32_t r = 255, g = 255, b = 255, a = 255;
    switch (fmt) {
        case 0: { const uint32_t v = be16(p); r = ((v >> 11) & 31) * 255 / 31; g = ((v >> 5) & 63) * 255 / 63; b = (v & 31) * 255 / 31; break; }
        case 1: case 2: r = p[0]; g = p[1]; b = p[2]; break;
        case 3: { const uint32_t v = be16(p); r = ((v >> 12) & 15) * 17; g = ((v >> 8) & 15) * 17; b = ((v >> 4) & 15) * 17; a = (v & 15) * 17; break; }
        case 4: { const uint32_t v = (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2];
                  r = ((v >> 18) & 63) * 255 / 63; g = ((v >> 12) & 63) * 255 / 63; b = ((v >> 6) & 63) * 255 / 63; a = (v & 63) * 255 / 63; break; }
        default: r = p[0]; g = p[1]; b = p[2]; a = p[3]; break;
    }
    out[0] = r / 255.0f; out[1] = g / 255.0f; out[2] = b / 255.0f; out[3] = a / 255.0f;
}

struct RawVertex {
    uint32_t pn_mtx;
    uint32_t tex_mtx[8];
    float pos[3];
    float nrm[3];
    bool has_nrm;
    float col[2][4];
    bool has_col[2];
    float tc[8][2];
};

// Set by decode_vertex when the position index is all ones: the hardware drops that vertex (as Dolphin does)
bool g_skip_vertex = false;

const uint8_t* attr_ptr(WiiMemory& mem, int attr, const uint8_t*& p, uint32_t mode, uint32_t size, int sub = 0) {
    if (mode == 1) {
        const uint8_t* r = p;
        p += size;
        return r;
    }
    const uint32_t idx = mode == 2 ? p[0] : be16(p);
    p += mode == 2 ? 1 : 2;
    if (attr == kPos && idx == (mode == 2 ? 0xFFu : 0xFFFFu)) g_skip_vertex = true;
    const int array = attr == kPos ? 0 : attr == kNrm ? 1 : attr == kCol0 ? 2 : attr == kCol1 ? 3 : 4 + (attr - kTex0);
    const uint32_t base = to_virtual(g_cp[0xA0 + array]);
    const uint32_t stride = g_cp[0xB0 + array] & 0xFF;
    return mem.translate(base + idx * stride + uint32_t(sub), size);
}

RawVertex decode_vertex(WiiMemory& mem, int vat, const uint8_t*& p) {
    RawVertex v{};
    // Default matrices come from the XF matrix index registers (0x1018/0x1019), like the transform unit
    // does: the SDK also mirrors them into CP 0x30/0x40, but display lists may load only the XF copy.
    const uint32_t mi_a = g_xf[0x1018], mi_b = g_xf[0x1019];
    v.pn_mtx = mi_a & 63;
    for (int i = 0; i < 8; ++i) v.tex_mtx[i] = i < 4 ? (mi_a >> (6 + i * 6)) & 63 : (mi_b >> ((i - 4) * 6)) & 63;
    if (attr_mode(kPnMtx)) v.pn_mtx = *p++ & 63;
    for (int i = 0; i < 8; ++i)
        if (attr_mode(kTexMtx0 + i)) v.tex_mtx[i] = *p++ & 63;

    for (int a = kPos; a <= kTex0 + 7; ++a) {
        const uint32_t mode = attr_mode(a);
        if (!mode) continue;
        const CompFmt f = attr_fmt(vat, a);
        if (a == kCol0 || a == kCol1) {
            const uint8_t* d = attr_ptr(mem, a, p, mode, color_size(f.fmt));
            if (d) read_color(d, f.fmt, v.col[a - kCol0]);
            v.has_col[a - kCol0] = true;
            continue;
        }
        const uint32_t n = num_comps(a, f), cs = comp_size(f.fmt);
        const uint32_t shift = a == kNrm ? (f.fmt == 1 ? 6 : f.fmt == 3 ? 14 : 0) : f.shift;
        if (a == kNrm && mode >= 2 && f.cnt && ((g_cp[0x70 + vat] >> 31) & 1)) {
            // NBT with three separate indices: only the normal is used
            const uint8_t* d = attr_ptr(mem, a, p, mode, 3 * cs);
            attr_ptr(mem, a, p, mode, 3 * cs, int(3 * cs));
            attr_ptr(mem, a, p, mode, 3 * cs, int(6 * cs));
            if (d) for (int c = 0; c < 3; ++c) v.nrm[c] = read_comp(d + c * cs, f.fmt, shift);
            v.has_nrm = true;
            continue;
        }
        const uint8_t* d = attr_ptr(mem, a, p, mode, n * cs);
        if (!d) continue;
        if (a == kPos) {
            for (uint32_t c = 0; c < n; ++c) v.pos[c] = read_comp(d + c * cs, f.fmt, shift);
        } else if (a == kNrm) {
            for (int c = 0; c < 3; ++c) v.nrm[c] = read_comp(d + c * cs, f.fmt, shift);
            v.has_nrm = true;
        } else {
            for (uint32_t c = 0; c < n; ++c) v.tc[a - kTex0][c] = read_comp(d + c * cs, f.fmt, shift);
        }
    }
    return v;
}

// ---------------------------------------------------------------------------------------------
// Transform & lighting

void mtx_row(uint32_t base, const float in[4], float* out, int rows) {
    for (int r = 0; r < rows; ++r) {
        const uint32_t a = base + uint32_t(r) * 4u;
        out[r] = xf_float(a) * in[0] + xf_float(a + 1) * in[1] + xf_float(a + 2) * in[2] + xf_float(a + 3) * in[3];
    }
}

void unpack_rgba(uint32_t c, float out[4]) {
    out[0] = float((c >> 24) & 255) / 255.0f;
    out[1] = float((c >> 16) & 255) / 255.0f;
    out[2] = float((c >> 8) & 255) / 255.0f;
    out[3] = float(c & 255) / 255.0f;
}

float light_channel(uint32_t ctrl, int comp_lo, int comp_hi, const float pos[3], const float nrm[3], const float amb_in,
                    const float mat_in, bool alpha) {
    if (!((ctrl >> 1) & 1)) return mat_in;
    float lit = amb_in;
    const uint32_t mask = ((ctrl >> 2) & 15) | (((ctrl >> 11) & 15) << 4);
    const uint32_t diffuse_fn = (ctrl >> 7) & 3;
    const bool atten = (ctrl >> 10) & 1, spot = (ctrl >> 9) & 1;
    for (int l = 0; l < 8; ++l) {
        if (!((mask >> l) & 1)) continue;
        const uint32_t base = 0x600u + uint32_t(l) * 16u;
        float color[4];
        unpack_rgba(g_xf[base + 3], color);
        const float lp[3] = {xf_float(base + 10), xf_float(base + 11), xf_float(base + 12)};
        const float ld[3] = {xf_float(base + 13), xf_float(base + 14), xf_float(base + 15)};
        float dir[3] = {lp[0] - pos[0], lp[1] - pos[1], lp[2] - pos[2]};
        const float dist2 = dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2];
        const float dist = std::sqrt(dist2);
        if (dist > 0) for (float& d : dir) d /= dist;
        float diff = 1.0f;
        if (diffuse_fn != 0) {
            diff = dir[0] * nrm[0] + dir[1] * nrm[1] + dir[2] * nrm[2];
            if (diffuse_fn == 2) diff = std::max(0.0f, diff);
        }
        float att = 1.0f;
        if (atten) {
            if (spot) {
                const float cosang = std::max(0.0f, -(dir[0] * ld[0] + dir[1] * ld[1] + dir[2] * ld[2]));
                const float a = std::max(0.0f, xf_float(base + 4) + xf_float(base + 5) * cosang + xf_float(base + 6) * cosang * cosang);
                const float k = xf_float(base + 7) + xf_float(base + 8) * dist + xf_float(base + 9) * dist2;
                att = k > 0 ? a / k : a;
            } else {
                const float ndh = std::max(0.0f, nrm[0] * ld[0] + nrm[1] * ld[1] + nrm[2] * ld[2]);
                const float a = std::max(0.0f, xf_float(base + 4) + xf_float(base + 5) * ndh + xf_float(base + 6) * ndh * ndh);
                const float k = xf_float(base + 7) + xf_float(base + 8) * ndh + xf_float(base + 9) * ndh * ndh;
                att = k > 0 ? a / k : a;
            }
        }
        for (int c = comp_lo; c <= comp_hi; ++c) (void)c;
        lit += color[alpha ? 3 : comp_lo] * diff * att;
    }
    return mat_in * std::clamp(lit, 0.0f, 1.0f);
}

gxgl::Vertex transform(const RawVertex& rv) {
    gxgl::Vertex out{};
    const float p4[4] = {rv.pos[0], rv.pos[1], rv.pos[2], 1.0f};
    float view[3];
    mtx_row(rv.pn_mtx * 4u, p4, view, 3);
    float nrm[3] = {0, 0, 1};
    if (rv.has_nrm) {
        const uint32_t nb = 0x400u + (rv.pn_mtx & 31u) * 3u;
        for (int r = 0; r < 3; ++r)
            nrm[r] = xf_float(nb + r * 3) * rv.nrm[0] + xf_float(nb + r * 3 + 1) * rv.nrm[1] + xf_float(nb + r * 3 + 2) * rv.nrm[2];
        const float len = std::sqrt(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
        if (len > 0) for (float& n : nrm) n /= len;
    }

    // Projection
    const float* pr = reinterpret_cast<const float*>(&g_xf[0x1020]);
    float clip[4];
    if (g_xf[0x1026] == 0) {  // perspective
        clip[0] = pr[0] * view[0] + pr[1] * view[2];
        clip[1] = pr[2] * view[1] + pr[3] * view[2];
        clip[2] = pr[4] * view[2] + pr[5];
        clip[3] = -view[2];
    } else {
        clip[0] = pr[0] * view[0] + pr[1];
        clip[1] = pr[2] * view[1] + pr[3];
        clip[2] = pr[4] * view[2] + pr[5];
        clip[3] = 1.0f;
    }
    // GX viewport folded into GL clip space (EFB-sized GL viewport)
    const float wd = xf_float(0x101A), ht = xf_float(0x101B), zr = xf_float(0x101C);
    const float xo = xf_float(0x101D) - float((g_bp[0x59] & 0x3FF) * 2);
    const float yo = xf_float(0x101E) - float(((g_bp[0x59] >> 10) & 0x3FF) * 2);
    const float zf = xf_float(0x101F);
    const float W = float(gxgl::kEfbWidth), H = float(gxgl::kEfbHeight);
    out.pos[0] = clip[0] * (2.0f * wd / W) + clip[3] * (2.0f * xo / W - 1.0f);
    out.pos[1] = clip[3] * (1.0f - 2.0f * yo / H) - clip[1] * (2.0f * ht / H);
    out.pos[2] = clip[2] * (2.0f * zr / 16777215.0f) + clip[3] * (2.0f * zf / 16777215.0f - 1.0f);
    out.pos[3] = clip[3];

    // Color channels
    for (int ch = 0; ch < 2; ++ch) {
        const uint32_t cctrl = g_xf[0x100E + ch], actrl = g_xf[0x1010 + ch];
        float mat[4], amb[4], vtx[4] = {1, 1, 1, 1};
        if (rv.has_col[ch]) std::memcpy(vtx, rv.col[ch], sizeof(vtx));
        else if (ch == 1 && rv.has_col[0]) std::memcpy(vtx, rv.col[0], sizeof(vtx));
        float matreg[4], ambreg[4];
        unpack_rgba(g_xf[0x100C + ch], matreg);
        unpack_rgba(g_xf[0x100A + ch], ambreg);
        for (int c = 0; c < 3; ++c) {
            mat[c] = (cctrl & 1) ? vtx[c] : matreg[c];
            amb[c] = ((cctrl >> 6) & 1) ? vtx[c] : ambreg[c];
        }
        mat[3] = (actrl & 1) ? vtx[3] : matreg[3];
        amb[3] = ((actrl >> 6) & 1) ? vtx[3] : ambreg[3];
        float* dst = ch == 0 ? out.col0 : out.col1;
        for (int c = 0; c < 3; ++c) dst[c] = light_channel(cctrl, c, c, view, nrm, amb[c], mat[c], false);
        dst[3] = light_channel(actrl, 3, 3, view, nrm, amb[3], mat[3], true);
    }
    if (g_xf[0x1009] == 0) {
        std::memset(out.col0, 0, sizeof(out.col0));
        std::memset(out.col1, 0, sizeof(out.col1));
    }

    // Texture coordinate generation
    const uint32_t ntex = g_xf[0x103F] & 15;
    for (uint32_t i = 0; i < 8; ++i) {
        float* t = out.tc[i];
        t[2] = 1.0f;
        if (i >= ntex) continue;
        const uint32_t cfg = g_xf[0x1040 + i];
        const bool stq = (cfg >> 1) & 1, abc1 = (cfg >> 2) & 1;
        const uint32_t type = (cfg >> 4) & 7, src = (cfg >> 7) & 31;
        float in[4] = {0, 0, 1, 1};
        if (src == 0) { in[0] = rv.pos[0]; in[1] = rv.pos[1]; in[2] = rv.pos[2]; }
        else if (src == 1) { in[0] = rv.nrm[0]; in[1] = rv.nrm[1]; in[2] = rv.nrm[2]; }
        else if (src >= 5 && src <= 12) { in[0] = rv.tc[src - 5][0]; in[1] = rv.tc[src - 5][1]; in[2] = 1.0f; }
        if (!abc1 && src >= 5) in[2] = 1.0f;
        if (type == 2 || type == 3) {  // SRTG from color channel
            const float* c = type == 2 ? out.col0 : out.col1;
            t[0] = c[0];
            t[1] = c[1];
            continue;
        }
        if (type == 1) {  // emboss: reuse the source coordinate
            const uint32_t s = (cfg >> 12) & 7;
            t[0] = out.tc[s][0];
            t[1] = out.tc[s][1];
            continue;
        }
        float r[3] = {0, 0, 1};
        mtx_row(rv.tex_mtx[i] * 4u, in, r, stq ? 3 : 2);
        if (!stq) r[2] = 1.0f;
        if (g_xf[0x1012] & 1) {  // dual texture transform
            const uint32_t post = g_xf[0x1050 + i];
            float q[4] = {r[0], r[1], r[2], 1.0f};
            if ((post >> 8) & 1) {
                const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
                if (len > 0) for (int c = 0; c < 3; ++c) q[c] /= len;
            }
            mtx_row(0x500u + (post & 63) * 4u, q, r, 3);
        }
        t[0] = r[0];
        t[1] = r[1];
        t[2] = r[2];
    }
    return out;
}

gxgl::DrawState draw_state() {
    gxgl::DrawState st;
    st.num_stages = int((g_bp[0x00] >> 10) & 15) + 1;
    for (int i = 0; i < 16; ++i) {
        auto& s = st.stages[size_t(i)];
        s[0] = g_bp[0xC0 + i * 2];
        s[1] = g_bp[0xC1 + i * 2];
        const uint32_t ord = (i & 1) ? (g_bp[0x28 + i / 2] >> 12) & 0xFFF : g_bp[0x28 + i / 2] & 0xFFF;
        s[2] = ord;
        const uint32_t ks = g_bp[0xF6 + i / 2];
        s[3] = (i & 1) ? (((ks >> 14) & 31) | (((ks >> 19) & 31) << 5)) : (((ks >> 4) & 31) | (((ks >> 9) & 31) << 5));
        if (i < st.num_stages && ((ord >> 6) & 1)) {
            const uint32_t m = ord & 7;
            auto& tb = st.tex[m];
            tb.used = true;
            const uint32_t o = m < 4 ? m : m - 4 + 0x20;
            tb.mode0 = g_bp[0x80 + o];
            tb.image0 = g_bp[0x88 + o];
            tb.image3 = g_bp[0x94 + o];
            tb.tlut = g_bp[0x98 + o];
        }
    }
    st.regs = g_tev_regs;
    st.konst = g_konst;
    for (int t = 0; t < 4; ++t) {
        const uint32_t a = g_bp[0xF6 + t * 2], b = g_bp[0xF7 + t * 2];
        st.swap[size_t(t)] = {a & 3, (a >> 2) & 3, b & 3, (b >> 2) & 3};
    }
    st.alpha_compare = g_bp[0xF3];
    st.blend = g_bp[0x41];
    st.zmode = g_bp[0x40];
    st.cull = (g_bp[0x00] >> 14) & 3;
    const int xoff = int(g_bp[0x59] & 0x3FF) * 2, yoff = int((g_bp[0x59] >> 10) & 0x3FF) * 2;
    st.scissor[0] = int((g_bp[0x20] >> 12) & 0x7FF) - xoff;
    st.scissor[1] = int(g_bp[0x20] & 0x7FF) - yoff;
    st.scissor[2] = int((g_bp[0x21] >> 12) & 0x7FF) - xoff + 1;
    st.scissor[3] = int(g_bp[0x21] & 0x7FF) - yoff + 1;
    return st;
}

void draw(WiiMemory& mem, uint8_t cmd, const uint8_t* p, uint32_t count) {
    const int vat = cmd & 7;
    const uint32_t prim = cmd & 0xF8;
    if (g_frames == g_trace_live_frame && count > 0) {  // matrix / raw vertex dump when the matrix slot changes
        static uint32_t last_mtx = ~0u, last_proj = ~0u;
        const uint8_t* q = p;
        const RawVertex rv = decode_vertex(mem, vat, q);
        if (rv.pn_mtx != last_mtx || g_xf[0x1020] != last_proj) {
            last_mtx = rv.pn_mtx;
            last_proj = g_xf[0x1020];
            std::printf("  [mtx %u] raw0(%.3f %.3f %.3f) posarr %08X/%u", rv.pn_mtx, rv.pos[0], rv.pos[1], rv.pos[2], g_cp[0xA0],
                        g_cp[0xB0] & 0xFF);
            for (uint32_t k = 0; k < 12; ++k) std::printf("%s%.4g", k % 4 ? " " : " | ", xf_float(rv.pn_mtx * 4u + k));
            std::printf(" | proj");
            for (uint32_t k = 0; k < 7; ++k) std::printf(" %.4g", k < 6 ? xf_float(0x1020 + k) : float(g_xf[0x1026]));
            std::printf("\n");
        }
    }
    // reused across draws: no allocation per primitive
    static std::vector<gxgl::Vertex> in, tris;
    in.resize(count);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < count; ++i) {
        g_skip_vertex = false;
        const gxgl::Vertex v = transform(decode_vertex(mem, vat, p));
        if (!g_skip_vertex) in[kept++] = v;
    }
    count = kept;
    tris.clear();
    const auto tri = [&](uint32_t a, uint32_t b, uint32_t c) {
        tris.push_back(in[a]);
        tris.push_back(in[b]);
        tris.push_back(in[c]);
    };
    switch (prim) {
        case 0x80: case 0x88:  // quads
            for (uint32_t i = 0; i + 3 < count; i += 4) {
                tri(i, i + 1, i + 2);
                tri(i, i + 2, i + 3);
            }
            break;
        case 0x90:
            tris.assign(in.begin(), in.begin() + (count - count % 3));
            break;
        case 0x98:  // strip
            for (uint32_t i = 2; i < count; ++i) {
                if (i & 1) tri(i - 1, i - 2, i);
                else tri(i - 2, i - 1, i);
            }
            break;
        case 0xA0:  // fan
            for (uint32_t i = 2; i < count; ++i) tri(0, i - 1, i);
            break;
        default:  // lines / points are not rendered yet
            log_once(prim, "primitive not rendered");
            return;
    }
    ++g_draws;
    static const long trace_frame = [] {
        const char* e = std::getenv("SWA_TRACE_DRAW_FRAME");
        return e ? std::atol(e) : -1L;
    }();
    if (g_frames == g_trace_live_frame) {  // compact per-draw line for "trace_request" captures
        int nan = 0, outside = 0;
        for (const auto& v : tris) {
            if (!std::isfinite(v.pos[0]) || !std::isfinite(v.pos[1]) || !std::isfinite(v.pos[2]) || !std::isfinite(v.pos[3])) ++nan;
            else if (std::fabs(v.pos[0]) > v.pos[3] || std::fabs(v.pos[1]) > v.pos[3] || v.pos[3] <= 0) ++outside;
        }
        const gxgl::DrawState st = draw_state();
        const auto& v = tris.empty() ? gxgl::Vertex{} : tris[0];
        std::printf("  [d%llu] p%02X n%u vat%d vcd%X/%X vatA%08X mtx%u proj%u st%d c0=%06X tex%06X bl%04X z%02X ac%06X tris%zu nan%d out%d v0(%.2f %.2f %.3f w%.2f) col(%.2f %.2f %.2f %.2f)\n",
                    (unsigned long long)g_draws, prim, count, vat, g_cp[0x50], g_cp[0x60], g_cp[0x70 + vat],
                    g_cp[0x30] & 63, g_xf[0x1026], st.num_stages, st.stages[0][0], st.tex[0].image0 >> 20 ? st.tex[0].image0 : 0u,
                    st.blend, st.zmode, st.alpha_compare, tris.size(), nan, outside, v.pos[0], v.pos[1], v.pos[2], v.pos[3],
                    v.col0[0], v.col0[1], v.col0[2], v.col0[3]);
    }
    if (trace_frame >= 0 && tracing_frame(trace_frame) && !tris.empty()) {
        const gxgl::DrawState st = draw_state();
        const auto& v = tris[0];
        std::printf("  [draw %llu] prim %02X n=%u vat=%d stages=%d c0=%06X a0=%06X ord=%03X tex0=%08X/%08X blend=%06X z=%06X acmp=%06X\n"
                    "     scissor(%d %d %d %d) v1 pos(%.3f %.3f %.5f) v2 pos(%.3f %.3f %.5f)\n"
                    "     v0 pos(%.3f %.3f %.3f %.3f) col0(%.2f %.2f %.2f %.2f) tc0(%.3f %.3f %.3f) raw pos mtx %u\n"
                    "     vp(%.1f %.1f %.1f %.1f %.1f %.1f) proj(%g %g %g %g %g %g type %u) numcol %u ntex %u cc0 %X ac0 %X\n",
                    (unsigned long long)g_draws, prim, count, vat, st.num_stages, st.stages[0][0], st.stages[0][1],
                    st.stages[0][2], st.tex[0].image0, st.tex[0].image3, st.blend, st.zmode, st.alpha_compare,
                    st.scissor[0], st.scissor[1], st.scissor[2], st.scissor[3], tris[1].pos[0], tris[1].pos[1],
                    tris[1].pos[2], tris[2].pos[0], tris[2].pos[1], tris[2].pos[2],
                    v.pos[0], v.pos[1], v.pos[2], v.pos[3], v.col0[0], v.col0[1], v.col0[2], v.col0[3], v.tc[0][0],
                    v.tc[0][1], v.tc[0][2], g_cp[0x30] & 63, xf_float(0x101A), xf_float(0x101B), xf_float(0x101C),
                    xf_float(0x101D), xf_float(0x101E), xf_float(0x101F), xf_float(0x1020), xf_float(0x1021),
                    xf_float(0x1022), xf_float(0x1023), xf_float(0x1024), xf_float(0x1025), g_xf[0x1026],
                    g_xf[0x1009], g_xf[0x103F], g_xf[0x100E], g_xf[0x1010]);
    }
    static const bool trace_multi = std::getenv("SWA_TRACE_TEV_CONFIGS") != nullptr;
    static std::set<std::string> seen_cfg;
    static std::string cfg_key;
    cfg_key.clear();
    if (trace_multi) {
        const gxgl::DrawState st = draw_state();
        for (int k = 0; k < st.num_stages; ++k) cfg_key += std::to_string(st.stages[k][0]) + "/" + std::to_string(st.stages[k][1]) + "/" + std::to_string(st.stages[k][2]) + ";";
    }
    if ((trace_multi && seen_cfg.insert(cfg_key).second) ||
        (trace_frame >= 0 && tracing_frame(trace_frame) && !tris.empty() && g_draws <= 3)) {
        std::printf("   [tev config, frame %llu]\n", (unsigned long long)g_frames);
        const gxgl::DrawState st = draw_state();
        for (int k = 0; k < st.num_stages; ++k)
            std::printf("     stage %d: cenv %06X aenv %06X ord %03X ksel %03X\n", k, st.stages[k][0], st.stages[k][1],
                        st.stages[k][2], st.stages[k][3]);
        for (int k = 0; k < 4; ++k)
            std::printf("     reg%d (%.3f %.3f %.3f %.3f) konst%d (%.3f %.3f %.3f %.3f)\n", k, st.regs[k][0], st.regs[k][1],
                        st.regs[k][2], st.regs[k][3], k, st.konst[k][0], st.konst[k][1], st.konst[k][2], st.konst[k][3]);
        for (int k = 0; k < 8; ++k)
            if (st.tex[k].used) std::printf("     tex%d image0 %06X mode0 %06X\n", k, st.tex[k].image0, st.tex[k].mode0);
    }
    if (!tris.empty()) gxgl::draw_triangles(mem, draw_state(), tris);
}

// Parses commands from p[0..n); returns how many bytes were consumed (stops at an incomplete one).
size_t run(WiiMemory& mem, const uint8_t* p, size_t n, int depth) {
    size_t i = 0;
    while (i < n) {
        const uint8_t cmd = p[i];
        const size_t left = n - i;
        if (cmd != 0x00) {
            static unsigned slot = 0;
            RecentCmd& rc = g_recent_cmds[slot++ % 12];
            rc.pos = i;
            rc.depth = depth;
            rc.len = int(left < 10 ? left : 10);
            std::memcpy(rc.bytes, p + i, size_t(rc.len));
        }
        if (cmd == 0x00 || cmd == 0x48 || cmd == 0x44) {
            i += 1;
        } else if (cmd == 0x08) {
            if (left < 6) break;
            cp_write(p[i + 1], be32(p + i + 2));
            if (g_frames == g_trace_live_frame) std::printf("  [cmd d%d] CP %02X = %08X\n", depth, p[i + 1], be32(p + i + 2));
            i += 6;
        } else if (cmd == 0x10) {
            if (left < 5) break;
            const uint32_t h = be32(p + i + 1);
            const uint32_t cnt = ((h >> 16) & 15) + 1, addr = h & 0xFFFF;
            if (left < 5 + cnt * 4) break;
            for (uint32_t k = 0; k < cnt; ++k) xf_write(addr + k, be32(p + i + 5 + k * 4));
            if (g_frames == g_trace_live_frame) std::printf("  [cmd d%d] XF %04X x%u first %.4g\n", depth, addr, cnt, xf_float(addr));
            i += 5 + cnt * 4;
        } else if (cmd == 0x20 || cmd == 0x28 || cmd == 0x30 || cmd == 0x38) {
            if (left < 5) break;
            const uint32_t v = be32(p + i + 1);
            const uint32_t array = 12 + (cmd - 0x20) / 8;
            const uint32_t index = v >> 16, size = ((v >> 12) & 15) + 1, addr = v & 0xFFF;
            const uint32_t src = to_virtual(g_cp[0xA0 + array]) + index * (g_cp[0xB0 + array] & 0xFF);
            for (uint32_t k = 0; k < size; ++k) {
                if (const uint8_t* d = mem.translate(src + k * 4, 4)) xf_write(addr + k, be32(d));
                else log_once(0x20000u | (src >> 16), "XF indexed load from an unmapped address, page");
            }
            if (g_frames == g_trace_live_frame) std::printf("  [cmd d%d] XFIDX %02X idx %u addr %03X x%u src %08X first %.4g\n", depth, cmd, index, addr, size, src, xf_float(addr));
            i += 5;
        } else if (cmd == 0x40) {
            if (left < 9) break;
            const uint32_t addr = to_virtual(be32(p + i + 1)), size = be32(p + i + 5);
            i += 9;
            if (g_frames == g_trace_live_frame) std::printf("  [cmd d%d] CALL_DL %08X size %u\n", depth, addr, size);
            if (const uint8_t* dl = mem.translate(addr, size); dl && depth < 4) run(mem, dl, size, depth + 1);
        } else if (cmd == 0x61) {
            if (left < 5) break;
            bp_write(mem, be32(p + i + 1));
            i += 5;
        } else if (cmd >= 0x80 && cmd < 0xC0) {
            if (left < 3) break;
            const uint32_t count = be16(p + i + 1);
            const size_t need = 3 + size_t(count) * vertex_size(cmd & 7);
            if (left < need) break;
            {
                static unsigned slot = 0;
                g_recent[slot++ % 6] = {cmd, depth, count, vertex_size(cmd & 7), g_cp[0x50], g_cp[0x60],
                                        g_cp[0x70 + (cmd & 7)], g_cp[0x80 + (cmd & 7)], g_cp[0x90 + (cmd & 7)]};
            }
            draw(mem, cmd, p + i + 3, count);
            i += need;
        } else {
            static bool dumped = false;
            if (!dumped) {
                dumped = true;
                std::cout << "  [GX] desync: unknown command 0x" << std::hex << int(cmd) << std::dec << " (depth " << depth
                          << "), recent draws:\n";
                for (const auto& r : g_recent)
                    std::printf("     draw %02X n=%u vsize=%u VCD %X/%X VAT %X/%X/%X dl=%d\n", r.cmd, r.count, r.vsize,
                                r.vcd_lo, r.vcd_hi, r.vat_a, r.vat_b, r.vat_c, r.depth);
                for (const auto& r : g_recent_cmds) {
                    std::printf("     cmd @%zu d%d:", r.pos, r.depth);
                    for (int j = 0; j < r.len; ++j) std::printf(" %02X", r.bytes[j]);
                    std::printf("\n");
                }
            }
            log_once(0x10000u | cmd, "unknown FIFO command");
            i += 1;
        }
    }
    return i;
}

// The write-gather pipe feeds the CPU FIFO described by the PI registers (base/end/write pointer).
// Normally that FIFO is the GP's, but GXBeginDisplayList points it at a memory buffer instead, and
// GXEndDisplayList measures the list from the write pointer: both must behave as on hardware.
constexpr uint32_t kPiFifoBase = 0xCC00300Cu, kPiFifoEnd = 0xCC003010u, kPiFifoWptr = 0xCC003014u;
constexpr uint32_t kCpFifoBaseLo = 0xCC000020u, kCpFifoBaseHi = 0xCC000022u;

void kick(WiiMemory& mem);

void pipe_write(WiiMemory& mem, uint32_t value, uint32_t size) {
    // SWA_PIPE_WATCH=0xVALUE: guest back chain of the code writing that word to the FIFO
    static const uint32_t pipe_watch = [] { const char* e = std::getenv("SWA_PIPE_WATCH"); return e ? uint32_t(std::strtoul(e, nullptr, 16)) : 0u; }();
    static int watch_hits = 0;
    if (pipe_watch && size == 4 && value == pipe_watch && watch_hits < 6 && g_current_ctx) {
        ++watch_hits;
        const PPCContext& c = *g_current_ctx;
        std::printf("  [pipe-watch] %08X written, lr=%08X chain:", value, c.lr);
        uint32_t sp = c.r[1];
        for (int k = 0; k < 14 && mem.translate(sp, 8); ++k) {
            const uint32_t prev = mem.read32(sp);
            if (!mem.translate(prev + 4, 4) || prev <= sp) break;
            std::printf(" %08X", mem.read32(prev + 4));
            sp = prev;
        }
        std::printf("\n");
    }
    // PI and CP registers are read straight from the MMIO block (this runs for every gather-pipe write)
    static WiiMemory* regs_mem = nullptr;
    static uint8_t *pi = nullptr, *cp = nullptr;
    if (regs_mem != &mem) {
        regs_mem = &mem;
        pi = mem.translate(kPiFifoBase, 12);
        cp = mem.translate(kCpFifoBaseLo, 4);
    }
    const uint32_t base = be32(pi) & 0x03FFFFE0u;
    const uint32_t end = be32(pi + 4) & 0x03FFFFE0u;
    const uint32_t wraw = be32(pi + 8);
    uint32_t wptr = wraw & 0x03FFFFFFu;
    if (base != 0u && end > base) {
        if (wptr + size < end) {
            if (uint8_t* d = mem.translate(to_virtual(wptr), size))
                for (uint32_t k = 0; k < size; ++k) d[k] = uint8_t(value >> ((size - 1 - k) * 8));
            wptr += size;
        } else {
            for (uint32_t k = 0; k < size; ++k) {
                if (uint8_t* d = mem.translate(to_virtual(wptr), 1)) *d = uint8_t(value >> ((size - 1 - k) * 8));
                if (++wptr >= end) wptr = base;
            }
        }
        uint8_t* reg = pi + 8;
        const uint32_t nv = (wraw & ~0x03FFFFFFu) | wptr;
        reg[0] = uint8_t(nv >> 24); reg[1] = uint8_t(nv >> 16); reg[2] = uint8_t(nv >> 8); reg[3] = uint8_t(nv);
        const uint32_t gp_base = ((uint32_t(be16(cp + 2)) << 16) | be16(cp)) & 0x03FFFFE0u;
        static const bool trace_fifo = std::getenv("SWA_TRACE_FIFO") != nullptr;
        if (trace_fifo) {
            static uint32_t seg_base = ~0u, seg_gp = ~0u, seg_bytes = 0, seg_start = 0, logged = 0;
            if (base != seg_base || gp_base != seg_gp) {
                if (logged < 4000)
                    std::printf("  [fifo] seg cpu %08X gp %08X start %08X bytes %u -> new cpu %08X gp %08X frame %llu\n", seg_base,
                                seg_gp, seg_start, seg_bytes, base, gp_base, (unsigned long long)g_frames);
                ++logged;
                seg_base = base;
                seg_gp = gp_base;
                seg_bytes = 0;
                seg_start = wptr;
            }
            seg_bytes += size;
        }
        if (gp_base != 0u && gp_base != base) return;  // building a display list: not for the GPU
    }
    const size_t at = g_stage.size();
    g_stage.resize(at + size);
    for (uint32_t k = 0; k < size; ++k) g_stage[at + k] = uint8_t(value >> ((size - 1 - k) * 8));
    // SWA_GX_EAGER=1 (with SWA_GX_SYNC=1): decode right after every write, so indexed matrix loads read
    // guest memory as soon as the command is issued (diagnosis of late palette reads)
    static const bool eager = std::getenv("SWA_GX_EAGER") != nullptr;
    if (eager || g_stage.size() >= kStageKick) kick(mem);
}

}  // namespace

void process(WiiMemory& mem) {
    if (g_processing || g_read == g_fifo.size()) return;
    g_processing = true;
    g_read += run(mem, g_fifo.data() + g_read, g_fifo.size() - g_read, 0);
    if (trace() && g_read < g_fifo.size()) {
        static size_t last_stuck = 0;
        if (g_read != last_stuck) {
            last_stuck = g_read;
            std::cout << "  [GX] FIFO waits on cmd 0x" << std::hex << int(g_fifo[g_read]) << std::dec << " with "
                      << (g_fifo.size() - g_read) << " bytes buffered";
            if (g_fifo[g_read] >= 0x80 && g_fifo[g_read] < 0xC0) {
                const int vat = g_fifo[g_read] & 7;
                std::cout << " (draw: count " << (g_read + 2 < g_fifo.size() ? be16(&g_fifo[g_read + 1]) : 0)
                          << ", vertex size " << vertex_size(vat) << ", VCD 0x" << std::hex << g_cp[0x50] << "/0x"
                          << g_cp[0x60] << " VAT 0x" << g_cp[0x70 + vat] << "/0x" << g_cp[0x80 + vat] << "/0x"
                          << g_cp[0x90 + vat] << std::dec << ")";
            }
            std::cout << "\n";
        }
    }
    if (g_read == g_fifo.size()) {
        g_fifo.clear();
        g_read = 0;
    } else if (g_read > (1u << 22)) {
        g_fifo.erase(g_fifo.begin(), g_fifo.begin() + std::ptrdiff_t(g_read));
        g_read = 0;
    }
    g_processing = false;
}

namespace {

void decode_pending(WiiMemory& mem, std::vector<uint8_t>& bytes) {
    g_fifo.insert(g_fifo.end(), bytes.begin(), bytes.end());
    bytes.clear();
    process(mem);
}

// Hands the staged gather-pipe bytes to the GP (scheduler sync hook)
void kick(WiiMemory& mem) {
    if (g_stage.empty()) return;
    if (!g_threaded) return decode_pending(mem, g_stage);
    {
        std::unique_lock lk(g_queue_mutex);
        g_queue_cv.wait(lk, [] { return g_queue.size() < kQueueMax; });
        g_queue.insert(g_queue.end(), g_stage.begin(), g_stage.end());
    }
    g_stage.clear();
    g_queue_cv.notify_all();
}

[[noreturn]] void gx_thread_main(WiiMemory* mem) {
    gxgl::acquire_context();
    std::vector<uint8_t> bytes;
    bytes.reserve(kQueueMax * 2);
    for (;;) {
        {
            std::unique_lock lk(g_queue_mutex);
            g_queue_cv.wait(lk, [] { return !g_queue.empty(); });
            bytes.swap(g_queue);
        }
        g_queue_cv.notify_all();  // room for the CPU again
        decode_pending(*mem, bytes);
    }
}

}  // namespace

bool live_trace_active() { return g_frames == g_trace_live_frame; }
unsigned long long frame_count() { return g_frames; }

void init(WiiMemory& mem) {
    g_fifo.reserve(1u << 23);
    g_bp[0x41] = 0x18;  // color/alpha update
    g_bp[0x40] = 0x17;
    gxgl::init();
    WiiMemory::pipe_hook = &pipe_write;
    g_stage.reserve(kStageKick * 2);
    sched_set_sync_hook(&kick);
    // SWA_GX_SYNC=1: decode on the guest threads at sync points (the old, single-threaded path)
    g_threaded = std::getenv("SWA_GX_SYNC") == nullptr;
    if (g_threaded) {
        gxgl::release_context();  // the GL context now belongs to the GX thread
        g_queue.reserve(kQueueMax * 2);
        std::thread(gx_thread_main, &mem).detach();
    } else {
        sched_set_switch_hook(&gxgl::release_context);
    }
    sched_set_speed_provider(&gxgl::turbo_speed);
}

}  // namespace swa::gx
