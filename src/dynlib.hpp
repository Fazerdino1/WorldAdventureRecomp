#pragma once

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifdef CreateWindow
#undef CreateWindow
#endif
#ifdef DrawState
#undef DrawState
#endif
#else
#include <dlfcn.h>
#endif

namespace swa {

struct DynLib {
#ifdef _WIN32
    HMODULE handle = nullptr;
#else
    void* handle = nullptr;
#endif

    bool open(const char* name) {
        close();
#ifdef _WIN32
        handle = ::LoadLibraryA(name);
#else
        handle = ::dlopen(name, RTLD_LAZY | RTLD_LOCAL);
#endif
        return handle != nullptr;
    }

    bool open_sdl2() {
#ifdef _WIN32
        return open("SDL2.dll");
#else
        return open("libSDL2-2.0.so.0") || open("libSDL2.so");
#endif
    }

    template <typename T = void*>
    T sym(const char* symbol) const {
        if (!handle) return nullptr;
#ifdef _WIN32
        return reinterpret_cast<T>(reinterpret_cast<void*>(::GetProcAddress(handle, symbol)));
#else
        return reinterpret_cast<T>(::dlsym(handle, symbol));
#endif
    }

    void close() {
        if (!handle) return;
#ifdef _WIN32
        ::FreeLibrary(handle);
#else
        ::dlclose(handle);
#endif
        handle = nullptr;
    }

    explicit operator bool() const { return handle != nullptr; }
};

}  // namespace swa
