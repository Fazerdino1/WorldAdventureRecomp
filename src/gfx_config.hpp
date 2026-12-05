#pragma once

#include <cstdint>
#include <vector>

namespace swa::gfx {

/// Graphics settings, changeable at any time from the Graphics Settings menu (F1 / L3+R3).
/// Every value is an int (booleans 0/1, choices by index, fractions in percent) so one table
/// drives loading, saving and the menu. Saved in swa_graphics.cfg; SWA_<KEY> env vars win.
struct GfxConfig {
    // GX fidelity
    int fog = 1;           // BP 0xEE-0xF2 fog
    int lines_points = 1;  // GX_LINES / GX_LINESTRIP / GX_POINTS expanded to quads
    int mipmaps = 1;       // 0 base level only, 1 the game's mip levels, 2 + generated for textures without
    int cull = 0;          // GENMODE culling on the CPU: 0 off, 1 on, 2 on with flipped winding (experimental)
    int near_clip = 0;     // 0 depth clamp (geometry before the near plane kept), 1 clipped as on hardware
    int indirect = 1;      // GX indirect texture stages (water, heat haze, glass distortion)
    // HD
    int efb_scale = 2;     // internal resolution multiplier of the 640x528 EFB
    int aspect_ratio = 2;  // 0 = 4:3, 1 = 16:9, 2 = Fill Window (native 16:9, zero bars)
    int fullscreen = 0;    // 0 = Windowed, 1 = Fullscreen (F11 / Alt+Enter)
    int msaa = 0;          // 0 off, 1 2x, 2 4x, 3 8x
    int anisotropy = 0;  // 0 off, 1 2x, 2 4x, 3 8x, 4 16x
    int fxaa = 0;
    int hd_textures = 0;   // textures/<hash>.png replaces the game texture
    int dump_textures = 0; // writes textures/dump/<hash>.png for every new texture
    // Post-processing
    int bloom = 0;
    int bloom_strength = 60;   // percent
    int bloom_threshold = 70;  // percent of full brightness
    int ssao = 0;
    int ssao_strength = 100;  // percent
    int radial_blur = 0;
    int radial_strength = 50;  // percent
    int tonemap = 0;      // 0 off, 1 ACES
    int exposure = 100;   // percent
    int gamma = 100;      // percent (100 = unchanged)
    int saturation = 100; // percent
    // Gameplay
    int werehog_battle_music = 1;  // 0 = Off (keep Night stage BGM), 1 = On
    int skip_cutscenes = 1;        // 0 = Default, 1 = Always Allow (Start/Enter/Space), 2 = Auto Skip
};

enum Tab { kTabGx, kTabHd, kTabPost, kTabGameplay, kTabCount };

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
