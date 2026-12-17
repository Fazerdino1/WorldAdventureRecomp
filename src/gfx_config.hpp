#pragma once

#include <cstdint>
#include <vector>

namespace swa::gfx {

/// Graphics settings, changeable at any time from the Graphics Settings menu (F1 / L3+R3).
/// Every value is an int (booleans 0/1, choices by index, fractions in percent) so one table
/// drives loading, saving and the menu. Saved in swa_graphics.cfg; SWA_<KEY> env vars win.
struct GfxConfig {
    // GX fidelity
    int fog = 1;           // BP 0xEE-0xF2 fog: 0 = Off, 1 = Clear HD, 2 = Original (Wii)
    int lines_points = 1;  // GX_LINES / GX_LINESTRIP / GX_POINTS expanded to quads
    int mipmaps = 2;       // 0 base level only, 1 the game's mip levels, 2 + generated for textures without
    int cull = 0;          // GENMODE culling on the CPU: 0 off, 1 on, 2 on with flipped winding (experimental)
    int near_clip = 0;     // 0 depth clamp (geometry before the near plane kept), 1 clipped as on hardware
    int indirect = 1;      // GX indirect texture stages (water, heat haze, glass distortion)
    // HD
    int preset = 6;        // 0 = Default (HD), 1 = Performance, 2 = Balanced, 3 = Ultra HD, 4 = Original (SD), 5 = Unleashed Best, 6 = Unleashed Next-Gen, 7 = Unleashed Modern PC, 8 = Custom
    int efb_scale = 3;     // internal resolution multiplier of the base EFB (3x = 1920x1368 crisp 1080p SSAA)
    int aspect_ratio = 2;  // 0 = 4:3, 1 = 16:9, 2 = Fill Window (native 16:9, zero bars)
    int fullscreen = 1;    // 0 = Windowed, 1 = Fullscreen (F11 / Alt+Enter)
    int vsync = 1;         // 0 = Off, 1 = On
    int show_fps = 1;      // 0 = Off, 1 = Top-Left, 2 = Top-Right
    int msaa = 2;          // 0 off, 1 2x, 2 4x, 3 8x
    int anisotropy = 4;  // 0 off, 1 2x, 2 4x, 3 8x, 4 16x
    int fxaa = 0;
    int upscaler = 0;      // 0 = Off, 1 = AMD FSR 1.0
    int aa_mode = 2;       // 0 = Off, 1 = FXAA, 2 = SMAA, 3 = TAA, 4 = TAA + SMAA
    int frame_gen = 1;     // 0 = Off, 1 = On (2x -> 120 FPS Optical Flow)
    int low_latency = 1;   // 0 = Off, 1 = On (GPU fence pacing)
    int drs = 0;           // 0 = Off, 1 = On (Dynamic Resolution Scaling)
    int hud_separate = 1;  // 0 = Off, 1 = On (exclude 2D HUD from 3D post-FX)
    int bump_mapping = 0;  // 0 = Off, 1 = On (procedural micro-normal relief)
    int bump_strength = 40; // percent (0..100)
    int ui_upscale = 2;    // 0 = Off, 1 = Smooth HD 2x, 2 = Smooth HD 4x
    int tex_filter_3d = 1; // 0 = Fast Bilinear, 1 = HD Catmull-Rom
    int hd_textures = 1;   // textures/<hash>.png replaces the game texture
    int dump_textures = 0; // writes textures/dump/<hash>.png for every new texture
    // Post-processing
    int hdr_pipeline = 0;  // 0 = Off, 1 = On (RGBA16F)
    int auto_exposure = 0; // 0 = Off, 1 = On
    int sharpness = 35;       // AMD FidelityFX CAS percent (0..100)
    int bloom = 0;
    int bloom_strength = 60;   // percent
    int bloom_threshold = 70;  // percent of full brightness
    int ssao = 1;
    int ssao_strength = 60;  // percent
    int contact_shadows = 0;  // 0 = Off, 1 = On (directional contact shadows)
    int ssgi = 0;             // 0 = Off, 1 = On (Screen-Space Global Illumination)
    int ssgi_strength = 60;   // percent (0..100)
    int rim_light = 0;        // 0 = Off, 1 = On (Rim + Fresnel)
    int rim_light_strength = 50; // percent (0..100)
    int motion_blur = 0;          // 0 = Off, 1 = On (Optical Flow)
    int motion_blur_strength = 50; // percent (0..100)
    int dof = 0;                  // 0 = Off, 1 = On (Bokeh)
    int dof_focus = 35;           // 1..100
    int dof_strength = 50;        // percent (0..100)
    int god_rays = 0;             // 0 = Off, 1 = On
    int god_rays_strength = 50;   // percent (0..100)
    int ssr = 0;                  // 0 = Off, 1 = On
    int ssr_strength = 50;        // percent (0..100)
    int hd_water = 0;             // 0 = Off, 1 = On (animated ripples & caustics)
    int hd_grade = 0;             // 0 = Off, 1 = Day Vibrant, 2 = Night Cinematic, 3 = Auto
    int atmos_fog = 0;            // 0 = Off, 1 = On (atmospheric scattering fog)
    int atmos_fog_strength = 40;  // percent (0..100)
    int lens_flare = 0;           // 0 = Off, 1 = On (anamorphic sun flare)
    int chroma_aberration = 0;    // 0 = Off, 1 = On (edge chromatic aberration)
    int radial_blur = 0;
    int radial_strength = 50;  // percent
    int tonemap = 0;      // 0 off, 1 ACES
    int exposure = 100;   // percent
    int gamma = 100;      // percent (100 = unchanged)
    int saturation = 100; // percent
    // Gameplay & Audio
    int werehog_battle_music = 0;  // 0 = Off (keep Night stage BGM), 1 = On
    int skip_cutscenes = 1;        // 0 = Default, 1 = Always Allow (Start/Enter/Space), 2 = Auto Skip
    int controller_icons = 0;      // 0 = Auto, 1 = Xbox, 2 = PlayStation
    int rumble_strength = 100;     // 0..100 percent
    int vol_master = 100;          // 0..100 percent
    int vol_music = 100;           // 0..100 percent
    int vol_sfx = 100;             // 0..100 percent
    int discord_rpc = 1;           // 0 = Off, 1 = On
};

enum Tab { kTabGx, kTabHd, kTabPost, kTabGameplay, kTabControls, kTabCount };

constexpr int kPresetCount = 9;
constexpr int kCustomPreset = 8;

struct OptionDesc {
    const char* key;    // file key; env override is SWA_<KEY in upper case>
    const char* label;  // menu label
    const char* help;   // one line shown in the menu help bar
    int tab;
    int GfxConfig::*field;
    int min, max, step;
    const char* const* names;  // value names (min..max), or nullptr for a number printed with fmt
    const char* fmt;
};

const std::vector<OptionDesc>& options();
const char* tab_name(int tab);

/// Thread-safe snapshot of the current settings (loads swa_graphics.cfg on first use).
GfxConfig get();
/// Lock-free atomic audio volume getters (0..100, safe for 333 Hz DSP audio thread).
int vol_master_atomic();
int vol_music_atomic();
int vol_sfx_atomic();
/// Applies preset index (0..7) to graphics fields of `c`, preserving user display/gameplay/audio preferences.
void apply_preset(GfxConfig& c, int p);
/// Bumped on every change: renderers compare it to re-apply their state.
uint64_t version();
/// Sets one option (clamped), saves the file. Ignored if the option is forced by its env var.
void set(const OptionDesc& opt, int value);
/// Restores every option that is not forced by an env var to its default, saves the file.
void reset_defaults();
/// True when the option is forced by its SWA_<KEY> environment variable.
bool locked(const OptionDesc& opt);
/// Value text as shown in the menu ("On", "4x", "120%"...).
void format_value(const OptionDesc& opt, int value, char* out, int size);

}  // namespace swa::gfx
