#pragma once

namespace swa::log {

/// Rotates any existing log.txt to log(YYYYMMDD_HHMMSS_mmm).txt, tees stdout+stderr
/// to a fresh log.txt, logs system/session info, and installs crash signal handlers.
void init(int argc, char** argv);

/// Flushes stdio and waits briefly for the pipe tee thread to drain into log.txt.
void flush();

}  // namespace swa::log
