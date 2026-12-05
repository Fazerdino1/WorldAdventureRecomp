#include "gx_gl.hpp"

#include "memory.hpp"

#include <GL/glcorearb.h>
#include <dlfcn.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <atomic>
#include <iostream>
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
constexpr int SDL_GL_CONTEXT_MAJOR_VERSION = 17, SDL_GL_CONTEXT_MINOR_VERSION = 18, SDL_GL_CONTEXT_PROFILE_MASK = 21;
constexpr int SDL_GL_CONTEXT_PROFILE_CORE = 1, SDL_GL_DOUBLEBUFFER = 5;
constexpr uint32_t SDL_QUIT_EVENT = 0x100u;

struct Sdl {
    void* lib = nullptr;
    int (*Init)(uint32_t) = nullptr;
    void* (*CreateWindow)(const char*, int, int, int, int, uint32_t) = nullptr;
    int (*GL_SetAttribute)(int, int) = nullptr;
    void* (*GL_CreateContext)(void*) = nullptr;
    int (*GL_MakeCurrent)(void*, void*) = nullptr;
    void (*GL_SwapWindow)(void*) = nullptr;
    int (*GL_SetSwapInterval)(int) = nullptr;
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
    void (*SetWindowTitle)(void*, const char*) = nullptr;
    uint32_t (*GetMouseState)(int*, int*) = nullptr;
    void (*GetWindowSize)(void*, int*, int*) = nullptr;
    void* (*GetMouseFocus)() = nullptr;
} sdl;
void* g_pad = nullptr;

#define GL_FUNCS(X)                                                                                  \
    X(PFNGLCLEARPROC, Clear) X(PFNGLCLEARCOLORPROC, ClearColor) X(PFNGLCLEARDEPTHPROC, ClearDepth)    \
    X(PFNGLENABLEPROC, Enable) X(PFNGLDISABLEPROC, Disable) X(PFNGLVIEWPORTPROC, Viewport)            \
    X(PFNGLSCISSORPROC, Scissor) X(PFNGLBLENDFUNCPROC, BlendFunc)                                     \
    X(PFNGLBLENDEQUATIONPROC, BlendEquation) X(PFNGLDEPTHFUNCPROC, DepthFunc)                         \
    X(PFNGLCULLFACEPROC, CullFace) X(PFNGLFRONTFACEPROC, FrontFace)                                   \
    X(PFNGLDEPTHMASKPROC, DepthMask) X(PFNGLCOLORMASKPROC, ColorMask)                                 \
    X(PFNGLGENTEXTURESPROC, GenTextures) X(PFNGLDELETETEXTURESPROC, DeleteTextures)                   \
    X(PFNGLBINDTEXTUREPROC, BindTexture) X(PFNGLTEXIMAGE2DPROC, TexImage2D)                           \
    X(PFNGLTEXPARAMETERIPROC, TexParameteri) X(PFNGLACTIVETEXTUREPROC, ActiveTexture)                 \
    X(PFNGLDRAWARRAYSPROC, DrawArrays) X(PFNGLGENBUFFERSPROC, GenBuffers)                             \
    X(PFNGLBINDBUFFERPROC, BindBuffer) X(PFNGLBUFFERDATAPROC, BufferData)                             \
    X(PFNGLGENVERTEXARRAYSPROC, GenVertexArrays) X(PFNGLBINDVERTEXARRAYPROC, BindVertexArray)         \
    X(PFNGLENABLEVERTEXATTRIBARRAYPROC, EnableVertexAttribArray)                                      \
    X(PFNGLVERTEXATTRIBPOINTERPROC, VertexAttribPointer) X(PFNGLCREATESHADERPROC, CreateShader)       \
    X(PFNGLSHADERSOURCEPROC, ShaderSource) X(PFNGLCOMPILESHADERPROC, CompileShader)                   \
    X(PFNGLGETSHADERIVPROC, GetShaderiv) X(PFNGLGETSHADERINFOLOGPROC, GetShaderInfoLog)               \
    X(PFNGLCREATEPROGRAMPROC, CreateProgram) X(PFNGLATTACHSHADERPROC, AttachShader)                   \
    X(PFNGLLINKPROGRAMPROC, LinkProgram) X(PFNGLGETPROGRAMIVPROC, GetProgramiv)                       \
    X(PFNGLGETPROGRAMINFOLOGPROC, GetProgramInfoLog) X(PFNGLUSEPROGRAMPROC, UseProgram)               \
    X(PFNGLGETUNIFORMLOCATIONPROC, GetUniformLocation) X(PFNGLUNIFORM1IPROC, Uniform1i)               \
    X(PFNGLUNIFORM1IVPROC, Uniform1iv) X(PFNGLUNIFORM1UIPROC, Uniform1ui)                             \
    X(PFNGLUNIFORM4UIVPROC, Uniform4uiv) X(PFNGLUNIFORM4FVPROC, Uniform4fv)                           \
    X(PFNGLGENFRAMEBUFFERSPROC, GenFramebuffers) X(PFNGLBINDFRAMEBUFFERPROC, BindFramebuffer)         \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, FramebufferTexture2D)                                            \
    X(PFNGLBLITFRAMEBUFFERPROC, BlitFramebuffer) X(PFNGLGETERRORPROC, GetError)                       \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, CheckFramebufferStatus) X(PFNGLREADPIXELSPROC, ReadPixels)

struct Gl {
#define DECLARE(type, name) type name = nullptr;
    GL_FUNCS(DECLARE)
#undef DECLARE
} gl;

void* g_window = nullptr;
void* g_context = nullptr;
std::thread::id g_context_thread;
bool g_ready = false;
bool g_failed = false;
bool g_quit = false;
int g_scale = 2;

GLuint g_program = 0, g_vao = 0, g_vbo = 0;
GLuint g_efb_fbo = 0, g_efb_color = 0, g_efb_depth = 0;
GLuint g_copy_fbo = 0;
struct Uniforms {
    GLint num_stages, stage, regs, konst, swap, alpha_cmp, tex;
} u;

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

vec4 swizzle(vec4 c, uvec4 s) { return vec4(c[s.x], c[s.y], c[s.z], c[s.w]); }

vec4 sample_map(uint map, vec2 st) {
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

void main() {
    vec4 R[4] = u_regs;  // PREV, C0, C1, C2
    for (int i = 0; i < u_num_stages; ++i) {
        uvec4 s = u_stage[i];
        uint cenv = s.x, aenv = s.y, ord = s.z, ks = s.w;
        vec4 tex = vec4(1.0);
        if (((ord >> 6) & 1u) != 0u) {
            vec3 stq = v_tc[(ord >> 3) & 7u];
            vec2 st = stq.z != 0.0 ? stq.xy / stq.z : stq.xy;
            tex = sample_map(ord & 7u, st);
        }
        uint chan = (ord >> 7) & 7u;
        vec4 ras = chan == 0u ? v_col0 : (chan == 1u ? v_col1 : vec4(0.0));
        ras = swizzle(ras, u_swap[aenv & 3u]);
        tex = swizzle(tex, u_swap[(aenv >> 2) & 3u]);
        vec3 kc = konst_rgb(ks & 31u);
        float ka = konst_a((ks >> 5) & 31u);

        vec3 cin[16] = vec3[16](R[0].rgb, vec3(R[0].a), R[1].rgb, vec3(R[1].a), R[2].rgb, vec3(R[2].a),
                                R[3].rgb, vec3(R[3].a), tex.rgb, vec3(tex.a), ras.rgb, vec3(ras.a),
                                vec3(1.0), vec3(0.5), kc, vec3(0.0));
        float ain[8] = float[8](R[0].a, R[1].a, R[2].a, R[3].a, tex.a, ras.a, ka, 0.0);

        vec3 ca = clamp(cin[(cenv >> 12) & 15u], 0.0, 1.0), cb = clamp(cin[(cenv >> 8) & 15u], 0.0, 1.0);
        vec3 cc = clamp(cin[(cenv >> 4) & 15u], 0.0, 1.0), cd = cin[cenv & 15u];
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

        float aa = clamp(ain[(aenv >> 13) & 7u], 0.0, 1.0), ab = clamp(ain[(aenv >> 10) & 7u], 0.0, 1.0);
        float ac = clamp(ain[(aenv >> 7) & 7u], 0.0, 1.0), ad = ain[(aenv >> 4) & 7u];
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
        R[cdest].rgb = cres;
        R[adest].a = ares;
    }
    vec4 outc = clamp(R[0], 0.0, 1.0);
    float ref0 = float(u_alpha_cmp & 255u) / 255.0, ref1 = float((u_alpha_cmp >> 8) & 255u) / 255.0;
    bool t0 = alpha_test((u_alpha_cmp >> 16) & 7u, outc.a, ref0);
    bool t1 = alpha_test((u_alpha_cmp >> 19) & 7u, outc.a, ref1);
    uint logic = (u_alpha_cmp >> 22) & 3u;
    bool pass = logic == 0u ? (t0 && t1) : logic == 1u ? (t0 || t1) : logic == 2u ? (t0 != t1) : (t0 == t1);
    if (!pass) discard;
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
    fn = reinterpret_cast<T>(dlsym(sdl.lib, name));
    return fn != nullptr;
}

bool create_context() {
    setenv("SDL_NO_SIGNAL_HANDLERS", "1", 1);  // keep SIGINT/SIGTERM fatal
    sdl.lib = dlopen("libSDL2-2.0.so.0", RTLD_NOW);
    if (!sdl.lib) return false;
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
    load_sym(sdl.GetMouseState, "SDL_GetMouseState");
    load_sym(sdl.GetWindowSize, "SDL_GetWindowSize");
    load_sym(sdl.GetMouseFocus, "SDL_GetMouseFocus");
    load_sym(sdl.NumJoysticks, "SDL_NumJoysticks");
    load_sym(sdl.IsGameController, "SDL_IsGameController");
    load_sym(sdl.GameControllerOpen, "SDL_GameControllerOpen");
    load_sym(sdl.GameControllerClose, "SDL_GameControllerClose");
    load_sym(sdl.GameControllerGetAttached, "SDL_GameControllerGetAttached");
    load_sym(sdl.GameControllerGetButton, "SDL_GameControllerGetButton");
    load_sym(sdl.GameControllerGetAxis, "SDL_GameControllerGetAxis");
    load_sym(sdl.GameControllerName, "SDL_GameControllerName");
    if (!ok || sdl.Init(SDL_INIT_VIDEO) != 0) return false;
    if (sdl.InitSubSystem) sdl.InitSubSystem(0x2000u | 0x200u);  // SDL_INIT_GAMECONTROLLER | JOYSTICK
    sdl.GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    sdl.GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    sdl.GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    sdl.GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    g_window = sdl.CreateWindow("Sonic Unleashed (Wii) - Recompiled", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                kEfbWidth * g_scale, 480 * g_scale,
                                SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE |
                                    (std::getenv("SWA_HIDDEN_WINDOW") ? 0x8u /* SDL_WINDOW_HIDDEN */ : SDL_WINDOW_SHOWN));
    if (!g_window) return false;
    g_context = sdl.GL_CreateContext(g_window);
    if (!g_context) {
        std::cerr << "[GX] GL context: " << sdl.GetError() << "\n";
        return false;
    }
    g_context_thread = std::this_thread::get_id();
    sdl.GL_SetSwapInterval(0);  // pacing comes from the emulated VI
#define LOAD(type, name) gl.name = reinterpret_cast<type>(sdl.GL_GetProcAddress("gl" #name)); ok = ok && gl.name;
    GL_FUNCS(LOAD)
#undef LOAD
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
    pal[0] = from565(c0);
    pal[1] = from565(c1);
    auto ch = [](uint32_t c, int s) { return (c >> s) & 255u; };
    if (c0 > c1) {
        uint32_t p2 = 0, p3 = 0;
        for (int s = 0; s < 24; s += 8) {
            p2 |= ((ch(pal[0], s) * 2 + ch(pal[1], s)) / 3) << s;
            p3 |= ((ch(pal[0], s) + ch(pal[1], s) * 2) / 3) << s;
        }
        pal[2] = p2 | 0xFF000000u;
        pal[3] = p3 | 0xFF000000u;
    } else {
        uint32_t p2 = 0;
        for (int s = 0; s < 24; s += 8) p2 |= ((ch(pal[0], s) + ch(pal[1], s)) / 2) << s;
        pal[2] = p2 | 0xFF000000u;
        pal[3] = 0;
    }
    for (int y = 0; y < 4; ++y) {
        const uint8_t bits = src[4 + y];
        for (int x = 0; x < 4; ++x) out[y * stride + x] = pal[(bits >> (6 - x * 2)) & 3];
    }
}

std::vector<uint32_t> decode_texture(const uint8_t* src, uint32_t fmt, int w, int h, uint32_t tlut_fmt,
                                     uint32_t tlut_off) {
    const FormatInfo fi = format_info(fmt);
    const int bx_count = (w + fi.bw - 1) / fi.bw, by_count = (h + fi.bh - 1) / fi.bh;
    const int pw = bx_count * fi.bw, ph = by_count * fi.bh;
    std::vector<uint32_t> img(size_t(pw) * ph);
    for (int by = 0; by < by_count; ++by) {
        for (int bx = 0; bx < bx_count; ++bx) {
            const uint8_t* b = src + (size_t(by) * bx_count + bx) * fi.block_bytes;
            uint32_t* o = img.data() + size_t(by * fi.bh) * pw + bx * fi.bw;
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
                        o[(i / 8) * pw + i % 8] = tlut_color(tlut_fmt, tlut_off, idx);
                    }
                    break;
                case 9:  // C8
                    for (int i = 0; i < 32; ++i) o[(i / 8) * pw + i % 8] = tlut_color(tlut_fmt, tlut_off, b[i]);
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
        std::vector<uint32_t> crop(size_t(w) * h);
        for (int y = 0; y < h; ++y) std::memcpy(&crop[size_t(y) * w], &img[size_t(y) * pw], size_t(w) * 4);
        return crop;
    }
    return img;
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

struct CachedTexture {
    GLuint id = 0;
    uint64_t hash = 0;
    uint64_t frame_checked = ~0ULL;
};
std::unordered_map<uint64_t, CachedTexture> g_textures;
struct EfbCopyTexture {
    GLuint id = 0;
    int w = 0, h = 0;
};
std::map<uint32_t, EfbCopyTexture> g_efb_copies;  // guest address -> texture made from the EFB
uint64_t g_frame = 0;
GLuint g_white = 0;

GLuint bind_texture(WiiMemory& mem, const TexBinding& tb) {
    const uint32_t addr = 0x80000000u | ((tb.image3 & 0x00FFFFFFu) << 5);
    const int w = int(tb.image0 & 0x3FF) + 1, h = int((tb.image0 >> 10) & 0x3FF) + 1;
    const uint32_t fmt = (tb.image0 >> 20) & 0xF;
    if (auto it = g_efb_copies.find(addr); it != g_efb_copies.end()) return it->second.id;

    const uint32_t bytes = texture_bytes(fmt, w, h);
    const uint8_t* src = mem.translate(addr, bytes);
    if (!src) return g_white;
    const uint32_t tlut_fmt = (tb.tlut >> 10) & 3, tlut_off = (tb.tlut & 0x3FF) << 9;
    const uint64_t key = (uint64_t(addr) << 32) ^ (uint64_t(tb.image0) << 4) ^ (fmt >= 8 && fmt <= 10 ? tb.tlut : 0);
    CachedTexture& ct = g_textures[key];
    if (ct.id && ct.frame_checked == g_frame) return ct.id;
    uint64_t h64 = hash_bytes(src, bytes);
    if (fmt >= 8 && fmt <= 10) h64 ^= hash_bytes(g_tmem + (tlut_off & (sizeof(g_tmem) - 1)), fmt == 8 ? 32 : 512) * 31;
    ct.frame_checked = g_frame;
    if (ct.id && ct.hash == h64) return ct.id;
    ct.hash = h64;
    const std::vector<uint32_t> img = decode_texture(src, fmt, w, h, tlut_fmt, tlut_off);
    if (!ct.id) gl.GenTextures(1, &ct.id);
    gl.BindTexture(GL_TEXTURE_2D, ct.id);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, img.data());
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    return ct.id;
}

void apply_sampler(const TexBinding& tb) {
    static const GLint wraps[4] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT, GL_REPEAT};
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wraps[tb.mode0 & 3]);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wraps[(tb.mode0 >> 2) & 3]);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (tb.mode0 >> 4) & 1 ? GL_LINEAR : GL_NEAREST);
    const uint32_t minf = (tb.mode0 >> 5) & 7;
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (minf == 0 || minf == 2 || minf == 3) ? GL_NEAREST : GL_LINEAR);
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

void set_efb_scissor(int x0, int y0, int x1, int y1) {
    x0 = std::clamp(x0, 0, kEfbWidth);
    x1 = std::clamp(x1, 0, kEfbWidth);
    y0 = std::clamp(y0, 0, kEfbHeight);
    y1 = std::clamp(y1, 0, kEfbHeight);
    gl.Scissor(x0 * g_scale, (kEfbHeight - y1) * g_scale, std::max(0, x1 - x0) * g_scale,
               std::max(0, y1 - y0) * g_scale);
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
    std::string name = "frame_" + std::to_string(g_frame) + ".ppm";
    if (std::FILE* req = std::fopen("dump_request", "r")) {  // on-demand capture for remote testing
        std::fclose(req);
        std::remove("dump_request");
        name = "live.ppm";
    } else if (std::find(wanted.begin(), wanted.end(), g_frame) == wanted.end()) {
        return;
    }
    std::vector<uint8_t> px(size_t(sw) * sh * 4);
    gl.ReadPixels(sx, sy, sw, sh, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    std::ofstream f(name, std::ios::binary);
    f << "P6\n" << sw << " " << sh << "\n255\n";
    for (int y = sh - 1; y >= 0; --y)
        for (int x = 0; x < sw; ++x) f.write(reinterpret_cast<const char*>(&px[(size_t(y) * sw + x) * 4]), 3);
    std::cout << "[GX] dumped frame " << g_frame << "\n";
}

}  // namespace

bool init() {
    if (g_ready || g_failed) return g_ready;
    if (const char* s = std::getenv("SWA_EFB_SCALE")) g_scale = std::clamp(std::atoi(s), 1, 8);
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
    std::string fsrc = kFragmentShader;
    if (const char* e = std::getenv("SWA_GX_FLAT"); e && e[0] == '1') {
        fsrc.replace(fsrc.find("    frag = outc;"), 16, "    frag = vec4(1.0, 0.0, 1.0, 1.0);");
    }
    const GLuint fs = compile(GL_FRAGMENT_SHADER, fsrc.c_str());
    g_program = gl.CreateProgram();
    gl.AttachShader(g_program, vs);
    gl.AttachShader(g_program, fs);
    gl.LinkProgram(g_program);
    GLint linked = 0;
    gl.GetProgramiv(g_program, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[4096];
        gl.GetProgramInfoLog(g_program, sizeof(log), nullptr, log);
        std::cerr << "[GX] program link error:\n" << log << "\n";
        g_failed = true;
        return false;
    }
    u.num_stages = gl.GetUniformLocation(g_program, "u_num_stages");
    u.stage = gl.GetUniformLocation(g_program, "u_stage");
    u.regs = gl.GetUniformLocation(g_program, "u_regs");
    u.konst = gl.GetUniformLocation(g_program, "u_konst");
    u.swap = gl.GetUniformLocation(g_program, "u_swap");
    u.alpha_cmp = gl.GetUniformLocation(g_program, "u_alpha_cmp");
    u.tex = gl.GetUniformLocation(g_program, "u_tex");

    gl.GenVertexArrays(1, &g_vao);
    gl.BindVertexArray(g_vao);
    gl.GenBuffers(1, &g_vbo);
    gl.BindBuffer(GL_ARRAY_BUFFER, g_vbo);
    const GLsizei stride = sizeof(Vertex);
    gl.EnableVertexAttribArray(0);
    gl.VertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(offsetof(Vertex, pos)));
    gl.EnableVertexAttribArray(1);
    gl.VertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(offsetof(Vertex, col0)));
    gl.EnableVertexAttribArray(2);
    gl.VertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(offsetof(Vertex, col1)));
    for (int i = 0; i < 8; ++i) {
        gl.EnableVertexAttribArray(3 + i);
        gl.VertexAttribPointer(3 + i, 3, GL_FLOAT, GL_FALSE, stride,
                               reinterpret_cast<void*>(offsetof(Vertex, tc) + sizeof(float) * 3 * i));
    }

    g_efb_color = make_texture(kEfbWidth * g_scale, kEfbHeight * g_scale, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    g_efb_depth = make_texture(kEfbWidth * g_scale, kEfbHeight * g_scale, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT,
                               GL_UNSIGNED_INT);
    gl.GenFramebuffers(1, &g_efb_fbo);
    gl.BindFramebuffer(GL_FRAMEBUFFER, g_efb_fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_efb_color, 0);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, g_efb_depth, 0);
    if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        std::cerr << "[GX] EFB framebuffer incomplete\n";
    }
    gl.GenFramebuffers(1, &g_copy_fbo);
    gl.ClearColor(0, 0, 0, 1);
    gl.ClearDepth(1.0);
    gl.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    const uint32_t white = 0xFFFFFFFFu;
    g_white = make_texture(1, 1, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
    g_ready = true;
    std::cout << "[GX] OpenGL renderer ready (EFB x" << g_scale << ")\n";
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

void release_context() {
    if (g_ready && g_context_thread == std::this_thread::get_id()) {
        flush_batch();
        sdl.GL_MakeCurrent(g_window, nullptr);
        g_context_thread = std::thread::id();
    }
}

void acquire_context() {
    if (g_ready) make_current();
}

bool same_tex(const TexBinding& a, const TexBinding& b) {
    return a.used == b.used && (!a.used || (a.mode0 == b.mode0 && a.image0 == b.image0 && a.image3 == b.image3 && a.tlut == b.tlut));
}

bool same_state(const DrawState& a, const DrawState& b) {
    if (a.num_stages != b.num_stages || a.alpha_compare != b.alpha_compare || a.blend != b.blend || a.zmode != b.zmode || a.cull != b.cull ||
        a.stages != b.stages || a.regs != b.regs || a.konst != b.konst || a.swap != b.swap)
        return false;
    for (int i = 0; i < 4; ++i)
        if (a.scissor[i] != b.scissor[i]) return false;
    for (int i = 0; i < 8; ++i)
        if (!same_tex(a.tex[i], b.tex[i])) return false;
    return true;
}

// Consecutive draws with identical GX state are merged into one GL draw (flushed on any state change,
// TLUT load, EFB copy or context release)
DrawState g_batch_state;
std::vector<Vertex> g_batch;
WiiMemory* g_batch_mem = nullptr;

void submit_batch(WiiMemory& mem, const DrawState& st, const std::vector<Vertex>& verts);

void flush_batch() {
    if (g_batch.empty()) return;
    submit_batch(*g_batch_mem, g_batch_state, g_batch);
    g_batch.clear();
}

void draw_triangles(WiiMemory& mem, const DrawState& st, const std::vector<Vertex>& verts) {
    if (!g_ready || verts.empty()) return;
    if (!g_batch.empty() && (g_batch_mem != &mem || !same_state(st, g_batch_state))) flush_batch();
    if (g_batch.empty()) {
        g_batch_state = st;
        g_batch_mem = &mem;
    }
    g_batch.insert(g_batch.end(), verts.begin(), verts.end());
}

void submit_batch(WiiMemory& mem, const DrawState& st, const std::vector<Vertex>& verts) {
    make_current();
    gl.BindFramebuffer(GL_FRAMEBUFFER, g_efb_fbo);
    gl.Viewport(0, 0, kEfbWidth * g_scale, kEfbHeight * g_scale);
    gl.UseProgram(g_program);
    gl.BindVertexArray(g_vao);

    gl.Uniform1i(u.num_stages, st.num_stages);
    gl.Uniform4uiv(u.stage, 16, &st.stages[0][0]);
    gl.Uniform4fv(u.regs, 4, &st.regs[0][0]);
    gl.Uniform4fv(u.konst, 4, &st.konst[0][0]);
    gl.Uniform4uiv(u.swap, 4, &st.swap[0][0]);
    gl.Uniform1ui(u.alpha_cmp, st.alpha_compare);
    const GLint units[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    gl.Uniform1iv(u.tex, 8, units);
    for (int i = 0; i < 8; ++i) {
        gl.ActiveTexture(GL_TEXTURE0 + i);
        if (st.tex[i].used) {
            gl.BindTexture(GL_TEXTURE_2D, bind_texture(mem, st.tex[i]));
            apply_sampler(st.tex[i]);
        } else {
            gl.BindTexture(GL_TEXTURE_2D, g_white);
        }
    }
    gl.ActiveTexture(GL_TEXTURE0);

    // Culling (GENMODE): the models rely on it, e.g. mirrored limbs (negative scale) flip the cull mode.
    // Experimental (broke every scene in both orientations): off unless SWA_CULL=1, SWA_CULL_FLIP=1 swaps faces.
    static const bool no_cull = std::getenv("SWA_CULL") == nullptr;
    static const bool cull_flip = std::getenv("SWA_CULL_FLIP") != nullptr;
    if (st.cull == 3 && !no_cull) return;  // GX_CULL_ALL: nothing is drawn
    if (st.cull == 0 || no_cull) {
        gl.Disable(GL_CULL_FACE);
    } else {
        gl.Enable(GL_CULL_FACE);
        gl.FrontFace(cull_flip ? GL_CCW : GL_CW);
        gl.CullFace(st.cull == 1 ? GL_BACK : GL_FRONT);
    }

    // PE state
    const uint32_t b = st.blend;
    if (b & 1) {
        gl.Enable(GL_BLEND);
        gl.BlendEquation((b >> 11) & 1 ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
        if ((b >> 11) & 1) gl.BlendFunc(GL_ONE, GL_ONE);
        else gl.BlendFunc(blend_factor((b >> 8) & 7, true), blend_factor((b >> 5) & 7, false));
    } else {
        gl.Disable(GL_BLEND);
    }
    gl.ColorMask((b >> 3) & 1, (b >> 3) & 1, (b >> 3) & 1, (b >> 4) & 1);
    if (st.zmode & 1) {
        gl.Enable(GL_DEPTH_TEST);
        gl.DepthFunc(kCompare[(st.zmode >> 1) & 7]);
    } else {
        gl.Disable(GL_DEPTH_TEST);
    }
    gl.DepthMask((st.zmode >> 4) & 1);
    gl.Enable(GL_DEPTH_CLAMP);  // GX geometry often sits exactly on the near plane
    gl.Enable(GL_SCISSOR_TEST);
    set_efb_scissor(st.scissor[0], st.scissor[1], st.scissor[2], st.scissor[3]);

    gl.BindBuffer(GL_ARRAY_BUFFER, g_vbo);
    gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(verts.size() * sizeof(Vertex)), verts.data(), GL_STREAM_DRAW);
    gl.DrawArrays(GL_TRIANGLES, 0, GLsizei(verts.size()));
}

void load_tlut(WiiMemory& mem, uint32_t src_addr, uint32_t tmem_offset, uint32_t bytes) {
    const uint8_t* src = mem.translate(src_addr, bytes);
    if (!src) return;
    flush_batch();
    for (uint32_t i = 0; i < bytes; ++i) g_tmem[(tmem_offset + i) & (sizeof(g_tmem) - 1)] = src[i];
}

void efb_copy(WiiMemory&, const CopyParams& cp) {
    if (!g_ready) return;
    flush_batch();
    make_current();
    const int sx = cp.src_x * g_scale, sy = (kEfbHeight - cp.src_y - cp.height) * g_scale;
    const int sw = cp.width * g_scale, sh = cp.height * g_scale;
    gl.Disable(GL_SCISSOR_TEST);
    if (cp.to_xfb) {
        int dw = 0, dh = 0;
        sdl.GL_GetDrawableSize(g_window, &dw, &dh);
        // Keep the 4:3 (or game) aspect of the copied region inside the window
        const float aspect = 4.0f / 3.0f;
        int vw = dw, vh = int(dw / aspect);
        if (vh > dh) {
            vh = dh;
            vw = int(dh * aspect);
        }
        const int vx = (dw - vw) / 2, vy = (dh - vh) / 2;
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g_efb_fbo);
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        gl.ColorMask(1, 1, 1, 1);
        gl.ClearColor(0, 0, 0, 1);
        gl.Clear(GL_COLOR_BUFFER_BIT);
        gl.BlitFramebuffer(sx, sy, sx + sw, sy + sh, vx, vy, vx + vw, vy + vh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        dump_frame(sx, sy, sw, sh);
        sdl.GL_SwapWindow(g_window);
        ++g_frame;
        static auto fps_start = std::chrono::steady_clock::now();
        static uint64_t fps_frames = 0;
        ++fps_frames;
        const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - fps_start).count();
        if (secs >= 1.0) {
            char title[128];
            std::snprintf(title, sizeof(title), "Sonic Unleashed (Wii) - Recompiled  |  %.1f FPS%s", fps_frames / secs,
                          g_pad ? "  |  manette OK" : "");
            if (sdl.SetWindowTitle) sdl.SetWindowTitle(g_window, title);
            static const bool show = std::getenv("SWA_SHOW_FPS") != nullptr;
            if (show) std::cout << "[GX] " << (fps_frames / secs) << " FPS\n";
            fps_start = std::chrono::steady_clock::now();
            fps_frames = 0;
        }
    } else {
        const int tw = cp.half_scale ? cp.width / 2 : cp.width, th = cp.half_scale ? cp.height / 2 : cp.height;
        EfbCopyTexture& t = g_efb_copies[cp.dest_addr];
        if (!t.id || t.w != tw || t.h != th) {
            if (t.id) gl.DeleteTextures(1, &t.id);
            t.id = make_texture(tw * g_scale, th * g_scale, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
            t.w = tw;
            t.h = th;
        }
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, g_efb_fbo);
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, g_copy_fbo);
        gl.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.id, 0);
        // GX textures are top-down, GL textures bottom-up: flip while copying
        gl.BlitFramebuffer(sx, sy, sx + sw, sy + sh, 0, th * g_scale, tw * g_scale, 0, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }
    if (cp.clear) {
        gl.BindFramebuffer(GL_FRAMEBUFFER, g_efb_fbo);
        gl.Enable(GL_SCISSOR_TEST);
        set_efb_scissor(cp.src_x, cp.src_y, cp.src_x + cp.width, cp.src_y + cp.height);
        gl.ColorMask(cp.color_update, cp.color_update, cp.color_update, cp.alpha_update);
        gl.DepthMask(cp.z_update);
        gl.ClearColor(float(cp.clear_ar & 255) / 255.0f, float((cp.clear_gb >> 8) & 255) / 255.0f,
                      float(cp.clear_gb & 255) / 255.0f, float((cp.clear_ar >> 8) & 255) / 255.0f);
        gl.ClearDepth(double(cp.clear_z & 0xFFFFFF) / 16777215.0);
        gl.Clear((cp.color_update || cp.alpha_update ? GL_COLOR_BUFFER_BIT : 0) |
                 (cp.z_update ? GL_DEPTH_BUFFER_BIT : 0));
    }
}

bool pump_events() {
    if (!g_ready) return !g_quit;
    uint8_t ev[64];
    while (sdl.PollEvent(ev)) {
        uint32_t type;
        std::memcpy(&type, ev, 4);
        if (type == SDL_QUIT_EVENT) g_quit = true;
    }
    // Pick up controllers connected at any time; drop one that was unplugged
    if (sdl.GameControllerOpen && sdl.NumJoysticks) {
        if (g_pad && !sdl.GameControllerGetAttached(g_pad)) {
            sdl.GameControllerClose(g_pad);
            g_pad = nullptr;
            std::cout << "[Input] controller disconnected\n";
        }
        static int scan = 0;
        if (!g_pad && scan++ % 30 == 0) {
            for (int i = 0; i < sdl.NumJoysticks(); ++i) {
                if (!sdl.IsGameController(i)) continue;
                if ((g_pad = sdl.GameControllerOpen(i))) {
                    std::cout << "[Input] controller: " << sdl.GameControllerName(g_pad) << "\n";
                    break;
                }
            }
        }
    }
    return !g_quit;
}

// Derived from the gamepad by wpad_buttons() (called first by every KPADRead)
bool g_pad_shake = false, g_pad_nunchuk_shake = false;
float g_pad_stick_x = 0.0f;  // quick step override of the Nunchuk stick (0 = none)
bool g_pad_stick_set = false;  // Werehog dash override of the whole stick
float g_pad_stick_ox = 0.0f, g_pad_stick_oy = 0.0f;
std::atomic<bool> g_werehog{false};

void set_werehog(bool on) {
    if (g_werehog.exchange(on) != on) std::cout << "[Input] " << (on ? "Werehog" : "Sonic") << " controls\n";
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
        {11, 0x8000},  // H  -> Home
    };
    uint32_t buttons = 0;
    for (const Map& m : kMap)
        if (k[m.scancode]) buttons |= m.bit;
    if (sdl.GetMouseState && sdl.GetMouseFocus && sdl.GetMouseFocus() == g_window &&
        (sdl.GetMouseState(nullptr, nullptr) & 1u))
        buttons |= 0x0800;  // left click -> A
    g_pad_shake = g_pad_nunchuk_shake = false;
    g_pad_stick_x = 0.0f;
    g_pad_stick_set = false;
    if (g_pad) {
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
            {5, 0x8000},   // Guide      -> Home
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

        // Werehog dash: the Wii wants the stick tapped twice in one direction, so RT plays
        // neutral / push / neutral (50 ms each) and then holds the stick fully in that direction.
        static bool rt_prev = false;
        static clk::time_point dash_start{};
        static float dash_x = 0.0f, dash_y = 1.0f;
        if (g_werehog && rt) {
            float sx, sy;
            pad_stick(sx, sy);
            if (const float len = std::sqrt(sx * sx + sy * sy); len > 0.3f) {
                dash_x = sx / len;
                dash_y = sy / len;
            } else if (!rt_prev) {
                dash_x = 0.0f;  // stick centered: dash forward
                dash_y = 1.0f;
            }
            if (!rt_prev) dash_start = now;
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - dash_start).count();
            const bool push = ms >= 150 || (ms >= 50 && ms < 100);
            g_pad_stick_set = true;
            g_pad_stick_ox = push ? dash_x : 0.0f;
            g_pad_stick_oy = push ? dash_y : 0.0f;
        }
        rt_prev = rt;

        g_pad_shake = now < homing_until || sdl.GameControllerGetAxis(g_pad, 4) > 16000 || btn(2);  // homing, LT, X
        g_pad_nunchuk_shake = btn(3);                                                            // Y
    }
    return buttons;
}

bool wpad_pointer(float& x, float& y) {
    x = y = 0.0f;
    if (!g_ready || !sdl.GetMouseState || !sdl.GetWindowSize) return false;
    if (!sdl.GetMouseFocus || sdl.GetMouseFocus() != g_window) return false;  // pointer stays centered
    int mx = 0, my = 0, ww = 0, wh = 0;
    sdl.GetMouseState(&mx, &my);
    sdl.GetWindowSize(g_window, &ww, &wh);
    if (ww <= 0 || wh <= 0) return false;
    // Same 4:3 letterbox as the presented image; KPAD pointer space is [-1,1] (x right, y down)
    float vw = float(ww), vh = vw * 3.0f / 4.0f;
    if (vh > wh) {
        vh = float(wh);
        vw = vh * 4.0f / 3.0f;
    }
    x = std::clamp((mx - (ww - vw) / 2.0f) / vw * 2.0f - 1.0f, -1.0f, 1.0f);
    y = std::clamp((my - (wh - vh) / 2.0f) / vh * 2.0f - 1.0f, -1.0f, 1.0f);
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
        if (g_pad_stick_set) {
            x = g_pad_stick_ox;
            y = g_pad_stick_oy;
        }
    }
}

}  // namespace swa::gxgl
