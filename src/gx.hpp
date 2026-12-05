#pragma once

#include "memory.hpp"

namespace swa::gx {

/// Hooks the GX write-gather pipe (0xCC008000) and the scheduler so that the command stream
/// the game emits is decoded and rendered through gx_gl.
void init(WiiMemory& mem);

/// Decodes whatever complete commands are buffered (called at scheduler sync points).
void process(WiiMemory& mem);

/// True while the frame selected by a "trace_request" file is being recorded.
bool live_trace_active();

/// Number of XFB copies (video frames) so far.
unsigned long long frame_count();

}  // namespace swa::gx
