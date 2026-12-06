#pragma once

#include <string>

namespace swa::installer {

/// Runs the Sonic Unleashed Wii Recompiled graphical installer.
/// Returns true if installation succeeded (or was already valid) and the game should launch.
/// Returns false if the user cancelled or closed the installer.
bool run(const std::string& target_data_dir);

/// Returns true if target_data_dir already contains main.dol and moduleA.rso.
bool is_game_installed(const std::string& target_data_dir);

}  // namespace swa::installer
