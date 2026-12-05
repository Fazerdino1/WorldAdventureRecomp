// "Graphics Settings" entry under the game's Options menu.
//
// The Options menu (ui_option_wii, code 0x803559AC-0x80359554) is a prebuilt layout with seven rows
// index_01..07; its texts are textures, so a real row cannot be added. Instead the menu object is
// watched. 0x80358144 is its per-frame update, in every state (row list, sub-window, info, pointer
// mode): it tells the overlay the screen is shown, so the injected row never drops out. 0x8035778C moves
// the gamepad cursor (this+452) and only runs while the row list has the gamepad. PAL shows rows 0, 2, 5
// and 6; row 6, the last one, is Rumble (vibration). The overlay (ui_graphics_menu.cpp) draws an extra
// row below it and takes the focus on Down from that row.

#include "ppc_context.hpp"
#include "sdk_hle.hpp"
#include "ui_graphics_menu.hpp"
#include "ui_text.hpp"

#include <unordered_map>

namespace swa::ui {

namespace {

RecompFunc g_lifted_option_update = nullptr;  // 0x80358144 option menu: per-frame update (this=r3)
RecompFunc g_lifted_option_nav = nullptr;     // 0x8035778C option menu: cursor up / down (this=r3)
RecompFunc g_kpad_read = nullptr;             // 0x8048084C KPADRead (HLE of sdk_hle.cpp)
constexpr uint32_t kIntroOutroPlaying = 0x803571E0u;  // nonzero while the menu's open / close animation plays
constexpr uint32_t kRowAnims = 0x803588C0u;      // plays "select" on row this+452, "idle" on the others
constexpr uint32_t kCursorFeedback = 0x80355948u;  // cursor-move feedback, as when the game moves its cursor
constexpr uint32_t kGameLanguage = 0x8086F408u;  // 0 JP, 1/2 EN, 3 FR, 4 DE, 5 ES, 6 IT
constexpr int kRumbleRow = 6;

bool g_parked = false;  // the game's cursor is parked at -1 while the injected row has the focus
uint32_t g_parked_menu = 0;

void hle_option_update(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t self = ctx.r[3];
    if (self != g_parked_menu) {  // another Options menu instance: nothing of ours to restore
        g_parked_menu = self;
        g_parked = false;
    }
    swa_call(ctx, mem, kIntroOutroPlaying);
    const bool animating = ctx.r[3] != 0;
    ctx.r[3] = self;
    g_lifted_option_update(ctx, mem);
    const int state = int(int32_t(mem.read32(self + 464u)));  // 0 row list, 1 sub-window, 3 info
    const int cursor = g_parked ? kRumbleRow : int(int32_t(mem.read32(self + 452u)));
    note_option_screen(cursor, state, animating);
}

void hle_option_nav(PPCContext& ctx, WiiMemory& mem) {
    const uint32_t self = ctx.r[3];
    g_lifted_option_nav(ctx, mem);
    // While the injected row has the focus the game's cursor is parked at -1 (its own "no row" value, which
    // every reader of this+452 tests), so Rumble is drawn unselected; it comes back to Rumble afterwards.
    if (self != g_parked_menu) {
        g_parked_menu = self;
        g_parked = false;
    }
    const bool want = entry_focused();
    if (want != g_parked) {
        g_parked = want;
        mem.write32(self + 452u, want ? 0xFFFFFFFFu : uint32_t(kRumbleRow));
        ctx.r[3] = self;
        swa_call(ctx, mem, kRowAnims);
        ctx.r[3] = self;
        swa_call(ctx, mem, kCursorFeedback);
    }
}

void hle_kpad_read_lang(PPCContext& ctx, WiiMemory& mem) {
    note_game_language(int(mem.read8(kGameLanguage)));
    g_kpad_read(ctx, mem);
}

}  // namespace

void register_option_entry(std::unordered_map<uint32_t, RecompFunc>& table) {
    if (auto it = table.find(0x80358144u); it != table.end()) {
        g_lifted_option_update = it->second;
        swa_register_func(0x80358144u, &hle_option_update);
    }
    if (auto it = table.find(0x8035778Cu); it != table.end()) {
        g_lifted_option_nav = it->second;
        swa_register_func(0x8035778Cu, &hle_option_nav);
    }
    if (auto it = table.find(0x8048084Cu); it != table.end()) {
        g_kpad_read = it->second;
        swa_register_func(0x8048084Cu, &hle_kpad_read_lang);
    }
}

}  // namespace swa::ui
