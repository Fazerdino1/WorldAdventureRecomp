#include "gfx_config.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>

namespace swa::gfx {

namespace {

constexpr const char* kPath = "swa_graphics.cfg";

const char* const kOnOff[] = {"Off", "On"};
const char* const kMipmaps[] = {"Off", "Game", "Game + Generated"};
const char* const kCull[] = {"Off", "On", "On (flipped)"};
const char* const kNearClip[] = {"Depth Clamp", "Clip"};
const char* const kAniso[] = {"Off", "2x", "4x", "8x", "16x"};
const char* const kTonemap[] = {"Off", "ACES"};
const char* const kMsaa[] = {"Off", "2x", "4x", "8x"};
const char* const kAspect[] = {"4:3", "16:9", "Fill Window"};
const char* const kDisplayMode[] = {"Windowed", "Fullscreen"};
const char* const kSkipCutscenes[] = {"Default", "Always Allow", "Auto Skip"};
const char* const kControllerIcons[] = {"Auto", "Xbox", "PlayStation"};
const char* const kUiUpscale[] = {"Off", "Super-xBR 2x", "Super-xBR 4x"};
const char* const kShowFps[] = {"Off", "Top-Left", "Top-Right"};
const char* const kUpscaler[] = {"Off", "AMD FSR 1.0"};
const char* const kAaMode[] = {"Off", "FXAA", "SMAA", "TAA", "TAA + SMAA"};
const char* const kFrameGen[] = {"Off", "On (2x -> 120 FPS)"};
const char* const kHdGrade[] = {"Off", "Day Vibrant", "Night Cinematic", "Auto"};
const char* const kPresets[] = {"Default (HD)", "Performance", "Balanced", "Ultra HD", "Wii Native", "Custom"};

const std::vector<OptionDesc> kOptions = {
    {"fog", "Fog", "Distance fog drawn by the game.", kTabGx, &GfxConfig::fog, 0, 1, 1, kOnOff, nullptr},
    {"lines_points", "Lines & Points", "Draws the game's line and point effects (trails, sparks).", kTabGx,
     &GfxConfig::lines_points, 0, 1, 1, kOnOff, nullptr},
    {"mipmaps", "Mipmaps", "Game: mip levels stored with the textures. Generated: also for textures without.", kTabGx,
     &GfxConfig::mipmaps, 0, 2, 1, kMipmaps, nullptr},
    {"indirect", "Indirect Textures", "Distortion of water, heat haze and glass.", kTabGx,
     &GfxConfig::indirect, 0, 1, 1, kOnOff, nullptr},
    {"cull", "Face Culling", "Experimental: hides the back faces of models.", kTabGx, &GfxConfig::cull,
     0, 2, 1, kCull, nullptr},
    {"near_clip", "Near Plane", "Clip removes geometry in front of the camera's near plane, as the Wii does.", kTabGx,
     &GfxConfig::near_clip, 0, 1, 1, kNearClip, nullptr},
    {"preset", "Graphics Preset", "Quickly switch between graphics presets (Default matches your base config).", kTabHd,
     &GfxConfig::preset, 0, 5, 1, kPresets, nullptr},
    {"efb_scale", "Internal Resolution", "Rendering resolution as a multiple of the Wii's 640x528.", kTabHd,
     &GfxConfig::efb_scale, 1, 6, 1, nullptr, "%dx"},
    {"aspect_ratio", "Aspect Ratio", "16:9 uses native Wii widescreen (restart after 4:3 <-> 16:9 for full 3D FOV).", kTabHd,
     &GfxConfig::aspect_ratio, 0, 2, 1, kAspect, nullptr},
    {"fullscreen", "Display Mode", "Borderless fullscreen mode (shortcut: F11 or Alt+Enter).", kTabHd,
     &GfxConfig::fullscreen, 0, 1, 1, kDisplayMode, nullptr},
    {"vsync", "V-Sync", "Synchronize frame presentation with your monitor refresh rate.", kTabHd,
     &GfxConfig::vsync, 0, 1, 1, kOnOff, nullptr},
    {"show_fps", "FPS Counter (OSD)", "Shows an on-screen FPS and frametime counter.", kTabHd,
     &GfxConfig::show_fps, 0, 2, 1, kShowFps, nullptr},
    {"msaa", "MSAA", "Multisample anti-aliasing of the rendered geometry.", kTabHd, &GfxConfig::msaa, 0, 3, 1, kMsaa,
     nullptr},
    {"anisotropy", "Anisotropic Filtering", "Sharper textures at grazing angles.", kTabHd, &GfxConfig::anisotropy, 0, 4,
     1, kAniso, nullptr},
    {"fxaa", "FXAA", "Fast anti-aliasing applied to the final image.", kTabHd, &GfxConfig::fxaa, 0, 1, 1, kOnOff,
     nullptr},
    {"upscaler", "Spatial Upscaler", "Edge-adaptive spatial upscaling from EFB to window resolution.", kTabHd,
     &GfxConfig::upscaler, 0, 1, 1, kUpscaler, nullptr},
    {"aa_mode", "Anti-Aliasing", "Post-process anti-aliasing (FXAA, SMAA, TAA temporal, or TAA + SMAA).", kTabHd,
     &GfxConfig::aa_mode, 0, 4, 1, kAaMode, nullptr},
    {"frame_gen", "Frame Generation", "GPU Optical Flow frame interpolation (60 FPS -> 120 FPS output).", kTabHd,
     &GfxConfig::frame_gen, 0, 1, 1, kFrameGen, nullptr},
    {"low_latency", "Low Latency Mode", "Strict GPU fence frame pacing to minimize input lag.", kTabHd,
     &GfxConfig::low_latency, 0, 1, 1, kOnOff, nullptr},
    {"drs", "Dynamic Resolution", "Automatically adjusts internal resolution to maintain 60 FPS.", kTabHd,
     &GfxConfig::drs, 0, 1, 1, kOnOff, nullptr},
    {"hud_separate", "Separate 2D HUD", "Keeps the 2D HUD/UI razor-sharp by excluding it from 3D post-effects.", kTabHd,
     &GfxConfig::hud_separate, 0, 1, 1, kOnOff, nullptr},
    {"bump_mapping", "Procedural Bump Map", "Generates micro-normal surface relief on world textures.", kTabHd,
     &GfxConfig::bump_mapping, 0, 1, 1, kOnOff, nullptr},
    {"bump_strength", "Bump Map Strength", "Intensity of procedural surface relief.", kTabHd,
     &GfxConfig::bump_strength, 0, 100, 10, nullptr, "%d%%"},
    {"ui_upscale", "UI Texture Upscaling", "Edge-directed Super-xBR 2x/4x upscaling for crisp 2D UI and fonts.",
     kTabHd, &GfxConfig::ui_upscale, 0, 2, 1, kUiUpscale, nullptr},
    {"hd_textures", "HD Texture Pack", "Replaces game textures by textures/<hash>.png when present.", kTabHd,
     &GfxConfig::hd_textures, 0, 1, 1, kOnOff, nullptr},
    {"dump_textures", "Dump Textures", "Writes every new game texture to textures/dump/ (to make packs).",
     kTabHd, &GfxConfig::dump_textures, 0, 1, 1, kOnOff, nullptr},
    {"sharpness", "Sharpness (CAS)", "Contrast-adaptive sharpening (AMD FidelityFX CAS) for crisp UI and textures.",
     kTabPost, &GfxConfig::sharpness, 0, 100, 10, nullptr, "%d%%"},
    {"hdr_pipeline", "HDR Pipeline", "16-bit floating-point post-processing buffer for rich highlights.", kTabPost,
     &GfxConfig::hdr_pipeline, 0, 1, 1, kOnOff, nullptr},
    {"auto_exposure", "Auto-Exposure", "Adapts brightness dynamically to dark and bright scenes.", kTabPost,
     &GfxConfig::auto_exposure, 0, 1, 1, kOnOff, nullptr},
    {"bloom", "Bloom", "Glow around bright areas.", kTabPost, &GfxConfig::bloom, 0, 1, 1, kOnOff, nullptr},
    {"bloom_strength", "Bloom Strength", "Intensity of the glow.", kTabPost, &GfxConfig::bloom_strength, 0, 200, 10,
     nullptr, "%d%%"},
    {"bloom_threshold", "Bloom Threshold", "Brightness from which an area glows.", kTabPost,
     &GfxConfig::bloom_threshold, 0, 100, 5, nullptr, "%d%%"},
    {"ssao", "Ambient Occlusion", "Soft shadows in creases and contact areas.", kTabPost,
     &GfxConfig::ssao, 0, 1, 1, kOnOff, nullptr},
    {"ssao_strength", "Ambient Occlusion Strength", "Darkness of the ambient occlusion.", kTabPost,
     &GfxConfig::ssao_strength, 0, 200, 10, nullptr, "%d%%"},
    {"contact_shadows", "Contact Shadows", "Directional GTAO contact shadows grounding characters and objects.", kTabPost,
     &GfxConfig::contact_shadows, 0, 1, 1, kOnOff, nullptr},
    {"ssgi", "Global Illumination (SSGI)", "Hedgehog Engine style colored light bounce across nearby surfaces.", kTabPost,
     &GfxConfig::ssgi, 0, 1, 1, kOnOff, nullptr},
    {"ssgi_strength", "SSGI Strength", "Intensity of indirect colored light bounce.", kTabPost,
     &GfxConfig::ssgi_strength, 0, 100, 10, nullptr, "%d%%"},
    {"rim_light", "Rim Lighting & Fresnel", "Hedgehog Engine edge rim light and specular highlights.", kTabPost,
     &GfxConfig::rim_light, 0, 1, 1, kOnOff, nullptr},
    {"rim_light_strength", "Rim Light Strength", "Intensity of character and world rim lighting.", kTabPost,
     &GfxConfig::rim_light_strength, 0, 100, 10, nullptr, "%d%%"},
    {"motion_blur", "Motion Blur", "Directional velocity blur driven by GPU optical flow.", kTabPost,
     &GfxConfig::motion_blur, 0, 1, 1, kOnOff, nullptr},
    {"motion_blur_strength", "Motion Blur Strength", "Intensity of the motion blur.", kTabPost,
     &GfxConfig::motion_blur_strength, 0, 100, 10, nullptr, "%d%%"},
    {"dof", "Depth of Field", "Bokeh background blur for cutscenes and Photo Mode.", kTabPost,
     &GfxConfig::dof, 0, 1, 1, kOnOff, nullptr},
    {"dof_focus", "DoF Focus Distance", "Focus distance for Depth of Field.", kTabPost,
     &GfxConfig::dof_focus, 1, 100, 5, nullptr, "%d"},
    {"dof_strength", "DoF Strength", "Blur strength outside the focus plane.", kTabPost,
     &GfxConfig::dof_strength, 0, 100, 10, nullptr, "%d%%"},
    {"god_rays", "God Rays", "Volumetric sun light shafts in outdoor stages.", kTabPost,
     &GfxConfig::god_rays, 0, 1, 1, kOnOff, nullptr},
    {"god_rays_strength", "God Rays Strength", "Intensity of volumetric light shafts.", kTabPost,
     &GfxConfig::god_rays_strength, 0, 100, 10, nullptr, "%d%%"},
    {"ssr", "Screen-Space Reflections", "Real-time reflections on water and glossy floors.", kTabPost,
     &GfxConfig::ssr, 0, 1, 1, kOnOff, nullptr},
    {"ssr_strength", "SSR Strength", "Intensity of screen-space reflections.", kTabPost,
     &GfxConfig::ssr_strength, 0, 100, 10, nullptr, "%d%%"},
    {"hd_water", "HD Water & Caustics", "Animated water ripples, caustics, and sun glints over reflections.", kTabPost,
     &GfxConfig::hd_water, 0, 1, 1, kOnOff, nullptr},
    {"hd_grade", "HD Color Grading", "Unleashed HD (Xbox 360/PS3) color palette: Day Vibrant, Night, or Auto.", kTabPost,
     &GfxConfig::hd_grade, 0, 3, 1, kHdGrade, nullptr},
    {"atmos_fog", "Atmospheric Fog", "Soft sun-tinted atmospheric distance scattering.", kTabPost,
     &GfxConfig::atmos_fog, 0, 1, 1, kOnOff, nullptr},
    {"atmos_fog_strength", "Atmospheric Fog Strength", "Density of atmospheric distance scattering.", kTabPost,
     &GfxConfig::atmos_fog_strength, 0, 100, 10, nullptr, "%d%%"},
    {"lens_flare", "Anamorphic Lens Flare", "Horizontal cinema sun flare from bright highlights.", kTabPost,
     &GfxConfig::lens_flare, 0, 1, 1, kOnOff, nullptr},
    {"chroma_aberration", "Chromatic Aberration", "Subtle edge color fringing amplified during high-speed Boost.", kTabPost,
     &GfxConfig::chroma_aberration, 0, 1, 1, kOnOff, nullptr},
    {"radial_blur", "Radial Blur", "Speed blur towards the edges of the screen.", kTabPost, &GfxConfig::radial_blur, 0,
     1, 1, kOnOff, nullptr},
    {"radial_strength", "Radial Blur Strength", "Length of the speed blur.", kTabPost, &GfxConfig::radial_strength, 0,
     100, 10, nullptr, "%d%%"},
    {"tonemap", "Tone Mapping", "ACES filmic curve (more contrast, softer highlights).", kTabPost, &GfxConfig::tonemap,
     0, 1, 1, kTonemap, nullptr},
    {"exposure", "Exposure", "Brightness before tone mapping.", kTabPost, &GfxConfig::exposure, 50, 200, 5, nullptr,
     "%d%%"},
    {"gamma", "Gamma", "Display gamma (100% = unchanged, higher = brighter).", kTabPost, &GfxConfig::gamma,
     50, 200, 5, nullptr, "%d%%"},
    {"saturation", "Saturation", "Color saturation.", kTabPost, &GfxConfig::saturation, 0, 200, 10, nullptr, "%d%%"},
    {"werehog_battle_music", "Werehog Battle Music", "Disable to keep the Night stage music during Werehog fights.", kTabGameplay,
     &GfxConfig::werehog_battle_music, 0, 1, 1, kOnOff, nullptr},
    {"skip_cutscenes", "Skip Cutscenes", "Always Allow lets you skip pre-rendered cutscenes anytime with Start, Enter or Space.", kTabGameplay,
     &GfxConfig::skip_cutscenes, 0, 2, 1, kSkipCutscenes, nullptr},
    {"controller_icons", "Controller Icons", "Choose button prompts and controller icons (Auto, Xbox, or PlayStation).", kTabGameplay,
     &GfxConfig::controller_icons, 0, 2, 1, kControllerIcons, nullptr},
    {"rumble_strength", "Rumble Strength", "Controller vibration intensity.", kTabGameplay,
     &GfxConfig::rumble_strength, 0, 100, 10, nullptr, "%d%%"},
    {"vol_master", "Master Volume", "Overall game audio volume.", kTabGameplay,
     &GfxConfig::vol_master, 0, 100, 5, nullptr, "%d%%"},
    {"vol_music", "Music Volume", "Background music volume.", kTabGameplay,
     &GfxConfig::vol_music, 0, 100, 5, nullptr, "%d%%"},
    {"vol_sfx", "SFX & Voice Volume", "Sound effects and character voices volume.", kTabGameplay,
     &GfxConfig::vol_sfx, 0, 100, 5, nullptr, "%d%%"},
    {"discord_rpc", "Discord Rich Presence", "Show current stage and form on Discord.", kTabGameplay,
     &GfxConfig::discord_rpc, 0, 1, 1, kOnOff, nullptr},
};

std::mutex g_mutex;
GfxConfig g_cfg;   // current values (env overrides included)
GfxConfig g_file;  // values written to the file (env overrides excluded)
bool g_locked[128] = {};
std::atomic<uint64_t> g_version{1};
std::once_flag g_loaded;

std::string env_name(const OptionDesc& o) {
    std::string n = "SWA_";
    for (const char* p = o.key; *p; ++p) n += char(std::toupper(static_cast<unsigned char>(*p)));
    return n;
}

int clamp_value(const OptionDesc& o, int v) { return std::clamp(v, o.min, o.max); }

void save_locked() {
    std::ofstream f(kPath);
    if (!f) {
        std::cerr << "[Gfx] cannot write " << kPath << "\n";
        return;
    }
    f << "# Sonic Unleashed (Wii) Recompiled - graphics settings (Graphics Settings menu: F1 or L3+R3)\n";
    for (const OptionDesc& o : kOptions) f << o.key << " = " << g_file.*o.field << "\n";
}

void load() {
    std::lock_guard lk(g_mutex);
    if (std::ifstream f(kPath); f) {
        std::string line;
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == '#') continue;
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string key = line.substr(0, eq);
            key.erase(key.find_last_not_of(" \t") + 1);
            const int value = std::atoi(line.c_str() + eq + 1);
            for (const OptionDesc& o : kOptions)
                if (key == o.key) g_file.*o.field = clamp_value(o, value);
        }
    }
    g_cfg = g_file;
    for (size_t i = 0; i < kOptions.size(); ++i) {
        const OptionDesc& o = kOptions[i];
        if (const char* e = std::getenv(env_name(o).c_str()); e && *e) {
            g_cfg.*o.field = clamp_value(o, std::atoi(e));
            g_locked[i] = true;
        }
    }
    if (std::getenv("SWA_CULL_FLIP") && g_cfg.cull == 1) g_cfg.cull = 2;  // legacy SWA_CULL_FLIP
    std::cout << "[Gfx] settings loaded from " << kPath << " (Graphics Settings menu: F1 or L3+R3)\n";
}

void ensure_loaded() { std::call_once(g_loaded, load); }

size_t index_of(const OptionDesc& o) { return size_t(&o - kOptions.data()); }

}  // namespace

const std::vector<OptionDesc>& options() { return kOptions; }

const char* tab_name(int tab) {
    static const char* const names[kTabCount] = {"GX Fidelity", "HD", "Post-Processing", "Gameplay", "Controls"};
    return tab >= 0 && tab < kTabCount ? names[tab] : "";
}

GfxConfig get() {
    ensure_loaded();
    std::lock_guard lk(g_mutex);
    return g_cfg;
}

uint64_t version() {
    ensure_loaded();
    return g_version.load(std::memory_order_acquire);
}

bool locked(const OptionDesc& o) {
    ensure_loaded();
    const size_t i = index_of(o);
    return i < kOptions.size() && g_locked[i];
}

void apply_preset(GfxConfig& c, int p) {
    if (p < 0 || p > 4) return;
    // Start from Default (HD) graphics values while preserving user display & gameplay/audio preferences
    const GfxConfig def;
    const int keep_aspect = c.aspect_ratio;
    const int keep_fs = c.fullscreen;
    const int keep_vsync = c.vsync;
    const int keep_fps = c.show_fps;
    const int keep_wbm = c.werehog_battle_music;
    const int keep_skip = c.skip_cutscenes;
    const int keep_pad = c.controller_icons;
    const int keep_rumble = c.rumble_strength;
    const int keep_vm = c.vol_master;
    const int keep_vmu = c.vol_music;
    const int keep_vs = c.vol_sfx;
    const int keep_rpc = c.discord_rpc;
    c = def;
    c.aspect_ratio = keep_aspect;
    c.fullscreen = keep_fs;
    c.vsync = keep_vsync;
    c.show_fps = keep_fps;
    c.werehog_battle_music = keep_wbm;
    c.skip_cutscenes = keep_skip;
    c.controller_icons = keep_pad;
    c.rumble_strength = keep_rumble;
    c.vol_master = keep_vm;
    c.vol_music = keep_vmu;
    c.vol_sfx = keep_vs;
    c.discord_rpc = keep_rpc;
    c.preset = p;
    if (p == 1) {  // Performance
        c.efb_scale = 2;
        c.msaa = 0;
        c.upscaler = 1;
        c.aa_mode = 1;
        c.fxaa = 1;
        c.frame_gen = 0;
        c.drs = 1;
        c.bump_mapping = 0;
        c.hdr_pipeline = 0;
        c.auto_exposure = 0;
        c.ssao = 0;
        c.contact_shadows = 0;
        c.ssgi = 0;
        c.rim_light = 0;
        c.motion_blur = 0;
        c.sharpness = 40;
    } else if (p == 2) {  // Balanced
        c.efb_scale = 3;
        c.msaa = 1;
        c.upscaler = 0;
        c.aa_mode = 2;
        c.fxaa = 0;
        c.frame_gen = 1;
        c.bump_mapping = 1;
        c.bump_strength = 60;
        c.hdr_pipeline = 1;
        c.auto_exposure = 1;
        c.ssao = 1;
        c.contact_shadows = 0;
        c.ssgi = 1;
        c.ssgi_strength = 45;
        c.rim_light = 1;
        c.motion_blur = 0;
        c.sharpness = 60;
    } else if (p == 3) {  // Ultra HD
        c.efb_scale = 4;
        c.msaa = 3;
        c.aa_mode = 4;
        c.fxaa = 0;
        c.frame_gen = 1;
        c.bump_mapping = 1;
        c.bump_strength = 100;
        c.hdr_pipeline = 1;
        c.auto_exposure = 1;
        c.bloom = 1;
        c.ssao = 1;
        c.contact_shadows = 1;
        c.ssgi = 1;
        c.ssgi_strength = 75;
        c.rim_light = 1;
        c.rim_light_strength = 60;
        c.motion_blur = 1;
        c.god_rays = 1;
        c.ssr = 1;
        c.hd_water = 1;
        c.hd_grade = 3;
        c.atmos_fog = 1;
        c.lens_flare = 1;
        c.chroma_aberration = 1;
        c.sharpness = 80;
    } else if (p == 4) {  // Wii Native
        c.mipmaps = 1;
        c.efb_scale = 1;
        c.msaa = 0;
        c.anisotropy = 0;
        c.fxaa = 0;
        c.upscaler = 0;
        c.aa_mode = 0;
        c.frame_gen = 0;
        c.low_latency = 0;
        c.drs = 0;
        c.bump_mapping = 0;
        c.ui_upscale = 0;
        c.sharpness = 0;
        c.hdr_pipeline = 0;
        c.auto_exposure = 0;
        c.bloom = 0;
        c.ssao = 0;
        c.contact_shadows = 0;
        c.ssgi = 0;
        c.rim_light = 0;
        c.motion_blur = 0;
        c.tonemap = 0;
    }
}

void set(const OptionDesc& o, int value) {
    ensure_loaded();
    if (locked(o)) return;
    std::lock_guard lk(g_mutex);
    value = clamp_value(o, value);
    if (g_cfg.*o.field == value) return;
    if (o.field == &GfxConfig::preset) {
        if (value >= 0 && value <= 4) {
            apply_preset(g_file, value);
            GfxConfig next = g_file;
            for (size_t i = 0; i < kOptions.size(); ++i)
                if (g_locked[i]) next.*kOptions[i].field = g_cfg.*kOptions[i].field;
            g_cfg = next;
        } else {
            g_cfg.preset = value;
            g_file.preset = value;
        }
    } else {
        g_cfg.*o.field = value;
        g_file.*o.field = value;
        if (o.tab == kTabGx || o.tab == kTabHd || o.tab == kTabPost) {
            g_cfg.preset = 5;
            g_file.preset = 5;
        }
    }
    save_locked();
    g_version.fetch_add(1, std::memory_order_release);
}

void reset_defaults() {
    ensure_loaded();
    std::lock_guard lk(g_mutex);
    const GfxConfig def;
    for (size_t i = 0; i < kOptions.size(); ++i) {
        const OptionDesc& o = kOptions[i];
        g_file.*o.field = def.*o.field;
        if (!g_locked[i]) g_cfg.*o.field = def.*o.field;
    }
    save_locked();
    g_version.fetch_add(1, std::memory_order_release);
}

void format_value(const OptionDesc& o, int value, char* out, int size) {
    if (o.names) std::snprintf(out, size_t(size), "%s", o.names[clamp_value(o, value) - o.min]);
    else std::snprintf(out, size_t(size), o.fmt ? o.fmt : "%d", value);
}

}  // namespace swa::gfx
