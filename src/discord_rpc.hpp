#pragma once

#include <string>

namespace swa::discord {

void init();
void shutdown();
void note_archive(const std::string& path);
void update(bool werehog, float fps);

}  // namespace swa::discord
