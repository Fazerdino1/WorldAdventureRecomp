#pragma once

#include <cmath>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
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
#include <sys/mman.h>
#include <unistd.h>
#endif
#include <vector>

namespace swa {

// Bit-exact single<->double conversions: Broadway keeps SNaN payloads when data (often non-float
// struct contents) moves through FPRs, while x86 cvtss2sd/cvtsd2ss would set the quiet bit.
[[gnu::noinline]] inline double f32_to_f64_slow(uint32_t b) {
    if ((b & 0x7F800000u) == 0x7F800000u) {
        if (b & 0x7FFFFFu)
            return std::bit_cast<double>((uint64_t(b >> 31) << 63) | 0x7FF0000000000000ull | (uint64_t(b & 0x7FFFFFu) << 29));
        return double(std::bit_cast<float>(b));
    }
    const uint32_t m = b & 0x7FFFFFu;
    if (m == 0u) return double(std::bit_cast<float>(b));
    const int p = 31 - std::countl_zero(m);
    return std::bit_cast<double>((uint64_t(b >> 31) << 63) | (uint64_t(p + 874) << 52) | ((uint64_t(m) << (52 - p)) & 0xFFFFFFFFFFFFFull));
}
[[gnu::always_inline]] inline double f32_to_f64(float f) {
    const uint32_t b = std::bit_cast<uint32_t>(f);
    const uint32_t exp = b & 0x7F800000u;
    if (__builtin_expect((exp - 0x00800000u) < 0x7F000000u || (b & 0x7FFFFFFFu) == 0u, 1))
        return double(f);
    return f32_to_f64_slow(b);
}
[[gnu::noinline]] inline float f64_to_f32_slow(uint64_t u) {
    const int e = int((u >> 52) & 0x7FF);
    if (e == 0x7FF) {
        if (u & 0xFFFFFFFFFFFFFull)
            return std::bit_cast<float>(uint32_t(u >> 63 << 31) | 0x7F800000u | uint32_t((u >> 29) & 0x7FFFFFu));
        return float(std::bit_cast<double>(u));
    }
    const uint64_t m = (u & 0xFFFFFFFFFFFFFull) | (1ull << 52);
    const int r = 926 - e;
    uint64_t q = m >> r;
    const uint64_t rem = m & ((1ull << r) - 1), half = 1ull << (r - 1);
    if (rem > half || (rem == half && (q & 1))) ++q;
    return std::bit_cast<float>(uint32_t(u >> 63 << 31) | uint32_t(q));
}
[[gnu::always_inline]] inline float f64_to_f32(double d) {
    const uint64_t u = std::bit_cast<uint64_t>(d);
    const uint32_t e = uint32_t((u >> 52) & 0x7FFu);
    if (__builtin_expect(e != 0x7FFu && (e - 874u) >= 23u, 1))
        return float(d);
    return f64_to_f32_slow(u);
}

/// Virtual Wii memory space (MEM1: 24 MB at 0x80000000, MEM2: 64 MB at 0x90000000).
class WiiMemory {
public:
    static constexpr uint32_t MEM1_BASE = 0x80000000u;
    static constexpr uint32_t MEM1_SIZE = 24u * 1024u * 1024u;
    static constexpr uint32_t MEM2_BASE = 0x90000000u;
    static constexpr uint32_t MEM2_SIZE = 64u * 1024u * 1024u;
    // Wii Hollywood/Flipper MMIO (0xCC000000..0xCC00FFFF, 0xCD000000..0xCD80FFFF)
    // GX write-gather pipe: every CPU store there is appended to the graphics FIFO
    static constexpr uint32_t kGatherPipe = 0xCC008000u;
    static inline void (*pipe_hook)(WiiMemory&, uint32_t value, uint32_t size) = nullptr;

    static constexpr uint32_t UNCACHED1_BASE = 0xC0000000u;
    static constexpr uint32_t UNCACHED2_BASE = 0xD0000000u;
    static constexpr uint32_t MMIO1_BASE = 0xCC000000u;
    static constexpr uint32_t MMIO1_SIZE = 0x00010000u;
    static constexpr uint32_t MMIO2_BASE = 0xCD000000u;
    static constexpr uint32_t MMIO2_SIZE = 0x00810000u;

    WiiMemory() {
#ifdef _WIN32
        // Windows 10 1803+: VirtualAlloc2 (MEM_RESERVE_PLACEHOLDER) + MapViewOfFile3 (MEM_REPLACE_PLACEHOLDER)
        // Loaded dynamically from kernelbase.dll so MinGW-w64 builds cleanly without extra import libs.
        using FnVirtualAlloc2 = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, void*, ULONG);
        using FnMapViewOfFile3 = PVOID(WINAPI*)(HANDLE, HANDLE, PVOID, ULONG64, SIZE_T, ULONG, ULONG, void*, ULONG);
        HMODULE kb = ::GetModuleHandleA("kernelbase.dll");
        auto pVirtualAlloc2 = kb ? reinterpret_cast<FnVirtualAlloc2>(::GetProcAddress(kb, "VirtualAlloc2")) : nullptr;
        auto pMapViewOfFile3 = kb ? reinterpret_cast<FnMapViewOfFile3>(::GetProcAddress(kb, "MapViewOfFile3")) : nullptr;
        if (!pVirtualAlloc2 || !pMapViewOfFile3) std::abort();

        constexpr ULONG kReservePlaceholder = 0x00040000u;   // MEM_RESERVE_PLACEHOLDER
        constexpr ULONG kPreservePlaceholder = 0x00000002u;  // MEM_PRESERVE_PLACEHOLDER
        constexpr ULONG kReplacePlaceholder = 0x00004000u;   // MEM_REPLACE_PLACEHOLDER

        void* region = pVirtualAlloc2(nullptr, nullptr, 0x100000000ULL,
                                      MEM_RESERVE | kReservePlaceholder, PAGE_NOACCESS, nullptr, 0);
        if (!region) std::abort();
        base_ = static_cast<uint8_t*>(region);

        auto split_and_map = [&](HANDLE mapping, uint32_t offset, uint32_t size) {
            if (!::VirtualFree(base_ + offset, size, MEM_RELEASE | kPreservePlaceholder)) std::abort();
            if (!pMapViewOfFile3(mapping, nullptr, base_ + offset, 0, size,
                                 kReplacePlaceholder, PAGE_READWRITE, nullptr, 0))
                std::abort();
        };

        map1_ = ::CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, MEM1_SIZE, nullptr);
        map2_ = ::CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, MEM2_SIZE, nullptr);
        if (!map1_ || !map2_) std::abort();
        split_and_map(map1_, MEM1_BASE, MEM1_SIZE);
        split_and_map(map1_, UNCACHED1_BASE, MEM1_SIZE);
        split_and_map(map2_, MEM2_BASE, MEM2_SIZE);
        split_and_map(map2_, UNCACHED2_BASE, MEM2_SIZE);
        m1_ = base_ + MEM1_BASE;
        m2_ = base_ + MEM2_BASE;
        mmio1_ = static_cast<uint8_t*>(::VirtualAlloc(nullptr, MMIO1_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        mmio2_ = static_cast<uint8_t*>(::VirtualAlloc(nullptr, MMIO2_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        if (!mmio1_ || !mmio2_) std::abort();
#else
        void* region = ::mmap(nullptr, 0x100000000ULL, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (region == MAP_FAILED) std::abort();
        base_ = static_cast<uint8_t*>(region);
        memfd1_ = ::memfd_create("swa_mem1", 0);
        memfd2_ = ::memfd_create("swa_mem2", 0);
        if (memfd1_ < 0 || memfd2_ < 0 || ::ftruncate(memfd1_, MEM1_SIZE) != 0 || ::ftruncate(memfd2_, MEM2_SIZE) != 0)
            std::abort();
        if (::mmap(base_ + MEM1_BASE, MEM1_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, memfd1_, 0) == MAP_FAILED ||
            ::mmap(base_ + UNCACHED1_BASE, MEM1_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, memfd1_, 0) == MAP_FAILED ||
            ::mmap(base_ + MEM2_BASE, MEM2_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, memfd2_, 0) == MAP_FAILED ||
            ::mmap(base_ + UNCACHED2_BASE, MEM2_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, memfd2_, 0) == MAP_FAILED)
            std::abort();
#ifdef MADV_HUGEPAGE
        ::madvise(base_ + MEM1_BASE, MEM1_SIZE, MADV_HUGEPAGE);
        ::madvise(base_ + UNCACHED1_BASE, MEM1_SIZE, MADV_HUGEPAGE);
        ::madvise(base_ + MEM2_BASE, MEM2_SIZE, MADV_HUGEPAGE);
        ::madvise(base_ + UNCACHED2_BASE, MEM2_SIZE, MADV_HUGEPAGE);
#endif
        m1_ = base_ + MEM1_BASE;
        m2_ = base_ + MEM2_BASE;
        mmio1_ = static_cast<uint8_t*>(::mmap(nullptr, MMIO1_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        mmio2_ = static_cast<uint8_t*>(::mmap(nullptr, MMIO2_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        if (mmio1_ == MAP_FAILED || mmio2_ == MAP_FAILED) std::abort();
#endif
    }

    ~WiiMemory() {
#ifdef _WIN32
        if (mmio1_) ::VirtualFree(mmio1_, 0, MEM_RELEASE);
        if (mmio2_) ::VirtualFree(mmio2_, 0, MEM_RELEASE);
        if (base_) {
            ::UnmapViewOfFile(base_ + MEM1_BASE);
            ::UnmapViewOfFile(base_ + UNCACHED1_BASE);
            ::UnmapViewOfFile(base_ + MEM2_BASE);
            ::UnmapViewOfFile(base_ + UNCACHED2_BASE);
            ::VirtualFree(base_, 0, MEM_RELEASE);
        }
        if (map1_) ::CloseHandle(map1_);
        if (map2_) ::CloseHandle(map2_);
#else
        if (mmio1_ && mmio1_ != MAP_FAILED) ::munmap(mmio1_, MMIO1_SIZE);
        if (mmio2_ && mmio2_ != MAP_FAILED) ::munmap(mmio2_, MMIO2_SIZE);
        if (base_) ::munmap(base_, 0x100000000ULL);
        if (memfd1_ >= 0) ::close(memfd1_);
        if (memfd2_ >= 0) ::close(memfd2_);
#endif
    }

    WiiMemory(const WiiMemory&) = delete;
    WiiMemory& operator=(const WiiMemory&) = delete;

    uint8_t* translate(uint32_t vaddr, uint32_t size = 1) {
        if (const uint32_t off = vaddr - MEM1_BASE; __builtin_expect(off < MEM1_SIZE && size <= MEM1_SIZE - off, 1)) {
            return m1_ + off;
        }
        if (const uint32_t off = vaddr - MEM2_BASE; __builtin_expect(off < MEM2_SIZE && size <= MEM2_SIZE - off, 1)) {
            return m2_ + off;
        }
        if (const uint32_t off = vaddr - MMIO1_BASE; off < MMIO1_SIZE && size <= MMIO1_SIZE - off) {
            return mmio1_ + off;
        }
        // Uncached mirrors: 0xC0000000 -> MEM1, 0xD0000000 -> MEM2
        if (const uint32_t off = vaddr - UNCACHED1_BASE; off < MEM1_SIZE && size <= MEM1_SIZE - off) {
            return m1_ + off;
        }
        if (const uint32_t off = vaddr - UNCACHED2_BASE; off < MEM2_SIZE && size <= MEM2_SIZE - off) {
            return m2_ + off;
        }
        if (const uint32_t off = vaddr - MMIO2_BASE; off < MMIO2_SIZE && size <= MMIO2_SIZE - off) {
            return mmio2_ + off;
        }
        return nullptr;
    }

    const uint8_t* translate(uint32_t vaddr, uint32_t size = 1) const {
        if (const uint32_t off = vaddr - MEM1_BASE; __builtin_expect(off < MEM1_SIZE && size <= MEM1_SIZE - off, 1)) {
            return m1_ + off;
        }
        if (const uint32_t off = vaddr - MEM2_BASE; __builtin_expect(off < MEM2_SIZE && size <= MEM2_SIZE - off, 1)) {
            return m2_ + off;
        }
        if (const uint32_t off = vaddr - MMIO1_BASE; off < MMIO1_SIZE && size <= MMIO1_SIZE - off) {
            return mmio1_ + off;
        }
        // Uncached mirrors: 0xC0000000 -> MEM1, 0xD0000000 -> MEM2
        if (const uint32_t off = vaddr - UNCACHED1_BASE; off < MEM1_SIZE && size <= MEM1_SIZE - off) {
            return m1_ + off;
        }
        if (const uint32_t off = vaddr - UNCACHED2_BASE; off < MEM2_SIZE && size <= MEM2_SIZE - off) {
            return m2_ + off;
        }
        if (const uint32_t off = vaddr - MMIO2_BASE; off < MMIO2_SIZE && size <= MMIO2_SIZE - off) {
            return mmio2_ + off;
        }
        return nullptr;
    }

    bool write_bytes(uint32_t vaddr, const void* src, uint32_t size) {
        uint8_t* dst = translate(vaddr, size);
        if (!dst) return false;
        std::memcpy(dst, src, size);
        return true;
    }

    bool zero_bytes(uint32_t vaddr, uint32_t size) {
        uint8_t* dst = translate(vaddr, size);
        if (!dst) return false;
        std::memset(dst, 0, size);
        return true;
    }

    [[noreturn]] static void throw_oob(const char* op, uint32_t vaddr) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%s out of bounds: 0x%08X", op, vaddr);
        throw std::out_of_range(buf);
    }

    // Fastmem hot paths: 1 bitmask check covers MEM1, MEM2, and their uncached mirrors (0x80/0x90/0xC0/0xD0);
    // MMIO (0xCC/0xCD), GX gather pipe, and out-of-bounds go through *_slow.
#define SWA_HOT [[gnu::always_inline]] inline
    SWA_HOT uint8_t read8(uint32_t vaddr) const {
        if (__builtin_expect((vaddr & 0xAC000000u) == 0x80000000u, 1)) return base_[vaddr];
        return read8_slow(vaddr);
    }

    SWA_HOT uint16_t read16(uint32_t vaddr) const {
        if (__builtin_expect((vaddr & 0xAC000000u) == 0x80000000u, 1)) {
            uint16_t v;
            std::memcpy(&v, base_ + vaddr, 2);
            return __builtin_bswap16(v);
        }
        return read16_slow(vaddr);
    }

    SWA_HOT uint32_t read32(uint32_t vaddr) const {
        if (__builtin_expect((vaddr & 0xAC000000u) == 0x80000000u, 1)) {
            uint32_t v;
            std::memcpy(&v, base_ + vaddr, 4);
            return __builtin_bswap32(v);
        }
        return read32_slow(vaddr);
    }

    SWA_HOT void write8(uint32_t vaddr, uint8_t val) {
        if (__builtin_expect((vaddr & 0xAC000000u) == 0x80000000u, 1)) {
            base_[vaddr] = val;
            return;
        }
        write8_slow(vaddr, val);
    }

    SWA_HOT void write16(uint32_t vaddr, uint16_t val) {
        if (__builtin_expect((vaddr & 0xAC000000u) == 0x80000000u, 1)) {
            const uint16_t v = __builtin_bswap16(val);
            std::memcpy(base_ + vaddr, &v, 2);
            return;
        }
        write16_slow(vaddr, val);
    }

    SWA_HOT void write32(uint32_t vaddr, uint32_t val) {
        if (__builtin_expect((vaddr & 0xAC000000u) == 0x80000000u, 1)) {
            const uint32_t v = __builtin_bswap32(val);
            std::memcpy(base_ + vaddr, &v, 4);
            return;
        }
        write32_slow(vaddr, val);
    }

    SWA_HOT uint64_t read64(uint32_t vaddr) const {
        if (__builtin_expect((vaddr & 0xAC000000u) == 0x80000000u, 1)) {
            uint64_t v;
            std::memcpy(&v, base_ + vaddr, 8);
            return __builtin_bswap64(v);
        }
        return (uint64_t(read32_slow(vaddr)) << 32) | uint64_t(read32(vaddr + 4));
    }

    SWA_HOT void write64(uint32_t vaddr, uint64_t val) {
        if (__builtin_expect((vaddr & 0xAC000000u) == 0x80000000u, 1)) {
            const uint64_t v = __builtin_bswap64(val);
            std::memcpy(base_ + vaddr, &v, 8);
            return;
        }
        write32_slow(vaddr, uint32_t(val >> 32));
        write32(vaddr + 4, uint32_t(val & 0xFFFFFFFFu));
    }

    [[gnu::noinline]] uint8_t read8_slow(uint32_t vaddr) const {
        const uint8_t* p = translate(vaddr, 1);
        if (!p) throw_oob("read8", vaddr);
        return p[0];
    }

    [[gnu::noinline]] uint16_t read16_slow(uint32_t vaddr) const {
        const uint8_t* p = translate(vaddr, 2);
        if (!p) throw_oob("read16", vaddr);
        return (uint16_t(p[0]) << 8) | uint16_t(p[1]);
    }

    [[gnu::noinline]] uint32_t read32_slow(uint32_t vaddr) const {
        const uint8_t* p = translate(vaddr, 4);
        if (!p) throw_oob("read32", vaddr);
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
    }

    [[gnu::noinline]] void write8_slow(uint32_t vaddr, uint8_t val) {
        if ((vaddr & ~31u) == kGatherPipe && pipe_hook) return pipe_hook(*this, val, 1);
        uint8_t* p = translate(vaddr, 1);
        if (!p) throw_oob("write8", vaddr);
        p[0] = val;
    }

    [[gnu::noinline]] void write16_slow(uint32_t vaddr, uint16_t val) {
        if ((vaddr & ~31u) == kGatherPipe && pipe_hook) return pipe_hook(*this, val, 2);
        uint8_t* p = translate(vaddr, 2);
        if (!p) throw_oob("write16", vaddr);
        p[0] = uint8_t((val >> 8) & 0xFF);
        p[1] = uint8_t(val & 0xFF);
    }

    [[gnu::noinline]] void write32_slow(uint32_t vaddr, uint32_t val) {
        if ((vaddr & ~31u) == kGatherPipe && pipe_hook) return pipe_hook(*this, val, 4);
        uint8_t* p = translate(vaddr, 4);
        if (!p) throw_oob("write32", vaddr);
        p[0] = uint8_t((val >> 24) & 0xFF);
        p[1] = uint8_t((val >> 16) & 0xFF);
        p[2] = uint8_t((val >> 8) & 0xFF);
        p[3] = uint8_t(val & 0xFF);
        if (vaddr >= MMIO1_BASE) mmio_post_write32(vaddr, p);
    }

    SWA_HOT float read_f32(uint32_t vaddr) const { return std::bit_cast<float>(read32(vaddr)); }
    SWA_HOT void write_f32(uint32_t vaddr, float v) { write32(vaddr, std::bit_cast<uint32_t>(v)); }
    SWA_HOT double read_f64(uint32_t vaddr) const { return std::bit_cast<double>(read64(vaddr)); }
    SWA_HOT void write_f64(uint32_t vaddr, double v) { write64(vaddr, std::bit_cast<uint64_t>(v)); }

    // kPow2[32 + e] = 2^e for e in -32..32
    static inline const std::array<float, 65> kPow2 = [] {
        std::array<float, 65> t{};
        for (int e = -32; e <= 32; ++e) t[size_t(32 + e)] = std::ldexp(1.0f, e);
        return t;
    }();

    // GQR scale fields are 6-bit two's complement (-32..31)
    static int gqr_scale(uint32_t field) {
        const int v = int(field & 0x3Fu);
        return v >= 32 ? v - 64 : v;
    }

    [[gnu::noinline]] float read_psq_slow(uint32_t vaddr, uint32_t gqr, int slot) const {
        const uint32_t ld_type = (gqr >> 16) & 7u;
        const float scale = kPow2[32 - gqr_scale(gqr >> 24)];  // dequantize: value * 2^-scale
        switch (ld_type) {
            case 4: return float(read8(vaddr + uint32_t(slot))) * scale;
            case 5: return float(read16(vaddr + uint32_t(slot) * 2u)) * scale;
            case 6: return float(int8_t(read8(vaddr + uint32_t(slot)))) * scale;
            case 7: return float(int16_t(read16(vaddr + uint32_t(slot) * 2u))) * scale;
            default: return read_f32(vaddr + uint32_t(slot) * 4u);
        }
    }

    SWA_HOT float read_psq(uint32_t vaddr, uint32_t gqr, int slot) const {
        if (__builtin_expect((gqr & 0x00070000u) == 0u, 1)) return read_f32(vaddr + uint32_t(slot) * 4u);
        return read_psq_slow(vaddr, gqr, slot);
    }

    static float sat(float v, float lo, float hi) { return v != v ? 0.0f : (v < lo ? lo : (v > hi ? hi : v)); }

    [[gnu::noinline]] void write_psq_slow(uint32_t vaddr, uint32_t gqr, int slot, float v) {
        const uint32_t st_type = gqr & 7u;
        const float scale = kPow2[32 + gqr_scale(gqr >> 8)];  // quantize: value * 2^scale
        switch (st_type) {
            // Quantized stores saturate to the integer type's range (Broadway behavior)
            case 4: write8(vaddr + uint32_t(slot), uint8_t(sat(v * scale, 0.0f, 255.0f))); break;
            case 5: write16(vaddr + uint32_t(slot) * 2u, uint16_t(sat(v * scale, 0.0f, 65535.0f))); break;
            case 6: write8(vaddr + uint32_t(slot), uint8_t(int8_t(sat(v * scale, -128.0f, 127.0f)))); break;
            case 7: write16(vaddr + uint32_t(slot) * 2u, uint16_t(int16_t(sat(v * scale, -32768.0f, 32767.0f)))); break;
            default: write_f32(vaddr + uint32_t(slot) * 4u, v); break;
        }
    }

    SWA_HOT void write_psq(uint32_t vaddr, uint32_t gqr, int slot, float v) {
        if (__builtin_expect((gqr & 7u) == 0u, 1)) {
            write_f32(vaddr + uint32_t(slot) * 4u, v);
            return;
        }
        write_psq_slow(vaddr, gqr, slot, v);
    }

private:
    // Hardware side effects of MMIO register writes (registers are otherwise plain storage)
    static void mmio_post_write32(uint32_t vaddr, uint8_t* p) {
        const uint32_t reg = vaddr & 0x00FFFFFFu;
        // EXI channel 0..2 control register (0x680C + chan*0x14): transfers complete instantly
        if (reg >= 0x6800u && reg < 0x6800u + 3u * 0x14u && (reg - 0x6800u) % 0x14u == 0x0Cu) {
            p[3] &= uint8_t(~1u);  // clear TSTART
        }
    }

    uint8_t* base_ = nullptr;
    uint8_t* m1_ = nullptr;
    uint8_t* m2_ = nullptr;
    uint8_t* mmio1_ = nullptr;
    uint8_t* mmio2_ = nullptr;
#ifdef _WIN32
    HANDLE map1_ = nullptr;
    HANDLE map2_ = nullptr;
#else
    int memfd1_ = -1;
    int memfd2_ = -1;
#endif
};

}  // namespace swa
