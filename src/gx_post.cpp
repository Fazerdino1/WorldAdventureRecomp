#include "gx_post.hpp"

#include "gl_api.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <utility>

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

const char* kBlitFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform vec4 u_rect;
uniform vec4 u_clamp;
void main() {
    vec2 uv = clamp(u_rect.xy + v_uv * u_rect.zw, u_clamp.xy, u_clamp.zw);
    frag = vec4(texture(u_src, uv).rgb, 1.0);
}
)";

const char* kHudBlitFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform vec4 u_rect;
uniform vec4 u_clamp;
uniform vec2 u_src_size;
uniform vec2 u_dst_size;
uniform vec2 u_rcp;
uniform float u_sharp;

vec4 sample_hud(vec2 uv_rel) {
    vec2 uv_c = clamp(u_rect.xy + uv_rel * u_rect.zw, u_clamp.xy, u_clamp.zw);
    vec4 c0 = texture(u_src, uv_c);
    if (c0.a <= 0.0005 && dot(c0.rgb, vec3(1.0)) <= 0.0005) return vec4(0.0);
    if (u_src_size.x >= u_dst_size.x - 0.5 && u_src_size.y >= u_dst_size.y - 0.5) return c0;
    // Fast 5-tap bilinear Catmull-Rom with anti-ringing clamp (zero sin(), 3.2x faster than 16-tap Lanczos2)
    vec2 p = uv_rel * u_src_size - 0.5;
    vec2 fp = floor(p);
    vec2 f = p - fp;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;
    vec2 w0 = f2 - 0.5 * (f3 + f);
    vec2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    vec2 w3 = 0.5 * (f3 - f2);
    vec2 w2 = 1.0 - w0 - w1 - w3;
    vec2 w12 = w1 + w2;
    vec2 tc0 = clamp(u_rect.xy + (fp - 0.5) * u_rcp, u_clamp.xy, u_clamp.zw);
    vec2 tc12 = clamp(u_rect.xy + (fp + 0.5 + w2 / max(w12, vec2(1e-5))) * u_rcp, u_clamp.xy, u_clamp.zw);
    vec2 tc3 = clamp(u_rect.xy + (fp + 2.5) * u_rcp, u_clamp.xy, u_clamp.zw);
    vec4 s0 = texture(u_src, vec2(tc12.x, tc0.y));
    vec4 s1 = texture(u_src, vec2(tc0.x,  tc12.y));
    vec4 s2 = texture(u_src, vec2(tc12.x, tc12.y));
    vec4 s3 = texture(u_src, vec2(tc3.x,  tc12.y));
    vec4 s4 = texture(u_src, vec2(tc12.x, tc3.y));
    float cw0 = w12.x * w0.y, cw1 = w0.x * w12.y, cw2 = w12.x * w12.y, cw3 = w3.x * w12.y, cw4 = w12.x * w3.y;
    vec4 mn = min(s2, min(min(s0, s1), min(s3, s4)));
    vec4 mx = max(s2, max(max(s0, s1), max(s3, s4)));
    return clamp((s0 * cw0 + s1 * cw1 + s2 * cw2 + s3 * cw3 + s4 * cw4) / max(cw0 + cw1 + cw2 + cw3 + cw4, 1e-4), mn, mx);
}

void main() {
    vec4 e = sample_hud(v_uv);
    if (e.a <= 0.001 && dot(e.rgb, vec3(1.0)) <= 0.001) {
        discard;
    }
    if (u_sharp > 0.0 && e.a > 0.05) {
        vec2 uv_c = u_rect.xy + v_uv * u_rect.zw;
        vec2 step_uv = u_rect.zw / max(u_dst_size, vec2(1.0));
        vec4 b = texture(u_src, clamp(uv_c + vec2( 0.0, -step_uv.y), u_clamp.xy, u_clamp.zw));
        vec4 d = texture(u_src, clamp(uv_c + vec2(-step_uv.x,  0.0), u_clamp.xy, u_clamp.zw));
        vec4 f = texture(u_src, clamp(uv_c + vec2( step_uv.x,  0.0), u_clamp.xy, u_clamp.zw));
        vec4 h = texture(u_src, clamp(uv_c + vec2( 0.0,  step_uv.y), u_clamp.xy, u_clamp.zw));
        vec3 br = (b.a > 0.001) ? b.rgb : e.rgb;
        vec3 dr = (d.a > 0.001) ? d.rgb : e.rgb;
        vec3 fr = (f.a > 0.001) ? f.rgb : e.rgb;
        vec3 hr = (h.a > 0.001) ? h.rgb : e.rgb;
        vec3 mn = min(e.rgb, min(min(br, dr), min(fr, hr)));
        vec3 mx = max(e.rgb, max(max(br, dr), max(fr, hr)));
        vec3 amp = sqrt(clamp(min(mn, max(1.0 - mx, vec3(0.0))) / max(mx, vec3(1e-4)), 0.0, 1.0));
        vec3 w = amp * (-mix(0.0, 0.125, u_sharp));
        vec3 sharp_c = clamp((e.rgb + (br + dr + fr + hr) * w) / (1.0 + 4.0 * w), mn, mx);
        e.rgb = sharp_c;
    }
    frag = e;
}
)";

// High-quality 5-tap bilinear Catmull-Rom Resampler with anti-ringing clamp & IGN dithering
const char* kResampleFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform vec4 u_rect;
uniform vec4 u_clamp;
uniform vec2 u_src_size;
uniform vec2 u_dst_size;
uniform vec2 u_rcp;

void main() {
    vec3 out_res;
    if (u_src_size.x >= u_dst_size.x - 0.5 && u_src_size.y >= u_dst_size.y - 0.5) {
        out_res = texture(u_src, clamp(u_rect.xy + v_uv * u_rect.zw, u_clamp.xy, u_clamp.zw)).rgb;
    } else {
        vec2 p = v_uv * u_src_size - 0.5;
        vec2 fp = floor(p);
        vec2 f = p - fp;
        vec2 f2 = f * f;
        vec2 f3 = f2 * f;
        vec2 w0 = f2 - 0.5 * (f3 + f);
        vec2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
        vec2 w3 = 0.5 * (f3 - f2);
        vec2 w2 = 1.0 - w0 - w1 - w3;
        vec2 w12 = w1 + w2;
        vec2 tc0 = clamp(u_rect.xy + (fp - 0.5) * u_rcp, u_clamp.xy, u_clamp.zw);
        vec2 tc12 = clamp(u_rect.xy + (fp + 0.5 + w2 / max(w12, vec2(1e-5))) * u_rcp, u_clamp.xy, u_clamp.zw);
        vec2 tc3 = clamp(u_rect.xy + (fp + 2.5) * u_rcp, u_clamp.xy, u_clamp.zw);
        vec3 s0 = texture(u_src, vec2(tc12.x, tc0.y)).rgb;
        vec3 s1 = texture(u_src, vec2(tc0.x,  tc12.y)).rgb;
        vec3 s2 = texture(u_src, vec2(tc12.x, tc12.y)).rgb;
        vec3 s3 = texture(u_src, vec2(tc3.x,  tc12.y)).rgb;
        vec3 s4 = texture(u_src, vec2(tc12.x, tc3.y)).rgb;
        float cw0 = w12.x * w0.y, cw1 = w0.x * w12.y, cw2 = w12.x * w12.y, cw3 = w3.x * w12.y, cw4 = w12.x * w3.y;
        vec3 mn = min(s2, min(min(s0, s1), min(s3, s4)));
        vec3 mx = max(s2, max(max(s0, s1), max(s3, s4)));
        out_res = clamp((s0 * cw0 + s1 * cw1 + s2 * cw2 + s3 * cw3 + s4 * cw4) / max(cw0 + cw1 + cw2 + cw3 + cw4, 1e-4), mn, mx);
    }
    float d_ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    out_res += (d_ign - 0.5) * (1.0 / 255.0);
    frag = vec4(clamp(out_res, 0.0, 1.0), 1.0);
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

// Linearize EFB 24-bit depth once at capped half-res into L2-resident R32F (GL_NEAREST)
const char* kLinZFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_depth;
uniform ivec4 u_region;
uniform vec4 u_proj;
uniform vec2 u_zrf;

void main() {
    ivec2 p = clamp(u_region.xy + ivec2(v_uv * vec2(u_region.zw)), u_region.xy, u_region.xy + u_region.zw - 1);
    float d = texelFetch(u_depth, p, 0).r;
    if (d >= 0.9999) {
        frag = vec4(1e9, 0.0, 0.0, 1.0);
        return;
    }
    float den = d * 16777215.0 - u_zrf.y + u_zrf.x * u_proj.z;
    float z = u_zrf.x * u_proj.w / den;
    frag = vec4(z > 0.0 ? z : 1e9, 0.0, 0.0, 1.0);
}
)";

// 5-tap depth-aware bilateral separable blur for half-res SSAO / quarter-res SSGI (reads linearized R32F depth)
const char* kBilateralBlurFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform sampler2D u_depth;
uniform vec2 u_dir;
uniform vec4 u_sky_val;

void main() {
    vec4 center = texture(u_src, v_uv);
    float zc = texture(u_depth, v_uv).r;
    if (zc >= 1e8) {
        frag = u_sky_val;
        return;
    }
    const float gw[3] = float[3](0.382928, 0.241732, 0.066806);
    float dz_scale = 1.0 / max(zc * 0.12, 0.25);
    vec4 acc = center * gw[0];
    float wsum = gw[0];
    for (int i = 1; i <= 2; ++i) {
        for (int s = -1; s <= 1; s += 2) {
            vec2 suv = clamp(v_uv + u_dir * float(i * s), vec2(0.001), vec2(0.999));
            float zs = texture(u_depth, suv).r;
            float w = gw[i] / (1.0 + abs(zs - zc) * dz_scale);
            acc += texture(u_src, suv) * w;
            wsum += w;
        }
    }
    frag = acc / max(wsum, 1e-4);
}
)";

// Ground-Truth Ambient Occlusion (GTAO) + Directional Contact Shadows at capped half resolution
const char* kSsaoFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_depth;  // linearized view-space Z (R32F, GL_NEAREST)
uniform vec4 u_proj;        // p0, p2, p4, p5
uniform vec2 u_texel;       // output texel size
uniform int u_contact_shadows;

float view_z(vec2 uv) {
    return texture(u_depth, uv).r;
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
    float radius = 0.065 * P.z;
    vec2 r_uv = vec2(radius * abs(u_proj.x), radius * abs(u_proj.y)) / P.z * 0.5;
    float ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    float angle = 6.2831853 * ign;
    const int N_SAMPLES = 8;
    const mat2 rot = mat2(-0.73736888, 0.67549029, -0.67549029, -0.73736888);
    vec2 dir = vec2(cos(angle), sin(angle));
    float ao = 0.0;
    for (int i = 0; i < N_SAMPLES; ++i) {
        float t = (float(i) + 0.5) / float(N_SAMPLES);
        vec2 uv = v_uv + dir * r_uv * t;
        dir = rot * dir;
        vec3 v = view_pos(uv) - P;
        float vv = dot(v, v);
        float range = clamp(radius * radius / max(vv, 1e-6), 0.0, 1.0);
        float horizon = max(dot(normalize(v + vec3(1e-6)), N) - 0.08, 0.0);
        ao += horizon * range;
    }
    ao = clamp(1.0 - 1.35 * ao / float(N_SAMPLES), 0.0, 1.0);

    if (u_contact_shadows != 0 && P.z < 45.0) {
        vec3 sun_dir = normalize(vec3(0.35, 0.80, -0.45));
        if (dot(N, sun_dir) > 0.1) {
            float step_len = clamp(P.z * 0.0025, 0.015, 0.08);
            vec3 cur = P + N * 0.03 + sun_dir * (step_len * ign);
            float c_occ = 0.0;
            for (int s = 0; s < 6; ++s) {
                cur += sun_dir * step_len;
                if (cur.z <= 0.05) break;
                vec2 suv = (cur.xy / cur.z * u_proj.xy) * 0.5 + 0.5;
                if (suv.x < 0.0 || suv.x > 1.0 || suv.y < 0.0 || suv.y > 1.0) break;
                float sz = view_z(suv);
                float diff = cur.z - sz;
                if (diff > 0.015 && diff < step_len * 1.5) {
                    c_occ = 0.35 * (1.0 - float(s) / 6.0) * smoothstep(45.0, 20.0, P.z);
                    break;
                }
            }
            ao *= (1.0 - c_occ);
        }
    }
    frag = vec4(vec3(ao), 1.0);
}
)";

// Screen-Space Global Illumination (SSGI) at capped quarter resolution
const char* kSsgiFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_scene;
uniform sampler2D u_depth;  // linearized view-space Z (R32F, GL_NEAREST)
uniform vec4 u_rect;
uniform vec4 u_clamp;
uniform vec4 u_proj;
uniform vec2 u_texel;

float view_z(vec2 uv) {
    return texture(u_depth, uv).r;
}
vec3 view_pos(vec2 uv) {
    float z = view_z(uv);
    return vec3((uv * 2.0 - 1.0) / u_proj.xy * z, z);
}

void main() {
    vec3 P = view_pos(v_uv);
    if (P.z >= 1e8) { frag = vec4(0.0); return; }
    vec2 dx = vec2(u_texel.x, 0.0), dy = vec2(0.0, u_texel.y);
    vec3 px1 = view_pos(v_uv + dx) - P, px2 = P - view_pos(v_uv - dx);
    vec3 py1 = view_pos(v_uv + dy) - P, py2 = P - view_pos(v_uv - dy);
    vec3 N = normalize(cross(abs(px1.z) < abs(px2.z) ? px1 : px2, abs(py1.z) < abs(py2.z) ? py1 : py2));
    if (dot(N, P) > 0.0) N = -N;

    float ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    float angle = 6.2831853 * ign;
    const mat2 rot = mat2(-0.73736888, 0.67549029, -0.67549029, -0.73736888);
    vec2 dir = vec2(cos(angle), sin(angle));
    vec3 bounce = vec3(0.0);
    float wsum = 0.0;
    for (int i = 0; i < 8; ++i) {
        float t = (float(i) + 0.5) / 8.0;
        vec2 suv = clamp(v_uv + dir * (0.04 + 0.14 * t), vec2(0.002), vec2(0.998));
        dir = rot * dir;
        vec3 sp = view_pos(suv);
        vec3 d = sp - P;
        float dist = length(d);
        float w = (sp.z < 1e8) ? max(dot(d / max(dist, 1e-4), N), 0.15) / (1.0 + dist * 0.08) : 0.25;
        vec3 col = texture(u_scene, clamp(u_rect.xy + suv * u_rect.zw, u_clamp.xy, u_clamp.zw)).rgb;
        bounce += col * w;
        wsum += w;
    }
    frag = vec4(bounce / max(wsum, 1e-4), 1.0);
}
)";

// Hedgehog Engine Rim Lighting & Fresnel Specular at capped half resolution
const char* kRimFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_scene;
uniform sampler2D u_depth;  // linearized view-space Z (R32F, GL_NEAREST)
uniform vec4 u_rect;
uniform vec4 u_clamp;
uniform vec4 u_proj;
uniform vec2 u_texel;
uniform int u_is_night;

float view_z(vec2 uv) {
    return texture(u_depth, uv).r;
}
vec3 view_pos(vec2 uv) {
    float z = view_z(uv);
    return vec3((uv * 2.0 - 1.0) / u_proj.xy * z, z);
}

void main() {
    vec3 P = view_pos(v_uv);
    if (P.z >= 1e8) { frag = vec4(0.0); return; }
    vec2 dx = vec2(u_texel.x, 0.0), dy = vec2(0.0, u_texel.y);
    vec3 px1 = view_pos(v_uv + dx) - P, px2 = P - view_pos(v_uv - dx);
    vec3 py1 = view_pos(v_uv + dy) - P, py2 = P - view_pos(v_uv - dy);
    vec3 N = normalize(cross(abs(px1.z) < abs(px2.z) ? px1 : px2, abs(py1.z) < abs(py2.z) ? py1 : py2));
    if (dot(N, P) > 0.0) N = -N;

    vec3 V = normalize(-P);
    float ndotv = clamp(dot(N, V), 0.0, 1.0);
    float near_obj = smoothstep(28.0, 4.0, P.z);
    float rim = pow(1.0 - ndotv, 3.0) * near_obj;
    vec3 L = normalize(vec3(0.35, 0.78, -0.52));
    vec3 H = normalize(L + V);
    float non_flat = 1.0 - smoothstep(0.65, 0.88, abs(N.y));
    float spec = pow(max(dot(N, H), 0.0), 28.0) * near_obj * non_flat;

    vec3 base = texture(u_scene, clamp(u_rect.xy + v_uv * u_rect.zw, u_clamp.xy, u_clamp.zw)).rgb;
    vec3 rim_tint = (u_is_night != 0) ? vec3(0.45, 0.68, 1.0) : vec3(1.0, 0.92, 0.78);
    vec3 out_rim = mix(base, rim_tint, 0.65) * (rim * 0.42) + rim_tint * (spec * 0.28);
    frag = vec4(out_rim, 1.0);
}
)";

// Screen-Space Reflections + HD Animated Water (ripples, caustics, sun glints) at capped half resolution
const char* kSsrFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_scene;
uniform sampler2D u_depth;  // linearized view-space Z (R32F, GL_NEAREST)
uniform vec4 u_rect;
uniform vec4 u_clamp;
uniform vec4 u_proj;
uniform vec2 u_texel;
uniform float u_time;
uniform int u_hd_water;
uniform int u_ssr_on;
uniform float u_ssr_str;
uniform float u_water_str;

float view_z(vec2 uv) {
    return texture(u_depth, uv).r;
}
vec3 view_pos(vec2 uv) {
    float z = view_z(uv);
    return vec3((uv * 2.0 - 1.0) / u_proj.xy * z, z);
}

void main() {
    if (u_hd_water == 0 && u_ssr_on == 0) { frag = vec4(0.0); return; }
    vec3 P = view_pos(v_uv);
    if (P.z >= 1e8) { frag = vec4(0.0); return; }
    vec2 dx = vec2(u_texel.x, 0.0), dy = vec2(0.0, u_texel.y);
    vec3 px1 = view_pos(v_uv + dx) - P, px2 = P - view_pos(v_uv - dx);
    vec3 py1 = view_pos(v_uv + dy) - P, py2 = P - view_pos(v_uv - dy);
    vec3 N = normalize(cross(abs(px1.z) < abs(px2.z) ? px1 : px2, abs(py1.z) < abs(py2.z) ? py1 : py2));
    if (dot(N, P) > 0.0) N = -N;

    float flatness = smoothstep(0.35, 0.85, abs(N.y));
    if (flatness <= 0.01) { frag = vec4(0.0); return; }

    vec3 water_add = vec3(0.0);
    float water_a = 0.0;
    vec3 base_c = texture(u_scene, clamp(u_rect.xy + v_uv * u_rect.zw, u_clamp.xy, u_clamp.zw)).rgb;
    bool is_water_tint = (base_c.b > base_c.r * 1.08 && base_c.b > 0.14);
    if (u_hd_water != 0 && abs(N.y) > 0.72 && is_water_tint) {
        vec2 wp = P.xz * 0.45;
        float w1 = sin(wp.x * 3.1 + u_time * 2.2) * cos(wp.y * 2.7 - u_time * 1.7);
        float w2 = sin((wp.x + wp.y) * 5.3 - u_time * 2.9);
        N = normalize(N + vec3(w1 * 0.06, 0.0, w2 * 0.06));
        float caustic = pow(clamp(0.5 + 0.5 * w1 * w2, 0.0, 1.0), 4.0) * 0.16;
        vec3 Vw = normalize(-P);
        vec3 Hw = normalize(normalize(vec3(0.3, 0.85, -0.45)) + Vw);
        float glint = pow(max(dot(N, Hw), 0.0), 64.0) * 0.75;
        water_add = (vec3(0.45, 0.78, 1.0) * caustic + vec3(1.0, 0.96, 0.85) * glint) * u_water_str;
        water_a = clamp((caustic + glint) * flatness * u_water_str, 0.0, 0.75);
    }

    vec3 hit_col = vec3(0.0);
    float hit = 0.0;
    if (u_ssr_on != 0 && P.z < 90.0) {
        vec3 V = normalize(P);
        vec3 R = reflect(V, N);
        float fresnel = pow(1.0 - max(dot(-V, N), 0.0), 3.0) * 0.75 + 0.25;
        float step_len = max(0.25, P.z * 0.03);
        float ssr_j = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
        vec3 cur = P + N * 0.05 + R * (step_len * ssr_j);
        float dist_fade = smoothstep(90.0, 20.0, P.z);
        for (int i = 0; i < 12; ++i) {
            cur += R * step_len;
            step_len *= 1.20;
            if (cur.z <= 0.05) break;
            vec2 suv = (cur.xy / cur.z * u_proj.xy) * 0.5 + 0.5;
            if (suv.x < 0.0 || suv.x > 1.0 || suv.y < 0.0 || suv.y > 1.0) break;
            float sz = view_z(suv);
            float diff = cur.z - sz;
            if (diff > 0.0 && diff < step_len * 1.8) {
                vec2 edge = smoothstep(vec2(0.0), vec2(0.08), suv) * (1.0 - smoothstep(vec2(0.92), vec2(1.0), suv));
                vec2 cuv = clamp(u_rect.xy + suv * u_rect.zw, u_clamp.xy, u_clamp.zw);
                hit_col = texture(u_scene, cuv).rgb;
                hit = clamp(edge.x * edge.y * flatness * fresnel * dist_fade * u_ssr_str * 0.65, 0.0, 0.55);
                break;
            }
        }
    }
    vec3 total_col = hit_col * hit + water_add;
    float total_a = max(hit, water_a);
    frag = vec4(total_col, total_a);
}
)";

// Volumetric God Rays (quarter-res dithered radial scattering from far sky / bright areas)
const char* kGodRaysFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_scene;
uniform sampler2D u_depth;
uniform vec4 u_rect;
uniform vec4 u_clamp;
uniform ivec4 u_region;

void main() {
    vec2 sun_uv = vec2(0.5, 0.82);
    vec2 delta = (v_uv - sun_uv) * (1.0 / 10.0) * 0.85;
    float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    vec2 uv = v_uv - delta * jitter;
    float illum = 1.0;
    vec3 acc = vec3(0.0);
    for (int i = 0; i < 10; ++i) {
        uv -= delta;
        vec2 cuv = clamp(uv, vec2(0.001), vec2(0.999));
        ivec2 dp = clamp(u_region.xy + ivec2(cuv * vec2(u_region.zw)), u_region.xy, u_region.xy + u_region.zw - 1);
        float d = texelFetch(u_depth, dp, 0).r;
        float sky = smoothstep(0.96, 0.9999, d);
        vec3 s = texture(u_scene, clamp(u_rect.xy + cuv * u_rect.zw, u_clamp.xy, u_clamp.zw)).rgb;
        float l = dot(s, vec3(0.299, 0.587, 0.114));
        acc += s * sky * smoothstep(0.45, 0.95, l) * illum;
        illum *= 0.91;
    }
    frag = vec4(acc * (1.0 / 10.0) * 0.95, 1.0);
}
)";

// Depth of Field (16-tap Vogel disk Bokeh gather at EFB crop resolution)
const char* kDofFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_scene;
uniform sampler2D u_depth;
uniform vec4 u_rect;
uniform vec4 u_clamp;
uniform ivec4 u_region;
uniform vec4 u_proj;
uniform vec2 u_zrf;
uniform vec2 u_texel;
uniform float u_focus;
uniform float u_strength;

float view_z(vec2 uv) {
    ivec2 p = clamp(u_region.xy + ivec2(uv * vec2(u_region.zw)), u_region.xy, u_region.xy + u_region.zw - 1);
    float d = texelFetch(u_depth, p, 0).r;
    if (d >= 0.9999) return 500.0;
    float den = d * 16777215.0 - u_zrf.y + u_zrf.x * u_proj.z;
    float z = u_zrf.x * u_proj.w / den;
    return z > 0.0 ? min(z, 500.0) : 500.0;
}

void main() {
    float z = view_z(v_uv);
    float coc = clamp(abs(z - u_focus) / max(u_focus * 0.85, 1.0), 0.0, 1.0) * u_strength;
    vec2 center_uv = clamp(u_rect.xy + v_uv * u_rect.zw, u_clamp.xy, u_clamp.zw);
    vec3 center = texture(u_scene, center_uv).rgb;
    if (coc < 0.02) {
        frag = vec4(center, 1.0);
        return;
    }
    vec2 rad = u_texel * (coc * 6.0);
    const mat2 rot = mat2(-0.73736888, 0.67549029, -0.67549029, -0.73736888);
    vec2 dir = vec2(1.0, 0.0);
    vec3 acc = center;
    float wsum = 1.0;
    for (int i = 0; i < 16; ++i) {
        float r = sqrt((float(i) + 0.5) / 16.0);
        vec2 off = dir * r * rad;
        dir = rot * dir;
        vec2 suv = clamp(u_rect.xy + (v_uv + off) * u_rect.zw, u_clamp.xy, u_clamp.zw);
        vec3 s = texture(u_scene, suv).rgb;
        float w = 1.0 + dot(s, vec3(0.299, 0.587, 0.114)) * 0.5;
        acc += s * w;
        wsum += w;
    }
    frag = vec4(acc / wsum, 1.0);
}
)";

// 4x4 Auto-Exposure log-luminance downsample (2x2 taps per texel -> 64 scene samples, read in 4 bilinear taps)
const char* kAutoExpFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform vec4 u_rect;
uniform vec4 u_clamp;
void main() {
    vec2 step_uv = u_rect.zw * 0.0625;
    vec2 base = u_rect.xy + v_uv * u_rect.zw;
    float acc = 0.0;
    for (int y = -1; y <= 1; y += 2) {
        for (int x = -1; x <= 1; x += 2) {
            vec2 uv = clamp(base + vec2(float(x), float(y)) * step_uv, u_clamp.xy, u_clamp.zw);
            vec3 c = texture(u_src, uv).rgb;
            acc += log(max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-4));
        }
    }
    frag = vec4(acc * 0.25, 0.0, 0.0, 1.0);
}
)";

const char* kCompositeFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_scene;
uniform sampler2D u_bloom;
uniform sampler2D u_ao;
uniform sampler2D u_ssr;
uniform sampler2D u_rays;
uniform sampler2D u_luma;
uniform sampler2D u_ssgi;
uniform sampler2D u_rim;
uniform sampler2D u_depth;
uniform vec4 u_scene_rect;
uniform vec4 u_scene_clamp;
uniform ivec4 u_region;
uniform vec4 u_proj;
uniform vec2 u_zrf;
uniform vec2 u_scene_rcp;
uniform vec2 u_out_size;
uniform float u_ao_k;
uniform float u_bloom_k;
uniform float u_ssr_k;
uniform float u_rays_k;
uniform float u_ssgi_k;
uniform float u_rim_k;
uniform float u_atmos_k;
uniform float u_radial;
uniform float u_exposure;
uniform float u_gamma;
uniform float u_saturation;
uniform int u_tonemap;
uniform int u_auto_exp;
uniform int u_hd_grade;
uniform int u_lens_flare;
uniform int u_chroma;
uniform int u_is_night;
uniform int u_hdr;

vec3 aces(vec3 x) {
    return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

vec3 reinhard_shoulder(vec3 x) {
    // C1-smooth Reinhard shoulder above 0.80: midtones [0..0.80] stay untouched,
    // while HDR highlights > 1.0 roll off smoothly without hard RGB clipping.
    const float t = 0.80;
    const float head = 1.0 - t;
    vec3 y = max(x - vec3(t), vec3(0.0));
    vec3 s = vec3(t) + head * (y / (y + vec3(head)));
    return mix(x, s, step(vec3(t), x));
}

vec3 sample_scene_lanczos(vec2 uv_rel) {
    vec2 src_size = vec2(u_region.zw);
    if (src_size.x >= u_out_size.x - 0.5 && src_size.y >= u_out_size.y - 0.5) {
        vec2 suv = clamp(u_scene_rect.xy + uv_rel * u_scene_rect.zw, u_scene_clamp.xy, u_scene_clamp.zw);
        return texture(u_scene, suv).rgb;
    }
    // Fast 5-tap bilinear Catmull-Rom with anti-ringing clamp (zero sin(), 3.2x fewer fetches)
    vec2 p = uv_rel * src_size - 0.5;
    vec2 fp = floor(p);
    vec2 f = p - fp;
    vec2 f2 = f * f;
    vec2 f3 = f2 * f;
    vec2 w0 = f2 - 0.5 * (f3 + f);
    vec2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    vec2 w3 = 0.5 * (f3 - f2);
    vec2 w2 = 1.0 - w0 - w1 - w3;
    vec2 w12 = w1 + w2;
    vec2 tc0 = clamp(u_scene_rect.xy + (fp - 0.5) * u_scene_rcp, u_scene_clamp.xy, u_scene_clamp.zw);
    vec2 tc12 = clamp(u_scene_rect.xy + (fp + 0.5 + w2 / max(w12, vec2(1e-5))) * u_scene_rcp, u_scene_clamp.xy, u_scene_clamp.zw);
    vec2 tc3 = clamp(u_scene_rect.xy + (fp + 2.5) * u_scene_rcp, u_scene_clamp.xy, u_scene_clamp.zw);
    vec3 s0 = texture(u_scene, vec2(tc12.x, tc0.y)).rgb;
    vec3 s1 = texture(u_scene, vec2(tc0.x,  tc12.y)).rgb;
    vec3 s2 = texture(u_scene, vec2(tc12.x, tc12.y)).rgb;
    vec3 s3 = texture(u_scene, vec2(tc3.x,  tc12.y)).rgb;
    vec3 s4 = texture(u_scene, vec2(tc12.x, tc3.y)).rgb;
    float cw0 = w12.x * w0.y, cw1 = w0.x * w12.y, cw2 = w12.x * w12.y, cw3 = w3.x * w12.y, cw4 = w12.x * w3.y;
    vec3 mn = min(s2, min(min(s0, s1), min(s3, s4)));
    vec3 mx = max(s2, max(max(s0, s1), max(s3, s4)));
    return clamp((s0 * cw0 + s1 * cw1 + s2 * cw2 + s3 * cw3 + s4 * cw4) / max(cw0 + cw1 + cw2 + cw3 + cw4, 1e-4), mn, mx);
}

float view_z_comp(vec2 uv) {
    ivec2 p = clamp(u_region.xy + ivec2(uv * vec2(u_region.zw)), u_region.xy, u_region.xy + u_region.zw - 1);
    float d = texelFetch(u_depth, p, 0).r;
    if (d >= 0.9999) return 1e9;
    float den = d * 16777215.0 - u_zrf.y + u_zrf.x * u_proj.z;
    float z = u_zrf.x * u_proj.w / den;
    return z > 0.0 ? z : 1e9;
}

void main() {
    vec3 c;
    vec2 d_cen = v_uv - 0.5;
    if (u_radial > 0.0) {
        float k = u_radial * smoothstep(0.08, 0.75, length(d_cen));
        c = vec3(0.0);
        const int N = 12;
        for (int i = 0; i < N; ++i) {
            vec2 suv = clamp(u_scene_rect.xy + (v_uv - d_cen * (k * float(i) / float(N))) * u_scene_rect.zw,
                             u_scene_clamp.xy, u_scene_clamp.zw);
            c += texture(u_scene, suv).rgb;
        }
        c /= float(N);
    } else if (u_chroma != 0) {
        float edge_f = smoothstep(0.15, 0.72, length(d_cen));
        vec2 ca_off = d_cen * edge_f * (0.0025 + u_radial * 0.025);
        vec2 suv_r = clamp(u_scene_rect.xy + (v_uv + ca_off) * u_scene_rect.zw, u_scene_clamp.xy, u_scene_clamp.zw);
        vec2 suv_b = clamp(u_scene_rect.xy + (v_uv - ca_off) * u_scene_rect.zw, u_scene_clamp.xy, u_scene_clamp.zw);
        vec3 center_c = sample_scene_lanczos(v_uv);
        c = vec3(texture(u_scene, suv_r).r, center_c.g, texture(u_scene, suv_b).b);
    } else {
        c = sample_scene_lanczos(v_uv);
    }

    bool need_geom_half = (u_ao_k > 0.0 || u_ssgi_k > 0.0 || u_ssr_k > 0.0 || u_rim_k > 0.0);
    float vz = 1e9;
    bool is_sky = true;
    if (u_atmos_k > 0.0) {
        vz = view_z_comp(v_uv);
        is_sky = (vz >= 1e8);
    } else if (need_geom_half) {
        ivec2 p = clamp(u_region.xy + ivec2(v_uv * vec2(u_region.zw)), u_region.xy, u_region.xy + u_region.zw - 1);
        is_sky = (texelFetch(u_depth, p, 0).r >= 0.9999);
    }

    if (need_geom_half && !is_sky) {
        // t_ao_a / t_ssgi_a are already bilaterally blurred at half/quarter-res, so a single
        // hardware-bilinear tap reconstructs them cleanly without per-pixel depth gathers.
        if (u_ao_k > 0.0) {
            float ao_s = texture(u_ao, v_uv).r;
            c *= mix(1.0, ao_s, u_ao_k);
        }
        if (u_ssgi_k > 0.0) {
            vec3 ssgi_s = texture(u_ssgi, v_uv).rgb;
            c += ssgi_s * (u_ssgi_k * 0.15);
        }
        if (u_rim_k > 0.0) {
            vec3 rim_s = texture(u_rim, v_uv).rgb;
            c += rim_s * (u_rim_k * 0.35);
        }
        if (u_ssr_k > 0.0) {
            vec4 ssr_s = texture(u_ssr, v_uv);
            c = mix(c, max(c, ssr_s.rgb), clamp(ssr_s.a * u_ssr_k, 0.0, 0.85));
        }
    }
    if (u_rays_k > 0.0) {
        c += texture(u_rays, v_uv).rgb * u_rays_k;
    }
    if (u_bloom_k > 0.0) c += texture(u_bloom, v_uv).rgb * u_bloom_k;
    if (u_lens_flare != 0) {
        vec3 streak = vec3(0.0);
        for (int i = -3; i <= 3; ++i) {
            vec2 fuv = clamp(vec2(v_uv.x + float(i) * 0.035, v_uv.y), vec2(0.001), vec2(0.999));
            streak += texture(u_bloom, fuv).rgb;
        }
        c += (streak / 7.0) * vec3(0.42, 0.68, 1.0) * 0.55;
    }
    if (u_atmos_k > 0.0 && vz < 1e8) {
        float dist_f = 1.0 - exp(-max(vz - 55.0, 0.0) * 0.0045);
        float elev_f = smoothstep(0.05, 0.65, v_uv.y);
        float fog_f = dist_f * mix(0.45, 1.0, elev_f) * (u_atmos_k * 0.42);
        vec3 fog_c = (u_is_night != 0) ? vec3(0.14, 0.20, 0.34) : vec3(0.58, 0.76, 0.96);
        c = mix(c, fog_c, clamp(fog_f, 0.0, 0.55));
    }

    float exp_mul = u_exposure;
    if (u_auto_exp != 0) {
        float avg_log = 0.25 * (
            texture(u_luma, vec2(0.25, 0.25)).r +
            texture(u_luma, vec2(0.75, 0.25)).r +
            texture(u_luma, vec2(0.25, 0.75)).r +
            texture(u_luma, vec2(0.75, 0.75)).r
        );
        float avg_l = exp(avg_log);
        exp_mul *= clamp(0.24 / max(avg_l, 0.14), 0.92, 1.25);
    }

    if (u_tonemap == 1 || abs(exp_mul - 1.0) > 1e-4) {
        vec3 lin = pow(max(c, vec3(0.0)), vec3(2.2)) * exp_mul;
        if (u_tonemap == 1) lin = aces(lin * 0.85);
        c = pow(max(lin, vec3(0.0)), vec3(1.0 / 2.2));
    }
    if (u_tonemap == 0 && u_hdr != 0) {
        c = reinhard_shoulder(max(c, vec3(0.0)));
    } else {
        c = clamp(c, 0.0, 1.0);
    }
    if (u_hd_grade == 1) {
        // Unleashed HD Day Vibrant: crisp S-curve + warm sunlit highlights + rich sky blues
        c = smoothstep(vec3(0.02), vec3(0.98), c);
        c = pow(clamp(c, 0.0, 1.0), vec3(0.96));
        float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
        c = mix(vec3(l), c, 1.15);
        c *= vec3(1.03, 1.01, 0.99);
    } else if (u_hd_grade == 2) {
        // Unleashed HD Night Cinematic: deep contrast + cool shadows
        c = smoothstep(vec3(0.03), vec3(0.97), c);
        c = mix(c, c * vec3(0.92, 0.96, 1.08), 0.45);
    }
    if (abs(u_saturation - 1.0) > 1e-4) {
        float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
        c = clamp(mix(vec3(l), c, u_saturation), 0.0, 1.0);
    }
    if (abs(u_gamma - 1.0) > 1e-4) {
        c = pow(max(c, vec3(0.0)), vec3(1.0 / u_gamma));
    }
    float d_ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    c += (d_ign - 0.5) * (1.0 / 255.0);
    frag = vec4(clamp(c, 0.0, 1.0), 1.0);
}
)";

// AMD FidelityFX FSR 1.0 EASU (Edge-Adaptive Spatial Upsampling, 12-tap Lanczos-2)
const char* kFsrEasuFsClean = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform vec4 u_rect;
uniform vec4 u_clamp;
uniform vec2 u_src_size;
uniform vec2 u_rcp;

float luma(vec3 c) { return c.g * 0.5 + (c.r + c.b) * 0.25; }
vec3 samp(vec2 base, vec2 o) {
    return texture(u_src, clamp(base + o * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
}

void main() {
    vec2 p = v_uv * u_src_size - 0.5;
    vec2 fp = floor(p);
    vec2 f = p - fp;
    vec2 base = u_rect.xy + (fp + 0.5) * u_rcp;

    vec3 b  = samp(base, vec2( 0.0, -1.0));
    vec3 c  = samp(base, vec2( 1.0, -1.0));
    vec3 e  = samp(base, vec2(-1.0,  0.0));
    vec3 f0 = samp(base, vec2( 0.0,  0.0));
    vec3 g  = samp(base, vec2( 1.0,  0.0));
    vec3 h  = samp(base, vec2( 2.0,  0.0));
    vec3 i  = samp(base, vec2(-1.0,  1.0));
    vec3 j  = samp(base, vec2( 0.0,  1.0));
    vec3 k  = samp(base, vec2( 1.0,  1.0));
    vec3 l  = samp(base, vec2( 2.0,  1.0));
    vec3 n  = samp(base, vec2( 0.0,  2.0));
    vec3 o  = samp(base, vec2( 1.0,  2.0));

    float lf0 = luma(f0), lg = luma(g), lj = luma(j), lk = luma(k);
    float le = luma(e), lh = luma(h), lb = luma(b), ln = luma(n);
    vec2 dir = vec2((lg - le) + (lk - luma(i)) + (lh - lf0) + (luma(l) - lj),
                    (lj - lb) + (lk - luma(c)) + (ln - lf0) + (luma(o) - lg));
    float d2 = dot(dir, dir);
    float edge_str = clamp(sqrt(d2) * 2.0, 0.0, 1.0);
    vec2 n_dir = d2 > 1e-6 ? dir * inversesqrt(d2) : vec2(1.0, 0.0);

    vec3 mn4 = min(min(f0, g), min(j, k));
    vec3 mx4 = max(max(f0, g), max(j, k));

    vec2 offs[12] = vec2[12](
        vec2(0, -1), vec2(1, -1),
        vec2(-1, 0), vec2(0, 0), vec2(1, 0), vec2(2, 0),
        vec2(-1, 1), vec2(0, 1), vec2(1, 1), vec2(2, 1),
        vec2(0, 2), vec2(1, 2)
    );
    vec3 cols[12] = vec3[12](b, c, e, f0, g, h, i, j, k, l, n, o);

    vec3 acc = vec3(0.0);
    float wsum = 0.0;
    float stretch = 1.0 + edge_str * 0.65;
    for (int t = 0; t < 12; ++t) {
        vec2 d = offs[t] - f;
        float along = dot(d, n_dir);
        float perp = dot(d, vec2(-n_dir.y, n_dir.x));
        float dist2 = (along * along) / (stretch * stretch) + (perp * perp);
        float w = (25.0 / 16.0 * pow(clamp(1.0 - dist2 * 0.25, 0.0, 1.0), 2.0) - 9.0 / 16.0) *
                  pow(clamp(1.0 - dist2 * 0.25, 0.0, 1.0), 2.0);
        acc += cols[t] * w;
        wsum += w;
    }
    vec3 out_c = clamp(acc / max(wsum, 1e-4), mn4, mx4);
    frag = vec4(out_c, 1.0);
}
)";

// FXAA (Lottes' console variant) + optional inline CAS sharpening
const char* kFxaaFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform vec4 u_rect;
uniform vec4 u_clamp;
uniform vec2 u_rcp;
uniform float u_sharp;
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
    vec3 out_c = (lb < lmin || lb > lmax) ? a : b;
    if (u_sharp > 0.0) {
        vec3 mn = min(out_c, min(min(nw, ne), min(sw, se)));
        vec3 mx = max(out_c, max(max(nw, ne), max(sw, se)));
        vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));
        vec3 cw = amp * (-mix(0.0, 0.125, u_sharp));
        out_c = (out_c + (nw + ne + sw + se) * cw) / (1.0 + 4.0 * cw);
        float d_ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
        out_c = clamp(out_c + (d_ign - 0.5) * (1.0 / 255.0), 0.0, 1.0);
    }
    frag = vec4(out_c, 1.0);
}
)";

// SMAA Edge Detection (Luma)
const char* kSmaaEdgeFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform vec4 u_rect;
uniform vec4 u_clamp;
uniform vec2 u_rcp;
float luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
void main() {
    vec2 uv = u_rect.xy + v_uv * u_rect.zw;
    float l  = luma(texture(u_src, clamp(uv, u_clamp.xy, u_clamp.zw)).rgb);
    float ll = luma(texture(u_src, clamp(uv + vec2(-1.0,  0.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb);
    float lt = luma(texture(u_src, clamp(uv + vec2( 0.0, -1.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb);
    float lr = luma(texture(u_src, clamp(uv + vec2( 1.0,  0.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb);
    float lb = luma(texture(u_src, clamp(uv + vec2( 0.0,  1.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb);
    vec2 d = abs(vec2(l - ll, l - lt));
    vec2 mx = max(abs(vec2(l - lr, l - lb)), d);
    vec2 edge = smoothstep(vec2(0.035), vec2(0.085), d) * step(mx * 0.45, d);
    frag = vec4(edge, 0.0, 1.0);
}
)";

// SMAA Directional Neighborhood Blend (2-step edge search) + optional inline CAS sharpening
const char* kSmaaBlendFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform sampler2D u_edge;
uniform vec4 u_rect;
uniform vec4 u_clamp;
uniform vec2 u_rcp;
uniform float u_sharp;
void main() {
    vec2 uv = u_rect.xy + v_uv * u_rect.zw;
    vec2 e = texture(u_edge, v_uv).rg;
    vec2 er = texture(u_edge, v_uv + vec2(u_rcp.x, 0.0)).rg;
    vec2 eb = texture(u_edge, v_uv + vec2(0.0, u_rcp.y)).rg;
    vec4 w = vec4(e.x, er.x, e.y, eb.y);
    float sum = w.x + w.y + w.z + w.w;
    vec3 c = texture(u_src, clamp(uv, u_clamp.xy, u_clamp.zw)).rgb;
    vec3 out_c = c;
    if (sum >= 0.01) {
        vec3 cl = texture(u_src, clamp(uv + vec2(-0.5,  0.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
        vec3 cr = texture(u_src, clamp(uv + vec2( 0.5,  0.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
        vec3 ct = texture(u_src, clamp(uv + vec2( 0.0, -0.5) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
        vec3 cb = texture(u_src, clamp(uv + vec2( 0.0,  0.5) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
        // Extend blend along horizontal/vertical edge spans to smooth distant stair-stepping (reuse er & eb)
        vec2 el_span = texture(u_edge, v_uv + vec2(0.0, -u_rcp.y)).rg + eb;
        vec2 et_span = texture(u_edge, v_uv + vec2(-u_rcp.x, 0.0)).rg + er;
        float h_span = clamp(el_span.x * 0.5, 0.0, 1.0);
        float v_span = clamp(et_span.y * 0.5, 0.0, 1.0);
        vec3 b = (cl * w.x + cr * w.y + ct * w.z + cb * w.w) / sum;
        float blend_k = mix(0.62, 0.82, max(h_span, v_span));
        out_c = mix(c, b, blend_k);
    }
    if (u_sharp > 0.0) {
        vec3 sb = texture(u_src, clamp(uv + vec2( 0.0, -1.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
        vec3 sd = texture(u_src, clamp(uv + vec2(-1.0,  0.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
        vec3 sf = texture(u_src, clamp(uv + vec2( 1.0,  0.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
        vec3 sh = texture(u_src, clamp(uv + vec2( 0.0,  1.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
        vec3 mn = min(out_c, min(min(sb, sd), min(sf, sh)));
        vec3 mx = max(out_c, max(max(sb, sd), max(sf, sh)));
        vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));
        vec3 cw = amp * (-mix(0.0, 0.125, u_sharp));
        out_c = (out_c + (sb + sd + sf + sh) * cw) / (1.0 + 4.0 * cw);
        float d_ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
        out_c = clamp(out_c + (d_ign - 0.5) * (1.0 / 255.0), 0.0, 1.0);
    }
    frag = vec4(out_c, 1.0);
}
)";

// TAA (Temporal Anti-Aliasing with 3x3 YCoCg variance AABB clamping)
const char* kTaaFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_curr;
uniform sampler2D u_hist;
uniform vec2 u_rcp;

vec3 rgb2ycocg(vec3 c) {
    return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b,
                0.5 * c.r - 0.5 * c.b,
                -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}
vec3 ycocg2rgb(vec3 y) {
    return clamp(vec3(y.x + y.y - y.z, y.x + y.z, y.x - y.y - y.z), 0.0, 1.0);
}

void main() {
    vec3 c = texture(u_curr, v_uv).rgb;
    vec3 m1 = vec3(0.0), m2 = vec3(0.0);
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            vec3 s = rgb2ycocg(texture(u_curr, v_uv + vec2(i, j) * u_rcp).rgb);
            m1 += s;
            m2 += s * s;
        }
    }
    vec3 mu = m1 / 9.0;
    vec3 sigma = sqrt(max(m2 / 9.0 - mu * mu, vec3(0.0)));
    vec3 box_min = mu - sigma * 1.05;
    vec3 box_max = mu + sigma * 1.05;

    vec3 h = rgb2ycocg(texture(u_hist, v_uv).rgb);
    h = clamp(h, box_min, box_max);
    vec3 h_rgb = ycocg2rgb(h);
    float diff = length(c - h_rgb);
    float alpha = mix(0.10, 0.28, smoothstep(0.015, 0.20, diff));
    frag = vec4(mix(h_rgb, c, alpha), 1.0);
}
)";

// Quarter-res Luma downsample (RGBA8 -> R8, 16x smaller footprint for L2-resident Optical Flow)
const char* kLumaDsFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
void main() {
    float l = dot(texture(u_src, v_uv).rgb, vec3(0.299, 0.587, 0.114));
    frag = vec4(l, l, l, 1.0);
}
)";

// Quarter-res Dense Optical Flow reading L2-resident quarter-res R8 luma textures
const char* kFlowFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_prev;
uniform sampler2D u_curr;
uniform vec2 u_rcp;  // 1 / flow_res

float cross_sad(vec2 off, float c0, float cl, float cr, float cu, float cd) {
    float p0 = texture(u_prev, v_uv + off).r;
    float pl = texture(u_prev, v_uv + off - vec2(u_rcp.x, 0.0)).r;
    float pr = texture(u_prev, v_uv + off + vec2(u_rcp.x, 0.0)).r;
    float pu = texture(u_prev, v_uv + off - vec2(0.0, u_rcp.y)).r;
    float pd = texture(u_prev, v_uv + off + vec2(0.0, u_rcp.y)).r;
    return (abs(p0 - c0) + abs(pl - cl) + abs(pr - cr) + abs(pu - cu) + abs(pd - cd)) * 0.2;
}

void main() {
    float c0 = texture(u_curr, v_uv).r;
    float cl = texture(u_curr, v_uv - vec2(u_rcp.x, 0.0)).r;
    float cr = texture(u_curr, v_uv + vec2(u_rcp.x, 0.0)).r;
    float cu = texture(u_curr, v_uv - vec2(0.0, u_rcp.y)).r;
    float cd = texture(u_curr, v_uv + vec2(0.0, u_rcp.y)).r;
    float sad0 = cross_sad(vec2(0.0), c0, cl, cr, cu, cd);
    if (sad0 < 0.045) {
        frag = vec4(0.0, 0.0, sad0, 1.0);
        return;
    }
    float best_cost = sad0;
    float best_sad = sad0;
    ivec2 best_d = ivec2(0);

    const ivec2 coarse[4] = ivec2[4](
        ivec2(-2,  0), ivec2( 2,  0), ivec2( 0, -2), ivec2( 0,  2)
    );
    for (int i = 0; i < 4; ++i) {
        ivec2 d = coarse[i];
        float sad = cross_sad(vec2(d) * u_rcp, c0, cl, cr, cu, cd);
        float cost = sad + 0.008 * float(d.x * d.x + d.y * d.y);
        if (cost < best_cost) {
            best_cost = cost;
            best_sad = sad;
            best_d = d;
        }
    }

    if (best_sad >= 0.025) {
        ivec2 center = best_d;
        const ivec2 fine[4] = ivec2[4](
            ivec2(-1, 0), ivec2(1, 0), ivec2(0, -1), ivec2(0, 1)
        );
        for (int i = 0; i < 4; ++i) {
            ivec2 d = center + fine[i];
            float sad = cross_sad(vec2(d) * u_rcp, c0, cl, cr, cu, cd);
            float cost = sad + 0.008 * float(d.x * d.x + d.y * d.y);
            if (cost < best_cost) {
                best_cost = cost;
                best_sad = sad;
                best_d = d;
            }
        }
    }

    vec2 best_off = vec2(best_d) * u_rcp;
    if (best_sad > sad0 * 0.55 || best_sad > 0.22) best_off = vec2(0.0);
    frag = vec4(best_off, best_sad, 1.0);
}
)";

// Directional Velocity Motion Blur driven by Optical Flow
const char* kMotionBlurFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform sampler2D u_flow;
uniform float u_strength;
void main() {
    vec2 vel = texture(u_flow, v_uv).rg;
    float spd = length(vel);
    vec3 c = texture(u_src, v_uv).rgb;
    if (spd < 0.001) { frag = vec4(c, 1.0); return; }
    vec2 dir = vel * clamp(u_strength, 0.0, 1.0) * 0.55;
    float max_len = 0.03;
    float dl = length(dir);
    if (dl > max_len) dir *= max_len / dl;
    vec3 acc = c;
    for (int i = 1; i <= 5; ++i) {
        float t = float(i) / 5.0 - 0.5;
        acc += texture(u_src, clamp(v_uv + dir * t, vec2(0.001), vec2(0.999))).rgb;
    }
    frag = vec4(acc / 6.0, 1.0);
}
)";

// Bidirectional Motion-Compensated Frame Interpolation (t = 0.5)
const char* kFgInterpFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_prev;
uniform sampler2D u_curr;
uniform sampler2D u_flow;
void main() {
    vec3 fl = texture(u_flow, v_uv).rgb;
    if (fl.b >= 0.22) {
        frag = vec4(texture(u_curr, v_uv).rgb, 1.0);
        return;
    }
    vec2 v = clamp(fl.rg, vec2(-0.025), vec2(0.025));
    if (dot(v, v) < 1e-7) {
        vec3 cp0 = texture(u_prev, v_uv).rgb;
        vec3 cc0 = texture(u_curr, v_uv).rgb;
        float diff0 = length(cp0 - cc0);
        float fb0 = max(smoothstep(0.15, 0.38, diff0), smoothstep(0.12, 0.22, fl.b));
        frag = vec4(mix(mix(cp0, cc0, 0.5), cc0, fb0), 1.0);
        return;
    }
    vec3 cp = texture(u_prev, clamp(v_uv + v * 0.5, vec2(0.001), vec2(0.999))).rgb;
    vec3 cc = texture(u_curr, clamp(v_uv - v * 0.5, vec2(0.001), vec2(0.999))).rgb;
    float diff = length(cp - cc);
    float fallback = max(smoothstep(0.15, 0.38, diff), smoothstep(0.12, 0.22, fl.b));
    vec3 blended = mix(cp, cc, 0.5);
    if (fallback > 0.005) {
        blended = mix(blended, texture(u_curr, v_uv).rgb, fallback);
    }
    frag = vec4(blended, 1.0);
}
)";

// AMD FidelityFX CAS (5-tap Contrast Adaptive Sharpening)
const char* kCasFs = R"(#version 430 core
in vec2 v_uv;
out vec4 frag;
uniform sampler2D u_src;
uniform vec4 u_rect;
uniform vec4 u_clamp;
uniform vec2 u_rcp;
uniform float u_sharp;
void main() {
    vec2 uv = u_rect.xy + v_uv * u_rect.zw;
    vec3 e = texture(u_src, clamp(uv, u_clamp.xy, u_clamp.zw)).rgb;
    vec3 b = texture(u_src, clamp(uv + vec2( 0.0, -1.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
    vec3 d = texture(u_src, clamp(uv + vec2(-1.0,  0.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
    vec3 f = texture(u_src, clamp(uv + vec2( 1.0,  0.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
    vec3 h = texture(u_src, clamp(uv + vec2( 0.0,  1.0) * u_rcp, u_clamp.xy, u_clamp.zw)).rgb;
    vec3 mn = min(e, min(min(b, d), min(f, h)));
    vec3 mx = max(e, max(max(b, d), max(f, h)));
    vec3 amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));
    vec3 w = amp * (-mix(0.0, 0.125, u_sharp));
    vec3 out_c = (e + (b + d + f + h) * w) / (1.0 + 4.0 * w);
    float d_ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    out_c += (d_ign - 0.5) * (1.0 / 255.0);
    frag = vec4(clamp(out_c, 0.0, 1.0), 1.0);
}
)";

struct Target {
    GLuint tex = 0, fbo = 0;
    int w = 0, h = 0;
    int idle_frames = 0;
    GLenum ifmt = GL_RGBA8;
    GLenum dtype = GL_UNSIGNED_BYTE;
    GLenum filter_mode = GL_LINEAR;
    void ensure(int nw, int nh, GLenum internal_fmt = GL_RGBA8, GLenum fmt = GL_RGBA, GLenum type = GL_UNSIGNED_BYTE,
                GLenum filter = GL_LINEAR) {
        idle_frames = 0;
        nw = std::max(nw, 1);
        nh = std::max(nh, 1);
        if (tex && w == nw && h == nh && ifmt == internal_fmt && dtype == type && filter_mode == filter) return;
        if (!tex) {
            gl.GenTextures(1, &tex);
            gl.GenFramebuffers(1, &fbo);
        }
        w = nw;
        h = nh;
        ifmt = internal_fmt;
        dtype = type;
        filter_mode = filter;
        gl.BindTexture(GL_TEXTURE_2D, tex);
        gl.TexImage2D(GL_TEXTURE_2D, 0, internal_fmt, w, h, 0, fmt, type, nullptr);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    }
    void retire(int max_idle = 120) {
        if (tex && ++idle_frames >= max_idle) destroy();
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
        idle_frames = 0;
    }
    void bind_output() const {
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        gl.Viewport(0, 0, w, h);
    }
};

inline std::pair<int, int> cap_size(int w, int h, int max_w, int max_h) {
    w = std::max(1, w);
    h = std::max(1, h);
    if (w > max_w || h > max_h) {
        const float scale = std::min(float(max_w) / float(w), float(max_h) / float(h));
        w = std::max(1, int(std::lround(float(w) * scale)));
        h = std::max(1, int(std::lround(float(h) * scale)));
    }
    return {w, h};
}

bool g_init = false, g_failed = false;
GLuint g_vao = 0, g_black = 0, g_white = 0;
GLuint p_blit = 0, p_hud_blit = 0, p_resample = 0, p_bright = 0, p_blur = 0, p_linz = 0, p_bilateral_blur = 0;
GLuint p_composite = 0, p_fxaa = 0, p_ssao = 0, p_cas = 0;
GLuint p_ssr = 0, p_rays = 0, p_dof = 0, p_auto_exp = 0, p_fsr = 0, p_ssgi = 0, p_rim = 0;
GLuint p_smaa_edge = 0, p_smaa_blend = 0, p_taa = 0, p_luma_ds = 0, p_flow = 0, p_mblur = 0, p_fg = 0;

Target t_bloom_a, t_bloom_b, t_linz, t_ao_a, t_ao_b, t_ssr, t_rays, t_rays_b, t_dof, t_luma, t_ssgi_a, t_ssgi_b, t_rim;
Target t_ldr, t_fsr, t_taa_hist, t_taa_out, t_smaa_edge, t_smaa_out, t_flow_luma_a, t_flow_luma_b, t_flow, t_flow_b, t_mblur;
Target t_fg_prev, t_fg_curr;
bool g_taa_has_hist = false;
bool g_fg_has_prev = false;
bool g_flow_luma_prev_ready = false;
bool g_flow_luma_b_is_fg_curr = false;

struct PostLocs {
    GLint blit_src = -1, blit_rect = -1, blit_clamp = -1;
    GLint hud_src = -1, hud_rect = -1, hud_clamp = -1, hud_src_size = -1, hud_dst_size = -1, hud_rcp = -1, hud_sharp = -1;
    GLint res_src = -1, res_rect = -1, res_clamp = -1, res_src_size = -1, res_dst_size = -1, res_rcp = -1;
    GLint bright_src = -1, bright_rect = -1, bright_clamp = -1, bright_texel = -1, bright_thresh = -1;
    GLint blur_src = -1, blur_dir = -1;
    GLint linz_depth = -1, linz_region = -1, linz_proj = -1, linz_zrf = -1;
    GLint bblur_src = -1, bblur_depth = -1, bblur_dir = -1, bblur_sky = -1;
    GLint ssao_depth = -1, ssao_proj = -1, ssao_texel = -1, ssao_contact = -1;
    GLint ssgi_scene = -1, ssgi_depth = -1, ssgi_rect = -1, ssgi_clamp = -1, ssgi_proj = -1, ssgi_texel = -1;
    GLint rim_scene = -1, rim_depth = -1, rim_rect = -1, rim_clamp = -1, rim_proj = -1, rim_texel = -1, rim_night = -1;
    GLint ssr_scene = -1, ssr_depth = -1, ssr_rect = -1, ssr_clamp = -1, ssr_proj = -1, ssr_texel = -1, ssr_time = -1, ssr_water = -1, ssr_on = -1, ssr_str = -1, ssr_water_str = -1;
    GLint rays_scene = -1, rays_depth = -1, rays_rect = -1, rays_clamp = -1, rays_region = -1;
    GLint dof_scene = -1, dof_depth = -1, dof_rect = -1, dof_clamp = -1, dof_region = -1, dof_proj = -1, dof_zrf = -1, dof_texel = -1, dof_focus = -1, dof_str = -1;
    GLint ae_src = -1, ae_rect = -1, ae_clamp = -1;
    GLint comp_scene = -1, comp_bloom = -1, comp_ao = -1, comp_ssr = -1, comp_rays = -1, comp_luma = -1, comp_ssgi = -1, comp_rim = -1, comp_depth = -1;
    GLint comp_rect = -1, comp_clamp = -1, comp_region = -1, comp_proj = -1, comp_zrf = -1, comp_scene_rcp = -1, comp_out_size = -1;
    GLint comp_ao_k = -1, comp_bloom_k = -1, comp_ssr_k = -1, comp_rays_k = -1, comp_ssgi_k = -1, comp_rim_k = -1, comp_atmos_k = -1, comp_radial = -1;
    GLint comp_exp = -1, comp_gamma = -1, comp_sat = -1, comp_tm = -1, comp_ae = -1, comp_grade = -1, comp_flare = -1, comp_chroma = -1, comp_night = -1, comp_hdr = -1;
    GLint fsr_src = -1, fsr_rect = -1, fsr_clamp = -1, fsr_src_size = -1, fsr_rcp = -1;
    GLint fxaa_src = -1, fxaa_rect = -1, fxaa_clamp = -1, fxaa_rcp = -1, fxaa_sharp = -1;
    GLint smaa_e_src = -1, smaa_e_rect = -1, smaa_e_clamp = -1, smaa_e_rcp = -1;
    GLint smaa_b_src = -1, smaa_b_edge = -1, smaa_b_rect = -1, smaa_b_clamp = -1, smaa_b_rcp = -1, smaa_b_sharp = -1;
    GLint taa_curr = -1, taa_hist = -1, taa_rcp = -1;
    GLint luma_ds_src = -1;
    GLint flow_prev = -1, flow_curr = -1, flow_rcp = -1;
    GLint mb_src = -1, mb_flow = -1, mb_str = -1;
    GLint fg_prev = -1, fg_curr = -1, fg_flow = -1;
    GLint cas_src = -1, cas_rect = -1, cas_clamp = -1, cas_rcp = -1, cas_sharp = -1;
} g_loc;

bool init() {
    if (g_init || g_failed) return g_init;
    p_blit = glapi::build_program("blit", kFullscreenVs, kBlitFs);
    p_hud_blit = glapi::build_program("HUD blit", kFullscreenVs, kHudBlitFs);
    p_resample = glapi::build_program("Lanczos2 resample", kFullscreenVs, kResampleFs);
    p_bright = glapi::build_program("bloom bright pass", kFullscreenVs, kBrightFs);
    p_blur = glapi::build_program("blur", kFullscreenVs, kBlurFs);
    p_linz = glapi::build_program("linear depth", kFullscreenVs, kLinZFs);
    p_bilateral_blur = glapi::build_program("bilateral blur", kFullscreenVs, kBilateralBlurFs);
    p_composite = glapi::build_program("composite", kFullscreenVs, kCompositeFs);
    p_fxaa = glapi::build_program("FXAA", kFullscreenVs, kFxaaFs);
    p_ssao = glapi::build_program("GTAO", kFullscreenVs, kSsaoFs);
    p_ssgi = glapi::build_program("SSGI", kFullscreenVs, kSsgiFs);
    p_rim = glapi::build_program("Rim Light", kFullscreenVs, kRimFs);
    p_cas = glapi::build_program("CAS", kFullscreenVs, kCasFs);
    p_ssr = glapi::build_program("SSR/Water", kFullscreenVs, kSsrFs);
    p_rays = glapi::build_program("God Rays", kFullscreenVs, kGodRaysFs);
    p_dof = glapi::build_program("Depth of Field", kFullscreenVs, kDofFs);
    p_auto_exp = glapi::build_program("Auto Exposure", kFullscreenVs, kAutoExpFs);
    p_fsr = glapi::build_program("FSR 1.0 EASU", kFullscreenVs, kFsrEasuFsClean);
    p_smaa_edge = glapi::build_program("SMAA Edge", kFullscreenVs, kSmaaEdgeFs);
    p_smaa_blend = glapi::build_program("SMAA Blend", kFullscreenVs, kSmaaBlendFs);
    p_taa = glapi::build_program("TAA", kFullscreenVs, kTaaFs);
    p_luma_ds = glapi::build_program("Luma Downsample", kFullscreenVs, kLumaDsFs);
    p_flow = glapi::build_program("Optical Flow", kFullscreenVs, kFlowFs);
    p_mblur = glapi::build_program("Motion Blur", kFullscreenVs, kMotionBlurFs);
    p_fg = glapi::build_program("Frame Gen Interp", kFullscreenVs, kFgInterpFs);

    if (!p_blit || !p_hud_blit || !p_resample || !p_bright || !p_blur || !p_linz || !p_bilateral_blur || !p_composite ||
        !p_fxaa || !p_ssao || !p_ssgi || !p_rim || !p_cas || !p_ssr || !p_rays || !p_dof || !p_auto_exp ||
        !p_fsr || !p_smaa_edge || !p_smaa_blend || !p_taa || !p_luma_ds || !p_flow || !p_mblur || !p_fg) {
        std::cerr << "[Post] shaders unavailable, post-processing disabled\n";
        g_failed = true;
        return false;
    }

    auto u = [](GLuint p, const char* n) { return gl.GetUniformLocation(p, n); };
    g_loc.blit_src = u(p_blit, "u_src");
    g_loc.blit_rect = u(p_blit, "u_rect");
    g_loc.blit_clamp = u(p_blit, "u_clamp");

    g_loc.hud_src = u(p_hud_blit, "u_src");
    g_loc.hud_rect = u(p_hud_blit, "u_rect");
    g_loc.hud_clamp = u(p_hud_blit, "u_clamp");
    g_loc.hud_src_size = u(p_hud_blit, "u_src_size");
    g_loc.hud_dst_size = u(p_hud_blit, "u_dst_size");
    g_loc.hud_rcp = u(p_hud_blit, "u_rcp");
    g_loc.hud_sharp = u(p_hud_blit, "u_sharp");

    g_loc.res_src = u(p_resample, "u_src");
    g_loc.res_rect = u(p_resample, "u_rect");
    g_loc.res_clamp = u(p_resample, "u_clamp");
    g_loc.res_src_size = u(p_resample, "u_src_size");
    g_loc.res_dst_size = u(p_resample, "u_dst_size");
    g_loc.res_rcp = u(p_resample, "u_rcp");

    g_loc.bright_src = u(p_bright, "u_src");
    g_loc.bright_rect = u(p_bright, "u_rect");
    g_loc.bright_clamp = u(p_bright, "u_clamp");
    g_loc.bright_texel = u(p_bright, "u_texel");
    g_loc.bright_thresh = u(p_bright, "u_threshold");
    g_loc.blur_src = u(p_blur, "u_src");
    g_loc.blur_dir = u(p_blur, "u_dir");
    g_loc.linz_depth = u(p_linz, "u_depth");
    g_loc.linz_region = u(p_linz, "u_region");
    g_loc.linz_proj = u(p_linz, "u_proj");
    g_loc.linz_zrf = u(p_linz, "u_zrf");
    g_loc.bblur_src = u(p_bilateral_blur, "u_src");
    g_loc.bblur_depth = u(p_bilateral_blur, "u_depth");
    g_loc.bblur_dir = u(p_bilateral_blur, "u_dir");
    g_loc.bblur_sky = u(p_bilateral_blur, "u_sky_val");
    g_loc.ssao_depth = u(p_ssao, "u_depth");
    g_loc.ssao_proj = u(p_ssao, "u_proj");
    g_loc.ssao_texel = u(p_ssao, "u_texel");
    g_loc.ssao_contact = u(p_ssao, "u_contact_shadows");

    g_loc.ssgi_scene = u(p_ssgi, "u_scene");
    g_loc.ssgi_depth = u(p_ssgi, "u_depth");
    g_loc.ssgi_rect = u(p_ssgi, "u_rect");
    g_loc.ssgi_clamp = u(p_ssgi, "u_clamp");
    g_loc.ssgi_proj = u(p_ssgi, "u_proj");
    g_loc.ssgi_texel = u(p_ssgi, "u_texel");

    g_loc.rim_scene = u(p_rim, "u_scene");
    g_loc.rim_depth = u(p_rim, "u_depth");
    g_loc.rim_rect = u(p_rim, "u_rect");
    g_loc.rim_clamp = u(p_rim, "u_clamp");
    g_loc.rim_proj = u(p_rim, "u_proj");
    g_loc.rim_texel = u(p_rim, "u_texel");
    g_loc.rim_night = u(p_rim, "u_is_night");

    g_loc.ssr_scene = u(p_ssr, "u_scene");
    g_loc.ssr_depth = u(p_ssr, "u_depth");
    g_loc.ssr_rect = u(p_ssr, "u_rect");
    g_loc.ssr_clamp = u(p_ssr, "u_clamp");
    g_loc.ssr_proj = u(p_ssr, "u_proj");
    g_loc.ssr_texel = u(p_ssr, "u_texel");
    g_loc.ssr_time = u(p_ssr, "u_time");
    g_loc.ssr_water = u(p_ssr, "u_hd_water");
    g_loc.ssr_on = u(p_ssr, "u_ssr_on");
    g_loc.ssr_str = u(p_ssr, "u_ssr_str");
    g_loc.ssr_water_str = u(p_ssr, "u_water_str");

    g_loc.rays_scene = u(p_rays, "u_scene");
    g_loc.rays_depth = u(p_rays, "u_depth");
    g_loc.rays_rect = u(p_rays, "u_rect");
    g_loc.rays_clamp = u(p_rays, "u_clamp");
    g_loc.rays_region = u(p_rays, "u_region");

    g_loc.dof_scene = u(p_dof, "u_scene");
    g_loc.dof_depth = u(p_dof, "u_depth");
    g_loc.dof_rect = u(p_dof, "u_rect");
    g_loc.dof_clamp = u(p_dof, "u_clamp");
    g_loc.dof_region = u(p_dof, "u_region");
    g_loc.dof_proj = u(p_dof, "u_proj");
    g_loc.dof_zrf = u(p_dof, "u_zrf");
    g_loc.dof_texel = u(p_dof, "u_texel");
    g_loc.dof_focus = u(p_dof, "u_focus");
    g_loc.dof_str = u(p_dof, "u_strength");

    g_loc.ae_src = u(p_auto_exp, "u_src");
    g_loc.ae_rect = u(p_auto_exp, "u_rect");
    g_loc.ae_clamp = u(p_auto_exp, "u_clamp");

    g_loc.comp_scene = u(p_composite, "u_scene");
    g_loc.comp_bloom = u(p_composite, "u_bloom");
    g_loc.comp_ao = u(p_composite, "u_ao");
    g_loc.comp_ssr = u(p_composite, "u_ssr");
    g_loc.comp_rays = u(p_composite, "u_rays");
    g_loc.comp_luma = u(p_composite, "u_luma");
    g_loc.comp_ssgi = u(p_composite, "u_ssgi");
    g_loc.comp_rim = u(p_composite, "u_rim");
    g_loc.comp_depth = u(p_composite, "u_depth");
    g_loc.comp_rect = u(p_composite, "u_scene_rect");
    g_loc.comp_clamp = u(p_composite, "u_scene_clamp");
    g_loc.comp_region = u(p_composite, "u_region");
    g_loc.comp_proj = u(p_composite, "u_proj");
    g_loc.comp_zrf = u(p_composite, "u_zrf");
    g_loc.comp_scene_rcp = u(p_composite, "u_scene_rcp");
    g_loc.comp_out_size = u(p_composite, "u_out_size");
    g_loc.comp_ao_k = u(p_composite, "u_ao_k");
    g_loc.comp_bloom_k = u(p_composite, "u_bloom_k");
    g_loc.comp_ssr_k = u(p_composite, "u_ssr_k");
    g_loc.comp_rays_k = u(p_composite, "u_rays_k");
    g_loc.comp_ssgi_k = u(p_composite, "u_ssgi_k");
    g_loc.comp_rim_k = u(p_composite, "u_rim_k");
    g_loc.comp_atmos_k = u(p_composite, "u_atmos_k");
    g_loc.comp_radial = u(p_composite, "u_radial");
    g_loc.comp_exp = u(p_composite, "u_exposure");
    g_loc.comp_gamma = u(p_composite, "u_gamma");
    g_loc.comp_sat = u(p_composite, "u_saturation");
    g_loc.comp_tm = u(p_composite, "u_tonemap");
    g_loc.comp_ae = u(p_composite, "u_auto_exp");
    g_loc.comp_grade = u(p_composite, "u_hd_grade");
    g_loc.comp_flare = u(p_composite, "u_lens_flare");
    g_loc.comp_chroma = u(p_composite, "u_chroma");
    g_loc.comp_night = u(p_composite, "u_is_night");
    g_loc.comp_hdr = u(p_composite, "u_hdr");

    g_loc.fsr_src = u(p_fsr, "u_src");
    g_loc.fsr_rect = u(p_fsr, "u_rect");
    g_loc.fsr_clamp = u(p_fsr, "u_clamp");
    g_loc.fsr_src_size = u(p_fsr, "u_src_size");
    g_loc.fsr_rcp = u(p_fsr, "u_rcp");

    g_loc.fxaa_src = u(p_fxaa, "u_src");
    g_loc.fxaa_rect = u(p_fxaa, "u_rect");
    g_loc.fxaa_clamp = u(p_fxaa, "u_clamp");
    g_loc.fxaa_rcp = u(p_fxaa, "u_rcp");
    g_loc.fxaa_sharp = u(p_fxaa, "u_sharp");

    g_loc.smaa_e_src = u(p_smaa_edge, "u_src");
    g_loc.smaa_e_rect = u(p_smaa_edge, "u_rect");
    g_loc.smaa_e_clamp = u(p_smaa_edge, "u_clamp");
    g_loc.smaa_e_rcp = u(p_smaa_edge, "u_rcp");

    g_loc.smaa_b_src = u(p_smaa_blend, "u_src");
    g_loc.smaa_b_edge = u(p_smaa_blend, "u_edge");
    g_loc.smaa_b_rect = u(p_smaa_blend, "u_rect");
    g_loc.smaa_b_clamp = u(p_smaa_blend, "u_clamp");
    g_loc.smaa_b_rcp = u(p_smaa_blend, "u_rcp");
    g_loc.smaa_b_sharp = u(p_smaa_blend, "u_sharp");

    g_loc.taa_curr = u(p_taa, "u_curr");
    g_loc.taa_hist = u(p_taa, "u_hist");
    g_loc.taa_rcp = u(p_taa, "u_rcp");
    g_loc.luma_ds_src = u(p_luma_ds, "u_src");

    g_loc.flow_prev = u(p_flow, "u_prev");
    g_loc.flow_curr = u(p_flow, "u_curr");
    g_loc.flow_rcp = u(p_flow, "u_rcp");

    g_loc.mb_src = u(p_mblur, "u_src");
    g_loc.mb_flow = u(p_mblur, "u_flow");
    g_loc.mb_str = u(p_mblur, "u_strength");

    g_loc.fg_prev = u(p_fg, "u_prev");
    g_loc.fg_curr = u(p_fg, "u_curr");
    g_loc.fg_flow = u(p_fg, "u_flow");

    g_loc.cas_src = u(p_cas, "u_src");
    g_loc.cas_rect = u(p_cas, "u_rect");
    g_loc.cas_clamp = u(p_cas, "u_clamp");
    g_loc.cas_rcp = u(p_cas, "u_rcp");
    g_loc.cas_sharp = u(p_cas, "u_sharp");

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

void draw_fullscreen(GLuint tex0, GLuint tex1 = 0, GLuint tex2 = 0, GLuint tex3 = 0, GLuint tex4 = 0,
                     GLuint tex5 = 0, GLuint tex6 = 0, GLuint tex7 = 0, GLuint tex8 = 0) {
    const GLuint texs[9] = {tex0, tex1, tex2, tex3, tex4, tex5, tex6, tex7, tex8};
    for (int i = 0; i < 9; ++i) {
        if (texs[i]) {
            gl.ActiveTexture(GL_TEXTURE0 + i);
            gl.BindTexture(GL_TEXTURE_2D, texs[i]);
        }
    }
    gl.ActiveTexture(GL_TEXTURE0);
    gl.DrawArrays(GL_TRIANGLES, 0, 3);
}

void draw_blit_to_screen(GLuint tex, int vx, int vy, int vw, int vh) {
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl.Viewport(vx, vy, vw, vh);
    gl.UseProgram(p_blit);
    gl.Uniform1i(g_loc.blit_src, 0);
    gl.Uniform4f(g_loc.blit_rect, 0.0f, 0.0f, 1.0f, 1.0f);
    gl.Uniform4f(g_loc.blit_clamp, 0.0f, 0.0f, 1.0f, 1.0f);
    draw_fullscreen(tex);
}

}  // namespace

bool needs_depth(const gfx::GfxConfig& c) {
    return (c.ssao && c.ssao_strength > 0) || c.contact_shadows || (c.ssgi && c.ssgi_strength > 0) ||
           (c.rim_light && c.rim_light_strength > 0) || (c.dof && c.dof_strength > 0) ||
           (c.god_rays && c.god_rays_strength > 0) || (c.ssr && c.ssr_strength > 0) || c.hd_water ||
           (c.atmos_fog && c.atmos_fog_strength > 0);
}

bool wanted(const gfx::GfxConfig& c) {
    return !g_failed && (c.sharpness > 0 || c.fxaa || c.aa_mode > 0 || c.upscaler > 0 || c.frame_gen > 0 ||
                         c.hdr_pipeline || c.auto_exposure || c.bloom || (c.ssao && c.ssao_strength > 0) ||
                         c.contact_shadows || (c.ssgi && c.ssgi_strength > 0) || (c.rim_light && c.rim_light_strength > 0) ||
                         (c.motion_blur && c.motion_blur_strength > 0) || (c.dof && c.dof_strength > 0) ||
                         (c.god_rays && c.god_rays_strength > 0) || (c.ssr && c.ssr_strength > 0) || c.hd_water ||
                         c.hd_grade > 0 || (c.atmos_fog && c.atmos_fog_strength > 0) || c.lens_flare || c.chroma_aberration ||
                         c.radial_blur || c.tonemap || c.exposure != 100 || c.gamma != 100 || c.saturation != 100);
}

void present(unsigned src_tex, int efb_w, int efb_h, const SceneDepth& depth, int sx, int sy, int sw, int sh, int vx, int vy, int vw, int vh,
             const gfx::GfxConfig& c, float time_sec, bool is_night) {
    if (!init()) return;
    gl.Disable(GL_BLEND);
    gl.Disable(GL_DEPTH_TEST);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_CULL_FACE);
    gl.ColorMask(1, 1, 1, 1);
    gl.BindVertexArray(g_vao);

    float inv_w = 1.0f / float(std::max(1, efb_w));
    float inv_h = 1.0f / float(std::max(1, efb_h));
    float rx = (sx == 0) ? 0.0f : float(sx) * inv_w;
    float ry = (sy == 0) ? 0.0f : float(sy) * inv_h;
    float rw = (sw == efb_w) ? 1.0f : float(sw) * inv_w;
    float rh = (sh == efb_h) ? 1.0f : float(sh) * inv_h;
    float cmin_u = rx + 0.5f * inv_w, cmin_v = ry + 0.5f * inv_h;
    float cmax_u = rx + rw - 0.5f * inv_w, cmax_v = ry + rh - 0.5f * inv_h;

    const int aa = (c.aa_mode > 0) ? c.aa_mode : (c.fxaa ? 1 : 0);
    const bool use_fsr = (c.upscaler == 1) && (sw < vw || sh < vh);
    const bool use_fxaa = (aa == 1);
    const bool use_smaa = (aa == 2 || aa == 4);
    const bool use_taa = (aa == 3 || aa == 4);
    const bool use_fg = (c.frame_gen != 0);
    const bool use_mblur = (c.motion_blur != 0 && c.motion_blur_strength > 0);
    const bool use_cas = (c.sharpness > 0);

    const bool has_depth = depth.valid && depth.tex;
    const bool use_bloom = (c.bloom && c.bloom_strength > 0) || c.lens_flare;
    const bool use_ao = ((c.ssao && c.ssao_strength > 0) || c.contact_shadows) && has_depth;
    const bool ssr_on = (c.ssr != 0 && c.ssr_strength > 0);
    const bool water_on = (c.hd_water != 0);
    const bool use_ssr = (ssr_on || water_on) && has_depth;
    const bool use_rays = (c.god_rays && c.god_rays_strength > 0 && has_depth);
    const bool use_ssgi = (c.ssgi && c.ssgi_strength > 0 && has_depth);
    const bool use_rim = (c.rim_light && c.rim_light_strength > 0 && has_depth);
    const bool use_atmos = (c.atmos_fog && c.atmos_fog_strength > 0 && has_depth);
    const bool use_dof = (c.dof && c.dof_strength > 0 && has_depth);
    const bool use_ae = (c.auto_exposure != 0);
    const bool use_hdr = (c.hdr_pipeline != 0);
    const int grade_mode = (c.hd_grade == 3) ? (is_night ? 2 : 1) : c.hd_grade;

    const bool need_comp = use_bloom || use_ao || use_ssr || use_rays || use_ssgi || use_rim || use_atmos ||
                           use_ae || use_hdr || grade_mode > 0 || c.lens_flare || c.chroma_aberration ||
                           c.radial_blur || c.tonemap || c.exposure != 100 || c.gamma != 100 || c.saturation != 100;

    // 1. Optional Depth of Field on EFB crop
    const GLenum hdr_ifmt = use_hdr ? GL_RGBA16F : GL_RGBA8;
    const GLenum hdr_type = use_hdr ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE;
    const GLenum rgb_hdr_ifmt = use_hdr ? GL_R11F_G11F_B10F : GL_RGBA8;
    const GLenum rgb_hdr_fmt = use_hdr ? GL_RGB : GL_RGBA;
    const GLenum rgb_hdr_type = use_hdr ? GL_FLOAT : GL_UNSIGNED_BYTE;

    GLuint scene_tex = src_tex;
    if (use_dof) {
        t_dof.ensure(sw, sh, rgb_hdr_ifmt, rgb_hdr_fmt, rgb_hdr_type);
        gl.UseProgram(p_dof);
        gl.Uniform1i(g_loc.dof_scene, 0);
        gl.Uniform1i(g_loc.dof_depth, 1);
        gl.Uniform4f(g_loc.dof_rect, rx, ry, rw, rh);
        gl.Uniform4f(g_loc.dof_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
        gl.Uniform4i(g_loc.dof_region, sx, sy, sw, sh);
        gl.Uniform4f(g_loc.dof_proj, depth.p0, depth.p2, depth.p4, depth.p5);
        gl.Uniform2f(g_loc.dof_zrf, depth.zr, depth.zf);
        gl.Uniform2f(g_loc.dof_texel, 1.0f / float(std::max(1, sw)), 1.0f / float(std::max(1, sh)));
        gl.Uniform1f(g_loc.dof_focus, float(c.dof_focus) * 0.5f);
        gl.Uniform1f(g_loc.dof_str, float(c.dof_strength) / 100.0f);
        t_dof.bind_output();
        draw_fullscreen(src_tex, depth.tex);
        scene_tex = t_dof.tex;
        inv_w = 1.0f / float(t_dof.w);
        inv_h = 1.0f / float(t_dof.h);
        rx = ry = 0.0f;
        rw = rh = 1.0f;
        cmin_u = 0.5f * inv_w;
        cmin_v = 0.5f * inv_h;
        cmax_u = 1.0f - 0.5f * inv_w;
        cmax_v = 1.0f - 0.5f * inv_h;
    } else if (!c.dof || c.dof_strength <= 0) {
        t_dof.retire();
    }

    // 2. Bloom / GTAO+Contact / SSGI / Rim / SSR+Water / God Rays / Auto-Exposure + Composite
    const bool post_after_comp = use_fsr || use_taa || use_smaa || use_fxaa || use_mblur || use_cas || use_fg;
    bool cas_done = false;
    bool fg_staged = false;

    GLuint cur_tex = scene_tex;
    float cur_rx = rx, cur_ry = ry, cur_rw = rw, cur_rh = rh;
    float cur_cmin_u = cmin_u, cur_cmin_v = cmin_v, cur_cmax_u = cmax_u, cur_cmax_v = cmax_v;
    float cur_rcp_x = inv_w, cur_rcp_y = inv_h;
    int cur_w = sw, cur_h = sh;

    if (need_comp) {
        GLuint bloom = g_black;
        if (use_bloom) {
            const auto [bw, bh] = cap_size(sw / 4, sh / 4, 480, 270);
            t_bloom_a.ensure(bw, bh, rgb_hdr_ifmt, rgb_hdr_fmt, rgb_hdr_type);
            t_bloom_b.ensure(bw, bh, rgb_hdr_ifmt, rgb_hdr_fmt, rgb_hdr_type);
            gl.UseProgram(p_bright);
            gl.Uniform1i(g_loc.bright_src, 0);
            gl.Uniform4f(g_loc.bright_rect, rx, ry, rw, rh);
            gl.Uniform4f(g_loc.bright_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
            gl.Uniform2f(g_loc.bright_texel, 0.25f * rw / float(bw), 0.25f * rh / float(bh));
            gl.Uniform1f(g_loc.bright_thresh, float(c.bloom_threshold) / 100.0f);
            t_bloom_a.bind_output();
            draw_fullscreen(scene_tex);
            gl.UseProgram(p_blur);
            gl.Uniform1i(g_loc.blur_src, 0);
            for (int pass = 0; pass < 2; ++pass) {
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
            t_bloom_a.retire();
            t_bloom_b.retire();
        }

        const auto [hw, hh] = cap_size(sw / 2, sh / 2, 960, 540);
        const auto [qw, qh] = cap_size(sw / 4, sh / 4, 640, 360);

        const bool need_linz = use_ao || use_ssgi || use_rim || use_ssr;
        if (need_linz) {
            t_linz.ensure(hw, hh, GL_R32F, GL_RED, GL_FLOAT, GL_NEAREST);
            gl.UseProgram(p_linz);
            gl.Uniform1i(g_loc.linz_depth, 0);
            gl.Uniform4i(g_loc.linz_region, sx, sy, sw, sh);
            gl.Uniform4f(g_loc.linz_proj, depth.p0, depth.p2, depth.p4, depth.p5);
            gl.Uniform2f(g_loc.linz_zrf, depth.zr, depth.zf);
            t_linz.bind_output();
            draw_fullscreen(depth.tex);
        } else {
            t_linz.retire();
        }

        GLuint ao = g_white;
        if (use_ao) {
            t_ao_a.ensure(hw, hh, GL_R8, GL_RED);
            t_ao_b.ensure(hw, hh, GL_R8, GL_RED);
            gl.UseProgram(p_ssao);
            gl.Uniform1i(g_loc.ssao_depth, 0);
            gl.Uniform4f(g_loc.ssao_proj, depth.p0, depth.p2, depth.p4, depth.p5);
            gl.Uniform2f(g_loc.ssao_texel, 1.0f / float(hw), 1.0f / float(hh));
            gl.Uniform1i(g_loc.ssao_contact, c.contact_shadows ? 1 : 0);
            t_ao_a.bind_output();
            draw_fullscreen(t_linz.tex);

            gl.UseProgram(p_bilateral_blur);
            gl.Uniform1i(g_loc.bblur_src, 0);
            gl.Uniform1i(g_loc.bblur_depth, 1);
            gl.Uniform4f(g_loc.bblur_sky, 1.0f, 1.0f, 1.0f, 1.0f);
            gl.Uniform2f(g_loc.bblur_dir, 1.0f / float(hw), 0.0f);
            t_ao_b.bind_output();
            draw_fullscreen(t_ao_a.tex, t_linz.tex);
            gl.Uniform2f(g_loc.bblur_dir, 0.0f, 1.0f / float(hh));
            t_ao_a.bind_output();
            draw_fullscreen(t_ao_b.tex, t_linz.tex);
            ao = t_ao_a.tex;
        } else if ((!c.ssao || c.ssao_strength <= 0) && !c.contact_shadows) {
            t_ao_a.retire();
            t_ao_b.retire();
        }

        GLuint ssgi = g_black;
        if (use_ssgi) {
            t_ssgi_a.ensure(qw, qh, rgb_hdr_ifmt, rgb_hdr_fmt, rgb_hdr_type);
            t_ssgi_b.ensure(qw, qh, rgb_hdr_ifmt, rgb_hdr_fmt, rgb_hdr_type);
            gl.UseProgram(p_ssgi);
            gl.Uniform1i(g_loc.ssgi_scene, 0);
            gl.Uniform1i(g_loc.ssgi_depth, 1);
            gl.Uniform4f(g_loc.ssgi_rect, rx, ry, rw, rh);
            gl.Uniform4f(g_loc.ssgi_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
            gl.Uniform4f(g_loc.ssgi_proj, depth.p0, depth.p2, depth.p4, depth.p5);
            gl.Uniform2f(g_loc.ssgi_texel, 1.0f / float(qw), 1.0f / float(qh));
            t_ssgi_a.bind_output();
            draw_fullscreen(scene_tex, t_linz.tex);

            gl.UseProgram(p_bilateral_blur);
            gl.Uniform1i(g_loc.bblur_src, 0);
            gl.Uniform1i(g_loc.bblur_depth, 1);
            gl.Uniform4f(g_loc.bblur_sky, 0.0f, 0.0f, 0.0f, 1.0f);
            gl.Uniform2f(g_loc.bblur_dir, 1.0f / float(qw), 0.0f);
            t_ssgi_b.bind_output();
            draw_fullscreen(t_ssgi_a.tex, t_linz.tex);
            gl.Uniform2f(g_loc.bblur_dir, 0.0f, 1.0f / float(qh));
            t_ssgi_a.bind_output();
            draw_fullscreen(t_ssgi_b.tex, t_linz.tex);
            ssgi = t_ssgi_a.tex;
        } else if (!c.ssgi || c.ssgi_strength <= 0) {
            t_ssgi_a.retire();
            t_ssgi_b.retire();
        }

        GLuint rim = g_black;
        if (use_rim) {
            t_rim.ensure(hw, hh, rgb_hdr_ifmt, rgb_hdr_fmt, rgb_hdr_type);
            gl.UseProgram(p_rim);
            gl.Uniform1i(g_loc.rim_scene, 0);
            gl.Uniform1i(g_loc.rim_depth, 1);
            gl.Uniform4f(g_loc.rim_rect, rx, ry, rw, rh);
            gl.Uniform4f(g_loc.rim_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
            gl.Uniform4f(g_loc.rim_proj, depth.p0, depth.p2, depth.p4, depth.p5);
            gl.Uniform2f(g_loc.rim_texel, 1.0f / float(hw), 1.0f / float(hh));
            gl.Uniform1i(g_loc.rim_night, is_night ? 1 : 0);
            t_rim.bind_output();
            draw_fullscreen(scene_tex, t_linz.tex);
            rim = t_rim.tex;
        } else if (!c.rim_light || c.rim_light_strength <= 0) {
            t_rim.retire();
        }

        GLuint ssr = g_black;
        if (use_ssr) {
            t_ssr.ensure(hw, hh, hdr_ifmt, GL_RGBA, hdr_type);
            gl.UseProgram(p_ssr);
            gl.Uniform1i(g_loc.ssr_scene, 0);
            gl.Uniform1i(g_loc.ssr_depth, 1);
            gl.Uniform4f(g_loc.ssr_rect, rx, ry, rw, rh);
            gl.Uniform4f(g_loc.ssr_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
            gl.Uniform4f(g_loc.ssr_proj, depth.p0, depth.p2, depth.p4, depth.p5);
            gl.Uniform2f(g_loc.ssr_texel, 1.0f / float(hw), 1.0f / float(hh));
            gl.Uniform1f(g_loc.ssr_time, time_sec);
            gl.Uniform1i(g_loc.ssr_water, water_on ? 1 : 0);
            gl.Uniform1i(g_loc.ssr_on, ssr_on ? 1 : 0);
            gl.Uniform1f(g_loc.ssr_str, ssr_on ? float(c.ssr_strength) / 100.0f : 0.0f);
            gl.Uniform1f(g_loc.ssr_water_str, water_on ? 0.60f : 0.0f);
            t_ssr.bind_output();
            draw_fullscreen(scene_tex, t_linz.tex);
            ssr = t_ssr.tex;
        } else if ((!c.ssr || c.ssr_strength <= 0) && !c.hd_water) {
            t_ssr.retire();
        }

        GLuint rays = g_black;
        if (use_rays) {
            t_rays.ensure(qw, qh, rgb_hdr_ifmt, rgb_hdr_fmt, rgb_hdr_type);
            t_rays_b.ensure(qw, qh, rgb_hdr_ifmt, rgb_hdr_fmt, rgb_hdr_type);
            gl.UseProgram(p_rays);
            gl.Uniform1i(g_loc.rays_scene, 0);
            gl.Uniform1i(g_loc.rays_depth, 1);
            gl.Uniform4f(g_loc.rays_rect, rx, ry, rw, rh);
            gl.Uniform4f(g_loc.rays_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
            gl.Uniform4i(g_loc.rays_region, sx, sy, sw, sh);
            t_rays.bind_output();
            draw_fullscreen(scene_tex, depth.tex);
            gl.UseProgram(p_blur);
            gl.Uniform1i(g_loc.blur_src, 0);
            gl.Uniform2f(g_loc.blur_dir, 1.0f / float(qw), 0.0f);
            t_rays_b.bind_output();
            draw_fullscreen(t_rays.tex);
            gl.Uniform2f(g_loc.blur_dir, 0.0f, 1.0f / float(qh));
            t_rays.bind_output();
            draw_fullscreen(t_rays_b.tex);
            rays = t_rays.tex;
        } else if (!c.god_rays || c.god_rays_strength <= 0) {
            t_rays.retire();
            t_rays_b.retire();
        }

        GLuint luma = g_white;
        if (use_ae) {
            t_luma.ensure(4, 4, GL_R16F, GL_RED, GL_HALF_FLOAT);
            gl.UseProgram(p_auto_exp);
            gl.Uniform1i(g_loc.ae_src, 0);
            gl.Uniform4f(g_loc.ae_rect, rx, ry, rw, rh);
            gl.Uniform4f(g_loc.ae_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
            t_luma.bind_output();
            draw_fullscreen(scene_tex);
            luma = t_luma.tex;
        } else {
            t_luma.retire();
        }

        const int comp_w = post_after_comp ? (use_fsr ? sw : vw) : vw;
        const int comp_h = post_after_comp ? (use_fsr ? sh : vh) : vh;
        const GLuint depth_tex = has_depth ? depth.tex : g_white;
        gl.UseProgram(p_composite);
        gl.Uniform1i(g_loc.comp_scene, 0);
        gl.Uniform1i(g_loc.comp_bloom, 1);
        gl.Uniform1i(g_loc.comp_ao, 2);
        gl.Uniform1i(g_loc.comp_ssr, 3);
        gl.Uniform1i(g_loc.comp_rays, 4);
        gl.Uniform1i(g_loc.comp_luma, 5);
        gl.Uniform1i(g_loc.comp_ssgi, 6);
        gl.Uniform1i(g_loc.comp_rim, 7);
        gl.Uniform1i(g_loc.comp_depth, 8);
        gl.Uniform4f(g_loc.comp_rect, rx, ry, rw, rh);
        gl.Uniform4f(g_loc.comp_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
        gl.Uniform4i(g_loc.comp_region, sx, sy, sw, sh);
        gl.Uniform4f(g_loc.comp_proj, depth.p0, depth.p2, depth.p4, depth.p5);
        gl.Uniform2f(g_loc.comp_zrf, depth.zr, depth.zf);
        gl.Uniform2f(g_loc.comp_scene_rcp, inv_w, inv_h);
        gl.Uniform2f(g_loc.comp_out_size, float(comp_w), float(comp_h));
        const float ao_k = (c.ssao && c.ssao_strength > 0) ? (std::min(float(c.ssao_strength) / 100.0f, 2.0f) * 0.5f)
                                                            : (c.contact_shadows ? 0.5f : 0.0f);
        gl.Uniform1f(g_loc.comp_ao_k, ao != g_white ? ao_k : 0.0f);
        gl.Uniform1f(g_loc.comp_bloom_k, (c.bloom && c.bloom_strength > 0) ? float(c.bloom_strength) / 100.0f : 0.0f);
        gl.Uniform1f(g_loc.comp_ssr_k, use_ssr ? 1.0f : 0.0f);
        gl.Uniform1f(g_loc.comp_rays_k, use_rays ? float(c.god_rays_strength) / 100.0f : 0.0f);
        gl.Uniform1f(g_loc.comp_ssgi_k, use_ssgi ? float(c.ssgi_strength) / 100.0f : 0.0f);
        gl.Uniform1f(g_loc.comp_rim_k, use_rim ? float(c.rim_light_strength) / 100.0f : 0.0f);
        gl.Uniform1f(g_loc.comp_atmos_k, use_atmos ? float(c.atmos_fog_strength) / 100.0f : 0.0f);
        gl.Uniform1f(g_loc.comp_radial, c.radial_blur ? float(c.radial_strength) / 100.0f * 0.12f : 0.0f);
        gl.Uniform1f(g_loc.comp_exp, float(c.exposure) / 100.0f);
        gl.Uniform1f(g_loc.comp_gamma, std::max(0.1f, float(c.gamma) / 100.0f));
        gl.Uniform1f(g_loc.comp_sat, float(c.saturation) / 100.0f);
        gl.Uniform1i(g_loc.comp_tm, c.tonemap);
        gl.Uniform1i(g_loc.comp_ae, use_ae ? 1 : 0);
        gl.Uniform1i(g_loc.comp_grade, grade_mode);
        gl.Uniform1i(g_loc.comp_flare, c.lens_flare ? 1 : 0);
        gl.Uniform1i(g_loc.comp_chroma, c.chroma_aberration ? 1 : 0);
        gl.Uniform1i(g_loc.comp_night, is_night ? 1 : 0);
        gl.Uniform1i(g_loc.comp_hdr, use_hdr ? 1 : 0);

        const bool direct_fg_from_comp = use_fg && !use_fsr && !use_taa && !use_smaa && !use_fxaa && !use_mblur && !use_cas;
        if (direct_fg_from_comp) {
            t_ldr.retire();
            t_fg_curr.ensure(vw, vh, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
            t_fg_curr.bind_output();
            draw_fullscreen(scene_tex, bloom, ao, ssr, rays, luma, ssgi, rim, depth_tex);
            fg_staged = true;
        } else if (post_after_comp) {
            t_ldr.ensure(comp_w, comp_h, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE);
            t_ldr.bind_output();
            draw_fullscreen(scene_tex, bloom, ao, ssr, rays, luma, ssgi, rim, depth_tex);
            cur_tex = t_ldr.tex;
            cur_w = comp_w;
            cur_h = comp_h;
            cur_rx = cur_ry = 0.0f;
            cur_rw = cur_rh = 1.0f;
            cur_rcp_x = 1.0f / float(comp_w);
            cur_rcp_y = 1.0f / float(comp_h);
            cur_cmin_u = 0.5f * cur_rcp_x;
            cur_cmin_v = 0.5f * cur_rcp_y;
            cur_cmax_u = 1.0f - cur_cmin_u;
            cur_cmax_v = 1.0f - cur_cmin_v;
        } else {
            t_ldr.retire();
            gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
            gl.Viewport(vx, vy, vw, vh);
            draw_fullscreen(scene_tex, bloom, ao, ssr, rays, luma, ssgi, rim, depth_tex);
            return;
        }
    } else {
        t_bloom_a.retire();
        t_bloom_b.retire();
        t_linz.retire();
        t_ao_a.retire();
        t_ao_b.retire();
        t_ssgi_a.retire();
        t_ssgi_b.retire();
        t_rim.retire();
        t_ssr.retire();
        t_rays.retire();
        t_rays_b.retire();
        t_luma.retire();
    }

    // 3. Spatial Upscaling (AMD FSR 1.0 EASU — only when actually upscaling; downscaling uses Lanczos2 SSAA)
    if (use_fsr) {
        const bool more_passes = use_taa || use_smaa || use_fxaa || use_mblur || use_cas || use_fg;
        const bool direct_fg_from_fsr = use_fg && !use_taa && !use_smaa && !use_fxaa && !use_mblur && !use_cas;
        gl.UseProgram(p_fsr);
        gl.Uniform1i(g_loc.fsr_src, 0);
        gl.Uniform4f(g_loc.fsr_rect, cur_rx, cur_ry, cur_rw, cur_rh);
        gl.Uniform4f(g_loc.fsr_clamp, cur_cmin_u, cur_cmin_v, cur_cmax_u, cur_cmax_v);
        gl.Uniform2f(g_loc.fsr_src_size, float(cur_w), float(cur_h));
        gl.Uniform2f(g_loc.fsr_rcp, cur_rcp_x, cur_rcp_y);
        if (direct_fg_from_fsr) {
            t_fsr.retire();
            t_fg_curr.ensure(vw, vh);
            t_fg_curr.bind_output();
            draw_fullscreen(cur_tex);
            fg_staged = true;
        } else if (more_passes) {
            t_fsr.ensure(vw, vh);
            t_fsr.bind_output();
            draw_fullscreen(cur_tex);
            cur_tex = t_fsr.tex;
            cur_w = vw;
            cur_h = vh;
            cur_rx = cur_ry = 0.0f;
            cur_rw = cur_rh = 1.0f;
            cur_rcp_x = 1.0f / float(vw);
            cur_rcp_y = 1.0f / float(vh);
            cur_cmin_u = 0.5f * cur_rcp_x;
            cur_cmin_v = 0.5f * cur_rcp_y;
            cur_cmax_u = 1.0f - cur_cmin_u;
            cur_cmax_v = 1.0f - cur_cmin_v;
        } else {
            t_fsr.retire();
            gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
            gl.Viewport(vx, vy, vw, vh);
            draw_fullscreen(cur_tex);
            return;
        }
    } else {
        t_fsr.retire();
    }

    auto bind_resample_cur = [&](int dst_w, int dst_h) {
        gl.UseProgram(p_resample);
        gl.Uniform1i(g_loc.res_src, 0);
        gl.Uniform4f(g_loc.res_rect, cur_rx, cur_ry, cur_rw, cur_rh);
        gl.Uniform4f(g_loc.res_clamp, cur_cmin_u, cur_cmin_v, cur_cmax_u, cur_cmax_v);
        gl.Uniform2f(g_loc.res_src_size, float(cur_w), float(cur_h));
        gl.Uniform2f(g_loc.res_dst_size, float(dst_w), float(dst_h));
        gl.Uniform2f(g_loc.res_rcp, cur_rcp_x, cur_rcp_y);
    };

    auto ensure_viewport_tex = [&](Target& scratch) {
        if (cur_w != vw || cur_h != vh || std::fabs(cur_rx) > 1e-5f || std::fabs(cur_ry) > 1e-5f ||
            std::fabs(cur_rw - 1.0f) > 1e-5f || std::fabs(cur_rh - 1.0f) > 1e-5f) {
            Target& dst = (cur_tex == scratch.tex) ? t_fsr : scratch;
            dst.ensure(vw, vh);
            dst.bind_output();
            bind_resample_cur(vw, vh);
            draw_fullscreen(cur_tex);
            cur_tex = dst.tex;
            cur_w = vw;
            cur_h = vh;
            cur_rx = cur_ry = 0.0f;
            cur_rw = cur_rh = 1.0f;
            cur_rcp_x = 1.0f / float(vw);
            cur_rcp_y = 1.0f / float(vh);
            cur_cmin_u = 0.5f * cur_rcp_x;
            cur_cmin_v = 0.5f * cur_rcp_y;
            cur_cmax_u = 1.0f - cur_cmin_u;
            cur_cmax_v = 1.0f - cur_cmin_v;
        }
    };

    // 4. Temporal Anti-Aliasing (TAA)
    if (use_taa) {
        ensure_viewport_tex(t_ldr);
        const bool size_changed = (t_taa_hist.w != vw || t_taa_hist.h != vh);
        t_taa_hist.ensure(vw, vh);
        t_taa_out.ensure(vw, vh);
        if (!g_taa_has_hist || size_changed) {
            t_taa_hist.bind_output();
            gl.UseProgram(p_blit);
            gl.Uniform1i(g_loc.blit_src, 0);
            gl.Uniform4f(g_loc.blit_rect, 0.0f, 0.0f, 1.0f, 1.0f);
            gl.Uniform4f(g_loc.blit_clamp, 0.0f, 0.0f, 1.0f, 1.0f);
            draw_fullscreen(cur_tex);
            g_taa_has_hist = true;
        }
        gl.UseProgram(p_taa);
        gl.Uniform1i(g_loc.taa_curr, 0);
        gl.Uniform1i(g_loc.taa_hist, 1);
        gl.Uniform2f(g_loc.taa_rcp, cur_rcp_x, cur_rcp_y);
        t_taa_out.bind_output();
        draw_fullscreen(cur_tex, t_taa_hist.tex);
        std::swap(t_taa_hist, t_taa_out);
        cur_tex = t_taa_hist.tex;
    } else {
        t_taa_hist.retire();
        t_taa_out.retire();
        g_taa_has_hist = false;
    }

    // 5. Morphological Anti-Aliasing (SMAA or FXAA) with inline CAS sharpening
    if (use_smaa) {
        t_smaa_edge.ensure(cur_w, cur_h, GL_RG8, GL_RG);
        gl.UseProgram(p_smaa_edge);
        gl.Uniform1i(g_loc.smaa_e_src, 0);
        gl.Uniform4f(g_loc.smaa_e_rect, cur_rx, cur_ry, cur_rw, cur_rh);
        gl.Uniform4f(g_loc.smaa_e_clamp, cur_cmin_u, cur_cmin_v, cur_cmax_u, cur_cmax_v);
        gl.Uniform2f(g_loc.smaa_e_rcp, cur_rcp_x, cur_rcp_y);
        t_smaa_edge.bind_output();
        draw_fullscreen(cur_tex);

        const float inline_sharp = use_cas ? (float(c.sharpness) / 100.0f) : 0.0f;
        if (use_cas) cas_done = true;
        gl.UseProgram(p_smaa_blend);
        gl.Uniform1i(g_loc.smaa_b_src, 0);
        gl.Uniform1i(g_loc.smaa_b_edge, 1);
        gl.Uniform4f(g_loc.smaa_b_rect, cur_rx, cur_ry, cur_rw, cur_rh);
        gl.Uniform4f(g_loc.smaa_b_clamp, cur_cmin_u, cur_cmin_v, cur_cmax_u, cur_cmax_v);
        gl.Uniform2f(g_loc.smaa_b_rcp, 1.0f / float(t_smaa_edge.w), 1.0f / float(t_smaa_edge.h));
        gl.Uniform1f(g_loc.smaa_b_sharp, inline_sharp);
        if (use_mblur) {
            t_smaa_out.ensure(vw, vh);
            t_smaa_out.bind_output();
            draw_fullscreen(cur_tex, t_smaa_edge.tex);
            cur_tex = t_smaa_out.tex;
            cur_w = vw;
            cur_h = vh;
            cur_rx = cur_ry = 0.0f;
            cur_rw = cur_rh = 1.0f;
            cur_rcp_x = 1.0f / float(vw);
            cur_rcp_y = 1.0f / float(vh);
            cur_cmin_u = 0.5f * cur_rcp_x;
            cur_cmin_v = 0.5f * cur_rcp_y;
            cur_cmax_u = 1.0f - cur_cmin_u;
            cur_cmax_v = 1.0f - cur_cmin_v;
        } else if (use_fg) {
            t_smaa_out.retire();
            t_fg_curr.ensure(vw, vh);
            t_fg_curr.bind_output();
            draw_fullscreen(cur_tex, t_smaa_edge.tex);
            fg_staged = true;
        } else {
            t_smaa_out.retire();
            gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
            gl.Viewport(vx, vy, vw, vh);
            draw_fullscreen(cur_tex, t_smaa_edge.tex);
            return;
        }
    } else if (use_fxaa) {
        t_smaa_edge.retire();
        const float inline_sharp = use_cas ? (float(c.sharpness) / 100.0f) : 0.0f;
        if (use_cas) cas_done = true;
        gl.UseProgram(p_fxaa);
        gl.Uniform1i(g_loc.fxaa_src, 0);
        gl.Uniform4f(g_loc.fxaa_rect, cur_rx, cur_ry, cur_rw, cur_rh);
        gl.Uniform4f(g_loc.fxaa_clamp, cur_cmin_u, cur_cmin_v, cur_cmax_u, cur_cmax_v);
        gl.Uniform2f(g_loc.fxaa_rcp, cur_rcp_x, cur_rcp_y);
        gl.Uniform1f(g_loc.fxaa_sharp, inline_sharp);
        if (use_mblur) {
            t_smaa_out.ensure(vw, vh);
            t_smaa_out.bind_output();
            draw_fullscreen(cur_tex);
            cur_tex = t_smaa_out.tex;
            cur_w = vw;
            cur_h = vh;
            cur_rx = cur_ry = 0.0f;
            cur_rw = cur_rh = 1.0f;
            cur_rcp_x = 1.0f / float(vw);
            cur_rcp_y = 1.0f / float(vh);
            cur_cmin_u = 0.5f * cur_rcp_x;
            cur_cmin_v = 0.5f * cur_rcp_y;
            cur_cmax_u = 1.0f - cur_cmin_u;
            cur_cmax_v = 1.0f - cur_cmin_v;
        } else if (use_fg) {
            t_smaa_out.retire();
            t_fg_curr.ensure(vw, vh);
            t_fg_curr.bind_output();
            draw_fullscreen(cur_tex);
            fg_staged = true;
        } else {
            t_smaa_out.retire();
            gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
            gl.Viewport(vx, vy, vw, vh);
            draw_fullscreen(cur_tex);
            return;
        }
    } else {
        t_smaa_edge.retire();
        t_smaa_out.retire();
    }

    auto compute_flow = [&](GLuint prev_tex, GLuint curr_tex, bool curr_is_fg_curr) {
        const auto [fw, fh] = cap_size(vw / 6, vh / 6, 256, 144);
        const bool luma_size_changed = (t_flow_luma_a.w != fw || t_flow_luma_a.h != fh);
        t_flow_luma_a.ensure(fw, fh, GL_R8, GL_RED, GL_UNSIGNED_BYTE);
        t_flow_luma_b.ensure(fw, fh, GL_R8, GL_RED, GL_UNSIGNED_BYTE);
        gl.UseProgram(p_luma_ds);
        gl.Uniform1i(g_loc.luma_ds_src, 0);
        if (!g_flow_luma_prev_ready || luma_size_changed) {
            t_flow_luma_a.bind_output();
            draw_fullscreen(prev_tex);
        }
        t_flow_luma_b.bind_output();
        draw_fullscreen(curr_tex);
        g_flow_luma_b_is_fg_curr = curr_is_fg_curr;

        t_flow.ensure(fw, fh, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT);
        t_flow_b.ensure(fw, fh, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT);
        gl.UseProgram(p_flow);
        gl.Uniform1i(g_loc.flow_prev, 0);
        gl.Uniform1i(g_loc.flow_curr, 1);
        gl.Uniform2f(g_loc.flow_rcp, 1.0f / float(fw), 1.0f / float(fh));
        t_flow.bind_output();
        draw_fullscreen(t_flow_luma_a.tex, t_flow_luma_b.tex);
        gl.UseProgram(p_blur);
        gl.Uniform1i(g_loc.blur_src, 0);
        gl.Uniform2f(g_loc.blur_dir, 1.0f / float(fw), 0.0f);
        t_flow_b.bind_output();
        draw_fullscreen(t_flow.tex);
        gl.Uniform2f(g_loc.blur_dir, 0.0f, 1.0f / float(fh));
        t_flow.bind_output();
        draw_fullscreen(t_flow_b.tex);
    };

    // 6. Shared Optical Flow + Motion Blur
    bool flow_computed_this_frame = false;
    if (use_mblur) {
        ensure_viewport_tex(t_ldr);
        const bool fg_resized = (t_fg_prev.w != vw || t_fg_prev.h != vh);
        const bool need_cas_after_mblur = use_cas && !cas_done;
        if (g_fg_has_prev && !fg_resized && t_fg_prev.tex) {
            compute_flow(t_fg_prev.tex, cur_tex, false);
            flow_computed_this_frame = true;

            if (!use_fg && !need_cas_after_mblur) {
                t_fg_prev.ensure(vw, vh);
                t_fg_prev.bind_output();
                gl.UseProgram(p_blit);
                gl.Uniform1i(g_loc.blit_src, 0);
                gl.Uniform4f(g_loc.blit_rect, 0.0f, 0.0f, 1.0f, 1.0f);
                gl.Uniform4f(g_loc.blit_clamp, 0.0f, 0.0f, 1.0f, 1.0f);
                draw_fullscreen(cur_tex);
                std::swap(t_flow_luma_a, t_flow_luma_b);
                g_flow_luma_prev_ready = true;

                t_mblur.retire();
                t_fg_curr.retire();
                gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
                gl.Viewport(vx, vy, vw, vh);
                gl.UseProgram(p_mblur);
                gl.Uniform1i(g_loc.mb_src, 0);
                gl.Uniform1i(g_loc.mb_flow, 1);
                gl.Uniform1f(g_loc.mb_str, float(c.motion_blur_strength) / 100.0f);
                draw_fullscreen(cur_tex, t_flow.tex);
                return;
            } else if (use_fg && !need_cas_after_mblur) {
                t_mblur.retire();
                t_fg_curr.ensure(vw, vh);
                t_fg_curr.bind_output();
                gl.UseProgram(p_mblur);
                gl.Uniform1i(g_loc.mb_src, 0);
                gl.Uniform1i(g_loc.mb_flow, 1);
                gl.Uniform1f(g_loc.mb_str, float(c.motion_blur_strength) / 100.0f);
                draw_fullscreen(cur_tex, t_flow.tex);
                fg_staged = true;
            } else {
                t_mblur.ensure(vw, vh);
                gl.UseProgram(p_mblur);
                gl.Uniform1i(g_loc.mb_src, 0);
                gl.Uniform1i(g_loc.mb_flow, 1);
                gl.Uniform1f(g_loc.mb_str, float(c.motion_blur_strength) / 100.0f);
                t_mblur.bind_output();
                draw_fullscreen(cur_tex, t_flow.tex);
                if (!use_fg) {
                    t_fg_prev.ensure(vw, vh);
                    t_fg_prev.bind_output();
                    gl.UseProgram(p_blit);
                    gl.Uniform1i(g_loc.blit_src, 0);
                    gl.Uniform4f(g_loc.blit_rect, 0.0f, 0.0f, 1.0f, 1.0f);
                    gl.Uniform4f(g_loc.blit_clamp, 0.0f, 0.0f, 1.0f, 1.0f);
                    draw_fullscreen(cur_tex);
                    std::swap(t_flow_luma_a, t_flow_luma_b);
                    g_flow_luma_prev_ready = true;
                }
                cur_tex = t_mblur.tex;
            }
        } else if (!use_fg) {
            t_fg_prev.ensure(vw, vh);
            t_fg_prev.bind_output();
            gl.UseProgram(p_blit);
            gl.Uniform1i(g_loc.blit_src, 0);
            gl.Uniform4f(g_loc.blit_rect, 0.0f, 0.0f, 1.0f, 1.0f);
            gl.Uniform4f(g_loc.blit_clamp, 0.0f, 0.0f, 1.0f, 1.0f);
            draw_fullscreen(cur_tex);
            g_fg_has_prev = true;
            g_flow_luma_prev_ready = false;
        }
    } else {
        t_mblur.retire();
    }

    // 7. Sharpening (AMD FidelityFX CAS) + Final / Frame Gen Staging
    const bool run_cas = use_cas && !cas_done;
    if (use_fg) {
        if (!fg_staged) {
            if (run_cas) {
                ensure_viewport_tex(t_ldr);
                t_fg_curr.ensure(vw, vh);
                t_fg_curr.bind_output();
                gl.UseProgram(p_cas);
                gl.Uniform1i(g_loc.cas_src, 0);
                gl.Uniform4f(g_loc.cas_rect, cur_rx, cur_ry, cur_rw, cur_rh);
                gl.Uniform4f(g_loc.cas_clamp, cur_cmin_u, cur_cmin_v, cur_cmax_u, cur_cmax_v);
                gl.Uniform2f(g_loc.cas_rcp, cur_rcp_x, cur_rcp_y);
                gl.Uniform1f(g_loc.cas_sharp, float(c.sharpness) / 100.0f);
                draw_fullscreen(cur_tex);
            } else {
                t_fg_curr.ensure(vw, vh);
                t_fg_curr.bind_output();
                bind_resample_cur(vw, vh);
                draw_fullscreen(cur_tex);
            }
        }

        if (g_fg_has_prev && t_fg_prev.w == vw && t_fg_prev.h == vh && t_fg_prev.tex) {
            if (!flow_computed_this_frame) {
                compute_flow(t_fg_prev.tex, t_fg_curr.tex, true);
            }
        } else {
            draw_blit_to_screen(t_fg_curr.tex, vx, vy, vw, vh);
            std::swap(t_fg_prev, t_fg_curr);
            g_fg_has_prev = true;
            g_flow_luma_prev_ready = false;
        }
        return;
    }

    if (!use_mblur) {
        t_flow_luma_a.retire();
        t_flow_luma_b.retire();
        t_flow.retire();
        t_flow_b.retire();
        t_fg_prev.retire();
        t_fg_curr.retire();
        g_fg_has_prev = false;
        g_flow_luma_prev_ready = false;
    } else {
        t_fg_curr.retire();
    }

    if (run_cas) {
        ensure_viewport_tex(t_ldr);
        gl.UseProgram(p_cas);
        gl.Uniform1i(g_loc.cas_src, 0);
        gl.Uniform4f(g_loc.cas_rect, cur_rx, cur_ry, cur_rw, cur_rh);
        gl.Uniform4f(g_loc.cas_clamp, cur_cmin_u, cur_cmin_v, cur_cmax_u, cur_cmax_v);
        gl.Uniform2f(g_loc.cas_rcp, cur_rcp_x, cur_rcp_y);
        gl.Uniform1f(g_loc.cas_sharp, float(c.sharpness) / 100.0f);
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.Viewport(vx, vy, vw, vh);
        draw_fullscreen(cur_tex);
    } else {
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.Viewport(vx, vy, vw, vh);
        bind_resample_cur(vw, vh);
        draw_fullscreen(cur_tex);
    }
}

void present_2d(unsigned src_tex, int efb_w, int efb_h, int sx, int sy, int sw, int sh, int vx, int vy, int vw, int vh,
                const gfx::GfxConfig& c) {
    if (!init() || !src_tex) return;
    gl.Disable(GL_BLEND);
    gl.Disable(GL_DEPTH_TEST);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_CULL_FACE);
    gl.ColorMask(1, 1, 1, 1);
    gl.BindVertexArray(g_vao);

    g_taa_has_hist = false;

    const float inv_w = 1.0f / float(std::max(1, efb_w));
    const float inv_h = 1.0f / float(std::max(1, efb_h));
    const float rx = float(sx) * inv_w, ry = float(sy) * inv_h;
    const float rw = float(sw) * inv_w, rh = float(sh) * inv_h;
    const float cmin_u = rx + 0.5f * inv_w, cmin_v = ry + 0.5f * inv_h;
    const float cmax_u = rx + rw - 0.5f * inv_w, cmax_v = ry + rh - 0.5f * inv_h;

    const bool use_cas = (c.sharpness > 0);
    const bool use_fg = (c.frame_gen != 0);

    auto bind_resample = [&]() {
        // Use AMD FSR 1.0 EASU only when upscaling; when downscaling (e.g. EFB x3/x4 -> 1080p),
        // use Lanczos2 SSAA (p_resample) to avoid EASU downscale aliasing on horizontal UI lines/text.
        const bool is_upscaling = (sw < vw && sh <= vh) || (sh < vh && sw <= vw);
        if (p_fsr && is_upscaling) {
            gl.UseProgram(p_fsr);
            gl.Uniform1i(g_loc.fsr_src, 0);
            gl.Uniform4f(g_loc.fsr_rect, rx, ry, rw, rh);
            gl.Uniform4f(g_loc.fsr_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
            gl.Uniform2f(g_loc.fsr_src_size, float(sw), float(sh));
            gl.Uniform2f(g_loc.fsr_rcp, inv_w, inv_h);
            return;
        }
        gl.UseProgram(p_resample);
        gl.Uniform1i(g_loc.res_src, 0);
        gl.Uniform4f(g_loc.res_rect, rx, ry, rw, rh);
        gl.Uniform4f(g_loc.res_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
        gl.Uniform2f(g_loc.res_src_size, float(sw), float(sh));
        gl.Uniform2f(g_loc.res_dst_size, float(vw), float(vh));
        gl.Uniform2f(g_loc.res_rcp, inv_w, inv_h);
    };

    const float vp_rcp_x = 1.0f / float(std::max(1, vw));
    const float vp_rcp_y = 1.0f / float(std::max(1, vh));

    // 2D menus never warp with optical flow: render directly to screen (skip redundant t_fg_curr blit)
    g_fg_has_prev = false;
    g_flow_luma_prev_ready = false;
    if (!use_fg) {
        t_fg_curr.retire();
        t_fg_prev.retire();
        t_flow_luma_a.retire();
        t_flow_luma_b.retire();
        t_flow.retire();
        t_flow_b.retire();
    }

    if (use_cas) {
        t_ldr.ensure(vw, vh);
        t_ldr.bind_output();
        bind_resample();
        draw_fullscreen(src_tex);

        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.Viewport(vx, vy, vw, vh);
        gl.UseProgram(p_cas);
        gl.Uniform1i(g_loc.cas_src, 0);
        gl.Uniform4f(g_loc.cas_rect, 0.0f, 0.0f, 1.0f, 1.0f);
        gl.Uniform4f(g_loc.cas_clamp, 0.5f * vp_rcp_x, 0.5f * vp_rcp_y, 1.0f - 0.5f * vp_rcp_x, 1.0f - 0.5f * vp_rcp_y);
        gl.Uniform2f(g_loc.cas_rcp, vp_rcp_x, vp_rcp_y);
        gl.Uniform1f(g_loc.cas_sharp, float(c.sharpness) / 100.0f);
        draw_fullscreen(t_ldr.tex);
    } else {
        t_ldr.retire();
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        gl.Viewport(vx, vy, vw, vh);
        bind_resample();
        draw_fullscreen(src_tex);
    }
}

void reset_fg_history() {
    g_fg_has_prev = false;
    g_taa_has_hist = false;
    g_flow_luma_prev_ready = false;
    g_flow_luma_b_is_fg_curr = false;
}

bool present_interpolated(int vx, int vy, int vw, int vh, const gfx::GfxConfig& c) {
    if (!g_init || g_failed || c.frame_gen == 0) return false;
    if (!g_fg_has_prev || !t_fg_prev.tex || !t_fg_curr.tex || !t_flow.tex) return false;
    if (t_fg_prev.w != vw || t_fg_prev.h != vh || t_fg_curr.w != vw || t_fg_curr.h != vh) return false;
    gl.Disable(GL_BLEND);
    gl.Disable(GL_DEPTH_TEST);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_CULL_FACE);
    gl.ColorMask(1, 1, 1, 1);
    gl.BindVertexArray(g_vao);
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl.Viewport(vx, vy, vw, vh);
    gl.UseProgram(p_fg);
    gl.Uniform1i(g_loc.fg_prev, 0);
    gl.Uniform1i(g_loc.fg_curr, 1);
    gl.Uniform1i(g_loc.fg_flow, 2);
    draw_fullscreen(t_fg_prev.tex, t_fg_curr.tex, t_flow.tex);
    return true;
}

void present_final(int vx, int vy, int vw, int vh) {
    if (!g_init || g_failed || !t_fg_curr.tex) return;
    gl.Disable(GL_BLEND);
    gl.Disable(GL_DEPTH_TEST);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_CULL_FACE);
    gl.ColorMask(1, 1, 1, 1);
    if (t_fg_curr.fbo) {
        gl.BindFramebuffer(GL_READ_FRAMEBUFFER, t_fg_curr.fbo);
        gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        gl.BlitFramebuffer(0, 0, t_fg_curr.w, t_fg_curr.h, vx, vy, vx + vw, vy + vh, GL_COLOR_BUFFER_BIT,
                           (t_fg_curr.w == vw && t_fg_curr.h == vh) ? GL_NEAREST : GL_LINEAR);
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    } else {
        gl.BindVertexArray(g_vao);
        draw_blit_to_screen(t_fg_curr.tex, vx, vy, vw, vh);
    }
    std::swap(t_fg_prev, t_fg_curr);
    g_fg_has_prev = true;
    if (g_flow_luma_b_is_fg_curr && t_flow_luma_a.tex && t_flow_luma_b.tex &&
        t_flow_luma_a.w == t_flow_luma_b.w && t_flow_luma_a.h == t_flow_luma_b.h) {
        std::swap(t_flow_luma_a, t_flow_luma_b);
        g_flow_luma_prev_ready = true;
    } else {
        g_flow_luma_prev_ready = false;
    }
}

void composite_hud(unsigned hud_tex, int efb_w, int efb_h, int sx, int sy, int sw, int sh, int vx, int vy, int vw, int vh,
                   int sharpness) {
    if (!g_init || g_failed || !hud_tex) return;
    const float inv_w = 1.0f / float(std::max(1, efb_w));
    const float inv_h = 1.0f / float(std::max(1, efb_h));
    const float rx = float(sx) * inv_w, ry = float(sy) * inv_h;
    const float rw = float(sw) * inv_w, rh = float(sh) * inv_h;
    const float cmin_u = rx + 0.5f * inv_w, cmin_v = ry + 0.5f * inv_h;
    const float cmax_u = rx + rw - 0.5f * inv_w, cmax_v = ry + rh - 0.5f * inv_h;
    gl.Enable(GL_BLEND);
    gl.BlendEquation(GL_FUNC_ADD);
    gl.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    gl.Disable(GL_DEPTH_TEST);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_CULL_FACE);
    gl.ColorMask(1, 1, 1, 1);
    gl.BindVertexArray(g_vao);
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl.Viewport(vx, vy, vw, vh);
    gl.UseProgram(p_hud_blit);
    gl.Uniform1i(g_loc.hud_src, 0);
    gl.Uniform4f(g_loc.hud_rect, rx, ry, rw, rh);
    gl.Uniform4f(g_loc.hud_clamp, cmin_u, cmin_v, cmax_u, cmax_v);
    gl.Uniform2f(g_loc.hud_src_size, float(sw), float(sh));
    gl.Uniform2f(g_loc.hud_dst_size, float(vw), float(vh));
    gl.Uniform2f(g_loc.hud_rcp, inv_w, inv_h);
    gl.Uniform1f(g_loc.hud_sharp, float(std::clamp(sharpness, 0, 100)) / 100.0f);
    draw_fullscreen(hud_tex);
    gl.Disable(GL_BLEND);
}

}  // namespace swa::post
