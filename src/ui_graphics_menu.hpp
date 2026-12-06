#pragma once

#include "sdk_hle.hpp"

#include <cstdint>
#include <unordered_map>

namespace swa::ui {

/// Graphics Settings menu, styled after the game's Options menu: a sub-window beside the game's row list
/// when opened from the injected Options row, a centered window over the game when opened with F1 or L3+R3.
/// Everything except captures_input() runs on the thread that owns the GL context (the GX thread).

/// SDL key press (scancode) seen by gxgl::pump_events.
void on_key(int scancode, bool repeat);
/// Mouse click / wheel for menu navigation.
void on_mouse_click(int x, int y, int button);
void on_mouse_wheel(int dy);
/// Keyboard rebind capture state.
bool is_rebinding();
void on_rebind_key(int scancode);
/// Once per presented frame: gamepad navigation, toggle combo, input release tracking.
void update();
/// Draws the menu (or the startup hint) over the presented frame; dw x dh is the window drawable.
void draw(int dw, int dh);
bool is_open();
/// True while the game must not see the controls: menu open, or a button used by the menu still held.
/// Safe to call from any thread.
bool captures_input();

/// "Graphics Settings" entry under the game's Options menu (ui_option_entry.cpp): hooks the menu's
/// cursor function. Call after the lifted functions are registered.
void register_option_entry();
/// Called (guest thread) each frame the Options screen updates: the game's cursor row, the menu state
/// (0 row list, 1 sub-window, 3 info) and whether its open / close animation plays.
void note_option_screen(int cursor, int state, bool animating);
/// True while the injected row has the cursor (the game's own cursor is then parked at -1).
bool entry_focused();

}  // namespace swa::ui
