#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace swa::ui {

/// Game files used by the overlay menus (the game's own help-bar words and button icons), read from the
/// extracted disc at runtime: nothing of the game is shipped with the recompilation.

/// Directory holding sys/ and files/ (the swa_recomp argument).
void set_game_data_dir(const std::string& dir);

struct GameImage {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;  // w * h * 4, top row first
};

/// Decodes texture `name` (e.g. "ui_option_key.gvr") from the archive `onz_path` (relative to files/, e.g.
/// "one_wii/option/ui_option_wii.onz": LZ11-compressed "one" archive of GVR textures). False if unavailable.
bool load_game_image(const char* onz_path, const char* name, GameImage& out);

}  // namespace swa::ui
