#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "gfx_config.hpp"

namespace swa {
class WiiMemory;
}

namespace swa::gxgl {

constexpr int kEfbWidth = 640;
constexpr int kEfbHeight = 528;

/// One transformed vertex: position already in GL clip space (GX viewport folded in).
struct Vertex {
    float pos[4];
    uint32_t col0;
    uint32_t col1;
    float tc[8][3];
};

struct TexBinding {
    bool used = false;
    uint32_t mode0 = 0;  // BP TX_SETMODE0
    uint32_t mode1 = 0;  // BP TX_SETMODE1 (min / max LOD)
    uint32_t image0 = 0;  // BP TX_SETIMAGE0 (size/format)
    uint32_t image3 = 0;  // BP TX_SETIMAGE3 (address >> 5)
    uint32_t tlut = 0;    // BP TX_SETTLUT
};

/// Everything the uber-shader and fixed-function state need for one draw.
struct DrawState {
    uint64_t state_gen = 0;
    int num_stages = 1;
    std::array<std::array<uint32_t, 4>, 16> stages{};  // color env, alpha env, order, ksel
    std::array<std::array<float, 4>, 4> regs{};         // PREV, C0, C1, C2
    std::array<std::array<float, 4>, 4> konst{};
    std::array<std::array<uint32_t, 4>, 4> swap{};
    uint32_t alpha_compare = 0;  // BP 0xF3
    uint32_t blend = 0;          // BP 0x41
    uint32_t zmode = 0;          // BP 0x40
    uint32_t cull = 0;           // BP 0x00 GENMODE bits 14-15: 0 none, 1 back, 2 front, 3 all
    int scissor[4] = {0, 0, kEfbWidth, kEfbHeight};  // x0, y0, x1, y1 in EFB pixels
    std::array<uint32_t, 5> fog{};  // BP 0xEE-0xF2: A, B magnitude, B shift, C / proj / fsel, color
    // Indirect texturing
    int num_ind = 0;                     // GENMODE bits 16-18
    uint32_t iref = 0;                   // BP 0x27: texmap / texcoord of each indirect stage
    std::array<uint32_t, 2> ind_ss{};    // BP 0x25-0x26: coordinate scales
    std::array<uint32_t, 9> ind_mtx{};   // BP 0x06-0x0E: three 2x3 matrices
    std::array<uint32_t, 16> ind_cmd{};  // BP 0x10-0x1F: per TEV stage indirect command
    std::array<TexBinding, 8> tex{};
    bool is_hud_2d = false;
};

bool init();
/// Releases the GL context from the calling thread so another thread can render.
void release_context();
/// Makes the GL context current on the calling thread (the GX thread, once at start).
void acquire_context();
bool available();
/// Graphics settings snapshot of the current frame (refreshed at each presented frame, GX thread).
const gfx::GfxConfig& config();
/// Records the perspective projection of a draw (XF 0x1020 terms, viewport z scale / offset) weighted by its
/// triangle count: the heaviest one of the frame is taken as the scene camera by SSAO.
void note_projection(float p0, float p2, float p4, float p5, float zr, float zf, size_t weight);

/// GX primitives are converted to triangles by the caller.
void draw_triangles(WiiMemory& mem, const DrawState& st, const std::vector<Vertex>& verts);
/// Direct-append into the active GX indexed batch (flushes if state changed); returns false if renderer is unavailable.
bool batch_begin(WiiMemory& mem, const DrawState& st, size_t reserve_verts, size_t reserve_idx,
                 std::vector<Vertex>*& out_verts, std::vector<uint32_t>*& out_idx);

/// TMEM palette storage (LOADTLUT): byte offset -> big-endian 16-bit entries.
void load_tlut(WiiMemory& mem, uint32_t src_addr, uint32_t tmem_offset, uint32_t bytes);

struct CopyParams {
    int src_x, src_y, width, height;
    uint32_t dest_addr;
    bool to_xfb;
    bool clear;
    bool half_scale;
    uint32_t clear_ar, clear_gb, clear_z;
    bool color_update, alpha_update, z_update;
};
void efb_copy(WiiMemory& mem, const CopyParams& cp);

/// Pumps window events; returns false once the window was closed.
bool pump_events();
/// True while the Graphics Settings menu holds the controls: KPADRead then reports nothing pressed.
bool input_captured();
/// Raw gamepad / keyboard access for the menu (SDL GameController button / axis ids, SDL scancodes).
bool pad_button(int button);
float pad_axis(int axis);
bool key_held(int scancode);

/// Keyboard-driven controller state (bit layout of WPAD buttons).
uint32_t wpad_buttons();
void wpad_stick(float& x, float& y);
/// True while the Wii Remote is shaken: M, gamepad LT / X, or a second A press in the air (homing attack).
bool wpad_shake();
/// True while the Nunchuk is shaken: N or gamepad Y (Werehog left punch).
bool wpad_nunchuk_shake();
/// Fast-forward factor: 4 while Tab (keyboard) or Back/View (gamepad) is held, else 1.
int turbo_speed();
void set_remote_turbo(bool on);
/// Night stage loaded (load_main_game/stage1xx) or Werehog active: A in the air stays a plain A (double jump).
void set_werehog(bool on, const std::string& why);
/// True while Werehog (Night stage) controls and profile are active.
bool is_werehog();
/// True while the Werehog sprint input (gamepad RT alone, or keyboard R/LAlt) is held.
bool werehog_dash_held();
/// Classic Controller state (KPADEXStatus.cl) from the gamepad, face buttons by letter:
/// Xbox A/B/X/Y -> a/b/x/y, LB/RB -> L/R, LT/RT -> ZL/ZR, sticks, D-pad, Start +, L3 -, Guide Home.
struct ClassicState {
    uint32_t hold = 0;
    float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;
};
/// Connected gamepad type (used for PlayStation vs Xbox detection and per-controller UI texture packs).
enum class PadType { None, Xbox, PlayStation };
PadType pad_type();

/// True when the game is offered a Classic Controller (a gamepad is connected and SWA_NUNCHUK is unset).
bool classic_mode();
ClassicState wpad_classic();
/// Wii Remote pointer from the mouse, in KPAD coordinates ([-1,1], y down).
bool wpad_pointer(float& x, float& y);

/// Controller rumble, FPS OSD telemetry, and clean F12 screenshot capture.
void set_rumble(bool on);
float current_fps();
float current_frametime_ms();
void request_screenshot();
bool in_gameplay_mode();
void note_loading_io();
bool is_loading_boost();

}  // namespace swa::gxgl
