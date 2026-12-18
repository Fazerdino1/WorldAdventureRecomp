#include "gx_gl.hpp"

#include "discord_rpc.hpp"
#include "dynlib.hpp"
#include "freecam.hpp"
#include "gl_api.hpp"
#include "gx_post.hpp"
#include "input_remap.hpp"
#include "logger.hpp"
#include "memory.hpp"
#include "ui_graphics_menu.hpp"

#include <png.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <unordered_set>
#include <map>
#include <thread>
#include <unordered_map>

namespace swa::gxgl {

namespace {

// ---------------------------------------------------------------------------------------------
// SDL2 (dlopen'ed) and OpenGL 4.x core entry points (resolved through SDL_GL_GetProcAddress)

constexpr uint32_t SDL_INIT_VIDEO = 0x20u;
constexpr int SDL_WINDOWPOS_CENTERED = 0x2FFF0000;
constexpr uint32_t SDL_WINDOW_OPENGL = 0x2u, SDL_WINDOW_SHOWN = 0x4u, SDL_WINDOW_RESIZABLE = 0x20u;
constexpr uint32_t SDL_WINDOW_FULLSCREEN_DESKTOP = 0x1001u;
constexpr int SDL_GL_CONTEXT_MAJOR_VERSION = 17, SDL_GL_CONTEXT_MINOR_VERSION = 18, SDL_GL_CONTEXT_PROFILE_MASK = 21;
constexpr int SDL_GL_CONTEXT_PROFILE_CORE = 1, SDL_GL_DOUBLEBUFFER = 5;
constexpr uint32_t SDL_QUIT_EVENT = 0x100u, SDL_KEYDOWN_EVENT = 0x300u, SDL_MOUSEBUTTONDOWN_EVENT = 0x401u,
                   SDL_MOUSEWHEEL_EVENT = 0x403u;

struct Sdl {
    swa::DynLib lib;
    int (*Init)(uint32_t) = nullptr;
    void* (*CreateWindow)(const char*, int, int, int, int, uint32_t) = nullptr;
    int (*GL_SetAttribute)(int, int) = nullptr;
    void* (*GL_CreateContext)(void*) = nullptr;
    int (*GL_MakeCurrent)(void*, void*) = nullptr;
    void (*GL_SwapWindow)(void*) = nullptr;
    struct SdlDisplayMode {
        uint32_t format;
        int w;
        int h;
        int refresh_rate;
        void* driverdata;
    };
    int (*GL_SetSwapInterval)(int) = nullptr;
    int (*GL_GetSwapInterval)() = nullptr;
    int (*GetCurrentDisplayMode)(int, SdlDisplayMode*) = nullptr;
    int (*GetWindowDisplayIndex)(void*) = nullptr;
    void* (*GL_GetProcAddress)(const char*) = nullptr;
    void (*GL_GetDrawableSize)(void*, int*, int*) = nullptr;
    int (*PollEvent)(void*) = nullptr;
    const uint8_t* (*GetKeyboardState)(int*) = nullptr;
    const char* (*GetError)() = nullptr;
    int (*InitSubSystem)(uint32_t) = nullptr;
    int (*NumJoysticks)() = nullptr;
    int (*IsGameController)(int) = nullptr;
    void* (*GameControllerOpen)(int) = nullptr;
    void (*GameControllerClose)(void*) = nullptr;
    int (*GameControllerGetAttached)(void*) = nullptr;
    uint8_t (*GameControllerGetButton)(void*, int) = nullptr;
    int16_t (*GameControllerGetAxis)(void*, int) = nullptr;
    const char* (*GameControllerName)(void*) = nullptr;
    int (*GameControllerGetType)(void*) = nullptr;
    uint16_t (*GameControllerGetVendor)(void*) = nullptr;
    int (*GameControllerRumble)(void*, uint16_t, uint16_t, uint32_t) = nullptr;
    void (*SetWindowTitle)(void*, const char*) = nullptr;
    int (*SetWindowFullscreen)(void*, uint32_t) = nullptr;
    uint32_t (*GetMouseState)(int*, int*) = nullptr;
    void (*GetWindowSize)(void*, int*, int*) = nullptr;
    void* (*GetMouseFocus)() = nullptr;
} sdl;
void* g_pad = nullptr;

using glapi::gl;

void* g_window = nullptr;
void* g_context = nullptr;
std::thread::id g_context_thread;
bool g_ready = false;
bool g_failed = false;
bool g_quit = false;
int g_scale = 2;
int g_hud_scale = 2;
int g_fullscreen = 0;

enum ProgKind {
    PROG_FULL = 0,
    PROG_FULL_EZ = 1,
    PROG_NOIND = 2,
    PROG_NOIND_EZ = 3,
    PROG_NOIND_NF = 4,
    PROG_NOIND_EZ_NF = 5,
    PROG_FAST2 = 6,
    PROG_FAST2_EZ = 7,
    PROG_FAST2_NF = 8,
    PROG_FAST2_EZ_NF = 9,
    PROG_FAST1 = 10,
    PROG_FAST1_EZ = 11,
    PROG_FAST1_NF = 12,
    PROG_FAST1_EZ_NF = 13,
    PROG_COUNT = 14,
};
GLuint g_progs[PROG_COUNT] = {};
uint64_t g_perf_batches = 0;
uint64_t g_perf_tris = 0;
uint64_t g_frame_batches = 0;
uint64_t g_frame_tris = 0;
uint64_t g_perf_prog[PROG_COUNT] = {};

struct FrameDiag {
    uint32_t new_tex = 0;
    uint32_t hd_up = 0;
    uint32_t xbr_up = 0;
    uint32_t mip_up = 0;
    uint32_t efb_copies = 0;
    uint32_t msaa_resolves = 0;
    uint32_t vbo_wraps = 0;
    uint32_t evictions = 0;
};
FrameDiag g_fdiag{};
FrameDiag g_sdiag{};

struct SessionDiag {
    std::chrono::steady_clock::time_point start_tp = std::chrono::steady_clock::now();
    uint64_t gp_secs = 0;
    uint64_t gp_secs_ge59 = 0;
    double gp_fps_sum = 0.0;
    double gp_min_fps = 1e9;
    uint64_t peak_batches = 0;
    uint64_t peak_tris = 0;
    size_t peak_vram_bytes = 0;
    uint64_t spikes_total = 0;
    uint64_t spikes_dvd = 0;
    uint64_t spikes_guest = 0;
    uint64_t spikes_gpu = 0;
    uint64_t spikes_gx_cpu = 0;
    uint64_t spikes_tex = 0;
    uint64_t spikes_vbo = 0;
    uint64_t spikes_swap = 0;
    uint64_t spikes_other = 0;
    uint64_t gl_errors = 0;
    bool summary_logged = false;
};
SessionDiag g_session{};
constexpr int kNumVbos = 4;
constexpr size_t kVboCapacityVerts = 262144;
constexpr size_t kEboCapacityIdx = 786432;
GLuint g_vaos[kNumVbos] = {};
GLuint g_vbos[kNumVbos] = {};
GLuint g_ebos[kNumVbos] = {};
Vertex* g_vbo_mapped[kNumVbos] = {};
uint32_t* g_ebo_mapped[kNumVbos] = {};
GLsync g_vbo_fences[kNumVbos] = {};
int g_vbo_idx = 0;
bool g_vbo_allocated[kNumVbos] = {};
bool g_ebo_allocated[kNumVbos] = {};
bool g_has_s3tc = false;
constexpr GLenum kGlCompressedRgbaS3tcDxt1Ext = 0x83F1u;
constexpr GLenum kGlSampleAlphaToCoverage = 0x809Eu;
GLuint g_efb_fbo = 0, g_efb_color = 0, g_efb_depth = 0;
// MSAA: g_efb_fbo renders into multisampled renderbuffers, resolved into g_efb_color/g_efb_depth
// (attached to g_resolve_fbo) before anything reads the EFB. Without MSAA g_efb_fbo holds the textures.
GLuint g_resolve_fbo = 0, g_ms_color = 0, g_ms_depth = 0;
int g_samples = 1, g_max_samples = 1;
bool g_efb_msaa_attached = false;
bool g_efb_resolve_dirty = true;
bool g_efb_depth_resolved = false;
int g_efb_res_x0 = 0, g_efb_res_y0 = 0, g_efb_res_x1 = 0, g_efb_res_y1 = 0;
int g_cur_swap_interval = 1;
int g_tear_supported = -1;  // -1 untested, 0 unsupported, 1 supported
uint64_t g_frame_cpu_ns = 0;
std::chrono::steady_clock::time_point g_frame_first_draw_tp;
bool g_frame_has_draw_tp = false;
constexpr int kGpuQuerySlots = 4;
struct GpuFrameQuery {
    GLuint q[2] = {0, 0};
    int count = 0;
    bool pending = false;
};
GpuFrameQuery g_gpu_frames[kGpuQuerySlots] = {};
int g_gpu_q_idx = 0;
int g_gpu_q_part = 0;
bool g_gpu_q_active = false;
double g_last_gpu_ms = 0.0;
// Perspective projections of the frame with their triangle counts; the heaviest is the scene camera (SSAO)
struct ProjCandidate {
    post::SceneDepth p;
    size_t weight;
};
std::vector<ProjCandidate> g_proj_candidates;
post::SceneDepth g_proj_last;
GLuint g_copy_fbo = 0;
bool g_efb_hdr = false;
GLuint g_hud_fbo = 0, g_hud_color = 0, g_hud_depth = 0;
bool g_has_3d_draws = false, g_has_hud_draws = false;
struct Uniforms {
    GLint num_stages, stage, regs, konst, swap, alpha_cmp, tex, fog, fog_color, bump_str, cr_enable;
    GLint num_ind, iref, ind_ss, ind_mtx, ind_cmd, texsize;
} g_u[PROG_COUNT];
gfx::GfxConfig g_cfg;  // settings of the current frame
uint64_t g_cfg_version = 0;
GLfloat g_max_aniso = 1.0f;

uint8_t g_tmem[1u << 20];  // palettes loaded by LOADTLUT

// ---------------------------------------------------------------------------------------------

const char* kVertexShader = R"(#version 430 core
layout(location = 0) in vec4 a_pos;
layout(location = 1) in vec4 a_col0;
layout(location = 2) in vec4 a_col1;
layout(location = 3) in vec3 a_tc[8];
out vec4 v_col0;
out vec4 v_col1;
out vec3 v_tc[8];
void main() {
    gl_Position = a_pos;
    v_col0 = a_col0;
    v_col1 = a_col1;
    for (int i = 0; i < 8; ++i) v_tc[i] = a_tc[i];
}
)";

// TEV uber-shader: stages are interpreted from the raw BP register values
const char* kFragmentShader = R"(#version 430 core
#ifdef OPAQUE_EARLY_Z
layout(early_fragment_tests) in;
#endif
in vec4 v_col0;
in vec4 v_col1;
in vec3 v_tc[8];
out vec4 frag;
uniform int u_num_stages;
uniform uvec4 u_stage[16];
uniform vec4 u_regs[4];
uniform vec4 u_konst[4];
uniform uvec4 u_swap[4];
uniform uint u_alpha_cmp;
uniform sampler2D u_tex[8];
uniform int u_num_ind;
uniform uint u_iref;
uniform uint u_ind_ss[2];
uniform vec4 u_ind_mtx[6];  // rows (ma mc me | mb md mf) of the 3 matrices, w = scale exponent
uniform uint u_ind_cmd[16];
uniform vec2 u_texsize[8];  // GX size of each texmap (texel units of indirect offsets)
uniform uvec4 u_fog;  // A (float bits), C (float bits), B magnitude, B shift | proj << 5 | fsel << 6
uniform vec4 u_fog_color;
uniform float u_bump_str;
uniform int u_cr_enable;

vec4 swizzle(vec4 c, uvec4 s) {
    if (s == uvec4(0u, 1u, 2u, 3u)) return c;
    return vec4(c[s.x], c[s.y], c[s.z], c[s.w]);
}

vec4 sample_cr(sampler2D tex, vec2 uv) {
    vec2 ts = vec2(textureSize(tex, 0));
    vec2 uv_ts = uv * ts;
    vec2 fw = fwidth(uv_ts);
    float fw_thresh = ((u_cr_enable & 4) != 0) ? 0.70 : 0.40;
    if (max(fw.x, fw.y) >= fw_thresh || min(ts.x, ts.y) < 4.0) return texture(tex, uv);
    vec2 inv_ts = 1.0 / ts;
    vec2 p = uv_ts - 0.5;
    vec2 f = fract(p);
    vec2 fp = p - f;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;
    vec2 w0 = f2 - 0.5 * (f3 + f);
    vec2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    vec2 w3 = 0.5 * (f3 - f2);
    vec2 w2 = 1.0 - w0 - w1 - w3;
    vec2 w12 = w1 + w2;
    vec2 tc0 = (fp - 0.5) * inv_ts;
    vec2 tc12 = (fp + 0.5 + w2 / max(w12, vec2(1e-5))) * inv_ts;
    vec2 tc3 = (fp + 2.5) * inv_ts;
    vec4 s0 = textureLod(tex, vec2(tc12.x, tc0.y), 0.0);
    vec4 s1 = textureLod(tex, vec2(tc0.x,  tc12.y), 0.0);
    vec4 s2 = textureLod(tex, vec2(tc12.x, tc12.y), 0.0);
    vec4 s3 = textureLod(tex, vec2(tc3.x,  tc12.y), 0.0);
    vec4 s4 = textureLod(tex, vec2(tc12.x, tc3.y), 0.0);
    float cw0 = w12.x * w0.y;
    float cw1 = w0.x  * w12.y;
    float cw2 = w12.x * w12.y;
    float cw3 = w3.x  * w12.y;
    float cw4 = w12.x * w3.y;
    vec4 mn = min(s2, min(min(s0, s1), min(s3, s4)));
    vec4 mx = max(s2, max(max(s0, s1), max(s3, s4)));
    vec4 res = (s0 * cw0 + s1 * cw1 + s2 * cw2 + s3 * cw3 + s4 * cw4) / (cw0 + cw1 + cw2 + cw3 + cw4);
    return clamp(res, mn, mx);
}

vec4 sample_map_raw(uint map, vec2 st) {
    switch (map) {
        case 0u: return texture(u_tex[0], st);
        case 1u: return texture(u_tex[1], st);
        case 2u: return texture(u_tex[2], st);
        case 3u: return texture(u_tex[3], st);
        case 4u: return texture(u_tex[4], st);
        case 5u: return texture(u_tex[5], st);
        case 6u: return texture(u_tex[6], st);
        default: return texture(u_tex[7], st);
    }
}

vec4 sample_map(uint map, vec2 st) {
    if ((u_cr_enable & 1) == 0) return sample_map_raw(map, st);
    switch (map) {
        case 0u: return sample_cr(u_tex[0], st);
        case 1u: return sample_cr(u_tex[1], st);
        case 2u: return sample_cr(u_tex[2], st);
        case 3u: return sample_cr(u_tex[3], st);
        case 4u: return sample_cr(u_tex[4], st);
        case 5u: return sample_cr(u_tex[5], st);
        case 6u: return sample_cr(u_tex[6], st);
        default: return sample_cr(u_tex[7], st);
    }
}

vec3 konst_rgb(uint sel) {
    if (sel <= 7u) return vec3(float(8u - sel) / 8.0);
    if (sel >= 12u && sel <= 15u) return u_konst[sel - 12u].rgb;
    if (sel >= 16u) return vec3(u_konst[(sel - 16u) & 3u][(sel - 16u) >> 2]);
    return vec3(0.0);
}
float konst_a(uint sel) {
    if (sel <= 7u) return float(8u - sel) / 8.0;
    if (sel >= 16u) return u_konst[(sel - 16u) & 3u][(sel - 16u) >> 2];
    return 0.0;
}

bool alpha_test(uint comp, float a, float ref) {
    switch (comp) {
        case 0u: return false;
        case 1u: return a < ref;
        case 2u: return abs(a - ref) < 0.5 / 255.0;
        case 3u: return a <= ref + 0.5 / 255.0;
        case 4u: return a > ref;
        case 5u: return abs(a - ref) >= 0.5 / 255.0;
        case 6u: return a >= ref - 0.5 / 255.0;
        default: return true;
    }
}

const float kBias[4] = float[4](0.0, 0.5, -0.5, 0.0);
const float kScale[4] = float[4](1.0, 2.0, 4.0, 0.5);

vec2 proj_tc(uint n) {
    vec3 stq = v_tc[n];
    return stq.z != 0.0 ? stq.xy / stq.z : stq.xy;
}

vec3 tev_c_in(uint sel, vec4 R0, vec4 R1, vec4 R2, vec4 R3, vec4 tex, vec4 ras, uint ks) {
    switch (sel) {
        case 0u: return R0.rgb;
        case 1u: return vec3(R0.a);
        case 2u: return R1.rgb;
        case 3u: return vec3(R1.a);
        case 4u: return R2.rgb;
        case 5u: return vec3(R2.a);
        case 6u: return R3.rgb;
        case 7u: return vec3(R3.a);
        case 8u: return tex.rgb;
        case 9u: return vec3(tex.a);
        case 10u: return ras.rgb;
        case 11u: return vec3(ras.a);
        case 12u: return vec3(1.0);
        case 13u: return vec3(0.5);
        case 14u: return konst_rgb(ks & 31u);
        default: return vec3(0.0);
    }
}

float tev_a_in(uint sel, vec4 R0, vec4 R1, vec4 R2, vec4 R3, vec4 tex, vec4 ras, uint ks) {
    switch (sel) {
        case 0u: return R0.a;
        case 1u: return R1.a;
        case 2u: return R2.a;
        case 3u: return R3.a;
        case 4u: return tex.a;
        case 5u: return ras.a;
        case 6u: return konst_a((ks >> 5) & 31u);
        default: return 0.0;
    }
}

void main() {
    vec4 R0 = u_regs[0], R1 = u_regs[1], R2 = u_regs[2], R3 = u_regs[3];  // PREV, C0, C1, C2
#ifndef NO_INDIRECT
    // Indirect stages: one sample each, read as integers in (A, B, G) order like the hardware
    ivec3 ind[4];
    if (u_num_ind > 0) {
        for (int k = 0; k < 4; ++k) {
            if (k >= u_num_ind) { ind[k] = ivec3(0); continue; }
            uint ref = u_iref >> (6 * k);
            uint ss = u_ind_ss[k >> 1] >> (8 * (k & 1));
            vec2 st = proj_tc((ref >> 3) & 7u) / vec2(float(1u << (ss & 15u)), float(1u << ((ss >> 4) & 15u)));
            ind[k] = ivec3(round(sample_map_raw(ref & 7u, st).abg * 255.0));
        }
    }
    vec2 tevcoord = vec2(0.0);  // texel units, carried from stage to stage (fb_addprev)
#endif
    for (int i = 0; i < u_num_stages; ++i) {
        uvec4 s = u_stage[i];
        uint cenv = s.x, aenv = s.y, ord = s.z, ks = s.w;
        vec4 tex = vec4(1.0);
        bool need_tex = ((ord >> 6) & 1u) != 0u;
#ifndef NO_INDIRECT
        if (need_tex || u_num_ind > 0) {
            uint ic = u_num_ind > 0 ? u_ind_cmd[i] : 0u;
            vec2 st = proj_tc((ord >> 3) & 7u);
            if (ic != 0u) {
                vec2 size = u_texsize[ord & 7u];
                // IND_CMD: bt 0-1, fmt 2-3, bias 4-6, mtx 9-12, wrap S 13-15, wrap T 16-18, add prev 20
                vec2 t = st * size;
                uint sw = (ic >> 13) & 7u, tw = (ic >> 16) & 7u;
                if (sw == 6u) t.x = 0.0; else if (sw != 0u) t.x = mod(t.x, float(256u >> (sw - 1u)));
                if (tw == 6u) t.y = 0.0; else if (tw != 0u) t.y = mod(t.y, float(256u >> (tw - 1u)));
                uint fmt = (ic >> 2) & 3u;
                ivec3 c = ind[ic & 3u] & ivec3(fmt == 0u ? 255 : fmt == 1u ? 31 : fmt == 2u ? 15 : 7);
                uint bias = (ic >> 4) & 7u;
                int b = fmt == 0u ? -128 : 1;
                if ((bias & 1u) != 0u) c.x += b;
                if ((bias & 2u) != 0u) c.y += b;
                if ((bias & 4u) != 0u) c.z += b;
                uint mid = (ic >> 9) & 15u;
                vec2 off = vec2(0.0);
                if (mid >= 1u && mid <= 3u) {
                    vec4 r0 = u_ind_mtx[(mid - 1u) * 2u], r1 = u_ind_mtx[(mid - 1u) * 2u + 1u];
                    off = vec2(dot(r0.xyz, vec3(c)), dot(r1.xyz, vec3(c))) * r0.w;
                } else if ((mid >= 5u && mid <= 7u) || (mid >= 9u && mid <= 11u)) {  // dynamic S / T matrices
                    float e = u_ind_mtx[((mid & 3u) - 1u) * 2u].w;
                    off = st * size * float(mid < 8u ? c.x : c.y) / 256.0 * e;
                }
                tevcoord = (((ic >> 20) & 1u) != 0u ? tevcoord : vec2(0.0)) + t + off;
                st = tevcoord / size;
            } else if (u_num_ind > 0) {
                tevcoord = st * u_texsize[ord & 7u];
            }
            if (need_tex) {
                bool use_cr = ((u_cr_enable & 1) != 0) && (i == 0 || (u_cr_enable & 4) != 0);
                tex = use_cr ? sample_map(ord & 7u, st) : sample_map_raw(ord & 7u, st);
            }
        }
#else
        if (need_tex) {
            bool use_cr = ((u_cr_enable & 1) != 0) && (i == 0 || (u_cr_enable & 4) != 0);
            vec2 st = proj_tc((ord >> 3) & 7u);
            tex = use_cr ? sample_map(ord & 7u, st) : sample_map_raw(ord & 7u, st);
        }
#endif
        uint chan = (ord >> 7) & 7u;
        vec4 ras = chan == 0u ? v_col0 : (chan == 1u ? v_col1 : vec4(0.0));
        ras = swizzle(ras, u_swap[aenv & 3u]);
        tex = swizzle(tex, u_swap[(aenv >> 2) & 3u]);

        vec3 ca = clamp(tev_c_in((cenv >> 12) & 15u, R0, R1, R2, R3, tex, ras, ks), 0.0, 1.0);
        vec3 cb = clamp(tev_c_in((cenv >> 8) & 15u, R0, R1, R2, R3, tex, ras, ks), 0.0, 1.0);
        vec3 cc = clamp(tev_c_in((cenv >> 4) & 15u, R0, R1, R2, R3, tex, ras, ks), 0.0, 1.0);
        vec3 cd = tev_c_in(cenv & 15u, R0, R1, R2, R3, tex, ras, ks);
        uint cbias = (cenv >> 16) & 3u, csub = (cenv >> 18) & 1u, cclamp = (cenv >> 19) & 1u;
        uint cscale = (cenv >> 20) & 3u, cdest = (cenv >> 22) & 3u;
        vec3 cres;
        if (cbias != 3u) {
            vec3 l = mix(ca, cb, cc);
            cres = (cd + (csub != 0u ? -l : l) + kBias[cbias]) * kScale[cscale];
        } else {
            uint mode = csub | (cscale << 1);
            vec3 ia = floor(ca * 255.0 + 0.5), ib = floor(cb * 255.0 + 0.5);
            bvec3 r;
            if (mode < 2u) { bool b = mode == 0u ? ia.r > ib.r : ia.r == ib.r; r = bvec3(b); }
            else if (mode < 4u) { float x = ia.g * 256.0 + ia.r, y = ib.g * 256.0 + ib.r; bool b = mode == 2u ? x > y : x == y; r = bvec3(b); }
            else if (mode < 6u) { float x = ia.b * 65536.0 + ia.g * 256.0 + ia.r, y = ib.b * 65536.0 + ib.g * 256.0 + ib.r; bool b = mode == 4u ? x > y : x == y; r = bvec3(b); }
            else r = mode == 6u ? greaterThan(ia, ib) : equal(ia, ib);
            cres = cd + mix(vec3(0.0), cc, vec3(r));
        }
        cres = cclamp != 0u ? clamp(cres, 0.0, 1.0) : clamp(cres, -4.0, 4.0);

        float aa = clamp(tev_a_in((aenv >> 13) & 7u, R0, R1, R2, R3, tex, ras, ks), 0.0, 1.0);
        float ab = clamp(tev_a_in((aenv >> 10) & 7u, R0, R1, R2, R3, tex, ras, ks), 0.0, 1.0);
        float ac = clamp(tev_a_in((aenv >> 7) & 7u, R0, R1, R2, R3, tex, ras, ks), 0.0, 1.0);
        float ad = tev_a_in((aenv >> 4) & 7u, R0, R1, R2, R3, tex, ras, ks);
        uint abias = (aenv >> 16) & 3u, asub = (aenv >> 18) & 1u, aclamp = (aenv >> 19) & 1u;
        uint ascale = (aenv >> 20) & 3u, adest = (aenv >> 22) & 3u;
        float ares;
        if (abias != 3u) {
            float l = mix(aa, ab, ac);
            ares = (ad + (asub != 0u ? -l : l) + kBias[abias]) * kScale[ascale];
        } else {
            uint mode = asub | (ascale << 1);
            float x = floor(aa * 255.0 + 0.5), y = floor(ab * 255.0 + 0.5);
            bool b = (mode & 1u) == 0u ? x > y : x == y;
            ares = ad + (b ? ac : 0.0);
        }
        ares = aclamp != 0u ? clamp(ares, 0.0, 1.0) : clamp(ares, -4.0, 4.0);
        if (cdest == 0u) R0.rgb = cres; else if (cdest == 1u) R1.rgb = cres; else if (cdest == 2u) R2.rgb = cres; else R3.rgb = cres;
        if (adest == 0u) R0.a = ares; else if (adest == 1u) R1.a = ares; else if (adest == 2u) R2.a = ares; else R3.a = ares;
    }
    vec4 outc = clamp(R0, 0.0, 1.0);
#ifndef OPAQUE_EARLY_Z
    float ref0 = float(u_alpha_cmp & 255u) / 255.0, ref1 = float((u_alpha_cmp >> 8) & 255u) / 255.0;
    if ((u_cr_enable & 2) != 0) {
        uint op0 = (u_alpha_cmp >> 16) & 7u;
        float ref = (op0 == 4u || op0 == 6u) ? ref0 : ref1;
        outc.a = clamp((outc.a - ref) / max(fwidth(outc.a), 0.001) + 0.5, 0.0, 1.0);
        if (outc.a <= 0.01) discard;
    } else {
        bool t0 = alpha_test((u_alpha_cmp >> 16) & 7u, outc.a, ref0);
        bool t1 = alpha_test((u_alpha_cmp >> 19) & 7u, outc.a, ref1);
        uint logic = (u_alpha_cmp >> 22) & 3u;
        bool pass = logic == 0u ? (t0 && t1) : logic == 1u ? (t0 || t1) : logic == 2u ? (t0 != t1) : (t0 == t1);
        if (!pass) discard;
    }
#endif
    if (u_bump_str > 0.0) {
        float bump_fade = 1.0 - smoothstep(0.55, 0.85, gl_FragCoord.z);
        if (bump_fade > 0.01) {
            float lum = dot(outc.rgb, vec3(0.299, 0.587, 0.114));
            vec2 grad = vec2(dFdx(lum), dFdy(lum));
            float grad_mag = abs(grad.x) + abs(grad.y);
            float aa_fade = 1.0 - smoothstep(0.18, 0.45, grad_mag);
            float b_eff = u_bump_str * bump_fade * aa_fade;
            vec2 g = clamp(grad, vec2(-0.14), vec2(0.14));
            float gx = -g.x * 3.0 * b_eff, gy = -g.y * 3.0 * b_eff;
            float inv_n = inversesqrt(gx * gx + gy * gy + 1.0);
            float blit_l = (gx * 0.3522 + gy * 0.7547 + 0.5535) * inv_n;
            outc.rgb *= clamp(mix(1.0, blit_l * 1.08, b_eff * 0.32), 0.90, 1.10);
        }
    }
#ifndef NO_FOG
    uint fsel = (u_fog.w >> 6) & 7u;
    if (fsel != 0u) {  // GX fog, as Dolphin computes it from the 24-bit depth
        uint zc = uint(clamp(gl_FragCoord.z, 0.0, 1.0) * 16777215.0);
        float a = uintBitsToFloat(u_fog.x), ze;
        if (((u_fog.w >> 5) & 1u) == 0u) ze = a * 16777216.0 / float(int(u_fog.z) - int(zc >> (u_fog.w & 31u)));
        else ze = a * float(zc) / 16777216.0;
        float f = clamp(ze - uintBitsToFloat(u_fog.y), 0.0, 1.0);
        if (fsel == 4u) f = 1.0 - exp2(-8.0 * f);
        else if (fsel == 5u) f = 1.0 - exp2(-8.0 * f * f);
        else if (fsel == 6u) f = exp2(-8.0 * (1.0 - f));
        else if (fsel == 7u) { f = 1.0 - f; f = exp2(-8.0 * f * f); }
        if (u_fog_color.a < 0.99) f = pow(f, 1.55) * u_fog_color.a;
        outc.rgb = mix(outc.rgb, u_fog_color.rgb, f);
    }
#endif
    frag = outc;
}
)";

const char* kVertexShaderFast1 = R"(#version 430 core
layout(location = 0) in vec4 a_pos;
layout(location = 1) in vec4 a_col0;
layout(location = 3) in vec3 a_tc0;
out vec4 v_col0;
out vec3 v_tc0;
void main() {
    gl_Position = a_pos;
    v_col0 = a_col0;
    v_tc0 = a_tc0;
}
)";

const char* kFragmentShaderFast1 = R"(#version 430 core
#ifdef OPAQUE_EARLY_Z
layout(early_fragment_tests) in;
#endif
in vec4 v_col0;
in vec3 v_tc0;
out vec4 frag;
uniform uvec4 u_stage0;
uniform vec4 u_regs[4];
uniform vec4 u_konst[4];
uniform uint u_alpha_cmp;
uniform sampler2D u_tex0;
uniform uvec4 u_fog;
uniform vec4 u_fog_color;
uniform float u_bump_str;
uniform int u_cr_enable;

vec3 konst_rgb(uint sel) {
    if (sel <= 7u) return vec3(float(8u - sel) / 8.0);
    if (sel >= 12u && sel <= 15u) return u_konst[sel - 12u].rgb;
    if (sel >= 16u) return vec3(u_konst[(sel - 16u) & 3u][(sel - 16u) >> 2]);
    return vec3(0.0);
}
float konst_a(uint sel) {
    if (sel <= 7u) return float(8u - sel) / 8.0;
    if (sel >= 16u) return u_konst[(sel - 16u) & 3u][(sel - 16u) >> 2];
    return 0.0;
}
bool alpha_test(uint comp, float a, float ref) {
    switch (comp) {
        case 0u: return false;
        case 1u: return a < ref;
        case 2u: return abs(a - ref) < 0.5 / 255.0;
        case 3u: return a <= ref + 0.5 / 255.0;
        case 4u: return a > ref;
        case 5u: return abs(a - ref) >= 0.5 / 255.0;
        case 6u: return a >= ref - 0.5 / 255.0;
        default: return true;
    }
}
const float kBias[4] = float[4](0.0, 0.5, -0.5, 0.0);
const float kScale[4] = float[4](1.0, 2.0, 4.0, 0.5);

vec3 tev_c_in(uint sel, vec4 R0, vec4 tex, vec4 ras, uint ks) {
    switch (sel) {
        case 0u: return R0.rgb;
        case 1u: return vec3(R0.a);
        case 2u: return u_regs[1].rgb;
        case 3u: return vec3(u_regs[1].a);
        case 4u: return u_regs[2].rgb;
        case 5u: return vec3(u_regs[2].a);
        case 6u: return u_regs[3].rgb;
        case 7u: return vec3(u_regs[3].a);
        case 8u: return tex.rgb;
        case 9u: return vec3(tex.a);
        case 10u: return ras.rgb;
        case 11u: return vec3(ras.a);
        case 12u: return vec3(1.0);
        case 13u: return vec3(0.5);
        case 14u: return konst_rgb(ks & 31u);
        default: return vec3(0.0);
    }
}
float tev_a_in(uint sel, vec4 R0, vec4 tex, vec4 ras, uint ks) {
    switch (sel) {
        case 0u: return R0.a;
        case 1u: return u_regs[1].a;
        case 2u: return u_regs[2].a;
        case 3u: return u_regs[3].a;
        case 4u: return tex.a;
        case 5u: return ras.a;
        case 6u: return konst_a((ks >> 5) & 31u);
        default: return 0.0;
    }
}
vec4 sample_cr(sampler2D tex, vec2 uv) {
    vec2 ts = vec2(textureSize(tex, 0));
    vec2 uv_ts = uv * ts;
    vec2 fw = fwidth(uv_ts);
    float fw_thresh = ((u_cr_enable & 4) != 0) ? 0.70 : 0.40;
    if (max(fw.x, fw.y) >= fw_thresh || min(ts.x, ts.y) < 4.0) return texture(tex, uv);
    vec2 inv_ts = 1.0 / ts;
    vec2 p = uv_ts - 0.5;
    vec2 f = fract(p);
    vec2 fp = p - f;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;
    vec2 w0 = f2 - 0.5 * (f3 + f);
    vec2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    vec2 w3 = 0.5 * (f3 - f2);
    vec2 w2 = 1.0 - w0 - w1 - w3;
    vec2 w12 = w1 + w2;
    vec2 tc0 = (fp - 0.5) * inv_ts;
    vec2 tc12 = (fp + 0.5 + w2 / max(w12, vec2(1e-5))) * inv_ts;
    vec2 tc3 = (fp + 2.5) * inv_ts;
    vec4 s0 = textureLod(tex, vec2(tc12.x, tc0.y), 0.0);
    vec4 s1 = textureLod(tex, vec2(tc0.x,  tc12.y), 0.0);
    vec4 s2 = textureLod(tex, vec2(tc12.x, tc12.y), 0.0);
    vec4 s3 = textureLod(tex, vec2(tc3.x,  tc12.y), 0.0);
    vec4 s4 = textureLod(tex, vec2(tc12.x, tc3.y), 0.0);
    float cw0 = w12.x * w0.y;
    float cw1 = w0.x  * w12.y;
    float cw2 = w12.x * w12.y;
    float cw3 = w3.x  * w12.y;
    float cw4 = w12.x * w3.y;
    vec4 mn = min(s2, min(min(s0, s1), min(s3, s4)));
    vec4 mx = max(s2, max(max(s0, s1), max(s3, s4)));
    vec4 res = (s0 * cw0 + s1 * cw1 + s2 * cw2 + s3 * cw3 + s4 * cw4) / (cw0 + cw1 + cw2 + cw3 + cw4);
    return clamp(res, mn, mx);
}
void main() {
    uint cenv = u_stage0.x, aenv = u_stage0.y, ord = u_stage0.z, ks = u_stage0.w;
    vec4 tex = vec4(1.0);
    if (((ord >> 6) & 1u) != 0u) {
        vec2 st = v_tc0.z != 0.0 ? v_tc0.xy / v_tc0.z : v_tc0.xy;
        tex = ((u_cr_enable & 1) != 0) ? sample_cr(u_tex0, st) : texture(u_tex0, st);
    }
    uint chan = (ord >> 7) & 7u;
    vec4 ras = chan == 0u ? v_col0 : vec4(0.0);
    vec4 R0 = u_regs[0];
    vec3 ca = clamp(tev_c_in((cenv >> 12) & 15u, R0, tex, ras, ks), 0.0, 1.0);
    vec3 cb = clamp(tev_c_in((cenv >> 8) & 15u, R0, tex, ras, ks), 0.0, 1.0);
    vec3 cc = clamp(tev_c_in((cenv >> 4) & 15u, R0, tex, ras, ks), 0.0, 1.0);
    vec3 cd = tev_c_in(cenv & 15u, R0, tex, ras, ks);
    uint cbias = (cenv >> 16) & 3u, csub = (cenv >> 18) & 1u, cclamp = (cenv >> 19) & 1u, cscale = (cenv >> 20) & 3u;
    vec3 cres = (cd + (csub != 0u ? -mix(ca, cb, cc) : mix(ca, cb, cc)) + kBias[cbias]) * kScale[cscale];
    cres = cclamp != 0u ? clamp(cres, 0.0, 1.0) : clamp(cres, -4.0, 4.0);
    float aa = clamp(tev_a_in((aenv >> 13) & 7u, R0, tex, ras, ks), 0.0, 1.0);
    float ab = clamp(tev_a_in((aenv >> 10) & 7u, R0, tex, ras, ks), 0.0, 1.0);
    float ac = clamp(tev_a_in((aenv >> 7) & 7u, R0, tex, ras, ks), 0.0, 1.0);
    float ad = tev_a_in((aenv >> 4) & 7u, R0, tex, ras, ks);
    uint abias = (aenv >> 16) & 3u, asub = (aenv >> 18) & 1u, aclamp = (aenv >> 19) & 1u, ascale = (aenv >> 20) & 3u;
    float ares = (ad + (asub != 0u ? -mix(aa, ab, ac) : mix(aa, ab, ac)) + kBias[abias]) * kScale[ascale];
    ares = aclamp != 0u ? clamp(ares, 0.0, 1.0) : clamp(ares, -4.0, 4.0);
    vec4 outc = clamp(vec4(cres, ares), 0.0, 1.0);
#ifndef OPAQUE_EARLY_Z
    float ref0 = float(u_alpha_cmp & 255u) / 255.0, ref1 = float((u_alpha_cmp >> 8) & 255u) / 255.0;
    if ((u_cr_enable & 2) != 0) {
        uint op0 = (u_alpha_cmp >> 16) & 7u;
        float ref = (op0 == 4u || op0 == 6u) ? ref0 : ref1;
        outc.a = clamp((outc.a - ref) / max(fwidth(outc.a), 0.001) + 0.5, 0.0, 1.0);
        if (outc.a <= 0.01) discard;
    } else {
        bool t0 = alpha_test((u_alpha_cmp >> 16) & 7u, outc.a, ref0);
        bool t1 = alpha_test((u_alpha_cmp >> 19) & 7u, outc.a, ref1);
        uint logic = (u_alpha_cmp >> 22) & 3u;
        bool pass = logic == 0u ? (t0 && t1) : logic == 1u ? (t0 || t1) : logic == 2u ? (t0 != t1) : (t0 == t1);
        if (!pass) discard;
    }
#endif
    if (u_bump_str > 0.0) {
        float bump_fade = 1.0 - smoothstep(0.55, 0.85, gl_FragCoord.z);
        if (bump_fade > 0.01) {
            float lum = dot(outc.rgb, vec3(0.299, 0.587, 0.114));
            vec2 grad = vec2(dFdx(lum), dFdy(lum));
            float grad_mag = abs(grad.x) + abs(grad.y);
            float aa_fade = 1.0 - smoothstep(0.18, 0.45, grad_mag);
            float b_eff = u_bump_str * bump_fade * aa_fade;
            vec2 g = clamp(grad, vec2(-0.14), vec2(0.14));
            float gx = -g.x * 3.0 * b_eff, gy = -g.y * 3.0 * b_eff;
            float inv_n = inversesqrt(gx * gx + gy * gy + 1.0);
            float blit_l = (gx * 0.3522 + gy * 0.7547 + 0.5535) * inv_n;
            outc.rgb *= clamp(mix(1.0, blit_l * 1.08, b_eff * 0.32), 0.90, 1.10);
        }
    }
#ifndef NO_FOG
    uint fsel = (u_fog.w >> 6) & 7u;
    if (fsel != 0u) {
        uint zc = uint(clamp(gl_FragCoord.z, 0.0, 1.0) * 16777215.0);
        float a = uintBitsToFloat(u_fog.x), ze;
        if (((u_fog.w >> 5) & 1u) == 0u) ze = a * 16777216.0 / float(int(u_fog.z) - int(zc >> (u_fog.w & 31u)));
        else ze = a * float(zc) / 16777216.0;
        float f = clamp(ze - uintBitsToFloat(u_fog.y), 0.0, 1.0);
        if (fsel == 4u) f = 1.0 - exp2(-8.0 * f);
        else if (fsel == 5u) f = 1.0 - exp2(-8.0 * f * f);
        else if (fsel == 6u) f = exp2(-8.0 * (1.0 - f));
        else if (fsel == 7u) { f = 1.0 - f; f = exp2(-8.0 * f * f); }
        if (u_fog_color.a < 0.99) f = pow(f, 1.55) * u_fog_color.a;
        outc.rgb = mix(outc.rgb, u_fog_color.rgb, f);
    }
#endif
    frag = outc;
}
)";

const char* kVertexShaderFast2 = R"(#version 430 core
layout(location = 0) in vec4 a_pos;
layout(location = 1) in vec4 a_col0;
layout(location = 2) in vec4 a_col1;
layout(location = 3) in vec3 a_tc0;
layout(location = 4) in vec3 a_tc1;
out vec4 v_col0;
out vec4 v_col1;
out vec3 v_tc0;
out vec3 v_tc1;
void main() {
    gl_Position = a_pos;
    v_col0 = a_col0;
    v_col1 = a_col1;
    v_tc0 = a_tc0;
    v_tc1 = a_tc1;
}
)";

const char* kFragmentShaderFast2 = R"(#version 430 core
#ifdef OPAQUE_EARLY_Z
layout(early_fragment_tests) in;
#endif
in vec4 v_col0;
in vec4 v_col1;
in vec3 v_tc0;
in vec3 v_tc1;
out vec4 frag;
uniform uvec4 u_stage[2];
uniform vec4 u_regs[4];
uniform vec4 u_konst[4];
uniform uvec4 u_swap[4];
uniform uint u_alpha_cmp;
uniform sampler2D u_tex[2];
uniform uvec4 u_fog;
uniform vec4 u_fog_color;
uniform float u_bump_str;
uniform int u_cr_enable;

vec3 konst_rgb(uint sel) {
    if (sel <= 7u) return vec3(float(8u - sel) / 8.0);
    if (sel >= 12u && sel <= 15u) return u_konst[sel - 12u].rgb;
    if (sel >= 16u) return vec3(u_konst[(sel - 16u) & 3u][(sel - 16u) >> 2]);
    return vec3(0.0);
}
float konst_a(uint sel) {
    if (sel <= 7u) return float(8u - sel) / 8.0;
    if (sel >= 16u) return u_konst[(sel - 16u) & 3u][(sel - 16u) >> 2];
    return 0.0;
}
vec4 apply_swap(vec4 c, uint t) {
    uvec4 s = u_swap[t];
    return vec4(c[s.x], c[s.y], c[s.z], c[s.w]);
}
bool alpha_test(uint comp, float a, float ref) {
    switch (comp) {
        case 0u: return false;
        case 1u: return a < ref;
        case 2u: return abs(a - ref) < 0.5 / 255.0;
        case 3u: return a <= ref + 0.5 / 255.0;
        case 4u: return a > ref;
        case 5u: return abs(a - ref) >= 0.5 / 255.0;
        case 6u: return a >= ref - 0.5 / 255.0;
        default: return true;
    }
}
const float kBias[4] = float[4](0.0, 0.5, -0.5, 0.0);
const float kScale[4] = float[4](1.0, 2.0, 4.0, 0.5);

vec3 tev_c_in(uint sel, vec4 R0, vec4 R1, vec4 R2, vec4 R3, vec4 tex, vec4 ras, uint ks) {
    switch (sel) {
        case 0u: return R0.rgb;
        case 1u: return vec3(R0.a);
        case 2u: return R1.rgb;
        case 3u: return vec3(R1.a);
        case 4u: return R2.rgb;
        case 5u: return vec3(R2.a);
        case 6u: return R3.rgb;
        case 7u: return vec3(R3.a);
        case 8u: return tex.rgb;
        case 9u: return vec3(tex.a);
        case 10u: return ras.rgb;
        case 11u: return vec3(ras.a);
        case 12u: return vec3(1.0);
        case 13u: return vec3(0.5);
        case 14u: return konst_rgb(ks & 31u);
        default: return vec3(0.0);
    }
}
float tev_a_in(uint sel, vec4 R0, vec4 R1, vec4 R2, vec4 R3, vec4 tex, vec4 ras, uint ks) {
    switch (sel) {
        case 0u: return R0.a;
        case 1u: return R1.a;
        case 2u: return R2.a;
        case 3u: return R3.a;
        case 4u: return tex.a;
        case 5u: return ras.a;
        case 6u: return konst_a((ks >> 5) & 31u);
        default: return 0.0;
    }
}
vec4 sample_cr(sampler2D tex, vec2 uv) {
    vec2 ts = vec2(textureSize(tex, 0));
    vec2 uv_ts = uv * ts;
    vec2 fw = fwidth(uv_ts);
    float fw_thresh = ((u_cr_enable & 4) != 0) ? 0.70 : 0.40;
    if (max(fw.x, fw.y) >= fw_thresh || min(ts.x, ts.y) < 4.0) return texture(tex, uv);
    vec2 inv_ts = 1.0 / ts;
    vec2 p = uv_ts - 0.5;
    vec2 f = fract(p);
    vec2 fp = p - f;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;
    vec2 w0 = f2 - 0.5 * (f3 + f);
    vec2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    vec2 w3 = 0.5 * (f3 - f2);
    vec2 w2 = 1.0 - w0 - w1 - w3;
    vec2 w12 = w1 + w2;
    vec2 tc0 = (fp - 0.5) * inv_ts;
    vec2 tc12 = (fp + 0.5 + w2 / max(w12, vec2(1e-5))) * inv_ts;
    vec2 tc3 = (fp + 2.5) * inv_ts;
    vec4 s0 = textureLod(tex, vec2(tc12.x, tc0.y), 0.0);
    vec4 s1 = textureLod(tex, vec2(tc0.x,  tc12.y), 0.0);
    vec4 s2 = textureLod(tex, vec2(tc12.x, tc12.y), 0.0);
    vec4 s3 = textureLod(tex, vec2(tc3.x,  tc12.y), 0.0);
    vec4 s4 = textureLod(tex, vec2(tc12.x, tc3.y), 0.0);
    float cw0 = w12.x * w0.y;
    float cw1 = w0.x  * w12.y;
    float cw2 = w12.x * w12.y;
    float cw3 = w3.x  * w12.y;
    float cw4 = w12.x * w3.y;
    vec4 mn = min(s2, min(min(s0, s1), min(s3, s4)));
    vec4 mx = max(s2, max(max(s0, s1), max(s3, s4)));
    vec4 res = (s0 * cw0 + s1 * cw1 + s2 * cw2 + s3 * cw3 + s4 * cw4) / (cw0 + cw1 + cw2 + cw3 + cw4);
    return clamp(res, mn, mx);
}
void main() {
    vec4 R0 = u_regs[0], R1 = u_regs[1], R2 = u_regs[2], R3 = u_regs[3];
    vec4 outc = R0;
    for (int i = 0; i < 2; ++i) {
        uint cenv = u_stage[i].x, aenv = u_stage[i].y, ord = u_stage[i].z, ks = u_stage[i].w;
        vec4 tex = vec4(1.0);
        if (((ord >> 6) & 1u) != 0u) {
            uint tm = ord & 7u, tc = (ord >> 3) & 7u;
            vec3 raw_tc = tc == 0u ? v_tc0 : v_tc1;
            vec2 st = raw_tc.z != 0.0 ? raw_tc.xy / raw_tc.z : raw_tc.xy;
            bool use_cr = ((u_cr_enable & 1) != 0) && (i == 0 || (u_cr_enable & 4) != 0);
            vec4 smp;
            if (use_cr) smp = (tm == 0u) ? sample_cr(u_tex[0], st) : sample_cr(u_tex[1], st);
            else smp = (tm == 0u) ? texture(u_tex[0], st) : texture(u_tex[1], st);
            tex = apply_swap(smp, (aenv >> 2) & 3u);
        }
        uint chan = (ord >> 7) & 7u;
        vec4 ras = chan == 0u ? apply_swap(v_col0, aenv & 3u) : chan == 1u ? apply_swap(v_col1, aenv & 3u) : vec4(0.0);
        vec3 ca = clamp(tev_c_in((cenv >> 12) & 15u, R0, R1, R2, R3, tex, ras, ks), 0.0, 1.0);
        vec3 cb = clamp(tev_c_in((cenv >> 8) & 15u, R0, R1, R2, R3, tex, ras, ks), 0.0, 1.0);
        vec3 cc = clamp(tev_c_in((cenv >> 4) & 15u, R0, R1, R2, R3, tex, ras, ks), 0.0, 1.0);
        vec3 cd = tev_c_in(cenv & 15u, R0, R1, R2, R3, tex, ras, ks);
        uint cbias = (cenv >> 16) & 3u, csub = (cenv >> 18) & 1u, cclamp = (cenv >> 19) & 1u, cscale = (cenv >> 20) & 3u;
        vec3 cres = (cd + (csub != 0u ? -mix(ca, cb, cc) : mix(ca, cb, cc)) + kBias[cbias]) * kScale[cscale];
        cres = cclamp != 0u ? clamp(cres, 0.0, 1.0) : clamp(cres, -4.0, 4.0);
        uint cdst = (cenv >> 22) & 3u;
        float aa = clamp(tev_a_in((aenv >> 13) & 7u, R0, R1, R2, R3, tex, ras, ks), 0.0, 1.0);
        float ab = clamp(tev_a_in((aenv >> 10) & 7u, R0, R1, R2, R3, tex, ras, ks), 0.0, 1.0);
        float ac = clamp(tev_a_in((aenv >> 7) & 7u, R0, R1, R2, R3, tex, ras, ks), 0.0, 1.0);
        float ad = tev_a_in((aenv >> 4) & 7u, R0, R1, R2, R3, tex, ras, ks);
        uint abias = (aenv >> 16) & 3u, asub = (aenv >> 18) & 1u, aclamp = (aenv >> 19) & 1u, ascale = (aenv >> 20) & 3u;
        float ares = (ad + (asub != 0u ? -mix(aa, ab, ac) : mix(aa, ab, ac)) + kBias[abias]) * kScale[ascale];
        ares = aclamp != 0u ? clamp(ares, 0.0, 1.0) : clamp(ares, -4.0, 4.0);
        uint adst = (aenv >> 22) & 3u;
        if (cdst == 0u) R0.rgb = cres; else if (cdst == 1u) R1.rgb = cres; else if (cdst == 2u) R2.rgb = cres; else R3.rgb = cres;
        if (adst == 0u) R0.a = ares; else if (adst == 1u) R1.a = ares; else if (adst == 2u) R2.a = ares; else R3.a = ares;
        if (i == 1) outc = vec4(cres, ares);
    }
    outc = clamp(outc, 0.0, 1.0);
#ifndef OPAQUE_EARLY_Z
    float ref0 = float(u_alpha_cmp & 255u) / 255.0, ref1 = float((u_alpha_cmp >> 8) & 255u) / 255.0;
    if ((u_cr_enable & 2) != 0) {
        uint op0 = (u_alpha_cmp >> 16) & 7u;
        float ref = (op0 == 4u || op0 == 6u) ? ref0 : ref1;
        outc.a = clamp((outc.a - ref) / max(fwidth(outc.a), 0.001) + 0.5, 0.0, 1.0);
        if (outc.a <= 0.01) discard;
    } else {
        bool t0 = alpha_test((u_alpha_cmp >> 16) & 7u, outc.a, ref0);
        bool t1 = alpha_test((u_alpha_cmp >> 19) & 7u, outc.a, ref1);
        uint logic = (u_alpha_cmp >> 22) & 3u;
        bool pass = logic == 0u ? (t0 && t1) : logic == 1u ? (t0 || t1) : logic == 2u ? (t0 != t1) : (t0 == t1);
        if (!pass) discard;
    }
#endif
    if (u_bump_str > 0.0) {
        float bump_fade = 1.0 - smoothstep(0.55, 0.85, gl_FragCoord.z);
        if (bump_fade > 0.01) {
            float lum = dot(outc.rgb, vec3(0.299, 0.587, 0.114));
            vec2 grad = vec2(dFdx(lum), dFdy(lum));
            float grad_mag = abs(grad.x) + abs(grad.y);
            float aa_fade = 1.0 - smoothstep(0.18, 0.45, grad_mag);
            float b_eff = u_bump_str * bump_fade * aa_fade;
            vec2 g = clamp(grad, vec2(-0.14), vec2(0.14));
            float gx = -g.x * 3.0 * b_eff, gy = -g.y * 3.0 * b_eff;
            float inv_n = inversesqrt(gx * gx + gy * gy + 1.0);
            float blit_l = (gx * 0.3522 + gy * 0.7547 + 0.5535) * inv_n;
            outc.rgb *= clamp(mix(1.0, blit_l * 1.08, b_eff * 0.32), 0.90, 1.10);
        }
    }
#ifndef NO_FOG
    uint fsel = (u_fog.w >> 6) & 7u;
    if (fsel != 0u) {
        uint zc = uint(clamp(gl_FragCoord.z, 0.0, 1.0) * 16777215.0);
        float a = uintBitsToFloat(u_fog.x), ze;
        if (((u_fog.w >> 5) & 1u) == 0u) ze = a * 16777216.0 / float(int(u_fog.z) - int(zc >> (u_fog.w & 31u)));
        else ze = a * float(zc) / 16777216.0;
        float f = clamp(ze - uintBitsToFloat(u_fog.y), 0.0, 1.0);
        if (fsel == 4u) f = 1.0 - exp2(-8.0 * f);
        else if (fsel == 5u) f = 1.0 - exp2(-8.0 * f * f);
        else if (fsel == 6u) f = exp2(-8.0 * (1.0 - f));
        else if (fsel == 7u) { f = 1.0 - f; f = exp2(-8.0 * f * f); }
        if (u_fog_color.a < 0.99) f = pow(f, 1.55) * u_fog_color.a;
        outc.rgb = mix(outc.rgb, u_fog_color.rgb, f);
    }
#endif
    frag = outc;
}
)";

GLuint compile(GLenum type, const char* src) {
    const GLuint s = gl.CreateShader(type);
    gl.ShaderSource(s, 1, &src, nullptr);
    gl.CompileShader(s);
    GLint ok = 0;
    gl.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096];
        gl.GetShaderInfoLog(s, sizeof(log), nullptr, log);
        std::cerr << "[GX] shader compile error:\n" << log << "\n";
    }
    return s;
}

template <typename T>
bool load_sym(T& fn, const char* name) {
    fn = sdl.lib.sym<T>(name);
    return fn != nullptr;
}

bool create_context() {
#ifdef _WIN32
    _putenv_s("SDL_NO_SIGNAL_HANDLERS", "1");
#else
    setenv("SDL_NO_SIGNAL_HANDLERS", "1", 1);  // keep SIGINT/SIGTERM fatal
#endif
    if (!sdl.lib.open_sdl2()) return false;
    bool ok = load_sym(sdl.Init, "SDL_Init") && load_sym(sdl.CreateWindow, "SDL_CreateWindow") &&
              load_sym(sdl.GL_SetAttribute, "SDL_GL_SetAttribute") &&
              load_sym(sdl.GL_CreateContext, "SDL_GL_CreateContext") &&
              load_sym(sdl.GL_MakeCurrent, "SDL_GL_MakeCurrent") && load_sym(sdl.GL_SwapWindow, "SDL_GL_SwapWindow") &&
              load_sym(sdl.GL_SetSwapInterval, "SDL_GL_SetSwapInterval") &&
              load_sym(sdl.GL_GetProcAddress, "SDL_GL_GetProcAddress") &&
              load_sym(sdl.GL_GetDrawableSize, "SDL_GL_GetDrawableSize") && load_sym(sdl.PollEvent, "SDL_PollEvent") &&
              load_sym(sdl.GetKeyboardState, "SDL_GetKeyboardState") && load_sym(sdl.GetError, "SDL_GetError");
    // Game controllers are optional
    load_sym(sdl.InitSubSystem, "SDL_InitSubSystem");
    load_sym(sdl.SetWindowTitle, "SDL_SetWindowTitle");
    load_sym(sdl.SetWindowFullscreen, "SDL_SetWindowFullscreen");
    load_sym(sdl.GetMouseState, "SDL_GetMouseState");
    load_sym(sdl.GetWindowSize, "SDL_GetWindowSize");
    load_sym(sdl.GetMouseFocus, "SDL_GetMouseFocus");
    load_sym(sdl.GL_GetSwapInterval, "SDL_GL_GetSwapInterval");
    load_sym(sdl.GetCurrentDisplayMode, "SDL_GetCurrentDisplayMode");
    load_sym(sdl.GetWindowDisplayIndex, "SDL_GetWindowDisplayIndex");
    load_sym(sdl.NumJoysticks, "SDL_NumJoysticks");
    load_sym(sdl.IsGameController, "SDL_IsGameController");
    load_sym(sdl.GameControllerOpen, "SDL_GameControllerOpen");
    load_sym(sdl.GameControllerClose, "SDL_GameControllerClose");
    load_sym(sdl.GameControllerGetAttached, "SDL_GameControllerGetAttached");
    load_sym(sdl.GameControllerGetButton, "SDL_GameControllerGetButton");
    load_sym(sdl.GameControllerGetAxis, "SDL_GameControllerGetAxis");
    load_sym(sdl.GameControllerName, "SDL_GameControllerName");
    load_sym(sdl.GameControllerGetType, "SDL_GameControllerGetType");
    load_sym(sdl.GameControllerGetVendor, "SDL_GameControllerGetVendor");
    load_sym(sdl.GameControllerRumble, "SDL_GameControllerRumble");
    if (!ok || sdl.Init(SDL_INIT_VIDEO) != 0) return false;
    if (sdl.InitSubSystem) sdl.InitSubSystem(0x2000u | 0x200u);  // SDL_INIT_GAMECONTROLLER | JOYSTICK
    sdl.GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    sdl.GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    sdl.GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    sdl.GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    const int win_w = (g_cfg.aspect_ratio != 0) ? (g_scale == 1 ? 854 : 1280) : (kEfbWidth * g_scale);
    const int win_h = (g_cfg.aspect_ratio != 0) ? (g_scale == 1 ? 480 : 720) : (480 * g_scale);
    g_window = sdl.CreateWindow("Sonic Unleashed (Wii) Recompiled", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                win_w, win_h,
                                SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE |
                                    (std::getenv("SWA_HIDDEN_WINDOW") ? 0x8u /* SDL_WINDOW_HIDDEN */ : SDL_WINDOW_SHOWN));
    if (!g_window) return false;
    if (g_cfg.fullscreen != 0 && sdl.SetWindowFullscreen && !std::getenv("SWA_HIDDEN_WINDOW")) {
        sdl.SetWindowFullscreen(g_window, SDL_WINDOW_FULLSCREEN_DESKTOP);
        g_fullscreen = 1;
    }
    g_context = sdl.GL_CreateContext(g_window);
    if (!g_context) {
        std::cerr << "[GX] GL context: " << sdl.GetError() << "\n";
        return false;
    }
    g_context_thread = std::this_thread::get_id();
    g_cur_swap_interval = g_cfg.vsync ? 1 : 0;
    sdl.GL_SetSwapInterval(g_cur_swap_interval);
#define LOAD(type, name) gl.name = reinterpret_cast<type>(sdl.GL_GetProcAddress("gl" #name)); ok = ok && gl.name;
    SWA_GL_FUNCS(LOAD)
#undef LOAD
    gl.BufferStorage = reinterpret_cast<PFNGLBUFFERSTORAGEPROC>(sdl.GL_GetProcAddress("glBufferStorage"));
    gl.MapBufferRange = reinterpret_cast<PFNGLMAPBUFFERRANGEPROC>(sdl.GL_GetProcAddress("glMapBufferRange"));
    gl.FenceSync = reinterpret_cast<PFNGLFENCESYNCPROC>(sdl.GL_GetProcAddress("glFenceSync"));
    gl.ClientWaitSync = reinterpret_cast<PFNGLCLIENTWAITSYNCPROC>(sdl.GL_GetProcAddress("glClientWaitSync"));
    gl.DeleteSync = reinterpret_cast<PFNGLDELETESYNCPROC>(sdl.GL_GetProcAddress("glDeleteSync"));
    return ok;
}

void make_current() {
    if (std::this_thread::get_id() != g_context_thread) {
        if (sdl.GL_MakeCurrent(g_window, g_context) != 0) {
            std::cerr << "[GX] SDL_GL_MakeCurrent failed: " << sdl.GetError() << "\n";
        }
        g_context_thread = std::this_thread::get_id();
    }
}

GLuint make_texture(int w, int h, GLenum internal, GLenum format, GLenum type) {
    GLuint t;
    gl.GenTextures(1, &t);
    gl.BindTexture(GL_TEXTURE_2D, t);
    gl.TexImage2D(GL_TEXTURE_2D, 0, internal, w, h, 0, format, type, nullptr);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    return t;
}

// ---------------------------------------------------------------------------------------------
// Texture decoding (GX tiled formats -> RGBA8)

inline uint32_t rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | (g << 8) | (b << 16) | (a << 24); }
inline uint32_t from565(uint16_t v) {
    const uint32_t r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
    return rgba((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2), 255);
}
inline uint32_t from5a3(uint16_t v) {
    if (v & 0x8000) {
        const uint32_t r = (v >> 10) & 31, g = (v >> 5) & 31, b = v & 31;
        return rgba((r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2), 255);
    }
    const uint32_t a = (v >> 12) & 7, r = (v >> 8) & 15, g = (v >> 4) & 15, b = v & 15;
    return rgba(r * 17, g * 17, b * 17, (a << 5) | (a << 2) | (a >> 1));
}
inline uint32_t from_ia8(uint16_t v) {
    const uint32_t i = v & 255, a = v >> 8;
    return rgba(i, i, i, a);
}

struct FormatInfo {
    int bw, bh, block_bytes;
};
FormatInfo format_info(uint32_t fmt) {
    switch (fmt) {
        case 0: case 8: return {8, 8, 32};    // I4, C4
        case 1: case 2: case 9: return {8, 4, 32};  // I8, IA4, C8
        case 3: case 4: case 5: case 10: return {4, 4, 32};  // IA8, RGB565, RGB5A3, C14X2
        case 6: return {4, 4, 64};   // RGBA8
        case 14: return {8, 8, 32};  // CMPR
        default: return {4, 4, 32};
    }
}

uint32_t texture_bytes(uint32_t fmt, int w, int h) {
    const FormatInfo fi = format_info(fmt);
    return uint32_t((w + fi.bw - 1) / fi.bw) * uint32_t((h + fi.bh - 1) / fi.bh) * uint32_t(fi.block_bytes);
}

uint32_t tlut_color(uint32_t tlut_fmt, uint32_t tlut_off, uint32_t index) {
    const uint32_t off = (tlut_off + index * 2u) & (sizeof(g_tmem) - 2u);
    const uint16_t v = uint16_t((g_tmem[off] << 8) | g_tmem[off + 1]);
    return tlut_fmt == 0 ? from_ia8(v) : tlut_fmt == 1 ? from565(v) : from5a3(v);
}

void decode_cmpr_block(const uint8_t* src, uint32_t* out, int stride) {
    const uint16_t c0 = uint16_t((src[0] << 8) | src[1]), c1 = uint16_t((src[2] << 8) | src[3]);
    uint32_t pal[4];
    const uint32_t p0 = from565(c0);
    const uint32_t p1 = from565(c1);
    pal[0] = p0;
    pal[1] = p1;
    const uint32_t r0 = p0 & 0xFFu, g0 = (p0 >> 8) & 0xFFu, b0 = (p0 >> 16) & 0xFFu;
    const uint32_t r1 = p1 & 0xFFu, g1 = (p1 >> 8) & 0xFFu, b1 = (p1 >> 16) & 0xFFu;
    if (c0 > c1) {
        pal[2] = (((r0 * 2u + r1) * 683u) >> 11) | ((((g0 * 2u + g1) * 683u) >> 11) << 8) |
                 ((((b0 * 2u + b1) * 683u) >> 11) << 16) | 0xFF000000u;
        pal[3] = (((r0 + r1 * 2u) * 683u) >> 11) | ((((g0 + g1 * 2u) * 683u) >> 11) << 8) |
                 ((((b0 + b1 * 2u) * 683u) >> 11) << 16) | 0xFF000000u;
    } else {
        pal[2] = ((r0 + r1) >> 1) | (((g0 + g1) >> 1) << 8) | (((b0 + b1) >> 1) << 16) | 0xFF000000u;
        pal[3] = 0u;
    }
    for (int y = 0; y < 4; ++y) {
        const uint8_t bits = src[4 + y];
        uint32_t* row = out + y * stride;
        row[0] = pal[bits >> 6];
        row[1] = pal[(bits >> 4) & 3];
        row[2] = pal[(bits >> 2) & 3];
        row[3] = pal[bits & 3];
    }
}

void decode_texture(const uint8_t* src, uint32_t fmt, int w, int h, uint32_t tlut_fmt, uint32_t tlut_off,
                    std::vector<uint32_t>& out, std::vector<uint32_t>& scratch) {
    const FormatInfo fi = format_info(fmt);
    const int bx_count = (w + fi.bw - 1) / fi.bw, by_count = (h + fi.bh - 1) / fi.bh;
    const int pw = bx_count * fi.bw, ph = by_count * fi.bh;
    std::vector<uint32_t>& target = (pw != w || ph != h) ? scratch : out;
    target.resize(size_t(pw) * ph);
    uint32_t pal[256];
    if (fmt == 8 || fmt == 9) {
        const int count = fmt == 8 ? 16 : 256;
        for (int i = 0; i < count; ++i) pal[i] = tlut_color(tlut_fmt, tlut_off, uint32_t(i));
    }
    for (int by = 0; by < by_count; ++by) {
        for (int bx = 0; bx < bx_count; ++bx) {
            const uint8_t* b = src + (size_t(by) * bx_count + bx) * fi.block_bytes;
            uint32_t* o = target.data() + size_t(by * fi.bh) * pw + bx * fi.bw;
            switch (fmt) {
                case 0:  // I4
                    for (int i = 0; i < 64; ++i) {
                        const uint32_t v = ((b[i / 2] >> ((i & 1) ? 0 : 4)) & 15) * 17;
                        o[(i / 8) * pw + i % 8] = rgba(v, v, v, v);
                    }
                    break;
                case 1:  // I8
                    for (int i = 0; i < 32; ++i) o[(i / 8) * pw + i % 8] = rgba(b[i], b[i], b[i], b[i]);
                    break;
                case 2:  // IA4
                    for (int i = 0; i < 32; ++i) {
                        const uint32_t a = (b[i] >> 4) * 17, v = (b[i] & 15) * 17;
                        o[(i / 8) * pw + i % 8] = rgba(v, v, v, a);
                    }
                    break;
                case 3:  // IA8
                    for (int i = 0; i < 16; ++i) o[(i / 4) * pw + i % 4] = from_ia8(uint16_t((b[i * 2] << 8) | b[i * 2 + 1]));
                    break;
                case 4:  // RGB565
                    for (int i = 0; i < 16; ++i) o[(i / 4) * pw + i % 4] = from565(uint16_t((b[i * 2] << 8) | b[i * 2 + 1]));
                    break;
                case 5:  // RGB5A3
                    for (int i = 0; i < 16; ++i) o[(i / 4) * pw + i % 4] = from5a3(uint16_t((b[i * 2] << 8) | b[i * 2 + 1]));
                    break;
                case 6:  // RGBA8: AR plane then GB plane
                    for (int i = 0; i < 16; ++i) {
                        o[(i / 4) * pw + i % 4] = rgba(b[i * 2 + 1], b[32 + i * 2], b[32 + i * 2 + 1], b[i * 2]);
                    }
                    break;
                case 8:  // C4
                    for (int i = 0; i < 64; ++i) {
                        const uint32_t idx = (b[i / 2] >> ((i & 1) ? 0 : 4)) & 15;
                        o[(i / 8) * pw + i % 8] = pal[idx];
                    }
                    break;
                case 9:  // C8
                    for (int i = 0; i < 32; ++i) o[(i / 8) * pw + i % 8] = pal[b[i]];
                    break;
                case 10:  // C14X2
                    for (int i = 0; i < 16; ++i) {
                        const uint32_t idx = ((b[i * 2] << 8) | b[i * 2 + 1]) & 0x3FFF;
                        o[(i / 4) * pw + i % 4] = tlut_color(tlut_fmt, tlut_off, idx);
                    }
                    break;
                case 14:  // CMPR: 2x2 DXT1 sub-blocks
                    for (int s = 0; s < 4; ++s) decode_cmpr_block(b + s * 8, o + (s / 2) * 4 * pw + (s % 2) * 4, pw);
                    break;
                default:
                    for (int y = 0; y < fi.bh; ++y)
                        for (int x = 0; x < fi.bw; ++x) o[y * pw + x] = rgba(255, 0, 255, 255);
            }
        }
    }
    if (pw != w || ph != h) {
        out.resize(size_t(w) * h);
        for (int y = 0; y < h; ++y) std::memcpy(&out[size_t(y) * w], &target[size_t(y) * pw], size_t(w) * 4);
    }
}

uint64_t hash_bytes(const uint8_t* p, size_t n) {
    uint64_t h = 1469598103934665603ULL;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t v;
        std::memcpy(&v, p + i, 8);
        h = (h ^ v) * 1099511628211ULL;
    }
    for (; i < n; ++i) h = (h ^ p[i]) * 1099511628211ULL;
    return h;
}

// Fast per-frame change detector for large textures (avoids hashing tens of MB every frame)
uint64_t hash_bytes_quick(const uint8_t* p, size_t n) {
    if (n <= 4096) return hash_bytes(p, n);
    uint64_t h = hash_bytes(p, 256) ^ (hash_bytes(p + n - 256, 256) * 0x9E3779B97F4A7C15ULL);
    const size_t span = n - 512;
    const size_t step = span / 8;
    for (size_t k = 0; k < 8; ++k) h ^= hash_bytes(p + 256 + k * step, 32) * (k + 17);
    return h;
}

struct SamplerCache {
    bool valid = false;
    uint32_t mode0 = 0, mode1 = 0;
    int aniso = -1;
    bool force_linear = false;
    bool clamp_s = false;
    bool clamp_t = false;
};

struct CachedTexture {
    GLuint id = 0;
    uint64_t hash = 0;
    uint64_t frame_checked = ~0ULL;
    uint64_t last_frame = 0;
    size_t vram_bytes = 0;
    int w = 0, h = 0;
    int levels = 1;          // mip levels uploaded from the game data
    bool generated = false;    // mip chain made by glGenerateMipmap
    bool dynamic = false;      // texture content changes over time (e.g. FMV video frames)
    uint64_t dynamic_until = 0; // frame deadline for frequent re-hash checks
    bool ui_sanitized = false; // alpha==0 RGB extruded/zeroed for clean 2D filtering
    bool ui_upscaled = false;  // Super-xBR 2D UI upscale applied
    SamplerCache sampler;
};
std::unordered_map<uint64_t, CachedTexture> g_textures;
size_t g_tex_vram_bytes = 0;
constexpr size_t kMaxTexVramBytes = 512u * 1024u * 1024u;
constexpr size_t kMaxTexCount = 2048u;
struct TexMru {
    uint64_t key = 0;
    uint32_t mode0_mip = 0;
    int cfg_mip = -1;
    bool ui_mode = false;
    CachedTexture* ct = nullptr;
};
constexpr size_t kTexMruSize = 2048u;
TexMru g_tex_mru[kTexMruSize] = {};
std::deque<std::pair<uint64_t, uint64_t>> g_pending_mipmaps;
struct EfbCopyTexture {
    GLuint id = 0;
    GLuint fbo = 0;
    uint64_t last_frame = 0;
    int w = 0, h = 0, scale = 0;
    bool hdr = false;
    SamplerCache sampler;
};
std::unordered_map<uint32_t, EfbCopyTexture> g_efb_copies;  // guest address -> texture made from the EFB
struct EfbCopyFlat {
    uint32_t addr = 0;
    EfbCopyTexture* ptr = nullptr;
};
std::vector<EfbCopyFlat> g_efb_copies_flat;
void rebuild_efb_copies_flat() {
    g_efb_copies_flat.clear();
    g_efb_copies_flat.reserve(g_efb_copies.size());
    for (auto& [a, t] : g_efb_copies) g_efb_copies_flat.push_back({a, &t});
}
uint64_t g_frame = 0;
GLuint g_white = 0;
std::atomic<bool> g_in_gameplay{false};

void log_gfx_config(const char* tag) {
    std::printf("[Gfx] %s: preset=%d efb=x%d(%dx%d) msaa=%dx hdr=%d fg=%d vsync=%d low_lat=%d drs=%d hud_sep=%d | "
                "aa=%d up=%d sharp=%d ui_up=%d bump=%d(%d) fog=%d | "
                "ae=%d bloom=%d ssao=%d ssgi=%d ssr=%d rays=%d dof=%d mblur=%d hd_tex=%d\n",
                tag, g_cfg.preset, g_scale, kEfbWidth * g_scale, kEfbHeight * g_scale, g_samples,
                g_efb_hdr ? 1 : 0, g_cfg.frame_gen, g_cfg.vsync, g_cfg.low_latency, g_cfg.drs, g_cfg.hud_separate,
                g_cfg.aa_mode, g_cfg.upscaler, g_cfg.sharpness, g_cfg.ui_upscale, g_cfg.bump_mapping,
                g_cfg.bump_strength, g_cfg.fog, g_cfg.auto_exposure, g_cfg.bloom, g_cfg.ssao, g_cfg.ssgi,
                g_cfg.ssr, g_cfg.god_rays, g_cfg.dof, g_cfg.motion_blur, g_cfg.hd_textures);
}

void log_session_summary() {
    if (g_session.summary_logged) return;
    g_session.summary_logged = true;
    const double dur = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_session.start_tp).count();
    const double gp_avg = g_session.gp_secs > 0 ? (g_session.gp_fps_sum / double(g_session.gp_secs)) : 0.0;
    const double gp_pct = g_session.gp_secs > 0 ? (100.0 * double(g_session.gp_secs_ge59) / double(g_session.gp_secs)) : 0.0;
    const double gp_min = (g_session.gp_secs > 0 && g_session.gp_min_fps < 1e8) ? g_session.gp_min_fps : 0.0;
    const log::DvdStats dvd = log::total_dvd_stats();
    std::printf("[Summary] dur=%.1fs frames=%llu | gameplay: avg=%.1f min=%.1f FPS (%.1f%% >=59fps over %llus) | "
                "peak: batches=%llu tris=%llu vram=%.1fMB | "
                "dvd: reads=%u disk_miss=%u total=%.1fMB | "
                "spikes=%llu (dvd=%llu guest=%llu gpu=%llu gx_cpu=%llu tex=%llu vbo=%llu swap=%llu other=%llu) | gl_err=%llu\n",
                dur, static_cast<unsigned long long>(g_frame), gp_avg, gp_min, gp_pct,
                static_cast<unsigned long long>(g_session.gp_secs),
                static_cast<unsigned long long>(g_session.peak_batches),
                static_cast<unsigned long long>(g_session.peak_tris),
                double(g_session.peak_vram_bytes) / (1024.0 * 1024.0),
                dvd.reads, dvd.disk_misses, double(dvd.bytes) / (1024.0 * 1024.0),
                static_cast<unsigned long long>(g_session.spikes_total),
                static_cast<unsigned long long>(g_session.spikes_dvd),
                static_cast<unsigned long long>(g_session.spikes_guest),
                static_cast<unsigned long long>(g_session.spikes_gpu),
                static_cast<unsigned long long>(g_session.spikes_gx_cpu),
                static_cast<unsigned long long>(g_session.spikes_tex),
                static_cast<unsigned long long>(g_session.spikes_vbo),
                static_cast<unsigned long long>(g_session.spikes_swap),
                static_cast<unsigned long long>(g_session.spikes_other),
                static_cast<unsigned long long>(g_session.gl_errors));
}

// Mip levels the sampler asks for (TX_SETMODE0 mip filter, TX_SETMODE1 max LOD), limited by the size
int texture_levels(const TexBinding& tb, int w, int h) {
    if (g_cfg.mipmaps == 0 || ((tb.mode0 >> 5) & 3) == 0) return 1;
    int full = 1;
    while ((std::max(w, h) >> full) > 0) ++full;
    const int max_lod = int((tb.mode1 >> 8) & 0xFF);
    return std::clamp((max_lod + 15) / 16 + 1, 1, std::min(full, 11));
}

int msaa_samples(int setting);
GLuint efb_read_fbo(int x, int y, int w, int h, bool depth);
void create_efb(int scale, int samples);

// ---------------------------------------------------------------------------------------------
// HD texture packs: textures/<hash>.png replaces a game texture; "Dump Textures" writes the originals to
// textures/dump/<hash>.png. The hash (16 hex digits) covers the base level data, its size / format and
// the palette, so it is stable from one run to the next.

std::unordered_map<uint64_t, std::string> g_hd_available;
bool g_hd_has_world_packs = false;
std::unordered_set<uint64_t> g_dumped;
std::atomic<PadType> g_pad_type{PadType::None};
std::atomic<bool> g_hd_rescan{false};
struct DecodedPng {
    int w = 0, h = 0;
    std::vector<uint32_t> px;
};
std::mutex g_hd_cache_mtx;
std::unordered_map<uint64_t, std::shared_ptr<const DecodedPng>> g_hd_decoded;
std::atomic<uint64_t> g_hd_gen{0};

bool load_png(const std::string& path, std::vector<uint32_t>& px, int& w, int& h);

uint64_t hd_hash(const uint8_t* src, uint32_t base_bytes, uint32_t image0, uint64_t tlut_hash) {
    return hash_bytes(src, base_bytes) ^ (uint64_t(image0 & 0xFFFFFFu) * 0x9E3779B97F4A7C15ULL) ^ tlut_hash;
}

std::string hd_name(uint64_t h) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)h);
    return buf;
}

void scan_hd_dir(const std::string& dir) {
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
        const std::filesystem::path& p = e.path();
        if (p.extension() != ".png" || p.stem().string().size() != 16) continue;
        char* end = nullptr;
        const std::string stem = p.stem().string();
        const uint64_t h = std::strtoull(stem.c_str(), &end, 16);
        if (end && *end == 0) g_hd_available[h] = p.string();
    }
}

void sanitize_transparent_rgb(std::vector<uint32_t>& px, int w, int h);

void scan_hd_textures() {
    PadType pt = g_pad_type.load();
    if (g_cfg.controller_icons == 1) pt = PadType::Xbox;
    else if (g_cfg.controller_icons == 2) pt = PadType::PlayStation;
    if (const char* env = std::getenv("SWA_PAD_TYPE")) {
        std::string v = env;
        for (char& c : v) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (v == "ps" || v == "playstation") pt = PadType::PlayStation;
        else if (v == "xbox") pt = PadType::Xbox;
    }
    static int s_last_hd = -1;
    static PadType s_last_pt = PadType::None;
    static bool s_scanned_once = false;
    const PadType effective_pt = (pt == PadType::PlayStation) ? PadType::PlayStation : PadType::Xbox;
    if (s_scanned_once && s_last_hd == g_cfg.hd_textures && s_last_pt == effective_pt) return;
    s_scanned_once = true;
    s_last_hd = g_cfg.hd_textures;
    s_last_pt = effective_pt;

    g_hd_available.clear();
    if (g_cfg.hd_textures) scan_hd_dir("textures");
    g_hd_has_world_packs = !g_hd_available.empty();
    const char* no_icons = std::getenv("SWA_NO_PAD_ICONS");
    std::vector<std::pair<uint64_t, std::string>> pad_jobs;
    if (!no_icons || no_icons[0] != '1') {
        const char* sub = (pt == PadType::PlayStation) ? "textures/ps" : "textures/xbox";
        scan_hd_dir(sub);
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(sub, ec)) {
            const std::filesystem::path& p = e.path();
            if (p.extension() != ".png" || p.stem().string().size() != 16) continue;
            char* end = nullptr;
            const uint64_t h = std::strtoull(p.stem().string().c_str(), &end, 16);
            if (end && *end == 0) pad_jobs.emplace_back(h, p.string());
        }
    }
    std::cout << "[GX] HD texture pack: " << g_hd_available.size() << " textures in textures/ (pad: "
              << (pt == PadType::PlayStation ? "PlayStation" : pt == PadType::Xbox ? "Xbox" : "default") << ")\n";
    const uint64_t gen = g_hd_gen.fetch_add(1, std::memory_order_acq_rel) + 1;
    {
        std::lock_guard lk(g_hd_cache_mtx);
        g_hd_decoded.clear();
    }
    if (!pad_jobs.empty()) {
        std::thread([jobs = std::move(pad_jobs), gen]() {
            for (const auto& [hh, path] : jobs) {
                if (g_hd_gen.load(std::memory_order_acquire) != gen) return;
                auto d = std::make_shared<DecodedPng>();
                if (load_png(path, d->px, d->w, d->h)) {
                    sanitize_transparent_rgb(d->px, d->w, d->h);
                    std::lock_guard lk(g_hd_cache_mtx);
                    if (g_hd_gen.load(std::memory_order_acquire) != gen) return;
                    g_hd_decoded.emplace(hh, std::move(d));
                }
            }
        }).detach();
    }
}

bool load_png(const std::string& path, std::vector<uint32_t>& px, int& w, int& h) {
    png_image img{};
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&img, path.c_str())) return false;
    img.format = PNG_FORMAT_RGBA;
    px.resize(size_t(img.width) * img.height);
    if (!png_image_finish_read(&img, nullptr, px.data(), 0, nullptr)) {
        std::cerr << "[GX] cannot read " << path << ": " << img.message << "\n";
        return false;
    }
    w = int(img.width);
    h = int(img.height);
    return true;
}

// PNG encoding runs on its own thread so dumping does not stall rendering
struct DumpJob {
    std::string path;
    int w, h;
    std::vector<uint32_t> px;
};
std::deque<DumpJob> g_dump_queue;
std::mutex g_dump_mutex;
std::condition_variable g_dump_cv;

void dump_texture(uint64_t h, const std::vector<uint32_t>& px, int w, int hgt) {
    if (!g_dumped.insert(h).second) return;
    static bool started = false;
    if (!started) {
        started = true;
        std::error_code ec;
        std::filesystem::create_directories("textures/dump", ec);
        std::thread([] {
            for (;;) {
                DumpJob job;
                {
                    std::unique_lock lk(g_dump_mutex);
                    g_dump_cv.wait(lk, [] { return !g_dump_queue.empty(); });
                    job = std::move(g_dump_queue.front());
                    g_dump_queue.pop_front();
                }
                if (std::filesystem::exists(job.path)) continue;
                png_image img{};
                img.version = PNG_IMAGE_VERSION;
                img.width = png_uint_32(job.w);
                img.height = png_uint_32(job.h);
                img.format = PNG_FORMAT_RGBA;
                if (!png_image_write_to_file(&img, job.path.c_str(), 0, job.px.data(), 0, nullptr))
                    std::cerr << "[GX] cannot write " << job.path << "\n";
            }
        }).detach();
    }
    {
        std::lock_guard lk(g_dump_mutex);
        g_dump_queue.push_back({"textures/dump/" + hd_name(h) + ".png", w, hgt, px});
    }
    g_dump_cv.notify_one();
}

// Per-draw GL state cache (pipeline state invalidated after EFB/post/menu; per-program uniforms persist in GL!)
struct ProgUniformCache {
    bool valid = false;
    uint64_t state_gen = 0;
    int num_stages = -1;
    std::array<std::array<uint32_t, 4>, 16> stages{};
    std::array<std::array<float, 4>, 4> regs{};
    std::array<std::array<float, 4>, 4> konst{};
    std::array<std::array<uint32_t, 4>, 4> swap{};
    uint32_t alpha_cmp = 0;
    std::array<uint32_t, 5> fog = {};
    int fog_enabled = -1;
    int num_ind = -1;
    bool ind_valid = false;
    uint32_t iref = 0;
    std::array<uint32_t, 2> ind_ss{};
    std::array<uint32_t, 9> ind_mtx{};
    std::array<uint32_t, 16> ind_cmd{};
    std::array<uint32_t, 8> ind_tex_img0{};
    float bump_str = -1.0f;
    int cr_enable = -1;
};
ProgUniformCache g_prog_u[PROG_COUNT];

struct GlStateCache {
    bool valid = false;
    int cur_prog = -1;
    int active_unit = -1;
    GLuint bound_tex[8] = {};
    uint32_t blend = 0, zmode = 0;
    uint32_t cull = ~0u;
    int cull_cfg = -1;
    int scissor[4] = {};
    int near_clip = -1;
    bool a2c = false;
    GLuint cur_fbo = 0;
} g_gl_cache;

void invalidate_gl_cache() {
    g_gl_cache.valid = false;
    g_gl_cache.cur_prog = -1;
    g_gl_cache.active_unit = -1;
    g_gl_cache.cull = ~0u;
    g_gl_cache.cull_cfg = -1;
    g_gl_cache.a2c = false;
    g_gl_cache.cur_fbo = 0;
}

void clear_async_xbr_pool();
void clear_async_hd_pool();

void drop_texture_cache() {
    clear_async_xbr_pool();
    clear_async_hd_pool();
    g_pending_mipmaps.clear();
    for (auto& [key, ct] : g_textures)
        if (ct.id) gl.DeleteTextures(1, &ct.id);
    g_textures.clear();
    g_tex_vram_bytes = 0;
    for (auto& e : g_tex_mru) e = {};
    invalidate_gl_cache();
}

void evict_textures_if_needed() {
    if (g_tex_vram_bytes <= kMaxTexVramBytes && g_textures.size() <= kMaxTexCount) return;
    int evicted = 0;
    for (auto it = g_textures.begin(); it != g_textures.end() && evicted < 16;) {
        if (g_frame > it->second.last_frame + 600ULL) {
            if (it->second.id) gl.DeleteTextures(1, &it->second.id);
            g_tex_vram_bytes -= std::min(g_tex_vram_bytes, it->second.vram_bytes);
            for (auto& m : g_tex_mru)
                if (m.ct == &it->second) m = {};
            it = g_textures.erase(it);
            ++evicted;
            ++g_fdiag.evictions;
            ++g_sdiag.evictions;
        } else {
            ++it;
        }
    }
    bool efb_erased = false;
    for (auto it = g_efb_copies.begin(); it != g_efb_copies.end();) {
        if (g_frame > it->second.last_frame + 600ULL) {
            if (it->second.fbo) gl.DeleteFramebuffers(1, &it->second.fbo);
            if (it->second.id) gl.DeleteTextures(1, &it->second.id);
            it = g_efb_copies.erase(it);
            efb_erased = true;
        } else {
            ++it;
        }
    }
    if (efb_erased) rebuild_efb_copies_flat();
}

struct BoundTexture {
    GLuint id;
    int levels;      // usable mip levels (1 = base only)
    bool generated;  // levels made by the driver rather than read from the game
    SamplerCache* sampler;
    bool is_efb_copy = false;
};

// Extrudes adjacent opaque edge colors into 1px alpha==0 borders (preventing dark GL_LINEAR fringes)
// and zeros stale hidden RGB inside transparent atlas gutters >1px from opaque texels.
void sanitize_transparent_rgb(std::vector<uint32_t>& px, int w, int h) {
    if (w <= 0 || h <= 0 || px.size() < size_t(w) * size_t(h)) return;
    const size_t n = size_t(w) * size_t(h);
    bool has_zero_a = false, has_nonzero_a = false;
    for (size_t i = 0; i < n; ++i) {
        const uint32_t a = (px[i] >> 24) & 0xFFu;
        if (a == 0u) has_zero_a = true;
        else has_nonzero_a = true;
        if (has_zero_a && has_nonzero_a) break;
    }
    if (!has_zero_a || !has_nonzero_a) return;

    static thread_local std::vector<uint32_t> src;
    src.assign(px.begin(), px.begin() + std::ptrdiff_t(n));
    for (int y = 0; y < h; ++y) {
        const int y0 = std::max(0, y - 1), y1 = std::min(h - 1, y + 1);
        for (int x = 0; x < w; ++x) {
            const size_t idx = size_t(y) * size_t(w) + size_t(x);
            if ((src[idx] >> 24) != 0u) continue;
            uint32_t sr = 0, sg = 0, sb = 0, sw = 0;
            const int x0 = std::max(0, x - 1), x1 = std::min(w - 1, x + 1);
            for (int ny = y0; ny <= y1; ++ny) {
                for (int nx = x0; nx <= x1; ++nx) {
                    if (nx == x && ny == y) continue;
                    const uint32_t c = src[size_t(ny) * size_t(w) + size_t(nx)];
                    const uint32_t a = (c >> 24) & 0xFFu;
                    if (a == 0u) continue;
                    sr += (c & 0xFFu) * a;
                    sg += ((c >> 8) & 0xFFu) * a;
                    sb += ((c >> 16) & 0xFFu) * a;
                    sw += a;
                }
            }
            if (sw > 0u) {
                const uint32_t r = std::min(255u, (sr + sw / 2u) / sw);
                const uint32_t g = std::min(255u, (sg + sw / 2u) / sw);
                const uint32_t b = std::min(255u, (sb + sw / 2u) / sw);
                px[idx] = r | (g << 8) | (b << 16);  // alpha stays 0
            } else {
                px[idx] = 0u;
            }
        }
    }
}

void sanitize_ia_rg8(std::vector<uint8_t>& rg, int w, int h) {
    if (w <= 0 || h <= 0 || rg.size() < size_t(w) * size_t(h) * 2u) return;
    const size_t n = size_t(w) * size_t(h);
    bool has_zero_a = false, has_nonzero_a = false;
    for (size_t i = 0; i < n; ++i) {
        if (rg[i * 2u + 1u] == 0u) has_zero_a = true;
        else has_nonzero_a = true;
        if (has_zero_a && has_nonzero_a) break;
    }
    if (!has_zero_a || !has_nonzero_a) return;

    static thread_local std::vector<uint8_t> src;
    src.assign(rg.begin(), rg.begin() + std::ptrdiff_t(n * 2u));
    for (int y = 0; y < h; ++y) {
        const int y0 = std::max(0, y - 1), y1 = std::min(h - 1, y + 1);
        for (int x = 0; x < w; ++x) {
            const size_t idx = size_t(y) * size_t(w) + size_t(x);
            if (src[idx * 2u + 1u] != 0u) continue;
            uint32_t si = 0, sw = 0;
            const int x0 = std::max(0, x - 1), x1 = std::min(w - 1, x + 1);
            for (int ny = y0; ny <= y1; ++ny) {
                for (int nx = x0; nx <= x1; ++nx) {
                    if (nx == x && ny == y) continue;
                    const size_t nidx = size_t(ny) * size_t(w) + size_t(nx);
                    const uint32_t a = src[nidx * 2u + 1u];
                    if (a == 0u) continue;
                    si += uint32_t(src[nidx * 2u]) * a;
                    sw += a;
                }
            }
            rg[idx * 2u] = (sw > 0u) ? uint8_t(std::min(255u, (si + sw / 2u) / sw)) : 0u;
        }
    }
}

// True centered Edge-Directed Super-xBR 2x upscaler in premultiplied-alpha space.
// Pass 1 reconstructs diagonal midpoints (x+0.5, y+0.5) along detected 45° contours;
// Pass 2 reconstructs horizontal/vertical midpoints along diamond contours;
// Final centered resampling evaluates at exact (-0.25, +0.25) texel centers (zero UV shift)
// with gentle anti-ringing edge sharpening — eliminates stair-stepping on 480p Wii fonts & UI.
void super_xbr_2x(const uint32_t* src, int w, int h, std::vector<uint32_t>& dst) {
    const int dw = w * 2, dh = h * 2;
    dst.resize(size_t(dw) * size_t(dh));
    if (w <= 0 || h <= 0) return;

    struct F4 {
        float r, g, b, a;
    };
    auto to_premul = [](uint32_t c) -> F4 {
        const float a = float((c >> 24) & 0xFFu);
        const float af = a * (1.0f / 255.0f);
        return {float(c & 0xFFu) * af, float((c >> 8) & 0xFFu) * af, float((c >> 16) & 0xFFu) * af, a};
    };
    auto to_rgba8 = [](const F4& p) -> uint32_t {
        const float a = std::clamp(p.a, 0.0f, 255.0f);
        if (a < 0.5f) return 0u;
        const float inv_a = 255.0f / a;
        const uint32_t r = uint32_t(std::clamp(p.r * inv_a, 0.0f, 255.0f) + 0.5f);
        const uint32_t g = uint32_t(std::clamp(p.g * inv_a, 0.0f, 255.0f) + 0.5f);
        const uint32_t b = uint32_t(std::clamp(p.b * inv_a, 0.0f, 255.0f) + 0.5f);
        const uint32_t ia = uint32_t(a + 0.5f);
        return r | (g << 8) | (b << 16) | (ia << 24);
    };
    auto luma_a = [](const F4& p) -> float {
        return 0.299f * p.r + 0.587f * p.g + 0.114f * p.b + 0.65f * p.a;
    };
    auto clamp4 = [](const F4& v, const F4& a, const F4& b, const F4& c, const F4& d) -> F4 {
        auto cl = [&](float F4::*f) {
            const float lo = std::min(std::min(a.*f, b.*f), std::min(c.*f, d.*f));
            const float hi = std::max(std::max(a.*f, b.*f), std::max(c.*f, d.*f));
            return std::clamp(v.*f, lo, hi);
        };
        return {cl(&F4::r), cl(&F4::g), cl(&F4::b), cl(&F4::a)};
    };
    auto blend4 = [](const F4& a, const F4& b, float t) -> F4 {
        const float u = 1.0f - t;
        return {a.r * u + b.r * t, a.g * u + b.g * t, a.b * u + b.b * t, a.a * u + b.a * t};
    };
    auto cubic4 = [](const F4& p0, const F4& p1, const F4& p2, const F4& p3, float w_outer) -> F4 {
        const float w_inner = 0.5f - w_outer;
        return {
            w_outer * (p0.r + p3.r) + w_inner * (p1.r + p2.r),
            w_outer * (p0.g + p3.g) + w_inner * (p1.g + p2.g),
            w_outer * (p0.b + p3.b) + w_inner * (p1.b + p2.b),
            w_outer * (p0.a + p3.a) + w_inner * (p1.a + p2.a),
        };
    };

    static std::vector<F4> S, D, H, V, stage;
    static std::vector<float> Y;
    const size_t n = size_t(w) * size_t(h);
    S.resize(n);
    Y.resize(n);
    for (size_t i = 0; i < n; ++i) {
        S[i] = to_premul(src[i]);
        Y[i] = luma_a(S[i]);
    }
    auto atS = [&](int x, int y) -> const F4& {
        return S[size_t(std::clamp(y, 0, h - 1)) * size_t(w) + size_t(std::clamp(x, 0, w - 1))];
    };
    auto atY = [&](int x, int y) -> float {
        return Y[size_t(std::clamp(y, 0, h - 1)) * size_t(w) + size_t(std::clamp(x, 0, w - 1))];
    };

    // Pass 1: Diagonal midpoint D(x+0.5, y+0.5) using Super-xBR 4x4 diagonal edge weights
    D.resize(n);
    constexpr float kW1 = -0.0625f;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float y00 = atY(x - 1, y - 1), y10 = atY(x, y - 1), y20 = atY(x + 1, y - 1), y30 = atY(x + 2, y - 1);
            const float y01 = atY(x - 1, y),     y11 = atY(x, y),     y21 = atY(x + 1, y),     y31 = atY(x + 2, y);
            const float y02 = atY(x - 1, y + 1), y12 = atY(x, y + 1), y22 = atY(x + 1, y + 1), y32 = atY(x + 2, y + 1);
            const float y03 = atY(x - 1, y + 2), y13 = atY(x, y + 2), y23 = atY(x + 1, y + 2), y33 = atY(x + 2, y + 2);

            // Gradient along '\' (main) vs '/' (anti)
            const float d_main = 2.0f * std::abs(y11 - y22) + std::abs(y00 - y11) + std::abs(y22 - y33) +
                                 0.5f * (std::abs(y10 - y21) + std::abs(y21 - y32) + std::abs(y01 - y12) + std::abs(y12 - y23));
            const float d_anti = 2.0f * std::abs(y21 - y12) + std::abs(y30 - y21) + std::abs(y12 - y03) +
                                 0.5f * (std::abs(y20 - y11) + std::abs(y11 - y02) + std::abs(y31 - y22) + std::abs(y22 - y13));

            const F4& p11 = atS(x, y), &p21 = atS(x + 1, y), &p12 = atS(x, y + 1), &p22 = atS(x + 1, y + 1);
            const F4 c_main = cubic4(atS(x - 1, y - 1), p11, p22, atS(x + 2, y + 2), kW1);
            const F4 c_anti = cubic4(atS(x + 2, y - 1), p21, p12, atS(x - 1, y + 2), kW1);
            const float denom = d_main + d_anti + 1e-4f;
            // Strong smoothstep bias toward the smoother contour direction
            const float r = std::clamp((d_anti - d_main) / denom, -1.0f, 1.0f);
            const float w_main = std::clamp(0.5f + 0.5f * r * 2.2f, 0.0f, 1.0f);
            D[size_t(y) * size_t(w) + size_t(x)] = clamp4(blend4(c_anti, c_main, w_main), p11, p21, p12, p22);
        }
    }

    auto atD = [&](int x, int y) -> const F4& {
        return D[size_t(std::clamp(y, 0, h - 1)) * size_t(w) + size_t(std::clamp(x, 0, w - 1))];
    };

    // Pass 2: Diamond edge-directed horizontal H(x+0.5, y) and vertical V(x, y+0.5) midpoints
    static std::vector<float> YD;
    YD.resize(n);
    for (size_t i = 0; i < n; ++i) YD[i] = luma_a(D[i]);
    auto atYD = [&](int x, int y) -> float {
        return YD[size_t(std::clamp(y, 0, h - 1)) * size_t(w) + size_t(std::clamp(x, 0, w - 1))];
    };
    H.resize(n);
    V.resize(n);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            // H(x+0.5, y) sits between S(x,y) & S(x+1,y) horizontally, D(x,y-1) & D(x,y) vertically
            const F4& sl = atS(x, y), &sr = atS(x + 1, y);
            const F4& du = atD(x, y - 1), &dd = atD(x, y);
            const float gh = std::abs(atY(x, y) - atY(x + 1, y));
            const float gv = std::abs(atYD(x, y - 1) - atYD(x, y));
            const F4 ch = cubic4(atS(x - 1, y), sl, sr, atS(x + 2, y), kW1);
            const F4 cv = blend4(du, dd, 0.5f);
            const float wh = std::clamp(0.5f + 0.5f * ((gv - gh) / (gh + gv + 1e-4f)) * 1.8f, 0.0f, 1.0f);
            H[size_t(y) * size_t(w) + size_t(x)] = clamp4(blend4(cv, ch, wh), sl, sr, du, dd);

            // V(x, y+0.5) sits between S(x,y) & S(x,y+1) vertically, D(x-1,y) & D(x,y) horizontally
            const F4& su = atS(x, y), &sd = atS(x, y + 1);
            const F4& dl = atD(x - 1, y), &dr = atD(x, y);
            const float gvv = std::abs(atY(x, y) - atY(x, y + 1));
            const float ghh = std::abs(atYD(x - 1, y) - atYD(x, y));
            const F4 cv2 = cubic4(atS(x, y - 1), su, sd, atS(x, y + 2), kW1);
            const F4 ch2 = blend4(dl, dr, 0.5f);
            const float wv = std::clamp(0.5f + 0.5f * ((ghh - gvv) / (ghh + gvv + 1e-4f)) * 1.8f, 0.0f, 1.0f);
            V[size_t(y) * size_t(w) + size_t(x)] = clamp4(blend4(ch2, cv2, wv), su, sd, dl, dr);
        }
    }

    auto atH = [&](int x, int y) -> const F4& {
        return H[size_t(std::clamp(y, 0, h - 1)) * size_t(w) + size_t(std::clamp(x, 0, w - 1))];
    };
    auto atV = [&](int x, int y) -> const F4& {
        return V[size_t(std::clamp(y, 0, h - 1)) * size_t(w) + size_t(std::clamp(x, 0, w - 1))];
    };
    auto eval_quad = [](const F4& p, const F4& h_n, const F4& v_n, const F4& d_n) -> F4 {
        // Exact centered (-0.25, +0.25) bilinear evaluation of the 2x Super-xBR grid
        return {
            0.5625f * p.r + 0.1875f * (h_n.r + v_n.r) + 0.0625f * d_n.r,
            0.5625f * p.g + 0.1875f * (h_n.g + v_n.g) + 0.0625f * d_n.g,
            0.5625f * p.b + 0.1875f * (h_n.b + v_n.b) + 0.0625f * d_n.b,
            0.5625f * p.a + 0.1875f * (h_n.a + v_n.a) + 0.0625f * d_n.a,
        };
    };

    stage.resize(size_t(dw) * size_t(dh));
    for (int y = 0; y < h; ++y) {
        F4* r0 = stage.data() + size_t(y * 2) * size_t(dw);
        F4* r1 = stage.data() + size_t(y * 2 + 1) * size_t(dw);
        for (int x = 0; x < w; ++x) {
            const F4& p = atS(x, y);
            const F4& hl = atH(x - 1, y), &hr = atH(x, y);
            const F4& vu = atV(x, y - 1), &vd = atV(x, y);
            r0[x * 2]     = eval_quad(p, hl, vu, atD(x - 1, y - 1));
            r0[x * 2 + 1] = eval_quad(p, hr, vu, atD(x, y - 1));
            r1[x * 2]     = eval_quad(p, hl, vd, atD(x - 1, y));
            r1[x * 2 + 1] = eval_quad(p, hr, vd, atD(x, y));
        }
    }

    // Gentle edge-preserving anti-ringing sharpen in premultiplied-alpha space
    constexpr float kSharp = 0.35f;
    for (int y = 0; y < dh; ++y) {
        const F4* row_u = stage.data() + size_t(std::max(0, y - 1)) * size_t(dw);
        const F4* row_c = stage.data() + size_t(y) * size_t(dw);
        const F4* row_d = stage.data() + size_t(std::min(dh - 1, y + 1)) * size_t(dw);
        uint32_t* out = dst.data() + size_t(y) * size_t(dw);
        for (int x = 0; x < dw; ++x) {
            const F4& c = row_c[x];
            if (c.a < 0.5f) {
                out[x] = 0u;
                continue;
            }
            const F4& l = row_c[std::max(0, x - 1)];
            const F4& r = row_c[std::min(dw - 1, x + 1)];
            const F4& u = row_u[x];
            const F4& d = row_d[x];
            auto sharpen = [&](float F4::*f) -> float {
                const float avg = 0.25f * (l.*f + r.*f + u.*f + d.*f);
                const float v = c.*f + kSharp * (c.*f - avg);
                const float lo = std::min(c.*f, std::min(std::min(l.*f, r.*f), std::min(u.*f, d.*f)));
                const float hi = std::max(c.*f, std::max(std::max(l.*f, r.*f), std::max(u.*f, d.*f)));
                return std::clamp(v, lo, hi);
            };
            out[x] = to_rgba8({sharpen(&F4::r), sharpen(&F4::g), sharpen(&F4::b), sharpen(&F4::a)});
        }
    }
}

// Background Super-xBR worker + binary disk cache (cache/ui_xbr/) to eliminate UI/menu hitches
struct XbrJob {
    uint64_t tex_key = 0;
    uint64_t tex_hash = 0;
    uint64_t disk_key = 0;
    int w = 0, h = 0, scale_mul = 2;
    std::vector<uint32_t> src_px;
};
struct XbrReady {
    uint64_t tex_key = 0;
    uint64_t tex_hash = 0;
    int w = 0, h = 0;
    std::vector<uint32_t> px;
};
struct AsyncXbrPool {
    std::mutex mtx;
    std::condition_variable cv;
    std::deque<XbrJob> pending;
    std::deque<XbrReady> ready;
    std::atomic<bool> has_ready{false};
    std::unordered_set<uint64_t> inflight;
    std::thread worker;
    bool started = false;
    bool stop = false;
    bool dir_ready = false;

    static std::string cache_path(uint64_t disk_key, int mul) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "cache/ui_xbr/%016llx_%dx.bin", (unsigned long long)disk_key, mul);
        return buf;
    }
    static bool load_disk(const std::string& path, int exp_w, int exp_h, std::vector<uint32_t>& out) {
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        uint32_t hdr[3] = {};
        if (!in.read(reinterpret_cast<char*>(hdr), sizeof(hdr))) return false;
        if (hdr[0] != 0x52425853u || int(hdr[1]) != exp_w || int(hdr[2]) != exp_h) return false;
        out.resize(size_t(exp_w) * exp_h);
        return bool(in.read(reinterpret_cast<char*>(out.data()), std::streamsize(out.size() * 4)));
    }
    void save_disk(const std::string& path, int w, int h, const std::vector<uint32_t>& px) {
        if (!dir_ready) {
            std::error_code ec;
            std::filesystem::create_directories("cache/ui_xbr", ec);
            dir_ready = true;
        }
        const std::string tmp = path + ".tmp";
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        const uint32_t hdr[3] = {0x52425853u, uint32_t(w), uint32_t(h)};
        out.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
        out.write(reinterpret_cast<const char*>(px.data()), std::streamsize(px.size() * 4));
        out.close();
        std::error_code ec;
        std::filesystem::rename(tmp, path, ec);
    }
    void ensure_started() {
        if (started) return;
        started = true;
        worker = std::thread([this]() {
            std::vector<uint32_t> tmp1, tmp2;
            for (;;) {
                XbrJob job;
                {
                    std::unique_lock lk(mtx);
                    cv.wait(lk, [&]() { return stop || !pending.empty(); });
                    if (stop && pending.empty()) return;
                    job = std::move(pending.front());
                    pending.pop_front();
                }
                const int tw = job.w * job.scale_mul;
                const int th = job.h * job.scale_mul;
                const std::string path = cache_path(job.disk_key, job.scale_mul);
                XbrReady res;
                res.tex_key = job.tex_key;
                res.tex_hash = job.tex_hash;
                res.w = tw;
                res.h = th;
                if (!load_disk(path, tw, th, res.px)) {
                    super_xbr_2x(job.src_px.data(), job.w, job.h, tmp1);
                    if (job.scale_mul == 4) {
                        super_xbr_2x(tmp1.data(), job.w * 2, job.h * 2, tmp2);
                        res.px = tmp2;
                    } else {
                        res.px = tmp1;
                    }
                    save_disk(path, tw, th, res.px);
                }
                {
                    std::lock_guard lk(mtx);
                    ready.push_back(std::move(res));
                    has_ready.store(true, std::memory_order_release);
                }
            }
        });
    }
    void enqueue_copy(uint64_t tex_key, uint64_t tex_hash, uint64_t disk_key, int w, int h, int scale_mul,
                      const std::vector<uint32_t>& src_px) {
        std::lock_guard lk(mtx);
        if (pending.size() >= 64) return;
        if (!inflight.insert(tex_key ^ tex_hash).second) return;
        ensure_started();
        XbrJob job;
        job.tex_key = tex_key;
        job.tex_hash = tex_hash;
        job.disk_key = disk_key;
        job.w = w;
        job.h = h;
        job.scale_mul = scale_mul;
        job.src_px = src_px;
        pending.push_back(std::move(job));
        cv.notify_one();
    }
    void clear_inflight() {
        std::lock_guard lk(mtx);
        pending.clear();
        ready.clear();
        has_ready.store(false, std::memory_order_release);
        inflight.clear();
    }
    ~AsyncXbrPool() {
        {
            std::lock_guard lk(mtx);
            stop = true;
        }
        cv.notify_all();
        if (worker.joinable()) worker.join();
    }
} g_xbr_pool;

void clear_async_xbr_pool() { g_xbr_pool.clear_inflight(); }

struct HdJob {
    uint64_t tex_key = 0;
    uint64_t tex_hash = 0;
    uint64_t hd_hash = 0;
    uint64_t gen = 0;
    std::string path;
    bool is_2d_ui = false;
};
struct HdReady {
    uint64_t tex_key = 0;
    uint64_t tex_hash = 0;
    std::shared_ptr<const DecodedPng> png;
    bool is_2d_ui = false;
};
struct AsyncHdPool {
    std::mutex mtx;
    std::condition_variable cv;
    std::deque<HdJob> pending;
    std::deque<HdReady> ready;
    std::atomic<bool> has_ready{false};
    std::unordered_set<uint64_t> inflight;
    std::thread worker;
    bool started = false;
    bool stop = false;

    void ensure_started() {
        if (started) return;
        started = true;
        worker = std::thread([this]() {
            for (;;) {
                HdJob job;
                {
                    std::unique_lock lk(mtx);
                    cv.wait(lk, [&]() { return stop || !pending.empty(); });
                    if (stop && pending.empty()) return;
                    job = std::move(pending.front());
                    pending.pop_front();
                }
                if (g_hd_gen.load(std::memory_order_acquire) != job.gen) continue;
                auto d = std::make_shared<DecodedPng>();
                if (!load_png(job.path, d->px, d->w, d->h)) continue;
                if (job.is_2d_ui) sanitize_transparent_rgb(d->px, d->w, d->h);
                {
                    std::lock_guard lk(g_hd_cache_mtx);
                    if (g_hd_gen.load(std::memory_order_acquire) != job.gen) continue;
                    g_hd_decoded.emplace(job.hd_hash, d);
                }
                {
                    std::lock_guard lk(mtx);
                    ready.push_back({job.tex_key, job.tex_hash, std::move(d), job.is_2d_ui});
                    has_ready.store(true, std::memory_order_release);
                }
            }
        });
    }
    void enqueue(uint64_t tex_key, uint64_t tex_hash, uint64_t hh, const std::string& path, bool is_2d_ui, uint64_t gen) {
        std::lock_guard lk(mtx);
        if (pending.size() >= 128) return;
        if (!inflight.insert(tex_key ^ tex_hash).second) return;
        ensure_started();
        pending.push_back({tex_key, tex_hash, hh, gen, path, is_2d_ui});
        cv.notify_one();
    }
    void clear_inflight() {
        std::lock_guard lk(mtx);
        pending.clear();
        ready.clear();
        has_ready.store(false, std::memory_order_release);
        inflight.clear();
    }
    ~AsyncHdPool() {
        {
            std::lock_guard lk(mtx);
            stop = true;
        }
        cv.notify_all();
        if (worker.joinable()) worker.join();
    }
} g_hd_pool;

void clear_async_hd_pool() { g_hd_pool.clear_inflight(); }

void drain_async_hd_uploads() {
    if (!g_hd_pool.has_ready.load(std::memory_order_acquire)) return;
    for (int n = 0; n < 6; ++n) {
        HdReady r;
        {
            std::lock_guard lk(g_hd_pool.mtx);
            if (g_hd_pool.ready.empty()) {
                g_hd_pool.has_ready.store(false, std::memory_order_release);
                break;
            }
            r = std::move(g_hd_pool.ready.front());
            g_hd_pool.ready.pop_front();
            if (g_hd_pool.ready.empty()) g_hd_pool.has_ready.store(false, std::memory_order_release);
        }
        if (!r.png) continue;
        auto it = g_textures.find(r.tex_key);
        if (it == g_textures.end() || !it->second.id || it->second.hash != r.tex_hash) continue;
        CachedTexture& ct = it->second;
        gl.ActiveTexture(GL_TEXTURE0);
        g_gl_cache.active_unit = 0;
        gl.BindTexture(GL_TEXTURE_2D, ct.id);
        g_gl_cache.bound_tex[0] = ct.id;
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, r.png->w, r.png->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, r.png->px.data());
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_RED);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_GREEN);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_BLUE);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ALPHA);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        const size_t new_vram = size_t(r.png->w) * size_t(r.png->h) * 4u;
        g_tex_vram_bytes += new_vram - std::min(g_tex_vram_bytes, ct.vram_bytes);
        ct.vram_bytes = new_vram;
        ct.w = r.png->w;
        ct.h = r.png->h;
        ct.levels = 1;
        ct.generated = false;
        ct.ui_sanitized = true;
        ct.ui_upscaled = true;
        ct.sampler.valid = false;
        ++g_fdiag.hd_up;
        ++g_sdiag.hd_up;
        if (!r.is_2d_ui && g_cfg.mipmaps != 0 && r.png->w > 1 && r.png->h > 1) {
            g_pending_mipmaps.emplace_back(r.tex_key, r.tex_hash);
        }
    }
}

void drain_pending_mipmaps() {
    if (g_pending_mipmaps.empty()) return;
    int done = 0;
    while (!g_pending_mipmaps.empty() && done < 4) {
        const auto [tex_key, tex_hash] = g_pending_mipmaps.front();
        g_pending_mipmaps.pop_front();
        auto it = g_textures.find(tex_key);
        if (it == g_textures.end() || !it->second.id || it->second.hash != tex_hash || it->second.generated) continue;
        CachedTexture& ct = it->second;
        gl.ActiveTexture(GL_TEXTURE0);
        g_gl_cache.active_unit = 0;
        gl.BindTexture(GL_TEXTURE_2D, ct.id);
        g_gl_cache.bound_tex[0] = ct.id;
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000);
        gl.GenerateMipmap(GL_TEXTURE_2D);
        ct.generated = true;
        ct.sampler.valid = false;
        const size_t extra = ct.vram_bytes / 3u;
        g_tex_vram_bytes += extra;
        ct.vram_bytes += extra;
        ++done;
        ++g_fdiag.mip_up;
        ++g_sdiag.mip_up;
    }
}

void drain_async_xbr_uploads() {
    if (!g_xbr_pool.has_ready.load(std::memory_order_acquire)) return;
    for (int n = 0; n < 4; ++n) {
        XbrReady r;
        {
            std::lock_guard lk(g_xbr_pool.mtx);
            if (g_xbr_pool.ready.empty()) {
                g_xbr_pool.has_ready.store(false, std::memory_order_release);
                break;
            }
            r = std::move(g_xbr_pool.ready.front());
            g_xbr_pool.ready.pop_front();
            if (g_xbr_pool.ready.empty()) g_xbr_pool.has_ready.store(false, std::memory_order_release);
        }
        auto it = g_textures.find(r.tex_key);
        if (it == g_textures.end() || !it->second.id || it->second.hash != r.tex_hash) continue;
        CachedTexture& ct = it->second;
        gl.ActiveTexture(GL_TEXTURE0);
        g_gl_cache.active_unit = 0;
        gl.BindTexture(GL_TEXTURE_2D, ct.id);
        g_gl_cache.bound_tex[0] = ct.id;
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, r.w, r.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, r.px.data());
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_RED);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_GREEN);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_BLUE);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ALPHA);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        const size_t new_vram = size_t(r.w) * r.h * 4u;
        g_tex_vram_bytes += new_vram - std::min(g_tex_vram_bytes, ct.vram_bytes);
        ct.vram_bytes = new_vram;
        ct.w = r.w;
        ct.h = r.h;
        ct.levels = 1;
        ct.ui_upscaled = true;
        ct.sampler.valid = false;
        ++g_fdiag.xbr_up;
        ++g_sdiag.xbr_up;
    }
}

BoundTexture bind_texture(WiiMemory& mem, const TexBinding& tb, int unit, bool is_2d_ui) {
    const uint32_t addr = 0x80000000u | ((tb.image3 & 0x00FFFFFFu) << 5);
    const int w = int(tb.image0 & 0x3FF) + 1, h = int((tb.image0 >> 10) & 0x3FF) + 1;
    const uint32_t fmt = (tb.image0 >> 20) & 0xF;
    if (!g_efb_copies_flat.empty()) {
        for (const EfbCopyFlat& e : g_efb_copies_flat) {
            if (e.addr == addr) {
                e.ptr->last_frame = g_frame;
                return {e.ptr->id, 1, false, &e.ptr->sampler, true};
            }
        }
    }

    const bool in_gp = g_in_gameplay.load(std::memory_order_relaxed);
    const uint32_t tlut_off = (tb.tlut & 0x3FF) << 9;
    const uint64_t fast_key = (uint64_t(addr) << 32) ^ (uint64_t(tb.image0) << 4) ^ (fmt >= 8 && fmt <= 10 ? tb.tlut : 0);
    const uint32_t mode0_mip = tb.mode0 & 0xE0u;
    TexMru& mru = g_tex_mru[((fast_key ^ (fast_key >> 29)) * 0x9E3779B97F4A7C15ULL) >> 53];
    if (mru.ct && mru.key == fast_key && mru.mode0_mip == mode0_mip && mru.cfg_mip == g_cfg.mipmaps &&
        (!is_2d_ui || mru.ui_mode || mru.ct->dynamic) && mru.ct->id) {
        const bool mru_dyn = mru.ct->dynamic && (g_frame < mru.ct->dynamic_until);
        const uint64_t mru_interval = mru_dyn ? 1u : (in_gp ? 64u : 8u);
        if ((g_frame - mru.ct->frame_checked) < mru_interval) {
            mru.ct->last_frame = g_frame;
            return {mru.ct->id, mru.ct->levels, mru.ct->generated, &mru.ct->sampler, false};
        }
    }

    int levels = texture_levels(tb, w, h);
    uint32_t bytes = 0;
    for (int l = 0; l < levels; ++l) bytes += texture_bytes(fmt, std::max(1, w >> l), std::max(1, h >> l));
    const uint8_t* src = mem.translate(addr, bytes);
    if (!src && levels > 1) {  // mip chain would run past the end of memory: base level only
        levels = 1;
        bytes = texture_bytes(fmt, w, h);
        src = mem.translate(addr, bytes);
    }
    if (!src) return {g_white, 1, false, nullptr};
    const uint32_t tlut_fmt = (tb.tlut >> 10) & 3;
    const uint64_t key = fast_key ^ (uint64_t(levels) << 58);
    CachedTexture& ct = g_textures[key];
    mru = {fast_key, mode0_mip, g_cfg.mipmaps, is_2d_ui, &ct};
    ct.last_frame = g_frame;
    const bool need_ui_sanitize = is_2d_ui && !ct.dynamic;
    const bool want_ui_upscale = need_ui_sanitize && (g_cfg.ui_upscale != 0) && (w >= 8 && h >= 8) &&
                                 (w <= 1024 && h <= 512);
    const bool is_dyn_now = ct.dynamic && (g_frame < ct.dynamic_until);
    const uint64_t check_interval = is_dyn_now ? 1u : (in_gp ? 64u : 8u);
    if (ct.id && (g_frame - ct.frame_checked) < check_interval &&
        (!need_ui_sanitize || (ct.ui_sanitized && (!want_ui_upscale || ct.ui_upscaled)))) {
        return {ct.id, ct.levels, ct.generated, &ct.sampler, false};
    }
    uint64_t h64 = hash_bytes_quick(src, bytes);
    const uint64_t tlut_hash =
        fmt >= 8 && fmt <= 10 ? hash_bytes(g_tmem + (tlut_off & (sizeof(g_tmem) - 1)), fmt == 8 ? 32 : 512) * 31 : 0;
    h64 ^= tlut_hash;
    ct.frame_checked = (!ct.id && g_frame >= 32u) ? (g_frame - (key & 31u)) : g_frame;
    const bool same_hash = (ct.id && ct.hash == h64);
    if (same_hash && (!need_ui_sanitize || (ct.ui_sanitized && (!want_ui_upscale || ct.ui_upscaled)))) {
        return {ct.id, ct.levels, ct.generated, &ct.sampler};
    }
    const bool is_dynamic_update = (ct.id != 0 && !same_hash);
    ct.hash = h64;
    ct.sampler.valid = false;
    if (is_dynamic_update) {
        ct.dynamic = true;
        ct.dynamic_until = g_frame + 60u;
    }
    const bool do_ui_upscale = !is_dynamic_update && !ct.dynamic && want_ui_upscale;
    const int scale_mul = do_ui_upscale ? ((g_cfg.ui_upscale >= 2 && (w * h) <= 256 * 256) ? 4 : 2) : 1;
    const int target_w = w * scale_mul;
    const int target_h = h * scale_mul;
    const bool reuse_storage = (ct.id != 0 && ct.w == target_w && ct.h == target_h && ct.levels == levels && !ct.generated);
    if (!ct.id) {
        gl.GenTextures(1, &ct.id);
        ++g_fdiag.new_tex;
        ++g_sdiag.new_tex;
    }
    if (g_gl_cache.active_unit != unit) {
        gl.ActiveTexture(GL_TEXTURE0 + unit);
        g_gl_cache.active_unit = unit;
    }
    gl.BindTexture(GL_TEXTURE_2D, ct.id);
    g_gl_cache.bound_tex[unit] = ct.id;
    uint64_t dump_hh = 0;
    if (!is_dynamic_update && (((g_hd_has_world_packs || is_2d_ui) && !g_hd_available.empty()) || g_cfg.dump_textures)) {
        const uint64_t hh = hd_hash(src, texture_bytes(fmt, w, h), tb.image0, tlut_hash);
        if (!g_hd_available.empty()) {
            const uint32_t* hd_data = nullptr;
            int hw = 0, hgt = 0;
            std::shared_ptr<const DecodedPng> cached_hd;
            if (auto it = g_hd_available.find(hh); it != g_hd_available.end()) {
                {
                    std::lock_guard lk(g_hd_cache_mtx);
                    if (auto dit = g_hd_decoded.find(hh); dit != g_hd_decoded.end()) cached_hd = dit->second;
                }
                if (cached_hd) {
                    hd_data = cached_hd->px.data();
                    hw = cached_hd->w;
                    hgt = cached_hd->h;
                } else {
                    // Decode HD PNG asynchronously so the render thread never stalls (0 ms p99 spike)
                    g_hd_pool.enqueue(key, h64, hh, it->second, is_2d_ui, g_hd_gen.load(std::memory_order_acquire));
                }
            }
            if (hd_data) {
                gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, hw, hgt, 0, GL_RGBA, GL_UNSIGNED_BYTE, hd_data);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_RED);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_GREEN);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_BLUE);
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ALPHA);
                ct.w = hw;
                ct.h = hgt;
                ct.levels = 1;
                ct.ui_sanitized = true;
                ct.ui_upscaled = true;
                ct.generated = false;
                gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
                if (!is_2d_ui && g_cfg.mipmaps != 0 && hw > 1 && hgt > 1) {
                    g_pending_mipmaps.emplace_back(key, h64);
                }
                const size_t new_vram = size_t(hw) * size_t(hgt) * 4u;
                g_tex_vram_bytes += new_vram - std::min(g_tex_vram_bytes, ct.vram_bytes);
                ct.vram_bytes = new_vram;
                return {ct.id, ct.levels, ct.generated, &ct.sampler, false};
            }
        }
        if (g_cfg.dump_textures) dump_hh = hh;
    }
    size_t uploaded_vram = 0;
    int final_w = w, final_h = h;
    const bool use_s3tc = (fmt == 14u && g_has_s3tc && (w & 3) == 0 && (h & 3) == 0 && dump_hh == 0 && !is_2d_ui);
    const bool sanitize_alpha = need_ui_sanitize;
    if (do_ui_upscale && dump_hh == 0) {
        static std::vector<uint32_t> decode_buf, decode_scratch;
        decode_texture(src, fmt, w, h, tlut_fmt, tlut_off, decode_buf, decode_scratch);
        sanitize_transparent_rgb(decode_buf, w, h);
        // Upload fast 1x texture immediately (0 ms stutter) and offload Super-xBR 2x/4x + disk cache to background worker
        if (ct.id && ct.w == w && ct.h == h && ct.levels == 1 && !ct.generated)
            gl.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, decode_buf.data());
        else
            gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, decode_buf.data());
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_RED);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_GREEN);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_BLUE);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ALPHA);
        uploaded_vram += size_t(w) * h * 4u;
        levels = 1;
        ct.ui_sanitized = true;
        ct.ui_upscaled = true;  // prevent re-decoding every frame while background worker finishes
        const uint64_t disk_key = h64 ^ (uint64_t(w) << 32) ^ (uint64_t(h) << 16) ^ uint64_t(fmt);
        g_xbr_pool.enqueue_copy(key, h64, disk_key, w, h, scale_mul, decode_buf);
    } else if (use_s3tc) {
        static constexpr std::array<uint8_t, 256> kCmprFlip = []() constexpr {
            std::array<uint8_t, 256> t{};
            for (int b = 0; b < 256; ++b)
                t[size_t(b)] = uint8_t(((b & 0x03) << 6) | ((b & 0x0C) << 2) | ((b & 0x30) >> 2) | ((b & 0xC0) >> 6));
            return t;
        }();
        static std::vector<uint8_t> dxt_buf;
        const uint8_t* level_src = src;
        for (int l = 0; l < levels; ++l) {
            const int lw = std::max(1, w >> l), lh = std::max(1, h >> l);
            const int dx = std::max(1, (lw + 3) / 4), dy = std::max(1, (lh + 3) / 4);
            const int mx = (lw + 7) / 8, my = (lh + 7) / 8;
            dxt_buf.resize(size_t(dx) * dy * 8u);
            for (int by = 0; by < my; ++by) {
                for (int bx = 0; bx < mx; ++bx) {
                    const uint8_t* mb = level_src + (size_t(by) * mx + bx) * 32u;
                    for (int s = 0; s < 4; ++s) {
                        const int tx = bx * 2 + (s & 1), ty = by * 2 + (s >> 1);
                        if (tx >= dx || ty >= dy) continue;
                        const uint8_t* sb = mb + s * 8;
                        uint8_t* db = dxt_buf.data() + (size_t(ty) * dx + tx) * 8u;
                        db[0] = sb[1];
                        db[1] = sb[0];
                        db[2] = sb[3];
                        db[3] = sb[2];
                        db[4] = kCmprFlip[sb[4]];
                        db[5] = kCmprFlip[sb[5]];
                        db[6] = kCmprFlip[sb[6]];
                        db[7] = kCmprFlip[sb[7]];
                    }
                }
            }
            gl.CompressedTexImage2D(GL_TEXTURE_2D, l, kGlCompressedRgbaS3tcDxt1Ext, lw, lh, 0, GLsizei(dxt_buf.size()), dxt_buf.data());
            uploaded_vram += dxt_buf.size();
            level_src += texture_bytes(fmt, lw, lh);
        }
    } else if ((fmt == 0u || fmt == 1u) && dump_hh == 0) {
        static std::vector<uint8_t> r8_buf;
        const uint8_t* level_src = src;
        gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (int l = 0; l < levels; ++l) {
            const int lw = std::max(1, w >> l), lh = std::max(1, h >> l);
            const int bx_c = (lw + 7) / 8, by_c = (lh + 7) / 8;
            r8_buf.resize(size_t(lw) * lh);
            if (fmt == 0u) {
                for (int by = 0; by < by_c; ++by) {
                    for (int bx = 0; bx < bx_c; ++bx) {
                        const uint8_t* b = level_src + (size_t(by) * bx_c + bx) * 32u;
                        const int max_y = std::min(8, lh - by * 8);
                        const int max_x = std::min(8, lw - bx * 8);
                        for (int y = 0; y < max_y; ++y) {
                            uint8_t* o = r8_buf.data() + size_t(by * 8 + y) * lw + bx * 8;
                            for (int x = 0; x < max_x; ++x) {
                                const int idx = y * 8 + x;
                                o[x] = uint8_t(((b[idx >> 1] >> ((idx & 1) ? 0 : 4)) & 15) * 17);
                            }
                        }
                    }
                }
            } else {
                const int by4_c = (lh + 3) / 4;
                for (int by = 0; by < by4_c; ++by) {
                    for (int bx = 0; bx < bx_c; ++bx) {
                        const uint8_t* b = level_src + (size_t(by) * bx_c + bx) * 32u;
                        const int max_y = std::min(4, lh - by * 4);
                        const int max_x = std::min(8, lw - bx * 8);
                        for (int y = 0; y < max_y; ++y) {
                            std::memcpy(r8_buf.data() + size_t(by * 4 + y) * lw + bx * 8, b + y * 8, size_t(max_x));
                        }
                    }
                }
            }
            if (reuse_storage)
                gl.TexSubImage2D(GL_TEXTURE_2D, l, 0, 0, lw, lh, GL_RED, GL_UNSIGNED_BYTE, r8_buf.data());
            else
                gl.TexImage2D(GL_TEXTURE_2D, l, GL_R8, lw, lh, 0, GL_RED, GL_UNSIGNED_BYTE, r8_buf.data());
            uploaded_vram += size_t(lw) * lh;
            level_src += texture_bytes(fmt, lw, lh);
        }
        gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_RED);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_RED);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_RED);
    } else if ((fmt == 2u || fmt == 3u) && dump_hh == 0) {
        static std::vector<uint8_t> rg8_buf;
        const uint8_t* level_src = src;
        gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
        const FormatInfo fi = format_info(fmt);
        for (int l = 0; l < levels; ++l) {
            const int lw = std::max(1, w >> l), lh = std::max(1, h >> l);
            const int bx_c = (lw + fi.bw - 1) / fi.bw, by_c = (lh + fi.bh - 1) / fi.bh;
            rg8_buf.resize(size_t(lw) * lh * 2u);
            for (int by = 0; by < by_c; ++by) {
                for (int bx = 0; bx < bx_c; ++bx) {
                    const uint8_t* b = level_src + (size_t(by) * bx_c + bx) * 32u;
                    const int max_y = std::min(fi.bh, lh - by * fi.bh);
                    const int max_x = std::min(fi.bw, lw - bx * fi.bw);
                    for (int y = 0; y < max_y; ++y) {
                        uint8_t* o = rg8_buf.data() + (size_t(by * fi.bh + y) * lw + bx * fi.bw) * 2u;
                        for (int x = 0; x < max_x; ++x) {
                            const int idx = y * fi.bw + x;
                            if (fmt == 2u) {
                                o[x * 2] = uint8_t((b[idx] & 15) * 17);
                                o[x * 2 + 1] = uint8_t((b[idx] >> 4) * 17);
                            } else {
                                o[x * 2] = b[idx * 2 + 1];
                                o[x * 2 + 1] = b[idx * 2];
                            }
                        }
                    }
                }
            }
            if (sanitize_alpha) sanitize_ia_rg8(rg8_buf, lw, lh);
            if (reuse_storage)
                gl.TexSubImage2D(GL_TEXTURE_2D, l, 0, 0, lw, lh, GL_RG, GL_UNSIGNED_BYTE, rg8_buf.data());
            else
                gl.TexImage2D(GL_TEXTURE_2D, l, GL_RG8, lw, lh, 0, GL_RG, GL_UNSIGNED_BYTE, rg8_buf.data());
            uploaded_vram += size_t(lw) * lh * 2u;
            level_src += texture_bytes(fmt, lw, lh);
        }
        gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_RED);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_RED);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_GREEN);
        ct.ui_sanitized = is_2d_ui;
        ct.ui_upscaled = false;
    } else {
        static std::vector<uint32_t> decode_buf, decode_scratch;
        const uint8_t* level_src = src;
        for (int l = 0; l < levels; ++l) {
            const int lw = std::max(1, w >> l), lh = std::max(1, h >> l);
            decode_texture(level_src, fmt, lw, lh, tlut_fmt, tlut_off, decode_buf, decode_scratch);
            if (l == 0 && dump_hh != 0) dump_texture(dump_hh, decode_buf, lw, lh);
            if (sanitize_alpha) sanitize_transparent_rgb(decode_buf, lw, lh);
            if (reuse_storage)
                gl.TexSubImage2D(GL_TEXTURE_2D, l, 0, 0, lw, lh, GL_RGBA, GL_UNSIGNED_BYTE, decode_buf.data());
            else
                gl.TexImage2D(GL_TEXTURE_2D, l, GL_RGBA8, lw, lh, 0, GL_RGBA, GL_UNSIGNED_BYTE, decode_buf.data());
            uploaded_vram += size_t(lw) * lh * 4u;
            level_src += texture_bytes(fmt, lw, lh);
        }
        ct.ui_sanitized = is_2d_ui;
        ct.ui_upscaled = false;
    }
    if (!do_ui_upscale && (fmt == 0u || fmt == 1u || use_s3tc)) {
        ct.ui_sanitized = is_2d_ui;
        ct.ui_upscaled = false;
    }
    ct.w = final_w;
    ct.h = final_h;
    ct.levels = levels;
    ct.generated = false;
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
    if (!is_2d_ui && !use_s3tc && levels == 1 && g_cfg.mipmaps == 2 && final_w > 1 && final_h > 1) {
        g_pending_mipmaps.emplace_back(key, h64);
    }
    g_tex_vram_bytes += uploaded_vram - std::min(g_tex_vram_bytes, ct.vram_bytes);
    ct.vram_bytes = uploaded_vram;
    return {ct.id, ct.levels, ct.generated, &ct.sampler};
}

// TX_SETMODE0: wrap S/T (bits 0-3), mag linear (4), mip mode (5-6: none / point / linear), min linear (7),
// LOD bias (9-16, signed, 1/32). TX_SETMODE1: min / max LOD (1/16).
void apply_sampler(const TexBinding& tb, const BoundTexture& bt, bool clamp_s, bool clamp_t) {
    const bool force_linear = (g_cfg.efb_scale > 1) || (g_cfg.ui_upscale != 0);
    if (bt.sampler && bt.sampler->valid && bt.sampler->mode0 == tb.mode0 && bt.sampler->mode1 == tb.mode1 &&
        bt.sampler->aniso == g_cfg.anisotropy && bt.sampler->force_linear == force_linear &&
        bt.sampler->clamp_s == clamp_s && bt.sampler->clamp_t == clamp_t)
        return;
    if (bt.sampler) {
        bt.sampler->valid = true;
        bt.sampler->mode0 = tb.mode0;
        bt.sampler->mode1 = tb.mode1;
        bt.sampler->aniso = g_cfg.anisotropy;
        bt.sampler->force_linear = force_linear;
        bt.sampler->clamp_s = clamp_s;
        bt.sampler->clamp_t = clamp_t;
    }
    static const GLint wraps[4] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT, GL_REPEAT};
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp_s ? GL_CLAMP_TO_EDGE : wraps[tb.mode0 & 3]);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp_t ? GL_CLAMP_TO_EDGE : wraps[(tb.mode0 >> 2) & 3]);
    const bool mag_linear = ((tb.mode0 >> 4) & 1) || force_linear;
    const bool min_linear = ((tb.mode0 >> 7) & 1) || force_linear;
    const uint32_t mip = (tb.mode0 >> 5) & 3;
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag_linear ? GL_LINEAR : GL_NEAREST);
    GLint minf = min_linear ? GL_LINEAR : GL_NEAREST;
    float min_lod = 0.0f, max_lod = 1000.0f, bias = 0.0f;
    if (bt.levels > 1) {
        if (g_cfg.anisotropy > 0) minf = GL_LINEAR_MIPMAP_LINEAR;
        else if (mip == 1) minf = min_linear ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST;
        else minf = min_linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR;
        min_lod = float(tb.mode1 & 0xFF) / 16.0f;
        max_lod = float((tb.mode1 >> 8) & 0xFF) / 16.0f;
        bias = float(int8_t((tb.mode0 >> 9) & 0xFF)) / 32.0f;
        if (g_cfg.anisotropy > 0) bias = std::min(bias, 0.0f);
    } else if (bt.generated) {
        minf = GL_LINEAR_MIPMAP_LINEAR;
    }
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minf);
    gl.TexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_LOD, min_lod);
    gl.TexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_LOD, max_lod);
    gl.TexParameterf(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, bias);
    static const float kAniso[5] = {1.0f, 2.0f, 4.0f, 8.0f, 16.0f};
    const float aniso =
        ((bt.levels > 1 || bt.generated) && (min_linear || mag_linear))
            ? std::min(kAniso[std::clamp(g_cfg.anisotropy, 0, 4)], g_max_aniso)
            : 1.0f;
    gl.TexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, aniso);
}

GLenum blend_factor(uint32_t f, bool is_src) {
    switch (f) {
        case 0: return GL_ZERO;
        case 1: return GL_ONE;
        case 2: return is_src ? GL_DST_COLOR : GL_SRC_COLOR;
        case 3: return is_src ? GL_ONE_MINUS_DST_COLOR : GL_ONE_MINUS_SRC_COLOR;
        case 4: return GL_SRC_ALPHA;
        case 5: return GL_ONE_MINUS_SRC_ALPHA;
        case 6: return GL_DST_ALPHA;
        default: return GL_ONE_MINUS_DST_ALPHA;
    }
}

const GLenum kCompare[8] = {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};

void set_efb_scissor(int x0, int y0, int x1, int y1, int scale = g_scale) {
    x0 = std::clamp(x0, 0, kEfbWidth);
    x1 = std::clamp(x1, 0, kEfbWidth);
    y0 = std::clamp(y0, 0, kEfbHeight);
    y1 = std::clamp(y1, 0, kEfbHeight);
    gl.Scissor(x0 * scale, (kEfbHeight - y1) * scale, std::max(0, x1 - x0) * scale,
               std::max(0, y1 - y0) * scale);
}

// SWA_DUMP_FRAMES=a,b,...: writes those presented frames (EFB copy source) to frame_<n>.ppm
void dump_frame(int sx, int sy, int sw, int sh) {
    static const std::vector<uint64_t> wanted = [] {
        std::vector<uint64_t> v;
        if (const char* e = std::getenv("SWA_DUMP_FRAMES")) {
            for (const char* p = e; *p;) {
                v.push_back(std::strtoull(p, const_cast<char**>(&p), 10));
                if (*p == ',') ++p;
                else if (*p) break;
            }
        }
        return v;
    }();
    bool use_live_name = false;
    static const bool poll_dump = std::getenv("SWA_DUMP_POLL") != nullptr;
    if (poll_dump && (g_frame & 31u) == 0u) {
        if (std::FILE* req = std::fopen("dump_request", "r")) {  // on-demand capture for remote testing
            std::fclose(req);
            std::remove("dump_request");
            use_live_name = true;
        }
    }
    if (!use_live_name && std::find(wanted.begin(), wanted.end(), g_frame) == wanted.end()) {
        return;
    }
    const std::string name = use_live_name ? "live.ppm" : ("frame_" + std::to_string(g_frame) + ".ppm");
    std::vector<uint8_t> px(size_t(sw) * sh * 4);
    gl.ReadPixels(sx, sy, sw, sh, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    std::ofstream f(name, std::ios::binary);
    f << "P6\n" << sw << " " << sh << "\n255\n";
    for (int y = sh - 1; y >= 0; --y)
        for (int x = 0; x < sw; ++x) f.write(reinterpret_cast<const char*>(&px[(size_t(y) * sw + x) * 4]), 3);
    std::cout << "[GX] dumped frame " << g_frame << "\n";
}


int active_refresh_hz() {
    static int s_cached_hz = 60;
    static uint64_t s_cached_frame = ~0ULL;
    if (s_cached_frame != ~0ULL && (g_frame - s_cached_frame) < 120u) return s_cached_hz;
    s_cached_frame = g_frame;
    if (!g_window || !sdl.GetCurrentDisplayMode) return s_cached_hz;
    const int idx = sdl.GetWindowDisplayIndex ? std::max(0, sdl.GetWindowDisplayIndex(g_window)) : 0;
    Sdl::SdlDisplayMode mode{};
    if (sdl.GetCurrentDisplayMode(idx, &mode) == 0 && mode.refresh_rate > 0) s_cached_hz = mode.refresh_rate;
    return s_cached_hz;
}

void sync_swap_interval(bool fg_active) {
    if (!sdl.GL_SetSwapInterval) return;
    int want = g_cfg.vsync ? 1 : 0;
    if (fg_active && g_cfg.vsync != 0) {
        const int hz = active_refresh_hz();
        if (hz >= 115 && hz < 135 && g_tear_supported != 0) want = -1;
        else want = 0;  // required so Frame Gen's 2 swaps/frame don't halve speed to 30 FPS on 60 Hz monitors
    }
    if (want == g_cur_swap_interval) return;
    if (want == -1) {
        if (sdl.GL_SetSwapInterval(-1) == 0) {
            g_tear_supported = 1;
            g_cur_swap_interval = -1;
        } else {
            g_tear_supported = 0;
            sdl.GL_SetSwapInterval(0);
            g_cur_swap_interval = 0;
        }
    } else {
        sdl.GL_SetSwapInterval(want);
        g_cur_swap_interval = want;
    }
}

void pace_until(std::chrono::steady_clock::time_point target) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= target) return;
    const auto coarse = target - std::chrono::microseconds(500);
    if (coarse > now) std::this_thread::sleep_until(coarse);
    while (std::chrono::steady_clock::now() < target) std::this_thread::yield();
}

void harvest_gpu_query_slot(int idx) {
    GpuFrameQuery& slot = g_gpu_frames[idx];
    if (!slot.pending || slot.count <= 0) return;
    for (int i = 0; i < slot.count; ++i) {
        GLuint64 avail = 0;
        gl.GetQueryObjectui64v(slot.q[i], GL_QUERY_RESULT_AVAILABLE, &avail);
        if (!avail) return;
    }
    GLuint64 total_ns = 0;
    for (int i = 0; i < slot.count; ++i) {
        GLuint64 ns = 0;
        gl.GetQueryObjectui64v(slot.q[i], GL_QUERY_RESULT, &ns);
        total_ns += ns;
    }
    g_last_gpu_ms = double(total_ns) * 1e-6;
    slot.pending = false;
    slot.count = 0;
}

void ensure_gpu_query_started() {
    if (g_gpu_q_active || !gl.GenQueries || !gl.BeginQuery || !gl.EndQuery || !gl.GetQueryObjectui64v) return;
    if (!g_gpu_frames[0].q[0]) {
        GLuint raw[kGpuQuerySlots * 2] = {};
        gl.GenQueries(kGpuQuerySlots * 2, raw);
        if (!raw[0]) return;
        for (int i = 0; i < kGpuQuerySlots; ++i) {
            g_gpu_frames[i].q[0] = raw[i * 2];
            g_gpu_frames[i].q[1] = raw[i * 2 + 1];
        }
    }
    harvest_gpu_query_slot(g_gpu_q_idx);
    GpuFrameQuery& slot = g_gpu_frames[g_gpu_q_idx];
    if (!slot.pending) {
        slot.count = 0;
        gl.BeginQuery(GL_TIME_ELAPSED, slot.q[0]);
        g_gpu_q_part = 0;
        g_gpu_q_active = true;
    }
}

void pause_gpu_query() {
    if (!g_gpu_q_active) return;
    gl.EndQuery(GL_TIME_ELAPSED);
    g_gpu_q_active = false;
    GpuFrameQuery& slot = g_gpu_frames[g_gpu_q_idx];
    slot.count = std::max(slot.count, g_gpu_q_part + 1);
}

void resume_gpu_query() {
    if (g_gpu_q_active || !gl.BeginQuery || !g_gpu_frames[0].q[1]) return;
    GpuFrameQuery& slot = g_gpu_frames[g_gpu_q_idx];
    if (!slot.pending && slot.count == 1) {
        gl.BeginQuery(GL_TIME_ELAPSED, slot.q[1]);
        g_gpu_q_part = 1;
        g_gpu_q_active = true;
    }
}

void finish_gpu_query() {
    pause_gpu_query();
    GpuFrameQuery& slot = g_gpu_frames[g_gpu_q_idx];
    if (!slot.pending && slot.count > 0) {
        slot.pending = true;
        g_gpu_q_idx = (g_gpu_q_idx + 1) % kGpuQuerySlots;
    }
    harvest_gpu_query_slot(g_gpu_q_idx);
}

int msaa_samples(int setting) { return std::clamp(1 << std::clamp(setting, 0, 3), 1, std::max(1, g_max_samples)); }

// Makes the EFB readable: with MSAA, resolves only the requested (x, y, w, h) rect when dirty or outside resolved rect.
GLuint efb_read_fbo(int x, int y, int w, int h, bool depth) {
    if (g_samples <= 1 || !g_efb_msaa_attached) return g_efb_fbo;
    const int x1 = x + w, y1 = y + h;
    const bool covered = !g_efb_resolve_dirty && x >= g_efb_res_x0 && y >= g_efb_res_y0 && x1 <= g_efb_res_x1 && y1 <= g_efb_res_y1;
    const bool need_col = !covered;
    const bool need_dep = depth && (!covered || !g_efb_depth_resolved);
    if (need_col || need_dep) {
        gl.Disable(GL_SCISSOR_TEST);
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g_efb_fbo);
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_resolve_fbo);
        gl.BlitFramebuffer(x, y, x1, y1, x, y, x1, y1,
                           (need_col ? GL_COLOR_BUFFER_BIT : 0u) | (need_dep ? GL_DEPTH_BUFFER_BIT : 0u), GL_NEAREST);
        ++g_fdiag.msaa_resolves;
        ++g_sdiag.msaa_resolves;
        if (g_efb_resolve_dirty) {
            g_efb_res_x0 = x;
            g_efb_res_y0 = y;
            g_efb_res_x1 = x1;
            g_efb_res_y1 = y1;
            g_efb_resolve_dirty = false;
            g_efb_depth_resolved = need_dep;
        } else {
            if (need_col) {
                g_efb_res_x0 = std::min(g_efb_res_x0, x);
                g_efb_res_y0 = std::min(g_efb_res_y0, y);
                g_efb_res_x1 = std::max(g_efb_res_x1, x1);
                g_efb_res_y1 = std::max(g_efb_res_y1, y1);
            }
            if (need_dep) g_efb_depth_resolved = true;
        }
    }
    return g_resolve_fbo;
}

void set_efb_msaa_attached(bool attach) {
    if (g_samples <= 1 || g_efb_msaa_attached == attach) return;
    const int w = kEfbWidth * g_scale, h = kEfbHeight * g_scale;
    gl.BindFramebuffer(GL_FRAMEBUFFER, g_efb_fbo);
    if (attach) {
        gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, g_ms_color);
        gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_ms_depth);
        gl.Disable(GL_SCISSOR_TEST);
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g_resolve_fbo);
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_efb_fbo);
        gl.BlitFramebuffer(0, 0, w, h, 0, 0, w, h,
                           GL_COLOR_BUFFER_BIT | (g_efb_depth ? GL_DEPTH_BUFFER_BIT : 0), GL_NEAREST);
        gl.BindFramebuffer(GL_FRAMEBUFFER, g_efb_fbo);
        std::memset(g_gl_cache.scissor, 0xFF, sizeof(g_gl_cache.scissor));
    } else {
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_efb_color, 0);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, g_efb_depth, 0);
    }
    g_efb_msaa_attached = attach;
}

// (Re)creates the EFB at an internal resolution and sample count. Single-sample contents are kept (scaled);
// a multisampled EFB starts cleared (a blit cannot write into it).
void create_efb(int scale, int samples) {
    invalidate_gl_cache();
    scale = std::clamp(scale, 1, 8);
    const int w = kEfbWidth * scale, h = kEfbHeight * scale;
    const int hud_scale = std::min(scale, 3);
    const int hw = kEfbWidth * hud_scale, hh = kEfbHeight * hud_scale;
    const bool need_depth_tex = (samples <= 1) || post::needs_depth(g_cfg);
    const bool hdr = (g_cfg.hdr_pipeline != 0);
    const GLuint color = make_texture(w, h, hdr ? GL_RGBA16F : GL_RGBA8, GL_RGBA, hdr ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE);
    const GLuint hud_color = make_texture(hw, hh, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    const GLuint hud_depth = make_texture(hw, hh, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    const GLuint depth = need_depth_tex ? make_texture(w, h, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT) : 0;
    if (depth) {
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    gl.Disable(GL_SCISSOR_TEST);
    const bool kept = g_efb_color != 0;
    if (kept) {
        const GLuint src = efb_read_fbo(0, 0, kEfbWidth * g_scale, kEfbHeight * g_scale, depth != 0 && g_efb_depth != 0);
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, src);
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_copy_fbo);
        gl.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        gl.BlitFramebuffer(0, 0, kEfbWidth * g_scale, kEfbHeight * g_scale, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        if (depth && g_efb_depth) {
            gl.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
            gl.BlitFramebuffer(0, 0, kEfbWidth * g_scale, kEfbHeight * g_scale, 0, 0, w, h, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            gl.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
        }
        gl.DeleteTextures(1, &g_efb_color);
        if (g_hud_color) gl.DeleteTextures(1, &g_hud_color);
        if (g_hud_depth) gl.DeleteTextures(1, &g_hud_depth);
        if (g_efb_depth) gl.DeleteTextures(1, &g_efb_depth);
        std::cout << "[GX] EFB x" << g_scale << " MSAA " << g_samples << " -> x" << scale << " (" << w << "x" << h
                  << ") MSAA " << samples << (hdr ? " HDR16F" : "") << "\n";
    }
    if (g_ms_color) {
        gl.DeleteRenderbuffers(1, &g_ms_color);
        gl.DeleteRenderbuffers(1, &g_ms_depth);
        g_ms_color = g_ms_depth = 0;
    }
    g_efb_color = color;
    g_hud_color = hud_color;
    g_hud_depth = hud_depth;
    g_efb_depth = depth;
    g_efb_hdr = hdr;
    g_scale = scale;
    g_hud_scale = hud_scale;
    g_samples = samples;
    g_efb_msaa_attached = (samples > 1);
    g_efb_resolve_dirty = true;
    g_efb_depth_resolved = false;
    if (!g_hud_fbo) gl.GenFramebuffers(1, &g_hud_fbo);
    gl.BindFramebuffer(GL_FRAMEBUFFER, g_hud_fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hud_color, 0);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, hud_depth, 0);
    gl.ColorMask(1, 1, 1, 1);
    gl.DepthMask(1);
    gl.ClearColor(0, 0, 0, 0);
    gl.ClearDepth(1.0);
    gl.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    gl.BindFramebuffer(GL_FRAMEBUFFER, g_resolve_fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
    gl.BindFramebuffer(GL_FRAMEBUFFER, g_efb_fbo);
    if (samples > 1) {
        gl.GenRenderbuffers(1, &g_ms_color);
        gl.BindRenderbuffer(GL_RENDERBUFFER, g_ms_color);
        gl.RenderbufferStorageMultisample(GL_RENDERBUFFER, samples, hdr ? GL_RGBA16F : GL_RGBA8, w, h);
        gl.GenRenderbuffers(1, &g_ms_depth);
        gl.BindRenderbuffer(GL_RENDERBUFFER, g_ms_depth);
        gl.RenderbufferStorageMultisample(GL_RENDERBUFFER, samples, GL_DEPTH_COMPONENT24, w, h);
        gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, g_ms_color);
        gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_ms_depth);
    } else {
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
    }
    if (!kept || samples > 1) {
        gl.ColorMask(1, 1, 1, 1);
        gl.DepthMask(1);
        gl.ClearColor(0, 0, 0, 1);
        gl.ClearDepth(1.0);
        gl.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }
    if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) std::cerr << "[GX] EFB framebuffer incomplete\n";
}

}  // namespace

bool init() {
    if (g_ready || g_failed) return g_ready;
    g_cfg = gfx::get();  // SWA_EFB_SCALE and the other SWA_<KEY> variables override swa_graphics.cfg
    g_cfg_version = gfx::version();
    g_scale = std::clamp(g_cfg.efb_scale, 1, 8);
    scan_hd_textures();
    if (const char* s = std::getenv("SWA_NO_VIDEO"); s && s[0] == '1') {
        g_failed = true;
        return false;
    }
    if (!create_context()) {
        std::cerr << "[GX] OpenGL 4.3 window unavailable, rendering disabled\n";
        g_failed = true;
        return false;
    }
    const GLuint vs = compile(GL_VERTEX_SHADER, kVertexShader);
    const GLuint vs_fast1 = compile(GL_VERTEX_SHADER, kVertexShaderFast1);
    const GLuint vs_fast2 = compile(GL_VERTEX_SHADER, kVertexShaderFast2);
    const bool flat_dbg = [] {
        const char* e = std::getenv("SWA_GX_FLAT");
        return e && e[0] == '1';
    }();
    auto prep_fsrc = [&](const char* base, const char* defines) {
        std::string s = base;
        if (flat_dbg) s.replace(s.find("    frag = outc;"), 16, "    frag = vec4(1.0, 0.0, 1.0, 1.0);");
        if (defines && defines[0]) {
            if (const size_t pos = s.find("#version 430 core\n"); pos != std::string::npos)
                s.insert(pos + 18, defines);
        }
        return s;
    };
    auto load_uniforms = [](GLuint prog, Uniforms& out, int mode) {
        // mode: 0 = full/noind, 1 = fast1, 2 = fast2
        out.num_stages = (mode != 0) ? -1 : gl.GetUniformLocation(prog, "u_num_stages");
        out.stage = gl.GetUniformLocation(prog, mode == 1 ? "u_stage0" : "u_stage");
        out.regs = gl.GetUniformLocation(prog, "u_regs");
        out.konst = gl.GetUniformLocation(prog, "u_konst");
        out.swap = mode == 1 ? -1 : gl.GetUniformLocation(prog, "u_swap");
        out.alpha_cmp = gl.GetUniformLocation(prog, "u_alpha_cmp");
        out.tex = gl.GetUniformLocation(prog, mode == 1 ? "u_tex0" : "u_tex");
        out.fog = gl.GetUniformLocation(prog, "u_fog");
        out.num_ind = (mode != 0) ? -1 : gl.GetUniformLocation(prog, "u_num_ind");
        out.iref = (mode != 0) ? -1 : gl.GetUniformLocation(prog, "u_iref");
        out.ind_ss = (mode != 0) ? -1 : gl.GetUniformLocation(prog, "u_ind_ss");
        out.ind_mtx = (mode != 0) ? -1 : gl.GetUniformLocation(prog, "u_ind_mtx");
        out.ind_cmd = (mode != 0) ? -1 : gl.GetUniformLocation(prog, "u_ind_cmd");
        out.texsize = (mode != 0) ? -1 : gl.GetUniformLocation(prog, "u_texsize");
        out.fog_color = gl.GetUniformLocation(prog, "u_fog_color");
        out.bump_str = gl.GetUniformLocation(prog, "u_bump_str");
        out.cr_enable = gl.GetUniformLocation(prog, "u_cr_enable");
        gl.UseProgram(prog);
        if (mode == 1) {
            gl.Uniform1i(out.tex, 0);
        } else if (mode == 2) {
            const GLint units[2] = {0, 1};
            gl.Uniform1iv(out.tex, 2, units);
        } else {
            const GLint units[8] = {0, 1, 2, 3, 4, 5, 6, 7};
            gl.Uniform1iv(out.tex, 8, units);
        }
    };
    auto link_prog = [&](ProgKind kind, GLuint vsh, const char* fbase, const char* defines, int mode) {
        const std::string fsrc = prep_fsrc(fbase, defines);
        const GLuint fsh = compile(GL_FRAGMENT_SHADER, fsrc.c_str());
        if (!fsh) return false;
        const GLuint p = gl.CreateProgram();
        gl.AttachShader(p, vsh);
        gl.AttachShader(p, fsh);
        gl.LinkProgram(p);
        GLint ok = 0;
        gl.GetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[4096];
            gl.GetProgramInfoLog(p, sizeof(log), nullptr, log);
            std::cerr << "[GX] program link error (" << int(kind) << "):\n" << log << "\n";
            return false;
        }
        g_progs[kind] = p;
        load_uniforms(p, g_u[kind], mode);
        return true;
    };
    if (!link_prog(PROG_FULL, vs, kFragmentShader, "", 0)) {
        g_failed = true;
        return false;
    }
    link_prog(PROG_FULL_EZ, vs, kFragmentShader, "#define OPAQUE_EARLY_Z\n", 0);
    link_prog(PROG_NOIND, vs, kFragmentShader, "#define NO_INDIRECT\n", 0);
    link_prog(PROG_NOIND_EZ, vs, kFragmentShader, "#define NO_INDIRECT\n#define OPAQUE_EARLY_Z\n", 0);
    link_prog(PROG_NOIND_NF, vs, kFragmentShader, "#define NO_INDIRECT\n#define NO_FOG\n", 0);
    link_prog(PROG_NOIND_EZ_NF, vs, kFragmentShader, "#define NO_INDIRECT\n#define OPAQUE_EARLY_Z\n#define NO_FOG\n", 0);
    link_prog(PROG_FAST2, vs_fast2, kFragmentShaderFast2, "", 2);
    link_prog(PROG_FAST2_EZ, vs_fast2, kFragmentShaderFast2, "#define OPAQUE_EARLY_Z\n", 2);
    link_prog(PROG_FAST2_NF, vs_fast2, kFragmentShaderFast2, "#define NO_FOG\n", 2);
    link_prog(PROG_FAST2_EZ_NF, vs_fast2, kFragmentShaderFast2, "#define OPAQUE_EARLY_Z\n#define NO_FOG\n", 2);
    link_prog(PROG_FAST1, vs_fast1, kFragmentShaderFast1, "", 1);
    link_prog(PROG_FAST1_EZ, vs_fast1, kFragmentShaderFast1, "#define OPAQUE_EARLY_Z\n", 1);
    link_prog(PROG_FAST1_NF, vs_fast1, kFragmentShaderFast1, "#define NO_FOG\n", 1);
    link_prog(PROG_FAST1_EZ_NF, vs_fast1, kFragmentShaderFast1, "#define OPAQUE_EARLY_Z\n#define NO_FOG\n", 1);
    gl.UseProgram(g_progs[PROG_FULL]);
    gl.GetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &g_max_aniso);
    gl.GetError();  // GL_MAX_TEXTURE_MAX_ANISOTROPY is core only since 4.6
    g_max_aniso = std::max(g_max_aniso, 1.0f);

    gl.GenVertexArrays(kNumVbos, g_vaos);
    gl.GenBuffers(kNumVbos, g_vbos);
    gl.GenBuffers(kNumVbos, g_ebos);
    const GLsizei stride = sizeof(Vertex);
    const bool use_persist = (gl.BufferStorage && gl.MapBufferRange && gl.FenceSync && gl.ClientWaitSync && gl.DeleteSync);
    if (gl.GetIntegerv && gl.GetStringi) {
        GLint next = 0;
        gl.GetIntegerv(GL_NUM_EXTENSIONS, &next);
        for (GLint i = 0; i < next; ++i) {
            const char* ext = reinterpret_cast<const char*>(gl.GetStringi(GL_EXTENSIONS, GLuint(i)));
            if (ext && std::strcmp(ext, "GL_EXT_texture_compression_s3tc") == 0) {
                g_has_s3tc = true;
                break;
            }
        }
    }
    if (gl.GetString) {
        const char* ren = reinterpret_cast<const char*>(gl.GetString(GL_RENDERER));
        const char* ver = reinterpret_cast<const char*>(gl.GetString(GL_VERSION));
        std::cout << "[GX] GPU: " << (ren ? ren : "unknown") << " | GL: " << (ver ? ver : "unknown")
                  << " | persistent VBO: " << (use_persist ? "on" : "off")
                  << " | S3TC: " << (g_has_s3tc ? "on" : "off") << "\n";
    }
    constexpr size_t kVboBytes = kVboCapacityVerts * sizeof(Vertex);
    constexpr size_t kEboBytes = kEboCapacityIdx * sizeof(uint32_t);
    for (int v = 0; v < kNumVbos; ++v) {
        gl.BindVertexArray(g_vaos[v]);
        gl.BindBuffer(GL_ARRAY_BUFFER, g_vbos[v]);
        gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_ebos[v]);
        if (use_persist) {
            constexpr GLbitfield kFlags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
            gl.BufferStorage(GL_ARRAY_BUFFER, GLsizeiptr(kVboBytes), nullptr, kFlags);
            void* ptr = gl.MapBufferRange(GL_ARRAY_BUFFER, 0, GLsizeiptr(kVboBytes), kFlags);
            if (ptr) {
                g_vbo_mapped[v] = static_cast<Vertex*>(ptr);
                g_vbo_allocated[v] = true;
            }
            gl.BufferStorage(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(kEboBytes), nullptr, kFlags);
            void* eptr = gl.MapBufferRange(GL_ELEMENT_ARRAY_BUFFER, 0, GLsizeiptr(kEboBytes), kFlags);
            if (eptr) {
                g_ebo_mapped[v] = static_cast<uint32_t*>(eptr);
                g_ebo_allocated[v] = true;
            }
        }
        gl.EnableVertexAttribArray(0);
        gl.VertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(offsetof(Vertex, pos)));
        gl.EnableVertexAttribArray(1);
        gl.VertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, reinterpret_cast<void*>(offsetof(Vertex, col0)));
        gl.EnableVertexAttribArray(2);
        gl.VertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, reinterpret_cast<void*>(offsetof(Vertex, col1)));
        for (int i = 0; i < 8; ++i) {
            gl.EnableVertexAttribArray(3 + i);
            gl.VertexAttribPointer(3 + i, 3, GL_FLOAT, GL_FALSE, stride,
                                   reinterpret_cast<void*>(offsetof(Vertex, tc) + sizeof(float) * 3 * i));
        }
    }
    gl.BindVertexArray(g_vaos[0]);
    gl.BindBuffer(GL_ARRAY_BUFFER, g_vbos[0]);
    gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_ebos[0]);

    gl.GetIntegerv(GL_MAX_SAMPLES, &g_max_samples);
    gl.GenFramebuffers(1, &g_efb_fbo);
    gl.GenFramebuffers(1, &g_resolve_fbo);
    gl.GenFramebuffers(1, &g_copy_fbo);
    create_efb(g_scale, msaa_samples(g_cfg.msaa));

    const uint32_t white = 0xFFFFFFFFu;
    g_white = make_texture(1, 1, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
    for (int i = 0; i < 8; ++i) {
        gl.ActiveTexture(GL_TEXTURE0 + i);
        gl.BindTexture(GL_TEXTURE_2D, g_white);
    }
    gl.ActiveTexture(GL_TEXTURE0);
    g_ready = true;
    std::cout << "[GX] OpenGL renderer ready (EFB x" << g_scale << ")\n";
    log_gfx_config("cfg");
    if (const char* e = std::getenv("SWA_GX_SELFTEST"); e && e[0] == '1') {
        DrawState st;
        st.stages[0] = {0x08FFFCu, 0x08FFF8u, 0, 0};  // color = ONE (konst path off), alpha = zero+...
        st.swap[0] = {0, 1, 2, 3};
        st.alpha_compare = 0x3F0000u;
        st.blend = 0x18u;
        std::vector<Vertex> tri(3);
        const float p[3][2] = {{-1, -1}, {3, -1}, {-1, 3}};
        for (int i = 0; i < 3; ++i) {
            tri[size_t(i)] = Vertex{};
            tri[size_t(i)].pos[0] = p[i][0];
            tri[size_t(i)].pos[1] = p[i][1];
            tri[size_t(i)].pos[3] = 1.0f;
        }
        static WiiMemory* none = nullptr;
        draw_triangles(*none, st, tri);
        uint8_t px[4] = {};
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g_efb_fbo);
        gl.ReadPixels(10, 10, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
        std::cout << "[GX] selftest pixel = " << int(px[0]) << "," << int(px[1]) << "," << int(px[2]) << ","
                  << int(px[3]) << " (GL error 0x" << std::hex << gl.GetError() << std::dec << ")\n";
    }
    return true;
}

void flush_batch();

bool available() { return g_ready; }

const gfx::GfxConfig& config() { return g_cfg; }

void note_projection(float p0, float p2, float p4, float p5, float zr, float zf, size_t weight) {
    for (ProjCandidate& c : g_proj_candidates) {
        if (c.p.p0 == p0 && c.p.p2 == p2 && c.p.p4 == p4 && c.p.p5 == p5 && c.p.zr == zr && c.p.zf == zf) {
            c.weight += weight;
            return;
        }
    }
    if (g_proj_candidates.size() >= 16) return;
    post::SceneDepth d;
    d.p0 = p0;
    d.p2 = p2;
    d.p4 = p4;
    d.p5 = p5;
    d.zr = zr;
    d.zf = zf;
    d.valid = true;
    g_proj_candidates.push_back({d, weight});
}

bool input_captured() { return ui::captures_input() || freecam::active(); }

std::atomic<float> g_hud_fps{60.0f};
std::atomic<float> g_hud_ms{16.67f};
std::atomic<bool> g_screenshot_req{false};
std::atomic<bool> g_werehog{false};
std::atomic<bool> g_loading_boost{false};
std::atomic<int64_t> g_last_dvd_io_ms{0};

bool in_gameplay_mode() { return g_in_gameplay.load(std::memory_order_relaxed); }
void note_loading_io() {
    g_last_dvd_io_ms.store(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(),
        std::memory_order_relaxed);
}
bool is_loading_boost() { return g_loading_boost.load(std::memory_order_relaxed); }

float current_fps() { return g_hud_fps.load(std::memory_order_relaxed); }
float current_frametime_ms() { return g_hud_ms.load(std::memory_order_relaxed); }
void request_screenshot() { g_screenshot_req.store(true, std::memory_order_relaxed); }

void set_rumble(bool on) {
    if (!g_ready || !g_pad || !sdl.GameControllerRumble) return;
    const int strength = std::clamp(g_cfg.rumble_strength, 0, 100);
    const uint16_t amp = (on && strength > 0) ? uint16_t((65535u * uint32_t(strength)) / 100u) : 0u;
    sdl.GameControllerRumble(g_pad, amp, amp, amp ? 3000u : 0u);
}

static void save_screenshot(int dw, int dh, const std::string& custom_path = {}) {
    if (dw <= 0 || dh <= 0) return;
    std::string out_path = custom_path;
    if (out_path.empty()) {
        std::error_code ec;
        std::filesystem::create_directories("screenshots", ec);
        const std::time_t t = std::time(nullptr);
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        char buf[128];
        std::snprintf(buf, sizeof(buf), "screenshots/swa_%04d%02d%02d_%02d%02d%02d.png",
                      tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
        out_path = buf;
    } else {
        std::error_code ec;
        const std::filesystem::path p(out_path);
        if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    }
    const char* path = out_path.c_str();
    std::vector<uint8_t> px(size_t(dw) * dh * 4u);
    gl.BindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    gl.ReadPixels(0, 0, dw, dh, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    FILE* f = std::fopen(path, "wb");
    if (!f) return;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop info = png ? png_create_info_struct(png) : nullptr;
    if (!png || !info || setjmp(png_jmpbuf(png))) {
        if (png) png_destroy_write_struct(&png, &info);
        std::fclose(f);
        return;
    }
    png_init_io(png, f);
    png_set_IHDR(png, info, png_uint_32(dw), png_uint_32(dh), 8, PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    std::vector<png_bytep> rows{size_t(dh)};
    for (int y = 0; y < dh; ++y) rows[y] = px.data() + size_t(dh - 1 - y) * dw * 4u;
    png_write_image(png, rows.data());
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);
    std::fclose(f);
    std::cout << "[PhotoMode] Screenshot saved: " << path << "\n";
}

bool pad_button(int button) { return g_ready && g_pad && sdl.GameControllerGetButton(g_pad, button) != 0; }

float pad_axis(int axis) { return g_ready && g_pad ? sdl.GameControllerGetAxis(g_pad, axis) / 32767.0f : 0.0f; }

bool key_held(int scancode) { return g_ready && sdl.GetKeyboardState(nullptr)[scancode] != 0; }

void release_context() {
    if (g_ready && g_context_thread == std::this_thread::get_id()) {
        flush_batch();
        invalidate_gl_cache();
        sdl.GL_MakeCurrent(g_window, nullptr);
        g_context_thread = std::thread::id();
    }
}

void acquire_context() {
    if (g_ready) make_current();
}

bool same_tex(const TexBinding& a, const TexBinding& b) {
    return a.used == b.used &&
           (!a.used || (a.mode0 == b.mode0 && a.mode1 == b.mode1 && a.image0 == b.image0 && a.image3 == b.image3 && a.tlut == b.tlut));
}

bool same_state(const DrawState& a, const DrawState& b) {
    if (a.state_gen != 0 && a.state_gen == b.state_gen) return true;
    if (a.is_hud_2d != b.is_hud_2d) return false;
    if (!same_tex(a.tex[0], b.tex[0]) || a.blend != b.blend || a.zmode != b.zmode || a.num_stages != b.num_stages ||
        a.alpha_compare != b.alpha_compare || a.cull != b.cull || a.num_ind != b.num_ind)
        return false;
    for (int i = 1; i < 8; ++i)
        if (!same_tex(a.tex[i], b.tex[i])) return false;
    for (int i = 0; i < a.num_stages; ++i)
        if (a.stages[size_t(i)] != b.stages[size_t(i)]) return false;
    if (a.regs != b.regs || a.konst != b.konst || a.swap != b.swap || a.fog != b.fog) return false;
    if (a.num_ind > 0) {
        if (a.iref != b.iref || a.ind_ss != b.ind_ss || a.ind_mtx != b.ind_mtx) return false;
        for (int i = 0; i < a.num_stages; ++i)
            if (a.ind_cmd[size_t(i)] != b.ind_cmd[size_t(i)]) return false;
    }
    for (int i = 0; i < 4; ++i)
        if (a.scissor[i] != b.scissor[i]) return false;
    return true;
}

// Consecutive draws with identical GX state are merged into one GL draw (flushed on any state change,
// TLUT load, EFB copy or context release)
DrawState g_batch_state;
std::vector<Vertex> g_batch;
std::vector<uint32_t> g_idx_batch;
WiiMemory* g_batch_mem = nullptr;

void submit_batch(WiiMemory& mem, const DrawState& st, const std::vector<Vertex>& verts, const std::vector<uint32_t>& idx);

void flush_batch() {
    if (g_idx_batch.empty()) return;
    submit_batch(*g_batch_mem, g_batch_state, g_batch, g_idx_batch);
    g_batch.clear();
    g_idx_batch.clear();
}

bool batch_begin(WiiMemory& mem, const DrawState& st, size_t reserve_verts, size_t reserve_idx,
                 std::vector<Vertex>*& out_verts, std::vector<uint32_t>*& out_idx) {
    if (!g_ready) return false;
    if (g_batch.capacity() < 4096) g_batch.reserve(4096);
    if (g_idx_batch.capacity() < 12288) g_idx_batch.reserve(12288);
    if (!g_idx_batch.empty() && (g_batch_mem != &mem || !same_state(st, g_batch_state))) flush_batch();
    if (g_idx_batch.empty()) {
        g_batch_state = st;
        g_batch_mem = &mem;
    }
    if (reserve_verts > 0 && g_batch.capacity() < g_batch.size() + reserve_verts)
        g_batch.reserve(g_batch.size() + reserve_verts);
    if (reserve_idx > 0 && g_idx_batch.capacity() < g_idx_batch.size() + reserve_idx)
        g_idx_batch.reserve(g_idx_batch.size() + reserve_idx);
    out_verts = &g_batch;
    out_idx = &g_idx_batch;
    return true;
}

void draw_triangles(WiiMemory& mem, const DrawState& st, const std::vector<Vertex>& verts) {
    if (verts.empty()) return;
    std::vector<Vertex>* b = nullptr;
    std::vector<uint32_t>* idx = nullptr;
    if (!batch_begin(mem, st, verts.size(), verts.size(), b, idx)) return;
    const uint32_t base = uint32_t(b->size());
    b->insert(b->end(), verts.begin(), verts.end());
    for (uint32_t i = 0; i < uint32_t(verts.size()); ++i) idx->push_back(base + i);
}

// Streaming 4-VBO/EBO rotating ring cursors (capacities defined above with kNumVbos)
size_t g_vbo_cursor = 0;
size_t g_ebo_cursor = 0;

bool opaque_alpha_cmp(uint32_t ac) {
    const uint32_t c0 = (ac >> 16) & 7u, c1 = (ac >> 19) & 7u, op = (ac >> 22) & 3u;
    return (op == 0u && c0 == 7u && c1 == 7u) ||
           (op == 1u && (c0 == 7u || c1 == 7u)) ||
           (op == 3u && ((c0 == 7u && c1 == 7u) || (c0 == 0u && c1 == 0u)));
}

bool is_fast1_state(const DrawState& st, int nind) {
    if (st.num_stages != 1 || nind != 0) return false;
    const uint32_t cenv = st.stages[0][0], aenv = st.stages[0][1], ord = st.stages[0][2];
    if (((cenv >> 16) & 3u) == 3u || ((aenv >> 16) & 3u) == 3u) return false;
    if (((cenv >> 22) & 3u) != 0u || ((aenv >> 22) & 3u) != 0u) return false;
    const bool need_tex = ((ord >> 6) & 1u) != 0u;
    if (need_tex && ((ord & 7u) != 0u || ((ord >> 3) & 7u) != 0u)) return false;
    if (((ord >> 7) & 7u) == 1u) return false;
    static constexpr std::array<uint32_t, 4> kIdSwap = {0u, 1u, 2u, 3u};
    if (st.swap[aenv & 3u] != kIdSwap) return false;
    if (need_tex && st.swap[(aenv >> 2) & 3u] != kIdSwap) return false;
    return true;
}

bool is_fast2_state(const DrawState& st, int nind) {
    if (st.num_stages != 2 || nind != 0) return false;
    for (int i = 0; i < 2; ++i) {
        const uint32_t cenv = st.stages[size_t(i)][0], aenv = st.stages[size_t(i)][1];
        if (((cenv >> 16) & 3u) == 3u || ((aenv >> 16) & 3u) == 3u) return false;
        const uint32_t ord = st.stages[size_t(i)][2];
        if (((ord >> 6) & 1u) != 0u) {
            if ((ord & 7u) >= 2u || ((ord >> 3) & 7u) >= 2u) return false;
        }
    }
    return true;
}

void submit_batch(WiiMemory& mem, const DrawState& st, const std::vector<Vertex>& verts, const std::vector<uint32_t>& idx) {
    static const bool s_exact_cpu_timer = (std::getenv("SWA_PERF_LOG") != nullptr);
    struct CpuTimerGuard {
        bool active;
        std::chrono::steady_clock::time_point t0;
        explicit CpuTimerGuard(bool on) : active(on), t0(on ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}
        ~CpuTimerGuard() {
            if (active) {
                g_frame_cpu_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                               std::chrono::steady_clock::now() - t0)
                                               .count());
            }
        }
    } cpu_timer(s_exact_cpu_timer);
    if (!g_frame_has_draw_tp) {
        g_frame_first_draw_tp = std::chrono::steady_clock::now();
        g_frame_has_draw_tp = true;
    }
    make_current();
    ensure_gpu_query_started();
    if (!st.is_hud_2d) g_has_3d_draws = true;
    const bool is_2d_ui = st.is_hud_2d || !g_has_3d_draws;
    const bool fresh = !g_gl_cache.valid;
    if (!st.is_hud_2d && g_samples > 1 && !g_efb_msaa_attached) {
        set_efb_msaa_attached(true);
        if (!fresh) gl.Enable(GL_SCISSOR_TEST);
    }
    const int nind = g_cfg.indirect != 0 ? std::min(st.num_ind, 4) : 0;
    const bool opaque = opaque_alpha_cmp(st.alpha_compare);
    const bool no_fog = !g_cfg.fog || ((st.fog[3] >> 21) & 7u) == 0u;
    ProgKind want = (opaque && g_progs[PROG_FULL_EZ] != 0) ? PROG_FULL_EZ : PROG_FULL;
    if (is_fast1_state(st, nind)) {
        const ProgKind k = opaque ? (no_fog ? PROG_FAST1_EZ_NF : PROG_FAST1_EZ) : (no_fog ? PROG_FAST1_NF : PROG_FAST1);
        if (g_progs[k] != 0) want = k;
    } else if (is_fast2_state(st, nind)) {
        const ProgKind k = opaque ? (no_fog ? PROG_FAST2_EZ_NF : PROG_FAST2_EZ) : (no_fog ? PROG_FAST2_NF : PROG_FAST2);
        if (g_progs[k] != 0) want = k;
    } else if (nind == 0) {
        const ProgKind k = opaque ? (no_fog ? PROG_NOIND_EZ_NF : PROG_NOIND_EZ) : (no_fog ? PROG_NOIND_NF : PROG_NOIND);
        if (g_progs[k] != 0) want = k;
    }
    ++g_perf_batches;
    g_perf_tris += idx.size() / 3u;
    ++g_frame_batches;
    g_frame_tris += idx.size() / 3u;
    ++g_perf_prog[want];
    const bool is_fast1 = (want >= PROG_FAST1 && want <= PROG_FAST1_EZ_NF);
    const bool is_fast2 = (want >= PROG_FAST2 && want <= PROG_FAST2_EZ_NF);
    const bool prog_switched = fresh || g_gl_cache.cur_prog != int(want);
    ProgUniformCache& pu = g_prog_u[want];
    const bool ufresh = !pu.valid;
    const Uniforms& cur_u = g_u[want];
    if (fresh) {
        gl.BindFramebuffer(GL_FRAMEBUFFER, g_efb_fbo);
        g_gl_cache.cur_fbo = g_efb_fbo;
        gl.Viewport(0, 0, kEfbWidth * g_scale, kEfbHeight * g_scale);
        gl.BindVertexArray(g_vaos[g_vbo_idx]);
        gl.BindBuffer(GL_ARRAY_BUFFER, g_vbos[g_vbo_idx]);
        gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_ebos[g_vbo_idx]);
        gl.Enable(GL_SCISSOR_TEST);
        for (int i = 0; i < 8; ++i) g_gl_cache.bound_tex[i] = 0;
    }
    if (prog_switched) {
        gl.UseProgram(g_progs[want]);
        g_gl_cache.cur_prog = int(want);
    }

    const bool same_bp = (!ufresh && st.state_gen != 0 && pu.state_gen == st.state_gen && pu.fog_enabled == g_cfg.fog);
    if (!same_bp) {
        if (!is_fast1 && !is_fast2 && (ufresh || pu.num_stages != st.num_stages)) {
            gl.Uniform1i(cur_u.num_stages, st.num_stages);
            pu.num_stages = st.num_stages;
        }
        bool stages_changed = ufresh;
        if (!stages_changed) {
            for (int i = 0; i < st.num_stages; ++i) {
                if (pu.stages[size_t(i)] != st.stages[size_t(i)]) {
                    stages_changed = true;
                    break;
                }
            }
        }
        if (stages_changed) {
            gl.Uniform4uiv(cur_u.stage, is_fast1 ? 1 : st.num_stages, &st.stages[0][0]);
            for (int i = 0; i < st.num_stages; ++i) pu.stages[size_t(i)] = st.stages[size_t(i)];
        }
        if (ufresh || pu.regs != st.regs) {
            gl.Uniform4fv(cur_u.regs, 4, &st.regs[0][0]);
            pu.regs = st.regs;
        }
        if (ufresh || pu.konst != st.konst) {
            gl.Uniform4fv(cur_u.konst, 4, &st.konst[0][0]);
            pu.konst = st.konst;
        }
        if (!is_fast1 && (ufresh || pu.swap != st.swap)) {
            gl.Uniform4uiv(cur_u.swap, 4, &st.swap[0][0]);
            pu.swap = st.swap;
        }
        if (!opaque && (ufresh || pu.alpha_cmp != st.alpha_compare)) {
            gl.Uniform1ui(cur_u.alpha_cmp, st.alpha_compare);
            pu.alpha_cmp = st.alpha_compare;
        }
    }
    const int tex_limit = is_fast1 ? 1 : is_fast2 ? 2 : 8;
    uint8_t tex_tc_mask[8] = {};
    if (st.is_hud_2d) {
        for (int s = 0; s < st.num_stages; ++s) {
            const uint32_t ord = st.stages[size_t(s)][2];
            if ((ord >> 6) & 1u) tex_tc_mask[ord & 7u] |= uint8_t(1u << ((ord >> 3) & 7u));
        }
        for (int k = 0; k < nind && k < 4; ++k) {
            const uint32_t tm = (st.iref >> (6 * k)) & 7u;
            const uint32_t tc = (st.iref >> (6 * k + 3)) & 7u;
            tex_tc_mask[tm] |= uint8_t(1u << tc);
        }
    }
    bool tex0_is_efb_copy = false;
    for (int i = 0; i < tex_limit; ++i) {
        if (!st.tex[i].used) continue;
        bool clamp_s = false, clamp_t = false;
        const bool need_s = (st.tex[i].mode0 & 3u) != 0u;
        const bool need_t = ((st.tex[i].mode0 >> 2) & 3u) != 0u;
        if (is_2d_ui && (need_s || need_t) && tex_tc_mask[i] != 0u && !verts.empty()) {
            bool can_s = need_s, can_t = need_t, have_uv = false;
            uint8_t mask = tex_tc_mask[i];
            while (mask && (can_s || can_t)) {
                const int tc = __builtin_ctz(mask);
                mask &= uint8_t(mask - 1u);
                for (const Vertex& v : verts) {
                    const float z = v.tc[tc][2];
                    const float u = (z != 0.0f) ? (v.tc[tc][0] / z) : v.tc[tc][0];
                    const float wv = (z != 0.0f) ? (v.tc[tc][1] / z) : v.tc[tc][1];
                    if (std::isfinite(u) && std::isfinite(wv)) {
                        have_uv = true;
                        if (can_s && (u < -1e-2f || u > 1.0f + 1e-2f)) can_s = false;
                        if (can_t && (wv < -1e-2f || wv > 1.0f + 1e-2f)) can_t = false;
                        if (!can_s && !can_t) break;
                    }
                }
            }
            if (have_uv) {
                clamp_s = can_s;
                clamp_t = can_t;
            }
        }
        const BoundTexture bt = bind_texture(mem, st.tex[i], i, is_2d_ui);
        if (bt.is_efb_copy) {
            clamp_s = true;
            clamp_t = true;
        }
        if (i == 0) tex0_is_efb_copy = bt.is_efb_copy;
        const bool force_linear = (g_cfg.efb_scale > 1) || (g_cfg.ui_upscale != 0);
        const bool need_bind = fresh || g_gl_cache.bound_tex[i] != bt.id;
        const bool need_sampler = !bt.sampler || !bt.sampler->valid || bt.sampler->mode0 != st.tex[i].mode0 ||
                                  bt.sampler->mode1 != st.tex[i].mode1 || bt.sampler->aniso != g_cfg.anisotropy ||
                                  bt.sampler->force_linear != force_linear ||
                                  bt.sampler->clamp_s != clamp_s || bt.sampler->clamp_t != clamp_t;
        if (need_bind || need_sampler) {
            if (g_gl_cache.active_unit != i) {
                gl.ActiveTexture(GL_TEXTURE0 + i);
                g_gl_cache.active_unit = i;
            }
            gl.BindTexture(GL_TEXTURE_2D, bt.id);
            g_gl_cache.bound_tex[i] = bt.id;
            if (need_sampler) apply_sampler(st.tex[i], bt, clamp_s, clamp_t);
        }
    }

    // Fog (BP 0xEE-0xF2): A and C are 20-bit floats (11-bit mantissa, 8-bit exponent, sign)
    if (!no_fog && (ufresh || pu.fog_enabled != g_cfg.fog || pu.fog != st.fog)) {
        const auto fog_float = [](uint32_t v) { return ((v >> 19) & 1u) << 31 | ((v >> 11) & 0xFFu) << 23 | (v & 0x7FFu) << 12; };
        const uint32_t fsel = g_cfg.fog ? (st.fog[3] >> 21) & 7u : 0u;
        uint32_t c_bits = fog_float(st.fog[3]);
        if (g_cfg.fog == 1) {  // Clear HD: push fog start toward the horizon and reduce milky mid-ground haze
            float c_val = 0.0f;
            std::memcpy(&c_val, &c_bits, sizeof(float));
            c_val += 0.22f;
            std::memcpy(&c_bits, &c_val, sizeof(float));
        }
        const GLuint fog[4] = {fog_float(st.fog[0]), c_bits, st.fog[1] & 0xFFFFFFu,
                               (st.fog[2] & 31u) | (((st.fog[3] >> 20) & 1u) << 5) | (fsel << 6)};
        gl.Uniform4uiv(cur_u.fog, 1, fog);
        const float fog_density = (g_cfg.fog == 1) ? 0.52f : 1.0f;
        gl.Uniform4f(cur_u.fog_color, float((st.fog[4] >> 16) & 255) / 255.0f, float((st.fog[4] >> 8) & 255) / 255.0f,
                     float(st.fog[4] & 255) / 255.0f, fog_density);
        pu.fog = st.fog;
        pu.fog_enabled = g_cfg.fog;
    }

    // Indirect texturing: only used in PROG_FULL(_EZ) when nind > 0, with per-field caching
    if (want == PROG_FULL || want == PROG_FULL_EZ) {
        if (ufresh || pu.num_ind != nind) {
            gl.Uniform1i(cur_u.num_ind, nind);
            pu.num_ind = nind;
        }
        if (nind > 0) {
            const bool iref_chg = ufresh || !pu.ind_valid || pu.iref != st.iref;
            if (iref_chg) {
                gl.Uniform1ui(cur_u.iref, st.iref);
                pu.iref = st.iref;
            }
            if (ufresh || !pu.ind_valid || pu.ind_ss != st.ind_ss) {
                gl.Uniform1uiv(cur_u.ind_ss, 2, st.ind_ss.data());
                pu.ind_ss = st.ind_ss;
            }
            bool cmd_chg = ufresh || !pu.ind_valid;
            if (!cmd_chg) {
                for (int i = 0; i < st.num_stages; ++i)
                    if (pu.ind_cmd[size_t(i)] != st.ind_cmd[size_t(i)]) { cmd_chg = true; break; }
            }
            if (cmd_chg) {
                gl.Uniform1uiv(cur_u.ind_cmd, st.num_stages, st.ind_cmd.data());
                for (int i = 0; i < st.num_stages; ++i) pu.ind_cmd[size_t(i)] = st.ind_cmd[size_t(i)];
            }
            if (ufresh || !pu.ind_valid || pu.ind_mtx != st.ind_mtx) {
                float mtx[6][4];
                const auto s11 = [](uint32_t v) {
                    int x = int(v & 0x7FF);
                    if (x & 0x400) x -= 0x800;
                    return float(x) / 1024.0f;
                };
                for (int m = 0; m < 3; ++m) {
                    const uint32_t a = st.ind_mtx[size_t(m * 3)], b = st.ind_mtx[size_t(m * 3 + 1)], c = st.ind_mtx[size_t(m * 3 + 2)];
                    const int scale = int(((a >> 22) & 3) | (((b >> 22) & 3) << 2) | (((c >> 22) & 3) << 4)) - 17;
                    const float pow2s = std::ldexp(1.0f, scale);
                    const float r0[4] = {s11(a), s11(b), s11(c), pow2s};
                    const float r1[4] = {s11(a >> 11), s11(b >> 11), s11(c >> 11), pow2s};
                    std::memcpy(mtx[m * 2], r0, sizeof(r0));
                    std::memcpy(mtx[m * 2 + 1], r1, sizeof(r1));
                }
                gl.Uniform4fv(cur_u.ind_mtx, 6, &mtx[0][0]);
                pu.ind_mtx = st.ind_mtx;
            }
            bool ts_chg = ufresh || !pu.ind_valid;
            if (!ts_chg) {
                for (int i = 0; i < 8; ++i) {
                    const uint32_t v = st.tex[i].used ? (st.tex[i].image0 & 0xFFFFFu) : 0u;
                    if (pu.ind_tex_img0[size_t(i)] != v) { ts_chg = true; break; }
                }
            }
            if (ts_chg) {
                float sizes[8][2];
                for (int i = 0; i < 8; ++i) {
                    const uint32_t v = st.tex[i].used ? (st.tex[i].image0 & 0xFFFFFu) : 0u;
                    pu.ind_tex_img0[size_t(i)] = v;
                    sizes[i][0] = st.tex[i].used ? float((v & 0x3FF) + 1) : 1.0f;
                    sizes[i][1] = st.tex[i].used ? float(((v >> 10) & 0x3FF) + 1) : 1.0f;
                }
                gl.Uniform2fv(cur_u.texsize, 8, &sizes[0][0]);
            }
            pu.ind_valid = true;
        }
    }
    const uint32_t b_src = (st.blend >> 8) & 7u;
    const uint32_t b_dst = (st.blend >> 5) & 7u;
    const bool color_upd = ((st.blend >> 3) & 1u) != 0u;
    const bool depth_upd = ((st.zmode >> 4) & 1u) != 0u;
    const bool is_sub = (st.blend & 1u) && (((st.blend >> 11) & 1u) != 0u);
    const bool is_additive = (st.blend & 1u) && !is_sub && (b_dst == 1u) && color_upd;
    const bool is_std_alpha = (st.blend & 1u) && !is_sub && (b_src == 4u && b_dst == 5u) && color_upd;
    const bool is_opaque_tex = !(st.blend & 1u) && color_upd && st.tex[0].used;
    const bool is_depth_mask = !color_upd && depth_upd;
    const bool uses_efb_copy = tex0_is_efb_copy;
    const bool is_quarter_efb = (st.scissor[0] <= 2 && st.scissor[1] <= 2 &&
                                 st.scissor[2] <= kEfbWidth / 2 + 2 && st.scissor[3] <= kEfbHeight / 2 + 2);
    const bool route_hud = (g_cfg.hud_separate != 0 && st.is_hud_2d &&
                            (is_std_alpha || is_additive || is_opaque_tex || is_depth_mask) &&
                            !uses_efb_copy && !is_quarter_efb &&
                            g_has_3d_draws && post::wanted(g_cfg) && g_hud_fbo != 0);
    if (cur_u.bump_str >= 0) {
        const float bstr = (!st.is_hud_2d && !(st.blend & 1u) && g_cfg.bump_mapping && g_cfg.bump_strength > 0)
                               ? (float(g_cfg.bump_strength) / 100.0f)
                               : 0.0f;
        if (ufresh || pu.bump_str != bstr) {
            gl.Uniform1f(cur_u.bump_str, bstr);
            pu.bump_str = bstr;
        }
    }
    const bool use_a2c = [&]() {
        if (st.is_hud_2d || opaque || (st.blend & 1u) != 0u || g_samples <= 1 || !g_efb_msaa_attached) return false;
        const uint32_t op0 = (st.alpha_compare >> 16) & 7u;
        const uint32_t op1 = (st.alpha_compare >> 19) & 7u;
        const uint32_t logic = (st.alpha_compare >> 22) & 3u;
        const bool gt0 = (op0 == 4u || op0 == 6u);
        const bool gt1 = (op1 == 4u || op1 == 6u);
        return (logic == 0u && ((gt0 && op1 == 7u) || (op0 == 7u && gt1))) ||
               (logic == 1u && ((gt0 && op1 == 0u) || (op0 == 0u && gt1)));
    }();
    if (cur_u.cr_enable >= 0) {
        const int cr_flags = ((!tex0_is_efb_copy && (is_2d_ui || g_cfg.tex_filter_3d != 0)) ? 1 : 0) |
                             (use_a2c ? 2 : 0) | (is_2d_ui ? 4 : 0);
        if (ufresh || pu.cr_enable != cr_flags) {
            gl.Uniform1i(cur_u.cr_enable, cr_flags);
            pu.cr_enable = cr_flags;
        }
    }
    if (fresh || g_gl_cache.a2c != use_a2c) {
        if (use_a2c) gl.Enable(kGlSampleAlphaToCoverage);
        else gl.Disable(kGlSampleAlphaToCoverage);
        g_gl_cache.a2c = use_a2c;
    }
    pu.state_gen = st.state_gen;
    pu.valid = true;

    const GLuint want_fbo = route_hud ? g_hud_fbo : g_efb_fbo;
    if (!route_hud) {
        g_efb_resolve_dirty = true;
        g_efb_depth_resolved = false;
    }
    const int fbo_scale = route_hud ? g_hud_scale : g_scale;
    if (fresh || g_gl_cache.cur_fbo != want_fbo) {
        gl.BindFramebuffer(GL_FRAMEBUFFER, want_fbo);
        g_gl_cache.cur_fbo = want_fbo;
        if (g_hud_scale != g_scale && (route_hud || !fresh)) {
            gl.Viewport(0, 0, kEfbWidth * fbo_scale, kEfbHeight * fbo_scale);
            std::memset(g_gl_cache.scissor, 0xFF, sizeof(g_gl_cache.scissor));
        }
    }
    if (route_hud && !g_has_hud_draws) {
        gl.Disable(GL_SCISSOR_TEST);
        gl.ColorMask(1, 1, 1, 1);
        gl.DepthMask(1);
        gl.ClearColor(0, 0, 0, 0);
        gl.ClearDepth(1.0);
        gl.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        gl.Enable(GL_SCISSOR_TEST);
        g_has_hud_draws = true;
        g_gl_cache.blend = ~0u;
        g_gl_cache.zmode = ~0u;
        std::memset(g_gl_cache.scissor, 0xFF, sizeof(g_gl_cache.scissor));
    }

    // PE state (bit 31 distinguishes HUD FBO blend setup from EFB blend setup so cache stays warm)
    const uint32_t b = st.blend;
    const uint32_t blend_key = (b & 0x7FFFFFFFu) | (route_hud ? 0x80000000u : 0u);
    if (fresh || g_gl_cache.blend != blend_key) {
        if (route_hud) {
            const GLboolean cm = color_upd ? 1 : 0;
            gl.ColorMask(cm, cm, cm, cm);
            if (!color_upd || !(b & 1u)) {
                gl.Disable(GL_BLEND);
            } else if (is_additive) {
                gl.Enable(GL_BLEND);
                gl.BlendEquation(GL_FUNC_ADD);
                gl.BlendFuncSeparate(blend_factor((b >> 8) & 7, true), GL_ONE, GL_ZERO, GL_ONE);
            } else {
                gl.Enable(GL_BLEND);
                gl.BlendEquation(GL_FUNC_ADD);
                gl.BlendFuncSeparate(blend_factor((b >> 8) & 7, true), blend_factor((b >> 5) & 7, false),
                                     GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            }
        } else {
            if (b & 1) {
                gl.Enable(GL_BLEND);
                gl.BlendEquation((b >> 11) & 1 ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
                if ((b >> 11) & 1) gl.BlendFunc(GL_ONE, GL_ONE);
                else gl.BlendFunc(blend_factor((b >> 8) & 7, true), blend_factor((b >> 5) & 7, false));
            } else {
                gl.Disable(GL_BLEND);
            }
            gl.ColorMask((b >> 3) & 1, (b >> 3) & 1, (b >> 3) & 1, (b >> 4) & 1);
        }
        g_gl_cache.blend = blend_key;
    }
    if (fresh || g_gl_cache.zmode != st.zmode) {
        if (st.zmode & 1) {
            gl.Enable(GL_DEPTH_TEST);
            gl.DepthFunc(kCompare[(st.zmode >> 1) & 7]);
        } else {
            gl.Disable(GL_DEPTH_TEST);
        }
        gl.DepthMask((st.zmode >> 4) & 1);
        g_gl_cache.zmode = st.zmode;
    }
    // GX geometry often sits exactly on the near plane: clamped by default, clipped on request
    if (fresh || g_gl_cache.near_clip != g_cfg.near_clip) {
        if (g_cfg.near_clip) gl.Disable(GL_DEPTH_CLAMP);
        else gl.Enable(GL_DEPTH_CLAMP);
        g_gl_cache.near_clip = g_cfg.near_clip;
    }
    const int cull_cfg = g_cfg.cull;
    const uint32_t want_cull = (cull_cfg != 0) ? st.cull : 0u;
    if (fresh || g_gl_cache.cull != want_cull || g_gl_cache.cull_cfg != cull_cfg) {
        if (want_cull == 0u) {
            gl.Disable(GL_CULL_FACE);
        } else {
            gl.Enable(GL_CULL_FACE);
            gl.FrontFace(cull_cfg == 2 ? GL_CW : GL_CCW);
            gl.CullFace(want_cull == 1u ? GL_BACK : want_cull == 2u ? GL_FRONT : GL_FRONT_AND_BACK);
        }
        g_gl_cache.cull = want_cull;
        g_gl_cache.cull_cfg = cull_cfg;
    }
    if (fresh || std::memcmp(g_gl_cache.scissor, st.scissor, sizeof(st.scissor)) != 0) {
        set_efb_scissor(st.scissor[0], st.scissor[1], st.scissor[2], st.scissor[3], fbo_scale);
        std::memcpy(g_gl_cache.scissor, st.scissor, sizeof(st.scissor));
    }
    g_gl_cache.valid = true;

    const size_t nv = verts.size(), ni = idx.size();
    if (g_vbo_mapped[g_vbo_idx] && g_ebo_mapped[g_vbo_idx] && nv <= kVboCapacityVerts && ni <= kEboCapacityIdx) {
        if (g_vbo_cursor + nv > kVboCapacityVerts || g_ebo_cursor + ni > kEboCapacityIdx) {
            if (g_vbo_fences[g_vbo_idx]) gl.DeleteSync(g_vbo_fences[g_vbo_idx]);
            g_vbo_fences[g_vbo_idx] = gl.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            g_vbo_idx = (g_vbo_idx + 1) & (kNumVbos - 1);
            ++g_fdiag.vbo_wraps;
            ++g_sdiag.vbo_wraps;
            if (g_vbo_fences[g_vbo_idx]) {
                gl.ClientWaitSync(g_vbo_fences[g_vbo_idx], GL_SYNC_FLUSH_COMMANDS_BIT, 1'000'000'000ULL);
                gl.DeleteSync(g_vbo_fences[g_vbo_idx]);
                g_vbo_fences[g_vbo_idx] = nullptr;
            }
            gl.BindVertexArray(g_vaos[g_vbo_idx]);
            gl.BindBuffer(GL_ARRAY_BUFFER, g_vbos[g_vbo_idx]);
            gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_ebos[g_vbo_idx]);
            g_vbo_cursor = 0;
            g_ebo_cursor = 0;
        }
        std::memcpy(g_vbo_mapped[g_vbo_idx] + g_vbo_cursor, verts.data(), nv * sizeof(Vertex));
        uint32_t* dst_idx = g_ebo_mapped[g_vbo_idx] + g_ebo_cursor;
        if (gl.DrawElementsBaseVertex) {
            std::memcpy(dst_idx, idx.data(), ni * sizeof(uint32_t));
            gl.DrawElementsBaseVertex(GL_TRIANGLES, GLsizei(ni), GL_UNSIGNED_INT,
                                      reinterpret_cast<void*>(g_ebo_cursor * sizeof(uint32_t)), GLint(g_vbo_cursor));
        } else {
            const uint32_t base_v = uint32_t(g_vbo_cursor);
            for (size_t k = 0; k < ni; ++k) dst_idx[k] = idx[k] + base_v;
            gl.DrawElements(GL_TRIANGLES, GLsizei(ni), GL_UNSIGNED_INT, reinterpret_cast<void*>(g_ebo_cursor * sizeof(uint32_t)));
        }
        g_vbo_cursor += nv;
        g_ebo_cursor += ni;
        return;
    }
    if (!g_vbo_allocated[g_vbo_idx] || !g_ebo_allocated[g_vbo_idx] || nv > kVboCapacityVerts || ni > kEboCapacityIdx ||
        g_vbo_cursor + nv > kVboCapacityVerts || g_ebo_cursor + ni > kEboCapacityIdx) {
        if (g_vbo_allocated[g_vbo_idx] && (g_vbo_cursor + nv > kVboCapacityVerts || g_ebo_cursor + ni > kEboCapacityIdx)) {
            g_vbo_idx = (g_vbo_idx + 1) & (kNumVbos - 1);
            ++g_fdiag.vbo_wraps;
            ++g_sdiag.vbo_wraps;
            gl.BindVertexArray(g_vaos[g_vbo_idx]);
            gl.BindBuffer(GL_ARRAY_BUFFER, g_vbos[g_vbo_idx]);
            gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, g_ebos[g_vbo_idx]);
        }
        const size_t vcap = std::max(kVboCapacityVerts, nv);
        const size_t ecap = std::max(kEboCapacityIdx, ni);
        gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(vcap * sizeof(Vertex)), nullptr, GL_STREAM_DRAW);
        gl.BufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(ecap * sizeof(uint32_t)), nullptr, GL_STREAM_DRAW);
        g_vbo_allocated[g_vbo_idx] = (vcap == kVboCapacityVerts);
        g_ebo_allocated[g_vbo_idx] = (ecap == kEboCapacityIdx);
        g_vbo_cursor = 0;
        g_ebo_cursor = 0;
    }
    static std::vector<uint32_t> tmp_idx;
    tmp_idx.resize(ni);
    const uint32_t base_v = uint32_t(g_vbo_cursor);
    for (size_t k = 0; k < ni; ++k) tmp_idx[k] = idx[k] + base_v;
    gl.BufferSubData(GL_ARRAY_BUFFER, GLintptr(g_vbo_cursor * sizeof(Vertex)), GLsizeiptr(nv * sizeof(Vertex)), verts.data());
    gl.BufferSubData(GL_ELEMENT_ARRAY_BUFFER, GLintptr(g_ebo_cursor * sizeof(uint32_t)), GLsizeiptr(ni * sizeof(uint32_t)), tmp_idx.data());
    gl.DrawElements(GL_TRIANGLES, GLsizei(ni), GL_UNSIGNED_INT, reinterpret_cast<void*>(g_ebo_cursor * sizeof(uint32_t)));
    g_vbo_cursor += nv;
    g_ebo_cursor += ni;
}

void load_tlut(WiiMemory& mem, uint32_t src_addr, uint32_t tmem_offset, uint32_t bytes) {
    const uint8_t* src = mem.translate(src_addr, bytes);
    if (!src || bytes == 0) return;
    constexpr uint32_t kMask = uint32_t(sizeof(g_tmem) - 1);
    const uint32_t off = tmem_offset & kMask;
    if (off + bytes <= sizeof(g_tmem)) {
        if (std::memcmp(g_tmem + off, src, bytes) == 0) return;
        flush_batch();
        std::memcpy(g_tmem + off, src, bytes);
    } else {
        flush_batch();
        const uint32_t first = uint32_t(sizeof(g_tmem)) - off;
        std::memcpy(g_tmem + off, src, first);
        std::memcpy(g_tmem, src + first, bytes - first);
    }
}

// Picks up settings changed in the menu (between two frames) or controller-type hot-swap
void apply_config() {
    if (g_hd_rescan.exchange(false)) {
        flush_batch();
        scan_hd_textures();
        drop_texture_cache();
    }
    const uint64_t v = gfx::version();
    if (v == g_cfg_version) return;
    flush_batch();
    const gfx::GfxConfig old = g_cfg;
    g_cfg = gfx::get();
    g_cfg_version = v;
    const bool depth_now = post::needs_depth(g_cfg);
    const bool need_depth_now = (msaa_samples(g_cfg.msaa) <= 1) || depth_now;
    const bool hdr_now = (g_cfg.hdr_pipeline != 0);
    const int target_scale = g_cfg.drs ? g_scale : g_cfg.efb_scale;
    if (g_cfg.efb_scale != old.efb_scale || target_scale != g_scale || msaa_samples(g_cfg.msaa) != g_samples ||
        hdr_now != g_efb_hdr || (need_depth_now && g_efb_depth == 0))
        create_efb(g_cfg.efb_scale != old.efb_scale ? g_cfg.efb_scale : target_scale, msaa_samples(g_cfg.msaa));
    if (g_cfg.mipmaps != old.mipmaps || g_cfg.hd_textures != old.hd_textures || g_cfg.dump_textures != old.dump_textures ||
        g_cfg.ui_upscale != old.ui_upscale || g_cfg.controller_icons != old.controller_icons)
        drop_texture_cache();
    if (g_cfg.hd_textures != old.hd_textures || g_cfg.controller_icons != old.controller_icons) scan_hd_textures();
    if (g_cfg.fullscreen != g_fullscreen && sdl.SetWindowFullscreen && !std::getenv("SWA_HIDDEN_WINDOW")) {
        sdl.SetWindowFullscreen(g_window, g_cfg.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0u);
        g_fullscreen = g_cfg.fullscreen;
    }
    if (g_cfg.vsync != old.vsync || g_cfg.frame_gen != old.frame_gen) {
        sync_swap_interval(g_cfg.frame_gen != 0);
    }
    log_gfx_config("cfg_changed");
}

void efb_copy(WiiMemory&, const CopyParams& cp) {
    if (!g_ready) return;
    flush_batch();
    if (cp.to_xfb) invalidate_gl_cache();
    make_current();
    const int sx = cp.src_x * g_scale, sy = (kEfbHeight - cp.src_y - cp.height) * g_scale;
    const int sw = cp.width * g_scale, sh = cp.height * g_scale;
    gl.Disable(GL_SCISSOR_TEST);
    if (cp.to_xfb) {
        drain_async_xbr_uploads();
        drain_async_hd_uploads();
        drain_pending_mipmaps();
        const int hsx = cp.src_x * g_hud_scale, hsy = (kEfbHeight - cp.src_y - cp.height) * g_hud_scale;
        const int hsw = cp.width * g_hud_scale, hsh = cp.height * g_hud_scale;
        const auto t_frame_enter = std::chrono::steady_clock::now();
        uint64_t sleep_swap_ns = 0;
        ensure_gpu_query_started();

        int dw = 0, dh = 0;
        sdl.GL_GetDrawableSize(g_window, &dw, &dh);
        int vw = dw, vh = dh;
        if (g_cfg.aspect_ratio != 2) {  // 0 = 4:3, 1 = 16:9, 2 = Fill Window
            const float aspect = (g_cfg.aspect_ratio == 0) ? (4.0f / 3.0f) : (16.0f / 9.0f);
            vh = int(std::lround(float(dw) / aspect));
            if (vh > dh) {
                vh = dh;
                vw = int(std::lround(float(dh) * aspect));
            }
        }
        const int vx = (dw - vw) / 2, vy = (dh - vh) / 2;
        const bool need_depth = g_has_3d_draws && post::needs_depth(g_cfg);
        const GLuint rd = efb_read_fbo(sx, sy, sw, sh, need_depth);
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, rd);
        dump_frame(sx, sy, sw, sh);
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        if (vw != dw || vh != dh) {
            gl.ColorMask(1, 1, 1, 1);
            gl.ClearColor(0, 0, 0, 1);
            gl.Clear(GL_COLOR_BUFFER_BIT);
        }

        // Low Latency Mode: 2-slot fence ring waiting on frame N-1 before frame N's post-FX/present
        static GLsync g_latency_fences[2] = {nullptr, nullptr};
        static int g_latency_slot = 0;
        if (g_cfg.low_latency != 0 && g_cfg.frame_gen == 0 && gl.FenceSync && gl.ClientWaitSync && gl.DeleteSync) {
            const int prev_slot = g_latency_slot ^ 1;
            if (g_latency_fences[prev_slot]) {
                const auto w0 = std::chrono::steady_clock::now();
                gl.ClientWaitSync(g_latency_fences[prev_slot], GL_SYNC_FLUSH_COMMANDS_BIT, 50000000ULL);
                gl.DeleteSync(g_latency_fences[prev_slot]);
                g_latency_fences[prev_slot] = nullptr;
                sleep_swap_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                              std::chrono::steady_clock::now() - w0)
                                              .count());
            }
        } else if (gl.DeleteSync) {
            for (int i = 0; i < 2; ++i) {
                if (g_latency_fences[i]) {
                    gl.DeleteSync(g_latency_fences[i]);
                    g_latency_fences[i] = nullptr;
                }
            }
        }

        const int64_t now_io_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                      std::chrono::steady_clock::now().time_since_epoch())
                                      .count();
        const bool loading_now = (now_io_ms - g_last_dvd_io_ms.load(std::memory_order_relaxed) < 300) &&
                                 !g_has_3d_draws;
        const bool blank_now = (g_frame_batches == 0u);
        static bool s_have_prev_scene = false;
        static bool s_prev_has_3d = false;
        static bool s_prev_loading = false;
        static bool s_prev_blank = false;
        static int s_prev_vw = 0, s_prev_vh = 0;
        if (s_have_prev_scene) {
            if (s_prev_has_3d != g_has_3d_draws || s_prev_loading != loading_now ||
                s_prev_blank != blank_now || s_prev_vw != vw || s_prev_vh != vh) {
                post::reset_fg_history();
            }
        }
        s_have_prev_scene = true;
        s_prev_has_3d = g_has_3d_draws;
        s_prev_loading = loading_now;
        s_prev_blank = blank_now;
        s_prev_vw = vw;
        s_prev_vh = vh;

        static const auto g_t0 = std::chrono::steady_clock::now();
        const float time_sec = std::chrono::duration<float>(std::chrono::steady_clock::now() - g_t0).count();
        const bool is_night = g_werehog.load(std::memory_order_relaxed);
        bool fg_active = false;
        if (g_has_3d_draws) {
            if (post::wanted(g_cfg)) {
                size_t best = 0;
                for (const ProjCandidate& c : g_proj_candidates)
                    if (c.weight > best) {
                        best = c.weight;
                        g_proj_last = c.p;
                    }
                post::SceneDepth depth = g_proj_last;
                depth.tex = g_efb_depth;
                depth.valid = depth.valid && need_depth;
                post::present(g_efb_color, kEfbWidth * g_scale, kEfbHeight * g_scale, depth, sx, sy, sw, sh, vx, vy, vw, vh, g_cfg,
                              time_sec, is_night);
                fg_active = (g_cfg.frame_gen != 0);
                if (!fg_active && g_has_hud_draws) {
                    post::composite_hud(g_hud_color, kEfbWidth * g_hud_scale, kEfbHeight * g_hud_scale, hsx, hsy, hsw, hsh, vx, vy, vw, vh,
                                        g_cfg.sharpness);
                }
            } else {
                gl.BlitFramebuffer(sx, sy, sx + sw, sy + sh, vx, vy, vx + vw, vy + vh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
            }
        } else {
            post::present_2d(g_efb_color, kEfbWidth * g_scale, kEfbHeight * g_scale, sx, sy, sw, sh, vx, vy, vw, vh, g_cfg);
            fg_active = (g_cfg.frame_gen != 0);
        }
        g_proj_candidates.clear();
        g_loading_boost.store(loading_now, std::memory_order_relaxed);
        static int low_tri_frames = 0;
        if (!loading_now && g_frame_tris > 1500u) {
            low_tri_frames = 0;
            g_in_gameplay.store(true, std::memory_order_relaxed);
        } else if (++low_tri_frames >= 30) {
            g_in_gameplay.store(false, std::memory_order_relaxed);
        }
        const uint64_t this_frame_batches = g_frame_batches;
        const uint64_t this_frame_tris = g_frame_tris;
        if (this_frame_batches > g_session.peak_batches) g_session.peak_batches = this_frame_batches;
        if (this_frame_tris > g_session.peak_tris) g_session.peak_tris = this_frame_tris;
        if (g_tex_vram_bytes > g_session.peak_vram_bytes) g_session.peak_vram_bytes = g_tex_vram_bytes;
        g_frame_batches = 0;
        g_frame_tris = 0;

        sync_swap_interval(fg_active);
        static uint64_t g_presented_frames = 0;
        static auto g_last_final_swap_tp = std::chrono::steady_clock::now();
        static auto g_prev_swap_tp = std::chrono::steady_clock::now();
        static std::vector<double> s_swap_ms_samples;
        ui::update();

        const auto pace_base = (t_frame_enter - g_last_final_swap_tp > std::chrono::milliseconds(30) ||
                                t_frame_enter < g_last_final_swap_tp)
                                   ? t_frame_enter
                                   : g_last_final_swap_tp;
        constexpr auto kFrameStep = std::chrono::nanoseconds(16666667);
        constexpr auto kHalfStep = std::chrono::nanoseconds(8333333);
        const bool should_pace = (turbo_speed() == 1) && (g_cur_swap_interval == 0) && !loading_now;

        if (fg_active && post::present_interpolated(vx, vy, vw, vh, g_cfg)) {
            if (g_has_hud_draws) {
                post::composite_hud(g_hud_color, kEfbWidth * g_hud_scale, kEfbHeight * g_hud_scale, hsx, hsy, hsw, hsh, vx, vy, vw, vh,
                                    g_cfg.sharpness);
            }
            ui::draw(dw, dh);
            pause_gpu_query();
            const auto sw0 = std::chrono::steady_clock::now();
            if (should_pace) pace_until(pace_base + kHalfStep);
            sdl.GL_SwapWindow(g_window);
            const auto sw1 = std::chrono::steady_clock::now();
            sleep_swap_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(sw1 - sw0).count());
            s_swap_ms_samples.push_back(std::chrono::duration<double, std::milli>(sw1 - g_prev_swap_tp).count());
            g_prev_swap_tp = sw1;
            ++g_presented_frames;
            resume_gpu_query();
            if (vw != dw || vh != dh) {
                gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
                gl.ColorMask(1, 1, 1, 1);
                gl.ClearColor(0, 0, 0, 1);
                gl.Clear(GL_COLOR_BUFFER_BIT);
            }
            post::present_final(vx, vy, vw, vh);
            if (g_has_hud_draws) {
                post::composite_hud(g_hud_color, kEfbWidth * g_hud_scale, kEfbHeight * g_hud_scale, hsx, hsy, hsw, hsh, vx, vy, vw, vh,
                                    g_cfg.sharpness);
            }
        } else if (fg_active && g_has_hud_draws) {
            post::composite_hud(g_hud_color, kEfbWidth * g_hud_scale, kEfbHeight * g_hud_scale, hsx, hsy, hsw, hsh, vx, vy, vw, vh,
                                g_cfg.sharpness);
        }
        g_has_3d_draws = false;
        g_has_hud_draws = false;

        static const std::vector<uint64_t> s_auto_shot_frames = [] {
            std::vector<uint64_t> v;
            if (const char* e = std::getenv("SWA_SCREENSHOT_AT_FRAME")) {
                for (const char* p = e; *p;) {
                    v.push_back(std::strtoull(p, const_cast<char**>(&p), 10));
                    if (*p == ',') ++p;
                    else if (*p) break;
                }
            }
            return v;
        }();
        static const std::string s_auto_shot_path = [] {
            const char* e = std::getenv("SWA_SCREENSHOT_PATH");
            return e ? std::string(e) : std::string{};
        }();
        const bool auto_snap =
            std::find(s_auto_shot_frames.begin(), s_auto_shot_frames.end(), g_frame) != s_auto_shot_frames.end();
        std::string auto_snap_file;
        if (auto_snap && !s_auto_shot_path.empty()) {
            if (s_auto_shot_frames.size() == 1 && s_auto_shot_path.back() != '/') {
                auto_snap_file = s_auto_shot_path;
            } else if (s_auto_shot_path.size() >= 4 &&
                       s_auto_shot_path.compare(s_auto_shot_path.size() - 4, 4, ".png") == 0) {
                auto_snap_file = s_auto_shot_path.substr(0, s_auto_shot_path.size() - 4) + "_" +
                                 std::to_string(g_frame) + ".png";
            } else {
                auto_snap_file = s_auto_shot_path + (s_auto_shot_path.back() == '/' ? "" : "/") +
                                 "frame_" + std::to_string(g_frame) + ".png";
            }
        }
        const bool snap = g_screenshot_req.exchange(false, std::memory_order_relaxed) || auto_snap;
        if (snap && freecam::active()) {
            const auto sc0 = std::chrono::steady_clock::now();
            save_screenshot(dw, dh, auto_snap ? auto_snap_file : std::string{});
            sleep_swap_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now() - sc0)
                                          .count());
        }
        ui::draw(dw, dh);
        finish_gpu_query();
        if (snap && !freecam::active()) {
            const auto sc0 = std::chrono::steady_clock::now();
            save_screenshot(dw, dh, auto_snap ? auto_snap_file : std::string{});
            sleep_swap_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now() - sc0)
                                          .count());
        }

        const auto fsw0 = std::chrono::steady_clock::now();
        const auto final_target = pace_base + kFrameStep;
        const bool did_final_pace = !loading_now && ((fg_active && should_pace) || (!fg_active && g_cfg.vsync == 0 && turbo_speed() == 1));
        if (did_final_pace) pace_until(final_target);
        sdl.GL_SwapWindow(g_window);
        const auto fsw1 = std::chrono::steady_clock::now();
        sleep_swap_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(fsw1 - fsw0).count());
        s_swap_ms_samples.push_back(std::chrono::duration<double, std::milli>(fsw1 - g_prev_swap_tp).count());
        g_prev_swap_tp = fsw1;
        g_last_final_swap_tp =
            (did_final_pace && fsw1 <= final_target + std::chrono::milliseconds(4)) ? final_target : fsw1;
        ++g_presented_frames;
        ++g_frame;

        if (g_cfg.low_latency != 0 && g_cfg.frame_gen == 0 && gl.FenceSync && gl.DeleteSync) {
            if (g_latency_fences[g_latency_slot]) gl.DeleteSync(g_latency_fences[g_latency_slot]);
            g_latency_fences[g_latency_slot] = gl.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            g_latency_slot ^= 1;
        }

        double frame_cpu_ms = 0.0;
        const auto t_draw_start = g_frame_has_draw_tp ? g_frame_first_draw_tp : t_frame_enter;
        if (g_frame_cpu_ns > 0) {
            const uint64_t total_efb_ns =
                uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(fsw1 - t_frame_enter).count());
            const uint64_t work_efb_ns = (total_efb_ns > sleep_swap_ns) ? (total_efb_ns - sleep_swap_ns) : 0ULL;
            frame_cpu_ms = double(g_frame_cpu_ns + work_efb_ns) * 1e-6;
        } else {
            const uint64_t span_ns =
                uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(fsw1 - t_draw_start).count());
            const uint64_t work_ns = (span_ns > sleep_swap_ns) ? (span_ns - sleep_swap_ns) : 0ULL;
            frame_cpu_ms = double(work_ns) * 1e-6;
        }
        static auto s_prev_frame_end = std::chrono::steady_clock::now();
        const double frame_dt_ms = std::chrono::duration<double, std::milli>(fsw1 - s_prev_frame_end).count();
        const double frame_guest_ms =
            (t_draw_start > s_prev_frame_end)
                ? std::chrono::duration<double, std::milli>(t_draw_start - s_prev_frame_end).count()
                : 0.0;
        const double frame_swap_ms = double(sleep_swap_ns) * 1e-6;
        s_prev_frame_end = fsw1;
        g_frame_cpu_ns = 0;
        g_frame_has_draw_tp = false;

        // Track loading screen durations (>=250 ms)
        static bool s_was_loading = false;
        static auto s_load_t0 = std::chrono::steady_clock::now();
        static log::DvdStats s_load_dvd0{};
        if (loading_now && !s_was_loading) {
            s_was_loading = true;
            s_load_t0 = fsw1;
            s_load_dvd0 = log::total_dvd_stats();
        } else if (!loading_now && s_was_loading) {
            s_was_loading = false;
            const double load_ms = std::chrono::duration<double, std::milli>(fsw1 - s_load_t0).count();
            if (load_ms >= 250.0) {
                const log::DvdStats d1 = log::total_dvd_stats();
                const uint32_t dr = d1.reads - s_load_dvd0.reads;
                const uint32_t dm = d1.disk_misses - s_load_dvd0.disk_misses;
                const uint64_t db = d1.bytes - s_load_dvd0.bytes;
                const std::string lp = log::last_dvd_path();
                std::printf("[Load] done in %.0fms | dvd=%u(%.1fMB, disk=%u) last=\"%s\"\n",
                            load_ms, dr, double(db) / (1024.0 * 1024.0), dm, lp.c_str());
            }
        }

        // Automatic [Spike] diagnostic on any frame stutter
        const log::DvdStats fdvd = log::take_frame_dvd_stats();
        const bool in_gp_now = g_in_gameplay.load(std::memory_order_relaxed);
        const double spike_thresh = in_gp_now ? 35.0 : 80.0;
        static int s_spikes_this_sec = 0;
        if (g_frame > 10u && frame_dt_ms >= spike_thresh) {
            ++g_session.spikes_total;
            const char* cause = "OTHER";
            if (fdvd.reads > 0 && frame_guest_ms >= 20.0) { cause = "DVD/LOAD"; ++g_session.spikes_dvd; }
            else if (frame_guest_ms >= 20.0) { cause = "GUEST_CPU"; ++g_session.spikes_guest; }
            else if (g_fdiag.new_tex >= 4u || g_fdiag.hd_up > 0u || g_fdiag.xbr_up > 0u || g_fdiag.mip_up > 0u) { cause = "TEX_UPLOAD"; ++g_session.spikes_tex; }
            else if (g_fdiag.vbo_wraps >= 2u) { cause = "VBO_STALL"; ++g_session.spikes_vbo; }
            else if (g_last_gpu_ms >= 16.5) { cause = "GPU_BOUND"; ++g_session.spikes_gpu; }
            else if (frame_cpu_ms >= 14.0) { cause = "GX_CPU"; ++g_session.spikes_gx_cpu; }
            else if (frame_swap_ms >= 20.0) { cause = "SWAP/VSYNC"; ++g_session.spikes_swap; }
            else { ++g_session.spikes_other; }
            if (s_spikes_this_sec < 5) {
                ++s_spikes_this_sec;
                const std::string lp = log::last_dvd_path();
                std::printf("[Spike] frame=%llu dt=%.1fms (guest=%.1fms gx_cpu=%.1fms gpu=%.1fms swap=%.1fms) | "
                            "cause=%s | batches=%llu tris=%llu | "
                            "new_tex=%u hd=%u xbr=%u mip=%u efb_cp=%u res=%u vbo_w=%u evict=%u | "
                            "dvd=%u(%lluKB,disk=%u) %s last=\"%s\"\n",
                            static_cast<unsigned long long>(g_frame), frame_dt_ms, frame_guest_ms, frame_cpu_ms,
                            g_last_gpu_ms, frame_swap_ms, cause,
                            static_cast<unsigned long long>(this_frame_batches),
                            static_cast<unsigned long long>(this_frame_tris),
                            g_fdiag.new_tex, g_fdiag.hd_up, g_fdiag.xbr_up, g_fdiag.mip_up,
                            g_fdiag.efb_copies, g_fdiag.msaa_resolves, g_fdiag.vbo_wraps, g_fdiag.evictions,
                            fdvd.reads, static_cast<unsigned long long>(fdvd.bytes / 1024u), fdvd.disk_misses,
                            loading_now ? "LOAD" : (in_gp_now ? "GP" : "UI"), lp.c_str());
            }
        }
        g_fdiag = {};

        // Dynamic Resolution Scaling (DRS): proactive 60 FPS lock across any GPU (steps MSAA then EFB scale)
        static int drs_over_cnt = 0;
        static int drs_under_cnt = 0;
        const double drs_ms = std::max(frame_cpu_ms, g_last_gpu_ms);
        const double drs_hi = (g_cfg.frame_gen != 0) ? 13.5 : 15.0;
        const double drs_lo = (g_cfg.frame_gen != 0) ? 9.0 : 11.0;
        const int want_msaa = msaa_samples(g_cfg.msaa);
        if (g_cfg.drs != 0 && g_in_gameplay.load(std::memory_order_relaxed)) {
            if (drs_ms > drs_hi && (g_samples > 1 || g_scale > 1)) {
                drs_under_cnt = 0;
                if (++drs_over_cnt >= 8) {
                    drs_over_cnt = 0;
                    if (g_samples > 2) {
                        create_efb(g_scale, g_samples / 2);
                        std::cout << "[DRS] MSAA -> " << g_samples << "x\n";
                    } else if (g_scale > 1) {
                        create_efb(g_scale - 1, g_samples);
                        std::cout << "[DRS] EFB scale -> x" << g_scale << "\n";
                    } else if (g_samples > 1) {
                        create_efb(g_scale, 1);
                        std::cout << "[DRS] MSAA -> Off\n";
                    }
                }
            } else if (drs_ms < drs_lo && (g_scale < g_cfg.efb_scale || g_samples < want_msaa)) {
                drs_over_cnt = 0;
                if (++drs_under_cnt >= 90) {
                    drs_under_cnt = 0;
                    if (g_scale < g_cfg.efb_scale) {
                        create_efb(g_scale + 1, g_samples);
                        std::cout << "[DRS] EFB scale -> x" << g_scale << "\n";
                    } else if (g_samples < want_msaa) {
                        create_efb(g_scale, std::min(want_msaa, std::max(2, g_samples * 2)));
                        std::cout << "[DRS] MSAA -> " << g_samples << "x\n";
                    }
                }
            } else {
                drs_over_cnt = 0;
                drs_under_cnt = 0;
            }
        } else {
            drs_over_cnt = 0;
            drs_under_cnt = 0;
            if (g_cfg.drs == 0 && (g_scale != g_cfg.efb_scale || g_samples != want_msaa)) {
                create_efb(g_cfg.efb_scale, want_msaa);
            }
        }

        if ((g_frame & 63u) == 0u) evict_textures_if_needed();
        static auto hud_t0 = std::chrono::steady_clock::now();
        static uint64_t hud_p0 = 0;
        const auto now_t = std::chrono::steady_clock::now();
        const double hud_dt = std::chrono::duration<double>(now_t - hud_t0).count();
        if (hud_dt >= 0.25) {
            const uint64_t dp = g_presented_frames - hud_p0;
            const float f = float(double(dp) / hud_dt);
            g_hud_fps.store(f, std::memory_order_relaxed);
            g_hud_ms.store(dp > 0 ? float(hud_dt * 1000.0 / double(dp)) : 0.0f, std::memory_order_relaxed);
            hud_t0 = now_t;
            hud_p0 = g_presented_frames;
            discord::update(g_werehog.load(std::memory_order_relaxed), f);
        }
        static auto fps_start = std::chrono::steady_clock::now();
        static uint64_t fps_frames = 0;
        static uint64_t title_p0 = 0;
        static double s_cpu_ms_sum = 0.0, s_gpu_ms_sum = 0.0, s_guest_ms_sum = 0.0, s_swap_ms_sum = 0.0;
        static uint64_t s_perf_samples = 0;
        s_cpu_ms_sum += frame_cpu_ms;
        s_gpu_ms_sum += g_last_gpu_ms;
        s_guest_ms_sum += frame_guest_ms;
        s_swap_ms_sum += frame_swap_ms;
        ++s_perf_samples;
        ++fps_frames;
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - fps_start).count();
        if (secs >= 1.0) {
            const uint64_t dp_title = g_presented_frames - title_p0;
            title_p0 = g_presented_frames;
            const double game_fps = double(fps_frames) / secs;
            const double present_fps = double(dp_title) / secs;
            const double avg_cpu_ms = s_perf_samples > 0 ? (s_cpu_ms_sum / double(s_perf_samples)) : 0.0;
            const double avg_gpu_ms = s_perf_samples > 0 ? (s_gpu_ms_sum / double(s_perf_samples)) : 0.0;
            const double avg_guest_ms = s_perf_samples > 0 ? (s_guest_ms_sum / double(s_perf_samples)) : 0.0;
            const double avg_swap_ms = s_perf_samples > 0 ? (s_swap_ms_sum / double(s_perf_samples)) : 0.0;
            double p50_ms = 0.0, p99_ms = 0.0, max_ms = 0.0;
            if (!s_swap_ms_samples.empty()) {
                std::sort(s_swap_ms_samples.begin(), s_swap_ms_samples.end());
                p50_ms = s_swap_ms_samples[s_swap_ms_samples.size() / 2];
                const size_t p99_idx = std::min(s_swap_ms_samples.size() - 1,
                                                size_t(double(s_swap_ms_samples.size()) * 0.99));
                p99_ms = s_swap_ms_samples[p99_idx];
                max_ms = s_swap_ms_samples.back();
                s_swap_ms_samples.clear();
            }
            s_cpu_ms_sum = 0.0;
            s_gpu_ms_sum = 0.0;
            s_guest_ms_sum = 0.0;
            s_swap_ms_sum = 0.0;
            s_perf_samples = 0;
            s_spikes_this_sec = 0;

            if (in_gp_now && fps_frames > 0) {
                ++g_session.gp_secs;
                g_session.gp_fps_sum += game_fps;
                if (game_fps >= 59.0) ++g_session.gp_secs_ge59;
                if (game_fps < g_session.gp_min_fps) g_session.gp_min_fps = game_fps;
            }
            if (gl.GetError) {
                const GLenum err = gl.GetError();
                if (err != 0u) {
                    ++g_session.gl_errors;
                    std::printf("[GL-ERR] 0x%04X at frame=%llu\n", unsigned(err), static_cast<unsigned long long>(g_frame));
                }
            }

            static std::string s_last_title;
            char title[128];
            std::snprintf(title, sizeof(title), "Sonic Unleashed (Wii) Recompiled  |  %.0f FPS%s", present_fps,
                          g_pad ? "  |  Pad OK" : "");
            if (sdl.SetWindowTitle && s_last_title != title) {
                sdl.SetWindowTitle(g_window, title);
                s_last_title = title;
            }
            static const bool show = std::getenv("SWA_SHOW_FPS") != nullptr;
            if (show) std::cout << "[GX] game=" << game_fps << " FPS | present=" << present_fps << " FPS\n";
            static uint64_t perf_sec_ticks = 0;
            ++perf_sec_ticks;

            static FILE* s_perf_log = []() -> FILE* {
                const char* p = std::getenv("SWA_PERF_LOG");
                if (!p || !p[0]) return nullptr;
                FILE* f = std::fopen(p, "w");
                if (f) {
                    std::fprintf(f, "sec,game_fps,present_fps,frame_cpu_ms,frame_gpu_ms,p99_frame_ms,fg_active,vsync_mode,efb_scale,msaa\n");
                    std::fflush(f);
                }
                return f;
            }();
            if (s_perf_log) {
                std::fprintf(s_perf_log, "%llu,%.2f,%.2f,%.3f,%.3f,%.3f,%d,%d,%d,%d\n",
                             static_cast<unsigned long long>(perf_sec_ticks), game_fps, present_fps,
                             avg_cpu_ms, avg_gpu_ms, p99_ms, fg_active ? 1 : 0, g_cur_swap_interval,
                             g_scale, g_samples);
                std::fflush(s_perf_log);
            }

            const log::DvdStats sdvd = log::take_sec_dvd_stats();
            if (fps_frames > 0 && (game_fps < 58.0 || p99_ms > 35.0 || (perf_sec_ticks % 5u) == 0u)) {
                const uint64_t fast1 = g_perf_prog[PROG_FAST1] + g_perf_prog[PROG_FAST1_EZ] +
                                       g_perf_prog[PROG_FAST1_NF] + g_perf_prog[PROG_FAST1_EZ_NF];
                const uint64_t fast2 = g_perf_prog[PROG_FAST2] + g_perf_prog[PROG_FAST2_EZ] +
                                       g_perf_prog[PROG_FAST2_NF] + g_perf_prog[PROG_FAST2_EZ_NF];
                const uint64_t noind = g_perf_prog[PROG_NOIND] + g_perf_prog[PROG_NOIND_EZ] +
                                       g_perf_prog[PROG_NOIND_NF] + g_perf_prog[PROG_NOIND_EZ_NF];
                const uint64_t full = g_perf_prog[PROG_FULL] + g_perf_prog[PROG_FULL_EZ];
                std::printf("[Perf] game=%.1f present=%.1f FPS | cpu=%.2fms gpu=%.2fms guest=%.2fms swap=%.2fms | "
                            "p50=%.1f p99=%.1f max=%.1fms | fg=%d vsync=%d | frame=%llu | "
                            "batches/f=%llu tris/f=%llu (f1=%llu f2=%llu ni=%llu fl=%llu) | "
                            "efb_cp=%.1f/f res=%.1f/f vbo_w=%u | "
                            "tex=%zu(%.1fMB,+%u) hd=%u xbr=%u mip=%u | "
                            "dvd=%u(%lluKB,disk=%u) | efb=x%d msaa=%d hdr=%d\n",
                            game_fps, present_fps, avg_cpu_ms, avg_gpu_ms, avg_guest_ms, avg_swap_ms,
                            p50_ms, p99_ms, max_ms,
                            fg_active ? 1 : 0, g_cur_swap_interval,
                            static_cast<unsigned long long>(g_frame),
                            static_cast<unsigned long long>(g_perf_batches / fps_frames),
                            static_cast<unsigned long long>(g_perf_tris / fps_frames),
                            static_cast<unsigned long long>(fast1),
                            static_cast<unsigned long long>(fast2),
                            static_cast<unsigned long long>(noind),
                            static_cast<unsigned long long>(full),
                            double(g_sdiag.efb_copies) / double(fps_frames),
                            double(g_sdiag.msaa_resolves) / double(fps_frames),
                            g_sdiag.vbo_wraps,
                            g_textures.size(), double(g_tex_vram_bytes) / (1024.0 * 1024.0), g_sdiag.new_tex,
                            g_sdiag.hd_up, g_sdiag.xbr_up, g_sdiag.mip_up,
                            sdvd.reads, static_cast<unsigned long long>(sdvd.bytes / 1024u), sdvd.disk_misses,
                            g_scale, g_samples, g_efb_hdr ? 1 : 0);
            }
            g_sdiag = {};
            g_perf_batches = 0;
            g_perf_tris = 0;
            for (auto& c : g_perf_prog) c = 0;
            fps_start = std::chrono::steady_clock::now();
            fps_frames = 0;
        }
    } else {
        ++g_fdiag.efb_copies;
        ++g_sdiag.efb_copies;
        const int tw = cp.half_scale ? cp.width / 2 : cp.width, th = cp.half_scale ? cp.height / 2 : cp.height;
        const int copy_scale = std::min(g_scale, 2);
        const bool existed = (g_efb_copies.find(cp.dest_addr) != g_efb_copies.end());
        EfbCopyTexture& t = g_efb_copies[cp.dest_addr];
        if (!existed) rebuild_efb_copies_flat();
        t.last_frame = g_frame;
        if (!t.id || t.w != tw || t.h != th || t.scale != copy_scale || t.hdr != g_efb_hdr) {
            if (t.id) gl.DeleteTextures(1, &t.id);
            t.id = make_texture(tw * copy_scale, th * copy_scale, g_efb_hdr ? GL_RGBA16F : GL_RGBA8, GL_RGBA,
                                g_efb_hdr ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE);
            if (!t.fbo) gl.GenFramebuffers(1, &t.fbo);
            gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, t.fbo);
            gl.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.id, 0);
            t.w = tw;
            t.h = th;
            t.scale = copy_scale;
            t.hdr = g_efb_hdr;
            t.sampler.valid = false;
            g_gl_cache.bound_tex[g_gl_cache.active_unit >= 0 ? g_gl_cache.active_unit : 0] = 0;
        }
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, efb_read_fbo(sx, sy, sw, sh, false));
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, t.fbo);
        // GX textures are top-down, GL textures bottom-up: flip while copying
        gl.BlitFramebuffer(sx, sy, sx + sw, sy + sh, 0, th * copy_scale, tw * copy_scale, 0, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        g_gl_cache.cur_fbo = 0;
        std::memset(g_gl_cache.scissor, 0xFF, sizeof(g_gl_cache.scissor));
        if (!cp.clear) gl.Enable(GL_SCISSOR_TEST);
        // Any 2D draw prior to an intermediate EFB copy (bloom/blur/glare prep) is not the final HUD
        g_has_hud_draws = false;
    }
    if (cp.clear) {
        gl.BindFramebuffer(GL_FRAMEBUFFER, g_efb_fbo);
        g_gl_cache.cur_fbo = 0;
        gl.Enable(GL_SCISSOR_TEST);
        set_efb_scissor(cp.src_x, cp.src_y, cp.src_x + cp.width, cp.src_y + cp.height);
        std::memset(g_gl_cache.scissor, 0xFF, sizeof(g_gl_cache.scissor));
        gl.ColorMask(cp.color_update, cp.color_update, cp.color_update, cp.alpha_update);
        gl.DepthMask(cp.z_update);
        g_gl_cache.blend = ~0u;
        g_gl_cache.zmode = ~0u;
        g_efb_resolve_dirty = true;
        g_efb_depth_resolved = false;
        gl.ClearColor(float(cp.clear_ar & 255) / 255.0f, float((cp.clear_gb >> 8) & 255) / 255.0f,
                      float(cp.clear_gb & 255) / 255.0f, float((cp.clear_ar >> 8) & 255) / 255.0f);
        gl.ClearDepth(double(cp.clear_z & 0xFFFFFF) / 16777215.0);
        gl.Clear((cp.color_update || cp.alpha_update ? GL_COLOR_BUFFER_BIT : 0) |
                 (cp.z_update ? GL_DEPTH_BUFFER_BIT : 0));
    }
    if (cp.to_xfb) apply_config();
}

static PadType detect_pad_type(void* pad) {
    if (const char* env = std::getenv("SWA_PAD_TYPE")) {
        std::string v = env;
        for (char& c : v) c = char(std::tolower(static_cast<unsigned char>(c)));
        if (v == "ps" || v == "playstation") return PadType::PlayStation;
        if (v == "xbox") return PadType::Xbox;
    }
    if (!pad) return PadType::None;
    if (sdl.GameControllerGetType) {
        const int t = sdl.GameControllerGetType(pad);
        if (t == 3 || t == 4 || t == 7) return PadType::PlayStation;  // PS3 / PS4 / PS5
        if (t == 1 || t == 2) return PadType::Xbox;                    // Xbox 360 / Xbox One
    }
    if (sdl.GameControllerGetVendor && sdl.GameControllerGetVendor(pad) == 0x054Cu) {
        return PadType::PlayStation;  // Sony Interactive Entertainment USB/BT VID
    }
    if (sdl.GameControllerName) {
        const char* raw = sdl.GameControllerName(pad);
        if (raw) {
            std::string name = raw;
            for (char& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
            for (const char* kw : {"playstation", "dualshock", "dualsense", "sony", "ps3", "ps4", "ps5", "sixaxis"}) {
                if (name.find(kw) != std::string::npos) return PadType::PlayStation;
            }
        }
    }
    return PadType::Xbox;
}

PadType pad_type() { return g_pad_type.load(); }

bool pump_events() {
    if (!g_ready) return !g_quit;
    uint8_t ev[64];
    while (sdl.PollEvent(ev)) {
        uint32_t type;
        std::memcpy(&type, ev, 4);
        if (type == SDL_QUIT_EVENT) g_quit = true;
        if (type == SDL_KEYDOWN_EVENT) {  // SDL_KeyboardEvent: repeat at 13, keysym.scancode at 16, mod at 24
            int32_t scancode = 0;
            uint16_t mod = 0;
            std::memcpy(&scancode, ev + 16, 4);
            std::memcpy(&mod, ev + 24, 2);
            const bool repeat = ev[13] != 0;
            if (ui::is_rebinding()) {
                if (!repeat) ui::on_rebind_key(scancode);
            } else if (!repeat && scancode == 59 /* F2 */) {
                freecam::toggle();
            } else if (!repeat && scancode == 60 /* F3 */) {
                freecam::toggle_freeze();
            } else if (!repeat && scancode == 69 /* F12 */) {
                request_screenshot();
            } else if (!repeat && (scancode == 68 /* F11 */ || (scancode == 40 /* Return */ && (mod & 0x0300u) != 0u))) {
                const int next_fs = g_fullscreen ? 0 : 1;
                for (const gfx::OptionDesc& o : gfx::options()) {
                    if (std::strcmp(o.key, "fullscreen") == 0) {
                        gfx::set(o, next_fs);
                        break;
                    }
                }
                if (sdl.SetWindowFullscreen && !std::getenv("SWA_HIDDEN_WINDOW")) {
                    sdl.SetWindowFullscreen(g_window, next_fs ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0u);
                    g_fullscreen = next_fs;
                }
            } else {
                ui::on_key(scancode, repeat);
            }
        } else if (type == SDL_MOUSEBUTTONDOWN_EVENT) {
            const int btn = ev[16];
            int32_t mx = 0, my = 0;
            std::memcpy(&mx, ev + 20, 4);
            std::memcpy(&my, ev + 24, 4);
            ui::on_mouse_click(mx, my, btn);
        } else if (type == SDL_MOUSEWHEEL_EVENT) {
            int32_t wy = 0;
            std::memcpy(&wy, ev + 20, 4);
            ui::on_mouse_wheel(wy);
        }
    }
    // Pick up controllers connected at any time; drop one that was unplugged
    if (sdl.GameControllerOpen && sdl.NumJoysticks) {
        if (g_pad && !sdl.GameControllerGetAttached(g_pad)) {
            sdl.GameControllerClose(g_pad);
            g_pad = nullptr;
            if (g_pad_type.exchange(PadType::None) != PadType::None) g_hd_rescan.store(true);
            std::cout << "[Input] controller disconnected\n";
        }
        static int scan = 0;
        if (!g_pad && scan++ % 30 == 0) {
            for (int i = 0; i < sdl.NumJoysticks(); ++i) {
                if (!sdl.IsGameController(i)) continue;
                if ((g_pad = sdl.GameControllerOpen(i))) {
                    const PadType pt = detect_pad_type(g_pad);
                    if (g_pad_type.exchange(pt) != pt) g_hd_rescan.store(true);
                    const char* cname = sdl.GameControllerName ? sdl.GameControllerName(g_pad) : nullptr;
                    std::cout << "[Input] controller: " << (cname ? cname : "unknown")
                              << (pt == PadType::PlayStation ? " (PlayStation)" : " (Xbox)") << "\n";
                    break;
                }
            }
        }
    }
    if (g_quit) log_session_summary();
    return !g_quit;
}

// Derived from the gamepad by wpad_buttons() (called first by every KPADRead)
bool g_pad_shake = false, g_pad_nunchuk_shake = false;
float g_pad_stick_x = 0.0f;  // quick step override of the Nunchuk stick (0 = none)

void set_werehog(bool on, const std::string& why) {
    if (g_werehog.exchange(on) != on) std::cout << "[Input] " << (on ? "Werehog" : "Sonic") << " controls (" << why << ")\n";
}

bool is_werehog() { return g_werehog.load(std::memory_order_relaxed); }

bool werehog_dash_held() {
    if (!g_ready || input_captured() || !is_werehog()) return false;
    if (g_pad) {
        const int pc_dash = input::pad_code(input::Profile::kNight, input::kActDriftR);
        const int pc_evade = input::pad_code(input::Profile::kNight, input::kActDriftL);
        const bool lt = (pc_evade == -1) ? (sdl.GameControllerGetAxis(g_pad, 4) > 8000) : false;
        if (pc_dash == -2) {
            if (sdl.GameControllerGetAxis(g_pad, 5) > 8000 && !lt) return true;
        } else if (pc_dash == -1) {
            if (sdl.GameControllerGetAxis(g_pad, 4) > 8000) return true;
        } else if (pc_dash >= 0 && sdl.GameControllerGetButton(g_pad, pc_dash) != 0) {
            return true;
        }
    }
    const uint8_t* k = sdl.GetKeyboardState(nullptr);
    const int k_dash = input::key_code(input::Profile::kNight, input::kActDriftR);
    return (k_dash > 0 && k[k_dash] != 0) || k[226] != 0;  // bound Night dash key (default R) or LAlt
}

// Gamepad left stick as a Nunchuk stick. It stays inside the unit circle (the Werehog blends its
// animations by stick magnitude): radial dead zone, rescaled so the output still starts at 0, clamped to length 1.
static void pad_stick(float& x, float& y) {
    const float ax = sdl.GameControllerGetAxis(g_pad, 0) / 32767.0f, ay = -sdl.GameControllerGetAxis(g_pad, 1) / 32767.0f;
    const float len = std::sqrt(ax * ax + ay * ay);
    constexpr float kDead = 0.15f;
    x = y = 0.0f;
    if (len > kDead) {
        const float mag = std::min(1.0f, (len - kDead) / (1.0f - kDead));
        x = ax / len * mag;
        y = ay / len * mag;
    }
}

uint32_t wpad_buttons() {
    if (!g_ready) return 0;
    const uint8_t* k = sdl.GetKeyboardState(nullptr);
    struct Map {
        int scancode;
        uint32_t bit;
    };
    // SDL scancodes -> WPAD button bits (Wii Remote + Nunchuk)
    static const Map kMap[] = {
        {13, 0x0001},  // J  -> D-pad left
        {15, 0x0002},  // L  -> D-pad right
        {14, 0x0004},  // K  -> D-pad down
        {12, 0x0008},  // I  -> D-pad up
        {40, 0x0010},  // Enter -> +
        {31, 0x0100},  // 2
        {30, 0x0200},  // 1
        {6, 0x0400},   // C  -> B
        {225, 0x0400}, // LShift -> B
        {27, 0x0800},  // X  -> A
        {44, 0x0800},  // Space -> A
        {42, 0x1000},  // Backspace -> -
        {29, 0x2000},  // Z  -> Nunchuk Z
        {25, 0x4000},  // V  -> Nunchuk C
    };
    uint32_t buttons = 0;
    for (const Map& m : kMap)
        if (k[m.scancode]) buttons |= m.bit;
    if (sdl.GetMouseState && sdl.GetMouseFocus && sdl.GetMouseFocus() == g_window &&
        (sdl.GetMouseState(nullptr, nullptr) & 1u))
        buttons |= 0x0800;  // left click -> A
    g_pad_shake = g_pad_nunchuk_shake = false;
    g_pad_stick_x = 0.0f;
    if (g_pad && !classic_mode()) {  // in Classic mode the gamepad is read by wpad_classic()
        // Sonic Unleashed HD (Xbox 360) layout translated to the Wii Remote + Nunchuk controls:
        //   A jump, A again in the air homing attack (Wii: shake), LT boost (Wii: shake on the ground),
        //   B slide / drift / stomp (Wii: Z), LB/RB quick step (Wii: B + Nunchuk stick left/right),
        //   X / Y Werehog punches (Wii: shake Wii Remote / Nunchuk), RT Wii B (Werehog grab).
        // Werehog (as in HD): RT held dash (Wii: stick tapped twice), LB guard (Z), RB grab (B).
        using clk = std::chrono::steady_clock;
        const clk::time_point now = clk::now();
        const auto btn = [](int b) { return sdl.GameControllerGetButton(g_pad, b) != 0; };
        static const Map kPad[] = {
            {0, 0x0800},   // A (south)  -> A (jump)
            {1, 0x2000},   // B (east)   -> Nunchuk Z (slide, drift, stomp)
            {6, 0x0010},   // Start      -> +
            {7, 0x0200},   // L3         -> 1
            {8, 0x4000},   // R3         -> Nunchuk C
            {11, 0x0008}, {12, 0x0004}, {13, 0x0001}, {14, 0x0002},  // D-pad
        };
        for (const Map& m : kPad)
            if (btn(m.scancode)) buttons |= m.bit;
        const bool rt = sdl.GameControllerGetAxis(g_pad, 5) > 16000;
        if (rt && !g_werehog) buttons |= 0x0400;  // RT -> B

        // Homing attack: a second A press within a jump's duration is made a short Wii Remote shake
        // (not for the Werehog: there it is the double jump, and a shake would punch)
        static bool a_prev = false;
        static clk::time_point last_a{}, homing_until{};
        const bool a = btn(0);
        if (a && !a_prev && !g_werehog) {
            if (now - last_a < std::chrono::milliseconds(1100)) homing_until = now + std::chrono::milliseconds(120);
            last_a = now;
        }
        a_prev = a;

        // Quick step: B with the Nunchuk stick flicked to that side for a moment
        static bool lb_prev = false, rb_prev = false;
        static clk::time_point step_until{};
        static float step_dir = 0.0f;
        const bool lb = btn(9), rb = btn(10);
        if (g_werehog) {
            if (lb) buttons |= 0x2000;  // guard
            if (rb) buttons |= 0x0400;  // grab
        } else if ((lb && !lb_prev) || (rb && !rb_prev)) {
            step_dir = (lb && !lb_prev) ? -1.0f : 1.0f;
            step_until = now + std::chrono::milliseconds(150);
        }
        lb_prev = lb;
        rb_prev = rb;
        if (now < step_until) {
            buttons |= 0x0400;
            g_pad_stick_x = step_dir;
        }

        g_pad_shake = now < homing_until || sdl.GameControllerGetAxis(g_pad, 4) > 16000 || btn(2);  // homing, LT, X
        g_pad_nunchuk_shake = btn(3);                                                            // Y
        // X + Y held: Wii Remote and Nunchuk shaken in turn (Werehog climbing a pole hand over hand)
        static clk::time_point climb_start{};
        static bool climb_prev = false;
        const bool climb = btn(2) && btn(3);
        if (climb && !climb_prev) climb_start = now;
        climb_prev = climb;
        if (climb) {
            const bool remote = std::chrono::duration_cast<std::chrono::milliseconds>(now - climb_start).count() / 200 % 2 == 0;
            g_pad_shake = remote;
            g_pad_nunchuk_shake = !remote;
        }
    }
    return buttons;
}

bool classic_mode() {
    static const bool nunchuk = std::getenv("SWA_NUNCHUK") != nullptr;
    return g_ready && !nunchuk;  // Classic Controller for both gamepad and keyboard+mouse
}

ClassicState wpad_classic() {
    ClassicState c;
    if (!g_ready) return c;
    const input::Profile prof = is_werehog() ? input::Profile::kNight : input::Profile::kDay;
    if (g_pad) {
        const auto btn = [](int b) { return sdl.GameControllerGetButton(g_pad, b) != 0; };
        const auto axis = [](int a) { return sdl.GameControllerGetAxis(g_pad, a) / 32767.0f; };
        struct Map {
            int button;
            uint32_t bit;
        };
        static const struct { int act; uint32_t bit; } kRemapClassic[] = {
            {input::kActJump, 0x0010},        // a
            {input::kActAttack, 0x0040},      // b
            {input::kActBoost, 0x0008},       // x
            {input::kActAction, 0x0020},      // y
            {input::kActLeftPunch, 0x2000},   // L
            {input::kActRightPunch, 0x0200},  // R
            {input::kActPause, 0x0400},       // +
            {input::kActSelect, 0x1000},      // -
        };
        const auto pad_code_held = [&](int pc) -> bool {
            if (pc >= 0) return btn(pc);
            if (pc == -1) return axis(4) > 0.25f;
            if (pc == -2) return axis(5) > 0.25f;
            return false;
        };
        for (const auto& rm : kRemapClassic)
            if (pad_code_held(input::pad_code(prof, rm.act))) c.hold |= rm.bit;
        static const Map kFixedPad[] = {
            {7, 0x1000},   // L3          -> -
            {11, 0x0001}, {12, 0x4000}, {13, 0x0002}, {14, 0x8000},  // D-pad
            {20, 0x1000},  // PS Touchpad -> -
        };
        for (const Map& m : kFixedPad)
            if (btn(m.button)) c.hold |= m.bit;
        const int pc_dl = input::pad_code(prof, input::kActDriftL);
        const int pc_dr = input::pad_code(prof, input::kActDriftR);
        c.lt = (pc_dl == -1) ? std::clamp(axis(4), 0.0f, 1.0f) : (pad_code_held(pc_dl) ? 1.0f : 0.0f);
        c.rt = (pc_dr == -2) ? std::clamp(axis(5), 0.0f, 1.0f) : (pad_code_held(pc_dr) ? 1.0f : 0.0f);
        if (c.lt > 0.25f) c.hold |= 0x0080;  // LT -> ZL (Drift in Day, Evade in Night)
        pad_stick(c.lx, c.ly);
        // Werehog: RT alone dashes (handled natively in sdk_hle without hijacking the stick);
        // LT + RT still sends ZL + ZR for Unleashed Mode.
        if (prof == input::Profile::kNight && c.rt > 0.25f && c.lt <= 0.25f) c.rt = 0.0f;
        else if (c.rt > 0.25f) c.hold |= 0x0004;
        const float ax = axis(2), ay = -axis(3);
        if (const float len = std::sqrt(ax * ax + ay * ay); len > 0.15f) {
            const float mag = std::min(1.0f, (len - 0.15f) / 0.85f);
            c.rx = ax / len * mag;
            c.ry = ay / len * mag;
        }
    }

    // Keyboard + mouse controls (always active alongside or without a gamepad)
    if (const uint8_t* k = sdl.GetKeyboardState(nullptr)) {
        float kx = 0.0f, ky = 0.0f;
        if (k[4]) kx -= 1.0f;   // A / Q (AZERTY)
        if (k[7]) kx += 1.0f;   // D
        if (k[26]) ky += 1.0f;  // W / Z (AZERTY)
        if (k[22]) ky -= 1.0f;  // S
        if (kx != 0.0f && ky != 0.0f) {
            kx *= 0.70710678f;
            ky *= 0.70710678f;
        }
        if (c.lx == 0.0f && c.ly == 0.0f) {
            c.lx = kx;
            c.ly = ky;
        }
        const auto sc_used_by_action = [&](int sc) {
            for (int act = 0; act < input::kActCount; ++act)
                if (input::key_code(prof, act) == sc) return true;
            return false;
        };
        float krx = 0.0f, kry = 0.0f;
        if (k[13] && !sc_used_by_action(13)) krx -= 1.0f;  // J
        if (k[15] && !sc_used_by_action(15)) krx += 1.0f;  // L
        if (k[12] && !sc_used_by_action(12)) kry += 1.0f;  // I
        if (k[14] && !sc_used_by_action(14)) kry -= 1.0f;  // K
        if (krx != 0.0f && kry != 0.0f) {
            krx *= 0.70710678f;
            kry *= 0.70710678f;
        }
        if (c.rx == 0.0f && c.ry == 0.0f) {
            c.rx = krx;
            c.ry = kry;
        }
        if (k[82]) c.hold |= 0x0001;  // Up
        if (k[81]) c.hold |= 0x4000;  // Down
        if (k[80]) c.hold |= 0x0002;  // Left
        if (k[79]) c.hold |= 0x8000;  // Right
        if (k[input::key_code(prof, input::kActJump)]) c.hold |= 0x0010;        // Jump -> a
        if (k[input::key_code(prof, input::kActAttack)] || (prof == input::Profile::kDay && k[224])) c.hold |= 0x0040;  // Attack / Grab -> b
        if (k[input::key_code(prof, input::kActBoost)]) c.hold |= 0x0008;       // Boost / Light Attack -> x
        if (k[input::key_code(prof, input::kActAction)]) c.hold |= 0x0020;      // Action / Heavy Attack -> y
        if (k[input::key_code(prof, input::kActLeftPunch)]) c.hold |= 0x2000;   // L (Quick Step L / Guard)
        if (k[input::key_code(prof, input::kActRightPunch)]) c.hold |= 0x0200;  // R (Quick Step R / Unleashed)
        if (k[input::key_code(prof, input::kActDriftL)]) {
            c.hold |= 0x0080;
            c.lt = 1.0f;
        }
        if (k[input::key_code(prof, input::kActDriftR)]) {
            c.rt = 1.0f;
            if (prof != input::Profile::kNight || c.lt > 0.25f) c.hold |= 0x0004;
        }
        if (k[25]) {                  // V -> ZL + ZR (Unleashed Mode / Drift)
            c.hold |= 0x0080 | 0x0004;
            c.lt = c.rt = 1.0f;
        }
        if (k[input::key_code(prof, input::kActPause)] || k[41]) c.hold |= 0x0400;   // Pause / Esc -> +
        if (k[input::key_code(prof, input::kActSelect)]) c.hold |= 0x1000;           // Select -> -
    }
    if (sdl.GetMouseState && sdl.GetMouseFocus && sdl.GetMouseFocus() == g_window) {
        const uint32_t mb = sdl.GetMouseState(nullptr, nullptr);
        if (mb & 1u) c.hold |= 0x0010;  // Left click  -> a (Click cursor / Jump / Confirm)
        if (mb & 4u) c.hold |= 0x0040;  // Right click -> b (Back / Slide / Stomp)
        if (mb & 2u) c.hold |= 0x0008;  // Middle click -> x (Boost / Right Punch)
    }
    return c;
}

bool wpad_pointer(float& x, float& y) {
    x = y = 0.0f;
    if (!g_ready) return false;
    using clk = std::chrono::steady_clock;
    static float cur_x = 0.0f, cur_y = 0.0f;
    static bool cur_active = false;
    static int last_mx = -1, last_my = -1;
    static clk::time_point last_time = clk::now(), last_move = {};

    const clk::time_point now = clk::now();
    const float dt = std::clamp(std::chrono::duration<float>(now - last_time).count(), 0.0f, 0.05f);
    last_time = now;

    bool moved = false;
    bool mouse_held = false;
    if (sdl.GetMouseState && sdl.GetWindowSize && sdl.GetMouseFocus && sdl.GetMouseFocus() == g_window) {
        int mx = 0, my = 0, ww = 0, wh = 0;
        const uint32_t mb = sdl.GetMouseState(&mx, &my);
        mouse_held = (mb & 7u) != 0u;
        if (mx != last_mx || my != last_my || mouse_held) {
            sdl.GetWindowSize(g_window, &ww, &wh);
            if (ww > 0 && wh > 0) {
                float vw = float(ww), vh = float(wh);
                if (g_cfg.aspect_ratio != 2) {
                    const float aspect = (g_cfg.aspect_ratio == 0) ? (4.0f / 3.0f) : (16.0f / 9.0f);
                    vh = vw / aspect;
                    if (vh > float(wh)) {
                        vh = float(wh);
                        vw = vh * aspect;
                    }
                }
                cur_x = std::clamp((mx - (ww - vw) / 2.0f) / vw * 2.0f - 1.0f, -1.0f, 1.0f);
                cur_y = std::clamp((my - (wh - vh) / 2.0f) / vh * 2.0f - 1.0f, -1.0f, 1.0f);
                cur_active = true;
                moved = true;
                last_move = now;
            }
            last_mx = mx;
            last_my = my;
        }
    }

    if (g_pad) {
        const float ax = sdl.GameControllerGetAxis(g_pad, 2) / 32767.0f;
        const float ay = sdl.GameControllerGetAxis(g_pad, 3) / 32767.0f;  // SDL +y is down, matching KPAD pointer
        const float len = std::sqrt(ax * ax + ay * ay);
        constexpr float kDead = 0.15f;
        if (len > kDead) {
            const float mag = std::min(1.0f, (len - kDead) / (1.0f - kDead));
            const float speed = 1.6f * dt;
            cur_x = std::clamp(cur_x + (ax / len) * mag * speed, -1.0f, 1.0f);
            cur_y = std::clamp(cur_y + (ay / len) * mag * speed, -1.0f, 1.0f);
            cur_active = true;
            moved = true;
            last_move = now;
        }
    }

    if (!moved) {
        bool dpad = false;
        if (g_pad) {
            for (int b : {11, 12, 13, 14})
                if (sdl.GameControllerGetButton(g_pad, b) != 0) dpad = true;
        }
        if (const uint8_t* k = sdl.GetKeyboardState(nullptr)) {
            if (k[79] || k[80] || k[81] || k[82]) dpad = true;
        }
        if (dpad || (!mouse_held && now - last_move > std::chrono::seconds(5))) {
            cur_active = false;
        }
    }

    if (!cur_active) return false;
    x = cur_x;
    y = cur_y;
    return true;
}

bool g_remote_turbo = false;
void set_remote_turbo(bool on) { g_remote_turbo = on; }

int turbo_speed() {
    if (g_remote_turbo) return 4;
    if (!g_ready) return 1;
    const bool held = sdl.GetKeyboardState(nullptr)[43] || (g_pad && sdl.GameControllerGetButton(g_pad, 4));  // Tab / Back
    return held ? 4 : 1;
}

bool wpad_shake() {
    if (!g_ready) return false;
    return g_pad_shake || sdl.GetKeyboardState(nullptr)[16] != 0;  // pad combos, M
}

bool wpad_nunchuk_shake() {
    if (!g_ready) return false;
    return g_pad_nunchuk_shake || sdl.GetKeyboardState(nullptr)[17] != 0;  // pad Y, N
}

void wpad_stick(float& x, float& y) {
    x = y = 0.0f;
    if (!g_ready) return;
    const uint8_t* k = sdl.GetKeyboardState(nullptr);
    if (k[80] || k[4]) x -= 1.0f;   // Left / A
    if (k[79] || k[7]) x += 1.0f;   // Right / D
    if (k[82] || k[26]) y += 1.0f;  // Up / W
    if (k[81] || k[22]) y -= 1.0f;  // Down / S
    if (x != 0.0f && y != 0.0f) {
        x *= 0.70710678f;
        y *= 0.70710678f;
    }
    if (g_pad) {
        float px, py;
        pad_stick(px, py);
        if (px != 0.0f || py != 0.0f) {
            x = px;
            y = py;
        }
        if (g_pad_stick_x != 0.0f) x = g_pad_stick_x;
    }
}

}  // namespace swa::gxgl

namespace swa::glapi {

Gl gl;

GLuint build_program(const char* what, const char* vs_src, const char* fs_src) {
    const auto stage = [&](GLenum type, const char* src) {
        const GLuint sh = gl.CreateShader(type);
        gl.ShaderSource(sh, 1, &src, nullptr);
        gl.CompileShader(sh);
        GLint ok = 0;
        gl.GetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[4096];
            gl.GetShaderInfoLog(sh, sizeof(log), nullptr, log);
            std::cerr << "[GL] " << what << " shader compile error:\n" << log << "\n";
        }
        return sh;
    };
    const GLuint p = gl.CreateProgram();
    gl.AttachShader(p, stage(GL_VERTEX_SHADER, vs_src));
    gl.AttachShader(p, stage(GL_FRAGMENT_SHADER, fs_src));
    gl.LinkProgram(p);
    GLint linked = 0;
    gl.GetProgramiv(p, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[4096];
        gl.GetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::cerr << "[GL] " << what << " program link error:\n" << log << "\n";
        return 0;
    }
    return p;
}

}  // namespace swa::glapi
