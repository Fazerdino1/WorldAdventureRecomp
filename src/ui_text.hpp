#pragma once

#include <cstdint>
#include <vector>

namespace swa::ui {

/// Overlay texts in the game's six languages, following the language chosen in the game.
enum Lang { kJa, kEn, kFr, kDe, kEs, kIt, kLangCount };

/// Language of the game (its language byte, read by ui_option_entry.cpp each controller poll).
Lang language();
/// Called with the game's language byte (0 JP, 1/2 EN, 3 FR, 4 DE, 5 ES, 6 IT). Any thread.
void note_game_language(int byte);

/// Translation of an English overlay string into the game's language (the English text if unknown).
const char* tr(const char* english);

/// Every code point the translations use (font atlases are built for them).
const std::vector<uint32_t>& text_codepoints();

}  // namespace swa::ui
