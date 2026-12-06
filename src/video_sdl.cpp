#include "video_sdl.hpp"

#include <iostream>

namespace swa {

namespace {
constexpr uint32_t SDL_INIT_VIDEO = 0x00000020u;
constexpr int SDL_WINDOWPOS_CENTERED = 0x2FFF0000;
constexpr uint32_t SDL_WINDOW_SHOWN = 0x00000004u;
constexpr uint32_t SDL_RENDERER_ACCELERATED = 0x00000002u;
constexpr uint32_t SDL_PIXELFORMAT_ARGB8888 = 0x16362004u;
constexpr int SDL_TEXTUREACCESS_STREAMING = 1;
constexpr uint32_t SDL_QUIT = 0x100u;

using FnInit = int (*)(uint32_t);
using FnQuit = void (*)();
using FnCreateWindow = void* (*)(const char*, int, int, int, int, uint32_t);
using FnDestroyWindow = void (*)(void*);
using FnCreateRenderer = void* (*)(void*, int, uint32_t);
using FnDestroyRenderer = void (*)(void*);
using FnCreateTexture = void* (*)(void*, uint32_t, int, int, int);
using FnDestroyTexture = void (*)(void*);
using FnUpdateTexture = int (*)(void*, const void*, const void*, int);
using FnRenderClear = int (*)(void*);
using FnRenderCopy = int (*)(void*, void*, const void*, const void*);
using FnRenderPresent = void (*)(void*);
using FnPollEvent = int (*)(void*);
}  // namespace

SdlVideo::~SdlVideo() { shutdown(); }

bool SdlVideo::init(const std::string& title, int width, int height) {
    if (!lib_.open_sdl2()) {
        std::cerr << "[SDL2] SDL2 runtime library not available\n";
        return false;
    }
    auto sdl_init = lib_.sym<FnInit>("SDL_Init");
    auto create_win = lib_.sym<FnCreateWindow>("SDL_CreateWindow");
    auto create_ren = lib_.sym<FnCreateRenderer>("SDL_CreateRenderer");
    auto create_tex = lib_.sym<FnCreateTexture>("SDL_CreateTexture");
    if (!sdl_init || !create_win || !create_ren || !create_tex) {
        std::cerr << "[SDL2] Missing required symbols\n";
        shutdown();
        return false;
    }
    if (sdl_init(SDL_INIT_VIDEO) != 0) {
        std::cerr << "[SDL2] SDL_Init(VIDEO) failed (headless or no DISPLAY)\n";
        shutdown();
        return false;
    }
    window_ = create_win(title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                         width, height, SDL_WINDOW_SHOWN);
    if (!window_) {
        shutdown();
        return false;
    }
    renderer_ = create_ren(window_, -1, SDL_RENDERER_ACCELERATED);
    if (!renderer_) {
        shutdown();
        return false;
    }
    texture_ = create_tex(renderer_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                          width, height);
    tex_w_ = width;
    tex_h_ = height;
    return texture_ != nullptr;
}

void SdlVideo::shutdown() {
    if (lib_) {
        if (texture_) lib_.sym<FnDestroyTexture>("SDL_DestroyTexture")(texture_);
        if (renderer_) lib_.sym<FnDestroyRenderer>("SDL_DestroyRenderer")(renderer_);
        if (window_) lib_.sym<FnDestroyWindow>("SDL_DestroyWindow")(window_);
        if (auto q = lib_.sym<FnQuit>("SDL_Quit")) q();
        lib_.close();
    }
    texture_ = nullptr;
    renderer_ = nullptr;
    window_ = nullptr;
}

bool SdlVideo::poll_events() {
    if (!lib_ || !window_) return false;
    auto poll = lib_.sym<FnPollEvent>("SDL_PollEvent");
    if (!poll) return true;
    alignas(16) uint8_t ev[64]{};
    while (poll(ev)) {
        uint32_t type = *reinterpret_cast<const uint32_t*>(ev);
        if (type == SDL_QUIT) return false;
    }
    return true;
}

void SdlVideo::present_argb8888(const uint32_t* pixels, int width, int height) {
    if (!lib_ || !texture_ || !renderer_) return;
    if (width != tex_w_ || height != tex_h_) return;
    auto upd = lib_.sym<FnUpdateTexture>("SDL_UpdateTexture");
    auto clr = lib_.sym<FnRenderClear>("SDL_RenderClear");
    auto cpy = lib_.sym<FnRenderCopy>("SDL_RenderCopy");
    auto prs = lib_.sym<FnRenderPresent>("SDL_RenderPresent");
    if (upd && clr && cpy && prs) {
        upd(texture_, nullptr, pixels, width * 4);
        clr(renderer_);
        cpy(renderer_, texture_, nullptr, nullptr);
        prs(renderer_);
    }
}

}  // namespace swa
