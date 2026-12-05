#include "gx_post.hpp"

#include "gl_api.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>

namespace swa::post {

namespace {

using glapi::gl;

const char* kFullscreenVs = R"(#version 430 core
out vec2 v_uv;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// Bright pass + 4x downsample (4 bilinear taps cover the 4x4 source texels)
const char* kBrightFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform vec4 u_rect;   // x0, y0, w, h in normalized UVs
uniform vec4 u_clamp;  // min_u, min_v, max_u, max_v
uniform vec2 u_texel;  // source texel size
uniform float u_threshold;
void main() {
    vec2 uv = u_rect.xy + v_uv * u_rect.zw;
    vec3 c = vec3(0.0);
    c += texture(u_src, clamp(uv + u_texel * vec2(-1.0, -1.0), u_clamp.xy, u_clamp.zw)).rgb;
    c += texture(u_src, clamp(uv + u_texel * vec2(1.0, -1.0), u_clamp.xy, u_clamp.zw)).rgb;
    c += texture(u_src, clamp(uv + u_texel * vec2(-1.0, 1.0), u_clamp.xy, u_clamp.zw)).rgb;
    c += texture(u_src, clamp(uv + u_texel * vec2(1.0, 1.0), u_clamp.xy, u_clamp.zw)).rgb;
    c *= 0.25;
    float l = max(c.r, max(c.g, c.b));
    frag = vec4(c * (max(l - u_threshold, 0.0) / max(l, 1e-4)), 1.0);
}
)";

// 9-tap Gaussian using linear filtering (5 fetches)
const char* kBlurFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform vec2 u_dir;  // texel step along the blur axis
void main() {
    const float w[3] = float[3](0.2270270270, 0.3162162162, 0.0702702703);
    const float o[3] = float[3](0.0, 1.3846153846, 3.2307692308);
    vec3 c = texture(u_src, v_uv).rgb * w[0];
    for (int i = 1; i < 3; ++i) {
        c += texture(u_src, v_uv + u_dir * o[i]).rgb * w[i];
        c += texture(u_src, v_uv - u_dir * o[i]).rgb * w[i];
    }
    frag = vec4(c, 1.0);
}
)";

// Screen-space ambient occlusion (Alchemy style) at half resolution, from the GX depth buffer
const char* kSsaoFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_depth;
uniform ivec4 u_region;  // EFB rectangle in GL pixels: x, y, w, h
uniform vec4 u_proj;     // p0, p2, p4, p5
uniform vec2 u_zrf;      // viewport z scale / offset (24-bit units)
uniform vec2 u_texel;    // output texel size

float view_z(vec2 uv) {
    ivec2 p = clamp(u_region.xy + ivec2(uv * vec2(u_region.zw)), u_region.xy, u_region.xy + u_region.zw - 1);
    float d = texelFetch(u_depth, p, 0).r;
    if (d >= 0.999999) return 1e9;
    float den = d * 16777215.0 - u_zrf.y + u_zrf.x * u_proj.z;
    float z = u_zrf.x * u_proj.w / den;
    return z > 0.0 ? z : 1e9;
}
vec3 view_pos(vec2 uv) {
    float z = view_z(uv);
    return vec3((uv * 2.0 - 1.0) / u_proj.xy * z, z);
}

void main() {
    vec3 P = view_pos(v_uv);
    if (P.z >= 1e8) { frag = vec4(1.0); return; }
    vec2 dx = vec2(u_texel.x, 0.0), dy = vec2(0.0, u_texel.y);
    vec3 px1 = view_pos(v_uv + dx) - P, px2 = P - view_pos(v_uv - dx);
    vec3 py1 = view_pos(v_uv + dy) - P, py2 = P - view_pos(v_uv - dy);
    vec3 N = normalize(cross(abs(px1.z) < abs(px2.z) ? px1 : px2, abs(py1.z) < abs(py2.z) ? py1 : py2));
    if (dot(N, P) > 0.0) N = -N;
    float radius = 0.06 * P.z;  // world radius grows with distance: constant on screen
    vec2 r_uv = vec2(radius * abs(u_proj.x), radius * abs(u_proj.y)) / P.z * 0.5;
    float angle = 6.2831853 * fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    const int N_SAMPLES = 12;
    float ao = 0.0;
    for (int i = 0; i < N_SAMPLES; ++i) {
        float t = (float(i) + 0.5) / float(N_SAMPLES);
        float a = angle + float(i) * 2.3999632;  // golden angle spiral
        vec2 uv = v_uv + vec2(cos(a), sin(a)) * r_uv * t;
        vec3 v = view_pos(uv) - P;
        float vv = dot(v, v);
        float range = clamp(radius * radius / max(vv, 1e-6), 0.0, 1.0);
        ao += max(dot(v, N) - 0.01 * P.z, 0.0) / (vv + 0.0001 * P.z * P.z) * range;
    }
    ao = clamp(1.0 - 1.6 * ao / float(N_SAMPLES), 0.0, 1.0);
    frag = vec4(vec3(ao), 1.0);
}
)";

const char* kCompositeFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_scene;
uniform sampler2D u_bloom;
uniform sampler2D u_ao;
uniform vec4 u_scene_rect;   // x0, y0, w, h in normalized UVs
uniform vec4 u_scene_clamp;  // min_u, min_v, max_u, max_v
uniform float u_ao_k;
uniform float u_bloom_k;
uniform float u_radial;
uniform float u_exposure;
uniform float u_gamma;
uniform float u_saturation;
uniform int u_tonemap;

vec3 aces(vec3 x) {  // Narkowicz 2015 fit
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

void main() {
    vec3 c;
    if (u_radial > 0.0) {
        vec2 d = v_uv - 0.5;
        float k = u_radial * smoothstep(0.08, 0.75, length(d));
        c = vec3(0.0);
        const int N = 12;
        for (int i = 0; i < N; ++i) {
            vec2 suv = clamp(u_scene_rect.xy + (v_uv - d * (k * float(i) / float(N))) * u_scene_rect.zw,
                             u_scene_clamp.xy, u_scene_clamp.zw);
            c += texture(u_scene, suv).rgb;
        }
        c /= float(N);
    } else {
        vec2 suv = clamp(u_scene_rect.xy + v_uv * u_scene_rect.zw, u_scene_clamp.xy, u_scene_clamp.zw);
        c = texture(u_scene, suv).rgb;
    }
    if (u_ao_k > 0.0) c *= mix(1.0, texture(u_ao, v_uv).r, u_ao_k);
    if (u_bloom_k > 0.0) c += texture(u_bloom, v_uv).rgb * u_bloom_k;
    if (u_tonemap == 1 || abs(u_exposure - 1.0) > 1e-4) {
        vec3 lin = pow(max(c, vec3(0.0)), vec3(2.2)) * u_exposure;
        if (u_tonemap == 1) lin = aces(lin) / aces(vec3(1.0)).r;
        c = pow(clamp(lin, 0.0, 1.0), vec3(1.0 / 2.2));
    }
    if (abs(u_saturation - 1.0) > 1e-4) {
        float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
        c = clamp(mix(vec3(l), c, u_saturation), 0.0, 1.0);
    }
    if (abs(u_gamma - 1.0) > 1e-4) {
        c = pow(max(c, vec3(0.0)), vec3(1.0 / u_gamma));
    }
    frag = vec4(c, 1.0);
}
)";

// FXAA (Lottes' console variant)
const char* kFxaaFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform vec4 u_rect;
uniform vec4 u_clamp;
uniform vec2 u_rcp;
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
void main() {
    vec2 uv = u_rect.xy + v_uv * u_rect.zw;
    vec3 nw = texture(u_src, clamp(uv + vec2(-1.0, -1.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
    vec3 ne = texture(u_src, clamp(uv + vec2(1.0, -1.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
    vec3 sw = texture(u_src, clamp(uv + vec2(-1.0, 1.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
    vec3 se = texture(u_src, clamp(uv + vec2(1.0, 1.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
    vec3 m = texture(u_src, clamp(uv, u_clamp.xy, u_clamp.zw)).rgb;
    float lnw = luma(nw), lne = luma(ne), lsw = luma(sw), lse = luma(se), lm = luma(m);
    float lmin = min(lm, min(min(lnw, lne), min(lsw, lse)));
    float lmax = max(lm, max(max(lnw, lne), max(lsw, lse)));
    vec2 dir = vec2(-((lnw + lne) - (lsw + lse)), (lnw + lsw) - (lne + lse));
    float reduce = max((lnw + lne + lsw + lse) * (0.25 / 8.0), 1.0 / 128.0);
    float rcp_min = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * rcp_min, vec2(-8.0), vec2(8.0)) * u_rcp;
    vec3 a = 0.5 * (texture(u_src, clamp(uv + dir * (1.0 / 3.0 - 0.5), u_clamp.xy, u_clamp.zw)).rgb +
                    texture(u_src, clamp(uv + dir * (2.0 / 3.0 - 0.5), u_clamp.xy, u_clamp.zw)).rgb);
    vec3 b = a * 0.5 + 0.25 * (texture(u_src, clamp(uv - dir * 0.5, u_clamp.xy, u_clamp.zw)).rgb +
                               texture(u_src, clamp(uv + dir * 0.5, u_clamp.xy, u_clamp.zw)).rgb);
    float lb = luma(b);
    frag = vec4((lb < lmin || lb > lmax) ? a : b, 1.0);
}
)";

struct Target {
    GLuint tex = 0, fbo = 0;
    int w = 0, h = 0;
    GLenum ifmt = GL_RGBA8;
    void ensure(int nw, int nh, GLenum internal_fmt = GL_RGBA8, GLenum fmt = GL_RGBA) {
        nw = std::max(nw, 1);
        nh = std::max(nh, 1);
        if (tex && w == nw && h == nh && ifmt == internal_fmt) return;
        if (!tex) {
            gl.GenTextures(1, &tex);
            gl.GenFramebuffers(1, &fbo);
        }
        w = nw;
        h = nh;
        ifmt = internal_fmt;
        gl.BindTexture(GL_TEXTURE_2D, tex);
        gl.TexImage2D(GL_TEXTURE_2D, 0, internal_fmt, w, h, 0, fmt, GL_UNSIGNED_BYTE, nullptr);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    }
    void destroy() {
        if (tex) {
            gl.DeleteTextures(1, &tex);
            tex = 0;
        }
        if (fbo) {
            gl.DeleteFramebuffers(1, &fbo);
            fbo = 0;
        }
        w = h = 0;
    }
    void bind_output() const {
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        gl.Viewport(0, 0, w, h);
    }
};

bool g_init = false, g_failed = false;
GLuint g_vao = 0, g_black = 0, g_white = 0;
GLuint p_bright = 0, p_blur = 0, p_composite = 0, p_fxaa = 0, p_ssao = 0;
Target t_bloom_a, t_bloom_b, t_ldr, t_ao_a, t_ao_b;

struct PostLocs {
    GLint bright_src = -1, bright_rect = -1, bright_clamp = -1, bright_texel = -1, bright_thresh = -1;
    GLint blur_src = -1, blur_dir = -1;
    GLint ssao_depth = -1, ssao_region = -1, ssao_proj = -1, ssao_zrf = -1, ssao_texel = -1;
    GLint comp_scene = -1, comp_bloom = -1, comp_ao = -1, comp_rect = -1, comp_clamp = -1;
    GLint comp_ao_k = -1, comp_bloom_k = -1, comp_radial = -1, comp_exp = -1, comp_gamma = -1, comp_sat = -1, comp_tm = -1;
    GLint fxaa_src = -1, fxaa_rect = -1, fxaa_clamp = -1, fxaa_rcp = -1;
} g_loc;

bool init() {
    if (g_init || g_failed) return g_init;
    p_bright = glapi::build_program("bloom bright pass", kFullscreenVs, kBrightFs);
    p_blur = glapi::build_program("blur", kFullscreenVs, kBlurFs);
    p_composite = glapi::build_program("composite", kFullscreenVs, kCompositeFs);
    p_fxaa = glapi::build_program("FXAA", kFullscreenVs, kFxaaFs);
    p_ssao = glapi::build_program("SSAO", kFullscreenVs, kSsaoFs);
    if (!p_bright || !p_blur || !p_composite || !p_fxaa || !p_ssao) {
        std::cerr << "[Post] shaders unavailable, post-processing disabled\n";
        g_failed = true;
        return false;
    }
    auto u = [](GLuint p, const char* n) { return gl.GetUniformLocation(p, n); };
    g_loc.bright_src = u(p_bright, "u_src");
    g_loc.bright_rect = u(p_bright, "u_rect");
    g_loc.bright_clamp = u(p_bright, "u_clamp");
    g_loc.bright_texel = u(p_bright, "u_texel");
    g_loc.bright_thresh = u(p_bright, "u_threshold");
    g_loc.blur_src = u(p_blur, "u_src");
    g_loc.blur_dir = u(p_blur, "u_dir");
    g_loc.ssao_depth = u(p_ssao, "u_depth");
    g_loc.ssao_region = u(p_ssao, "u_region");
    g_loc.ssao_proj = u(p_ssao, "u_proj");
    g_loc.ssao_zrf = u(p_ssao, "u_zrf");
    g_loc.ssao_texel = u(p_ssao, "u_texel");
    g_loc.comp_scene = u(p_composite, "u_scene");
    g_loc.comp_bloom = u(p_composite, "u_bloom");
    g_loc.comp_ao = u(p_composite, "u_ao");
    g_loc.comp_rect = u(p_composite, "u_scene_rect");
    g_loc.comp_clamp = u(p_composite, "u_scene_clamp");
    g_loc.comp_ao_k = u(p_composite, "u_ao_k");
    g_loc.comp_bloom_k = u(p_composite, "u_bloom_k");
    g_loc.comp_radial = u(p_composite, "u_radial");
    g_loc.comp_exp = u(p_composite, "u_exposure");
    g_loc.comp_gamma = u(p_composite, "u_gamma");
    g_loc.comp_sat = u(p_composite, "u_saturation");
    g_loc.comp_tm = u(p_composite, "u_tonemap");
    g_loc.fxaa_src = u(p_fxaa, "u_src");
    g_loc.fxaa_rect = u(p_fxaa, "u_rect");
    g_loc.fxaa_clamp = u(p_fxaa, "u_clamp");
    g_loc.fxaa_rcp = u(p_fxaa, "u_rcp");
    gl.GenVertexArrays(1, &g_vao);
    const uint32_t black = 0xFF000000u;
    gl.GenTextures(1, &g_black);
    gl.BindTexture(GL_TEXTURE_2D, g_black);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &black);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    const uint32_t white = 0xFFFFFFFFu;
    gl.GenTextures(1, &g_white);
    gl.BindTexture(GL_TEXTURE_2D, g_white);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    g_init = true;
    return true;
}

void draw_fullscreen(GLuint tex0, GLuint tex1 = 0, GLuint tex2 = 0) {
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, tex0);
    if (tex1) {
        gl.ActiveTexture(GL_TEXTURE1);
        gl.BindTexture(GL_TEXTURE_2D, tex1);
    }
    if (tex2) {
        gl.ActiveTexture(GL_TEXTURE2);
        gl.BindTexture(GL_TEXTURE_2D, tex2);
    }
    gl.ActiveTexture(GL_TEXTURE0);
    gl.DrawArrays(GL_TRIANGLES, 0, 3);
}

}  // namespace

bool wanted(const gfx::GfxConfig& c) {
    return !g_failed && (c.fxaa || c.bloom || (c.ssao && c.ssao_strength > 0) || c.radial_blur || c.tonemap || c.exposure != 100 || c.gamma != 100 ||
                         c.saturation != 100);
}

void present(unsigned src_tex, int efb_w, int efb_h, const SceneDepth& depth, int sx, int sy, int sw, int sh, int vx, int vy, int vw, int vh,
             const gfx::GfxConfig& c) {
    if (!init()) return;
    gl.Disable(GL_BLEND);
    gl.Disable(GL_DEPTH_TEST);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_CULL_FACE);
    gl.ColorMask(1, 1, 1, 1);
    gl.BindVertexArray(g_vao);

    const float inv_w = 1.0f / float(std::max(1, efb_w));
    const float inv_h = 1.0f / float(std::max(1, efb_h));
    const float rx = float(sx) * inv_w, ry = float(sy) * inv_h;
    const float rw = float(sw) * inv_w, rh = float(sh) * inv_h;
    const float cmin_u = rx + 0.5f * inv_w, cmin_v = ry + 0.5f * inv_h;
    const float cmax_u = rx + rw - 0.5f * inv_w, cmax_v = ry + rh - 0.5f * inv_h;

    const bool use_bloom = c.bloom && c.bloom_strength > 0;
    const bool use_ao = c.ssao && c.ssao_strength > 0 && depth.valid && depth.tex;
    const bool need_comp = use_bloom || use_ao || c.radial_blur || c.tonemap ||
                           c.exposure != 100 || c.gamma != 100 || c.saturation != 100;

    if (!need_comp && c.fxaa) {
        t_bloom_a.destroy();
        t_bloom_b.destroy();
        t_ao_a.destroy();
        t_ao_b.destroy();
        t_ldr.destroy();
        gl.UseProgram(p_fxaa);
        gl.Uniform1i(g_loc.fxaa_src, 0);
        gl.Uniform4f(g_loc.fxaa_rect, rx, ry, rw, rh);
        gl.Uniform4f(g_loc.fxaa_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
        gl.Uniform2f(g_loc.fxaa_rcp, inv_w, inv_h);
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.Viewport(vx, vy, vw, vh);
        draw_fullscreen(src_tex);
        return;
    }

    GLuint bloom = g_black;
    if (use_bloom) {
        const int bw = std::max(1, sw / 4), bh = std::max(1, sh / 4);
        t_bloom_a.ensure(bw, bh);
        t_bloom_b.ensure(bw, bh);
        gl.UseProgram(p_bright);
        gl.Uniform1i(g_loc.bright_src, 0);
        gl.Uniform4f(g_loc.bright_rect, rx, ry, rw, rh);
        gl.Uniform4f(g_loc.bright_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
        gl.Uniform2f(g_loc.bright_texel, inv_w, inv_h);
        gl.Uniform1f(g_loc.bright_thresh, float(c.bloom_threshold) / 100.0f);
        t_bloom_a.bind_output();
        draw_fullscreen(src_tex);
        gl.UseProgram(p_blur);
        gl.Uniform1i(g_loc.blur_src, 0);
        for (int pass = 0; pass < 2; ++pass) {  // two blur rounds: a wide, soft glow
            const float spread = float(pass + 1);
            gl.Uniform2f(g_loc.blur_dir, spread / float(bw), 0.0f);
            t_bloom_b.bind_output();
            draw_fullscreen(t_bloom_a.tex);
            gl.Uniform2f(g_loc.blur_dir, 0.0f, spread / float(bh));
            t_bloom_a.bind_output();
            draw_fullscreen(t_bloom_b.tex);
        }
        bloom = t_bloom_a.tex;
    } else {
        t_bloom_a.destroy();
        t_bloom_b.destroy();
    }

    GLuint ao = g_white;
    if (use_ao) {
        const int aw = std::max(1, sw / 2), ah = std::max(1, sh / 2);
        t_ao_a.ensure(aw, ah, GL_R8, GL_RED);
        t_ao_b.ensure(aw, ah, GL_R8, GL_RED);
        gl.UseProgram(p_ssao);
        gl.Uniform1i(g_loc.ssao_depth, 0);
        gl.Uniform4i(g_loc.ssao_region, sx, sy, sw, sh);
        gl.Uniform4f(g_loc.ssao_proj, depth.p0, depth.p2, depth.p4, depth.p5);
        gl.Uniform2f(g_loc.ssao_zrf, depth.zr, depth.zf);
        gl.Uniform2f(g_loc.ssao_texel, 1.0f / float(aw), 1.0f / float(ah));
        t_ao_a.bind_output();
        draw_fullscreen(depth.tex);
        gl.UseProgram(p_blur);  // soften the per-pixel noise of the sample pattern
        gl.Uniform1i(g_loc.blur_src, 0);
        gl.Uniform2f(g_loc.blur_dir, 1.0f / float(aw), 0.0f);
        t_ao_b.bind_output();
        draw_fullscreen(t_ao_a.tex);
        gl.Uniform2f(g_loc.blur_dir, 0.0f, 1.0f / float(ah));
        t_ao_a.bind_output();
        draw_fullscreen(t_ao_b.tex);
        ao = t_ao_a.tex;
    } else {
        t_ao_a.destroy();
        t_ao_b.destroy();
    }

    gl.UseProgram(p_composite);
    gl.Uniform1i(g_loc.comp_scene, 0);
    gl.Uniform1i(g_loc.comp_bloom, 1);
    gl.Uniform1i(g_loc.comp_ao, 2);
    gl.Uniform4f(g_loc.comp_rect, rx, ry, rw, rh);
    gl.Uniform4f(g_loc.comp_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
    gl.Uniform1f(g_loc.comp_ao_k, ao != g_white ? std::min(float(c.ssao_strength) / 100.0f, 2.0f) * 0.5f : 0.0f);
    gl.Uniform1f(g_loc.comp_bloom_k, c.bloom ? float(c.bloom_strength) / 100.0f : 0.0f);
    gl.Uniform1f(g_loc.comp_radial, c.radial_blur ? float(c.radial_strength) / 100.0f * 0.12f : 0.0f);
    gl.Uniform1f(g_loc.comp_exp, float(c.exposure) / 100.0f);
    gl.Uniform1f(g_loc.comp_gamma, std::max(0.1f, float(c.gamma) / 100.0f));
    gl.Uniform1f(g_loc.comp_sat, float(c.saturation) / 100.0f);
    gl.Uniform1i(g_loc.comp_tm, c.tonemap);
    if (c.fxaa) {
        t_ldr.ensure(vw, vh);
        t_ldr.bind_output();
    } else {
        t_ldr.destroy();
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.Viewport(vx, vy, vw, vh);
    }
    draw_fullscreen(src_tex, bloom, ao);

    if (c.fxaa) {
        gl.UseProgram(p_fxaa);
        gl.Uniform1i(g_loc.fxaa_src, 0);
        gl.Uniform4f(g_loc.fxaa_rect, 0.0f, 0.0f, 1.0f, 1.0f);
        gl.Uniform4f(g_loc.fxaa_clamp, 0.0f, 0.0f, 1.0f, 1.0f);
        gl.Uniform2f(g_loc.fxaa_rcp, 1.0f / float(t_ldr.w), 1.0f / float(t_ldr.h));
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.Viewport(vx, vy, vw, vh);
        draw_fullscreen(t_ldr.tex);
    }
}

}  // namespace swa::post
