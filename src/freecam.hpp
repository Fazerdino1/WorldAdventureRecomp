#pragma once

#include "memory.hpp"
#include "ppc_context.hpp"

namespace swa::freecam {

void toggle();
void toggle_freeze();
bool active();
bool frozen();
void on_set_camera(PPCContext& ctx, WiiMemory& mem);

}  // namespace swa::freecam
