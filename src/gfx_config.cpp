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
const char* const kFogMode[] = {"Off", "Clear HD", "Original"};
const char* const kTexFilter3d[] = {"Fast Bilinear", "HD Catmull-Rom"};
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
const char* const kUiUpscale[] = {"Off", "Smooth HD 2x", "Smooth HD 4x"};
const char* const kShowFps[] = {"Off", "Top-Left", "Top-Right"};
const char* const kUpscaler[] = {"Off", "AMD FSR 1.0"};
const char* const kAaMode[] = {"Off", "FXAA", "SMAA", "TAA", "TAA + SMAA"};
const char* const kFrameGen[] = {"Off", "On (2x -> 120 FPS)"};
const char* const kHdGrade[] = {"Off", "Day Vibrant", "Night Cinematic", "Auto"};
const char* const kPresets[] = {"Default (HD)", "Performance", "Balanced", "Ultra HD", "Original (SD)", "Unleashed Best", "Unleashed Next-Gen", "Unleashed Modern PC", "Custom"};
static_assert(sizeof(kPresets) / sizeof(kPresets[0]) == kPresetCount, "kPresets size mismatch");

const std::vector<OptionDesc> kOptions = {
    {"fog", "Fog", "Controls distance fog (Clear HD removes heavy haze while keeping horizons smooth).", kTabGx, &GfxConfig::fog, 0, 2, 1, kFogMode, nullptr},
    {"lines_points", "Lines & Points", "Draws thin trail and spark effects.", kTabGx,
     &GfxConfig::lines_points, 0, 1, 1, kOnOff, nullptr},
    {"mipmaps", "Mipmaps", "Reduces shimmer on distant surfaces and textures.", kTabGx,
     &GfxConfig::mipmaps, 0, 2, 1, kMipmaps, nullptr},
    {"indirect", "Indirect Textures", "Draws heat haze, water, and glass distortion.", kTabGx,
     &GfxConfig::indirect, 0, 1, 1, kOnOff, nullptr},
    {"cull", "Face Culling", "Hides the hidden back side of 3D objects.", kTabGx, &GfxConfig::cull,
     0, 2, 1, kCull, nullptr},
    {"near_clip", "Near Plane", "Chooses whether objects very close to the camera are cut off.", kTabGx,
     &GfxConfig::near_clip, 0, 1, 1, kNearClip, nullptr},
    {"preset", "Graphics Preset", "Quickly switch between ready-made graphics profiles.", kTabHd,
     &GfxConfig::preset, 0, kCustomPreset, 1, kPresets, nullptr},
    {"efb_scale", "Internal Resolution", "Raises the game's rendering sharpness (higher looks clearer).", kTabHd,
     &GfxConfig::efb_scale, 1, 6, 1, nullptr, "%dx"},
    {"aspect_ratio", "Aspect Ratio", "Sets the screen shape (restart after switching 4:3 and 16:9).", kTabHd,
     &GfxConfig::aspect_ratio, 0, 2, 1, kAspect, nullptr},
    {"fullscreen", "Display Mode", "Switch between windowed and borderless fullscreen (F11 or Alt+Enter).", kTabHd,
     &GfxConfig::fullscreen, 0, 1, 1, kDisplayMode, nullptr},
    {"vsync", "V-Sync", "Prevents screen tearing by syncing with your monitor.", kTabHd,
     &GfxConfig::vsync, 0, 1, 1, kOnOff, nullptr},
    {"show_fps", "FPS Counter (OSD)", "Shows the frame rate counter in a corner of the screen.", kTabHd,
     &GfxConfig::show_fps, 0, 2, 1, kShowFps, nullptr},
    {"msaa", "MSAA", "Smooths jagged edges on 3D characters and objects.", kTabHd, &GfxConfig::msaa, 0, 3, 1, kMsaa,
     nullptr},
    {"anisotropy", "Anisotropic Filtering", "Keeps roads and floors sharp when viewed at an angle.", kTabHd, &GfxConfig::anisotropy, 0, 4,
     1, kAniso, nullptr},
    {"fxaa", "FXAA", "Quickly smooths jagged edges across the whole image.", kTabHd, &GfxConfig::fxaa, 0, 1, 1, kOnOff,
     nullptr},
    {"upscaler", "Spatial Upscaler", "Boosts clarity when enlarging the image to fit your screen.", kTabHd,
     &GfxConfig::upscaler, 0, 1, 1, kUpscaler, nullptr},
    {"aa_mode", "Anti-Aliasing", "Choose how strongly jagged edges are smoothed across the screen.", kTabHd,
     &GfxConfig::aa_mode, 0, 4, 1, kAaMode, nullptr},
    {"frame_gen", "Frame Generation", "Creates extra frames to double motion smoothness up to 120 FPS.", kTabHd,
     &GfxConfig::frame_gen, 0, 1, 1, kFrameGen, nullptr},
    {"low_latency", "Low Latency Mode", "Makes controller and keyboard inputs respond faster.", kTabHd,
     &GfxConfig::low_latency, 0, 1, 1, kOnOff, nullptr},
    {"drs", "Dynamic Resolution", "Lowers resolution during heavy scenes to keep 60 FPS steady.", kTabHd,
     &GfxConfig::drs, 0, 1, 1, kOnOff, nullptr},
    {"hud_separate", "Separate 2D HUD", "Keeps menus and score displays unaffected by blur and glow.", kTabHd,
     &GfxConfig::hud_separate, 0, 1, 1, kOnOff, nullptr},
    {"bump_mapping", "Procedural Bump Map", "Adds fine surface depth and texture detail to walls and ground.", kTabHd,
     &GfxConfig::bump_mapping, 0, 1, 1, kOnOff, nullptr},
    {"bump_strength", "Bump Map Strength", "Controls how strong the surface depth effect looks.", kTabHd,
     &GfxConfig::bump_strength, 0, 100, 10, nullptr, "%d%%"},
    {"ui_upscale", "UI Texture Upscaling", "Sharpens and smooths 2D menus, icons, and text.",
     kTabHd, &GfxConfig::ui_upscale, 0, 2, 1, kUiUpscale, nullptr},
    {"tex_filter_3d", "3D Texture Filter", "HD Catmull-Rom sharpens close 3D textures; Fast Bilinear boosts FPS on weaker GPUs.",
     kTabHd, &GfxConfig::tex_filter_3d, 0, 1, 1, kTexFilter3d, nullptr},
    {"hd_textures", "HD Texture Pack", "Uses custom high-resolution textures when available.", kTabHd,
     &GfxConfig::hd_textures, 0, 1, 1, kOnOff, nullptr},
    {"dump_textures", "Dump Textures", "Saves game textures to disk for creating custom texture packs.",
     kTabHd, &GfxConfig::dump_textures, 0, 1, 1, kOnOff, nullptr},
    {"sharpness", "Sharpness (CAS)", "Makes textures and edges look crisper without adding grain.",
     kTabPost, &GfxConfig::sharpness, 0, 100, 10, nullptr, "%d%%"},
    {"hdr_pipeline", "HDR Pipeline", "Allows brighter sunlight and richer light transitions.", kTabPost,
     &GfxConfig::hdr_pipeline, 0, 1, 1, kOnOff, nullptr},
    {"auto_exposure", "Auto-Exposure", "Adjusts brightness automatically between dark and sunny areas.", kTabPost,
     &GfxConfig::auto_exposure, 0, 1, 1, kOnOff, nullptr},
    {"bloom", "Bloom", "Adds a soft glow around bright lights and sunlight.", kTabPost, &GfxConfig::bloom, 0, 1, 1, kOnOff, nullptr},
    {"bloom_strength", "Bloom Strength", "Controls how bright the light glow appears.", kTabPost, &GfxConfig::bloom_strength, 0, 200, 10,
     nullptr, "%d%%"},
    {"bloom_threshold", "Bloom Threshold", "Sets how bright an object must be before it starts to glow.", kTabPost,
     &GfxConfig::bloom_threshold, 0, 100, 5, nullptr, "%d%%"},
    {"ssao", "Ambient Occlusion", "Adds soft shading in corners and where objects touch.", kTabPost,
     &GfxConfig::ssao, 0, 1, 1, kOnOff, nullptr},
    {"ssao_strength", "Ambient Occlusion Strength", "Controls how dark the corner shadows appear.", kTabPost,
     &GfxConfig::ssao_strength, 0, 200, 10, nullptr, "%d%%"},
    {"contact_shadows", "Contact Shadows", "Adds extra grounding shadows right under characters and props.", kTabPost,
     &GfxConfig::contact_shadows, 0, 1, 1, kOnOff, nullptr},
    {"ssgi", "Global Illumination (SSGI)", "Bounces colored light from bright surfaces onto nearby objects.", kTabPost,
     &GfxConfig::ssgi, 0, 1, 1, kOnOff, nullptr},
    {"ssgi_strength", "SSGI Strength", "Controls how strong the bounced colored light looks.", kTabPost,
     &GfxConfig::ssgi_strength, 0, 100, 10, nullptr, "%d%%"},
    {"rim_light", "Rim Lighting & Fresnel", "Adds a crisp light outline on edges facing away from the camera.", kTabPost,
     &GfxConfig::rim_light, 0, 1, 1, kOnOff, nullptr},
    {"rim_light_strength", "Rim Light Strength", "Controls how bright the edge highlight appears.", kTabPost,
     &GfxConfig::rim_light_strength, 0, 100, 10, nullptr, "%d%%"},
    {"motion_blur", "Motion Blur", "Smoothly blurs fast movement for a greater sense of speed.", kTabPost,
     &GfxConfig::motion_blur, 0, 1, 1, kOnOff, nullptr},
    {"motion_blur_strength", "Motion Blur Strength", "Controls the amount of blur during fast movement.", kTabPost,
     &GfxConfig::motion_blur_strength, 0, 100, 10, nullptr, "%d%%"},
    {"dof", "Depth of Field", "Gently blurs distant backgrounds for a cinematic camera look.", kTabPost,
     &GfxConfig::dof, 0, 1, 1, kOnOff, nullptr},
    {"dof_focus", "DoF Focus Distance", "Sets how far from the camera the image stays in sharp focus.", kTabPost,
     &GfxConfig::dof_focus, 1, 100, 5, nullptr, "%d"},
    {"dof_strength", "DoF Strength", "Controls how strongly the out-of-focus background is blurred.", kTabPost,
     &GfxConfig::dof_strength, 0, 100, 10, nullptr, "%d%%"},
    {"god_rays", "God Rays", "Draws visible beams of sunlight shining through the sky.", kTabPost,
     &GfxConfig::god_rays, 0, 1, 1, kOnOff, nullptr},
    {"god_rays_strength", "God Rays Strength", "Controls how bright the sunlight beams appear.", kTabPost,
     &GfxConfig::god_rays_strength, 0, 100, 10, nullptr, "%d%%"},
    {"ssr", "Screen-Space Reflections", "Shows real-time reflections on water and shiny floors.", kTabPost,
     &GfxConfig::ssr, 0, 1, 1, kOnOff, nullptr},
    {"ssr_strength", "SSR Strength", "Controls how clearly reflections appear on shiny surfaces.", kTabPost,
     &GfxConfig::ssr_strength, 0, 100, 10, nullptr, "%d%%"},
    {"hd_water", "HD Water & Caustics", "Adds moving ripples and shimmering light patterns on water.", kTabPost,
     &GfxConfig::hd_water, 0, 1, 1, kOnOff, nullptr},
    {"hd_grade", "HD Color Grading", "Applies vibrant daytime or moody nighttime color tones.", kTabPost,
     &GfxConfig::hd_grade, 0, 3, 1, kHdGrade, nullptr},
    {"atmos_fog", "Atmospheric Fog", "Adds soft sun-tinted haze in the far distance.", kTabPost,
     &GfxConfig::atmos_fog, 0, 1, 1, kOnOff, nullptr},
    {"atmos_fog_strength", "Atmospheric Fog Strength", "Controls how thick the distant atmospheric haze looks.", kTabPost,
     &GfxConfig::atmos_fog_strength, 0, 100, 10, nullptr, "%d%%"},
    {"lens_flare", "Anamorphic Lens Flare", "Adds cinema-style horizontal light streaks from bright glare.", kTabPost,
     &GfxConfig::lens_flare, 0, 1, 1, kOnOff, nullptr},
    {"chroma_aberration", "Chromatic Aberration", "Adds subtle color fringes near screen edges during high speed.", kTabPost,
     &GfxConfig::chroma_aberration, 0, 1, 1, kOnOff, nullptr},
    {"radial_blur", "Radial Blur", "Adds outward speed blur around the edges of the screen.", kTabPost, &GfxConfig::radial_blur, 0,
     1, 1, kOnOff, nullptr},
    {"radial_strength", "Radial Blur Strength", "Controls how far the edge speed blur stretches.", kTabPost, &GfxConfig::radial_strength, 0,
     100, 10, nullptr, "%d%%"},
    {"tonemap", "Tone Mapping", "Balances bright highlights and deep shadows for a filmic look.", kTabPost, &GfxConfig::tonemap,
     0, 1, 1, kTonemap, nullptr},
    {"exposure", "Exposure", "Adjusts the overall scene brightness.", kTabPost, &GfxConfig::exposure, 50, 200, 5, nullptr,
     "%d%%"},
    {"gamma", "Gamma", "Adjusts mid-tone brightness (higher values look brighter).", kTabPost, &GfxConfig::gamma,
     50, 200, 5, nullptr, "%d%%"},
    {"saturation", "Saturation", "Adjusts how vivid or muted the colors appear.", kTabPost, &GfxConfig::saturation, 0, 200, 10, nullptr, "%d%%"},
    {"werehog_battle_music", "Werehog Battle Music", "Turn off to keep the Night stage music during Werehog fights.", kTabGameplay,
     &GfxConfig::werehog_battle_music, 0, 1, 1, kOnOff, nullptr},
    {"skip_cutscenes", "Skip Cutscenes", "Always Allow lets you skip cutscenes anytime with Start, Enter, or Space.", kTabGameplay,
     &GfxConfig::skip_cutscenes, 0, 2, 1, kSkipCutscenes, nullptr},
    {"controller_icons", "Controller Icons", "Choose which button icons to show: Auto, Xbox, or PlayStation.", kTabGameplay,
     &GfxConfig::controller_icons, 0, 2, 1, kControllerIcons, nullptr},
    {"rumble_strength", "Rumble Strength", "Adjusts controller vibration strength.", kTabGameplay,
     &GfxConfig::rumble_strength, 0, 100, 10, nullptr, "%d%%"},
    {"vol_master", "Master Volume", "Adjusts the overall game volume.", kTabGameplay,
     &GfxConfig::vol_master, 0, 100, 5, nullptr, "%d%%"},
    {"vol_music", "Music Volume", "Adjusts the background music volume.", kTabGameplay,
     &GfxConfig::vol_music, 0, 100, 5, nullptr, "%d%%"},
    {"vol_sfx", "SFX & Voice Volume", "Adjusts sound effects and character voices volume.", kTabGameplay,
     &GfxConfig::vol_sfx, 0, 100, 5, nullptr, "%d%%"},
    {"discord_rpc", "Discord Rich Presence", "Shows your current stage and form on Discord.", kTabGameplay,
     &GfxConfig::discord_rpc, 0, 1, 1, kOnOff, nullptr},
};

std::mutex g_mutex;
GfxConfig g_cfg;   // current values (env overrides included)
GfxConfig g_file;  // values written to the file (env overrides excluded)
bool g_locked[128] = {};
std::atomic<uint64_t> g_version{1};
std::atomic<int> g_vol_master{100};
std::atomic<int> g_vol_music{100};
std::atomic<int> g_vol_sfx{100};
std::once_flag g_loaded;

void sync_audio_atomics_locked() {
    g_vol_master.store(std::clamp(g_cfg.vol_master, 0, 100), std::memory_order_relaxed);
    g_vol_music.store(std::clamp(g_cfg.vol_music, 0, 100), std::memory_order_relaxed);
    g_vol_sfx.store(std::clamp(g_cfg.vol_sfx, 0, 100), std::memory_order_relaxed);
}

bool is_field_locked(int GfxConfig::*field) {
    for (size_t i = 0; i < kOptions.size(); ++i)
        if (kOptions[i].field == field) return g_locked[i];
    return false;
}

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
    sync_audio_atomics_locked();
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

int vol_master_atomic() {
    ensure_loaded();
    return g_vol_master.load(std::memory_order_relaxed);
}

int vol_music_atomic() {
    ensure_loaded();
    return g_vol_music.load(std::memory_order_relaxed);
}

int vol_sfx_atomic() {
    ensure_loaded();
    return g_vol_sfx.load(std::memory_order_relaxed);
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
    if (p < 0 || p >= kCustomPreset) return;
    // Start from Preset 0 (Default (HD)) graphics values while preserving user display & gameplay/audio preferences
    c.fog = 1;
    c.lines_points = 1;
    c.mipmaps = 2;
    c.cull = 0;
    c.near_clip = 0;
    c.indirect = 1;
    c.preset = p;
    c.efb_scale = 3;
    c.msaa = 2;
    c.anisotropy = 4;
    c.fxaa = 0;
    c.upscaler = 0;
    c.aa_mode = 2;
    c.frame_gen = 0;
    c.low_latency = 1;
    c.drs = 0;
    c.hud_separate = 0;
    c.bump_mapping = 0;
    c.bump_strength = 40;
    c.ui_upscale = 1;
    c.tex_filter_3d = 1;
    c.hd_textures = 1;
    c.dump_textures = 0;
    c.hdr_pipeline = 0;
    c.auto_exposure = 0;
    c.sharpness = 20;
    c.bloom = 0;
    c.bloom_strength = 60;
    c.bloom_threshold = 70;
    c.ssao = 1;
    c.ssao_strength = 60;
    c.contact_shadows = 0;
    c.ssgi = 0;
    c.ssgi_strength = 60;
    c.rim_light = 0;
    c.rim_light_strength = 50;
    c.motion_blur = 0;
    c.motion_blur_strength = 50;
    c.dof = 0;
    c.dof_focus = 35;
    c.dof_strength = 50;
    c.god_rays = 0;
    c.god_rays_strength = 50;
    c.ssr = 0;
    c.ssr_strength = 50;
    c.hd_water = 0;
    c.hd_grade = 0;
    c.atmos_fog = 0;
    c.atmos_fog_strength = 40;
    c.lens_flare = 0;
    c.chroma_aberration = 0;
    c.radial_blur = 0;
    c.radial_strength = 50;
    c.tonemap = 0;
    c.exposure = 100;
    c.gamma = 100;
    c.saturation = 100;
    if (p == 1) {  // Performance
        c.efb_scale = 2;
        c.msaa = 0;
        c.upscaler = 1;
        c.aa_mode = 1;
        c.fxaa = 1;
        c.frame_gen = 0;
        c.drs = 1;
        c.bump_mapping = 0;
        c.ui_upscale = 0;
        c.tex_filter_3d = 0;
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
        c.frame_gen = 0;
        c.ui_upscale = 1;
        c.bump_mapping = 0;
        c.hdr_pipeline = 1;
        c.auto_exposure = 0;
        c.ssao = 1;
        c.contact_shadows = 0;
        c.ssgi = 1;
        c.ssgi_strength = 35;
        c.rim_light = 1;
        c.motion_blur = 0;
        c.sharpness = 25;
    } else if (p == 3) {  // Ultra HD
        c.efb_scale = 4;
        c.msaa = 3;
        c.aa_mode = 4;
        c.fxaa = 0;
        c.frame_gen = 0;
        c.ui_upscale = 2;
        c.bump_mapping = 1;
        c.bump_strength = 60;
        c.hdr_pipeline = 1;
        c.auto_exposure = 0;
        c.bloom = 1;
        c.bloom_strength = 35;
        c.bloom_threshold = 82;
        c.ssao = 1;
        c.contact_shadows = 1;
        c.ssgi = 1;
        c.ssgi_strength = 40;
        c.rim_light = 1;
        c.rim_light_strength = 35;
        c.motion_blur = 1;
        c.god_rays = 1;
        c.god_rays_strength = 30;
        c.ssr = 0;
        c.hd_water = 0;
        c.hd_grade = 3;
        c.atmos_fog = 1;
        c.lens_flare = 0;
        c.chroma_aberration = 0;
        c.sharpness = 35;
    } else if (p == 4) {  // Original (SD)
        c.fog = 2;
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
        c.tex_filter_3d = 0;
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
    } else if (p == 5) {  // Unleashed Best (clean, crisp, faithful to original)
        c.efb_scale = 3;
        c.msaa = 2;
        c.anisotropy = 4;
        c.upscaler = 0;
        c.aa_mode = 2;  // SMAA
        c.fxaa = 0;
        c.frame_gen = 0;
        c.low_latency = 1;
        c.drs = 0;
        c.hud_separate = 0;
        c.bump_mapping = 0;
        c.ui_upscale = 1;
        c.hd_textures = 1;
        c.sharpness = 20;
        c.hdr_pipeline = 0;
        c.auto_exposure = 0;
        c.bloom = 0;
        c.ssao = 1;
        c.ssao_strength = 60;
        c.contact_shadows = 0;
        c.ssgi = 0;
        c.rim_light = 0;
        c.motion_blur = 0;
        c.dof = 0;
        c.god_rays = 0;
        c.ssr = 0;
        c.hd_water = 0;
        c.hd_grade = 0;
        c.atmos_fog = 0;
        c.lens_flare = 0;
        c.chroma_aberration = 0;
        c.radial_blur = 0;
        c.tonemap = 0;
        c.exposure = 100;
        c.gamma = 100;
        c.saturation = 100;
    } else if (p == 6) {  // Unleashed Next-Gen
        c.fog = 1;
        c.lines_points = 1;
        c.mipmaps = 2;
        c.indirect = 1;
        c.cull = 0;
        c.near_clip = 0;
        c.efb_scale = 3;
        c.msaa = 2;
        c.anisotropy = 4;
        c.fxaa = 0;
        c.upscaler = 0;
        c.aa_mode = 2;
        c.frame_gen = 1;
        c.low_latency = 1;
        c.drs = 0;
        c.hud_separate = 1;
        c.bump_mapping = 0;
        c.bump_strength = 40;
        c.ui_upscale = 2;
        c.tex_filter_3d = 1;
        c.hd_textures = 1;
        c.dump_textures = 0;
        c.sharpness = 35;
        c.hdr_pipeline = 0;
        c.auto_exposure = 0;
        c.bloom = 0;
        c.bloom_strength = 60;
        c.bloom_threshold = 70;
        c.ssao = 1;
        c.ssao_strength = 60;
        c.contact_shadows = 0;
        c.ssgi = 0;
        c.ssgi_strength = 60;
        c.rim_light = 0;
        c.rim_light_strength = 50;
        c.motion_blur = 0;
        c.motion_blur_strength = 50;
        c.dof = 0;
        c.dof_focus = 35;
        c.dof_strength = 50;
        c.god_rays = 0;
        c.god_rays_strength = 50;
        c.ssr = 0;
        c.ssr_strength = 50;
        c.hd_water = 0;
        c.hd_grade = 0;
        c.atmos_fog = 0;
        c.atmos_fog_strength = 40;
        c.lens_flare = 0;
        c.chroma_aberration = 0;
        c.radial_blur = 0;
        c.radial_strength = 50;
        c.tonemap = 0;
        c.exposure = 100;
        c.gamma = 100;
        c.saturation = 100;
    } else if (p == 7) {  // Unleashed Modern PC
        c.fog = 1;
        c.lines_points = 1;
        c.mipmaps = 2;
        c.indirect = 1;
        c.cull = 0;
        c.near_clip = 0;
        c.efb_scale = 3;
        c.msaa = 3;
        c.anisotropy = 4;
        c.fxaa = 0;
        c.upscaler = 1;
        c.aa_mode = 4;
        c.frame_gen = 1;
        c.low_latency = 1;
        c.drs = 0;
        c.hud_separate = 1;
        c.bump_mapping = 1;
        c.bump_strength = 45;
        c.ui_upscale = 2;
        c.tex_filter_3d = 1;
        c.hd_textures = 1;
        c.dump_textures = 0;
        c.sharpness = 25;
        c.hdr_pipeline = 1;
        c.auto_exposure = 1;
        c.bloom = 1;
        c.bloom_strength = 35;
        c.bloom_threshold = 82;
        c.ssao = 1;
        c.ssao_strength = 55;
        c.contact_shadows = 1;
        c.ssgi = 1;
        c.ssgi_strength = 40;
        c.rim_light = 1;
        c.rim_light_strength = 35;
        c.motion_blur = 0;
        c.motion_blur_strength = 50;
        c.dof = 0;
        c.dof_focus = 35;
        c.dof_strength = 50;
        c.god_rays = 1;
        c.god_rays_strength = 35;
        c.ssr = 1;
        c.ssr_strength = 40;
        c.hd_water = 1;
        c.hd_grade = 3;
        c.atmos_fog = 1;
        c.atmos_fog_strength = 30;
        c.lens_flare = 0;
        c.chroma_aberration = 0;
        c.radial_blur = 0;
        c.radial_strength = 50;
        c.tonemap = 1;
        c.exposure = 100;
        c.gamma = 100;
        c.saturation = 100;
    }
}

void set(const OptionDesc& o, int value) {
    ensure_loaded();
    if (locked(o)) return;
    std::lock_guard lk(g_mutex);
    value = clamp_value(o, value);
    if (g_cfg.*o.field == value) return;
    if (o.field == &GfxConfig::preset) {
        if (value >= 0 && value < kCustomPreset) {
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
        if (o.field == &GfxConfig::fxaa) {
            if (g_file.aa_mode <= 1) g_file.aa_mode = value;
            if (!is_field_locked(&GfxConfig::aa_mode) && g_cfg.aa_mode <= 1) g_cfg.aa_mode = value;
        } else if (o.field == &GfxConfig::aa_mode) {
            if (value == 0 || value == 1) {
                g_file.fxaa = value;
                if (!is_field_locked(&GfxConfig::fxaa)) g_cfg.fxaa = value;
            }
        }
        if (o.tab == kTabGx || o.tab == kTabHd || o.tab == kTabPost) {
            g_cfg.preset = kCustomPreset;
            g_file.preset = kCustomPreset;
        }
    }
    sync_audio_atomics_locked();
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
    sync_audio_atomics_locked();
    save_locked();
    g_version.fetch_add(1, std::memory_order_release);
}

void format_value(const OptionDesc& o, int value, char* out, int size) {
    if (o.names) std::snprintf(out, size_t(size), "%s", o.names[clamp_value(o, value) - o.min]);
    else std::snprintf(out, size_t(size), o.fmt ? o.fmt : "%d", value);
}

}  // namespace swa::gfx
