#pragma once

#include "dynlib.hpp"

#include <cstdint>
#include <string>

namespace swa {

/// Dynamic SDL2 backend loaded at runtime (SDL2.dll / libSDL2-2.0.so.0) — no -dev headers needed.
class SdlVideo {
public:
    ~SdlVideo();

    bool init(const std::string& title, int width = 640, int height = 480);
    void shutdown();

    bool is_available() const { return window_ != nullptr; }
    bool poll_events();
    void present_argb8888(const uint32_t* pixels, int width, int height);

private:
    DynLib lib_;
    void* window_ = nullptr;
    void* renderer_ = nullptr;
    void* texture_ = nullptr;
    int tex_w_ = 0;
    int tex_h_ = 0;
};

}  // namespace swa
