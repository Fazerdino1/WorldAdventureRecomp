#pragma once

#include <cmath>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace swa {

// Bit-exact single<->double conversions: Broadway keeps SNaN payloads when data (often non-float
// struct contents) moves through FPRs, while x86 cvtss2sd/cvtsd2ss would set the quiet bit.
inline double f32_to_f64(float f) {
    const uint32_t b = std::bit_cast<uint32_t>(f);
    if ((b & 0x7F800000u) == 0x7F800000u && (b & 0x7FFFFFu))
        return std::bit_cast<double>((uint64_t(b >> 31) << 63) | 0x7FF0000000000000ull | (uint64_t(b & 0x7FFFFFu) << 29));
    if ((b & 0x7F800000u) == 0 && (b & 0x7FFFFFu)) {  // denormal: widen exactly, DAZ would zero it
        const uint32_t m = b & 0x7FFFFFu;
        const int p = 31 - std::countl_zero(m);
        return std::bit_cast<double>((uint64_t(b >> 31) << 63) | (uint64_t(p + 874) << 52) | ((uint64_t(m) << (52 - p)) & 0xFFFFFFFFFFFFFull));
    }
    return double(f);
}
inline float f64_to_f32(double d) {
    if (d != d) {
        const uint64_t u = std::bit_cast<uint64_t>(d);
        return std::bit_cast<float>(uint32_t(u >> 63 << 31) | 0x7F800000u | uint32_t((u >> 29) & 0x7FFFFFu));
    }
    return float(d);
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

    WiiMemory() : mem1_(MEM1_SIZE, 0), mem2_(MEM2_SIZE, 0),
                  mmio1_(MMIO1_SIZE, 0), mmio2_(MMIO2_SIZE, 0) {}

    uint8_t* translate(uint32_t vaddr, uint32_t size = 1) {
        if (vaddr >= MEM1_BASE && (vaddr - MEM1_BASE) + size <= MEM1_SIZE) {
            return mem1_.data() + (vaddr - MEM1_BASE);
        }
        if (vaddr >= MEM2_BASE && (vaddr - MEM2_BASE) + size <= MEM2_SIZE) {
            return mem2_.data() + (vaddr - MEM2_BASE);
        }
        if (vaddr >= MMIO1_BASE && (vaddr - MMIO1_BASE) + size <= MMIO1_SIZE) {
            return mmio1_.data() + (vaddr - MMIO1_BASE);
        }
        // Uncached mirrors: 0xC0000000 -> MEM1, 0xD0000000 -> MEM2
        if (vaddr >= UNCACHED1_BASE && (vaddr - UNCACHED1_BASE) + size <= MEM1_SIZE) {
            return mem1_.data() + (vaddr - UNCACHED1_BASE);
        }
        if (vaddr >= UNCACHED2_BASE && (vaddr - UNCACHED2_BASE) + size <= MEM2_SIZE) {
            return mem2_.data() + (vaddr - UNCACHED2_BASE);
        }
        if (vaddr >= MMIO2_BASE && (vaddr - MMIO2_BASE) + size <= MMIO2_SIZE) {
            return mmio2_.data() + (vaddr - MMIO2_BASE);
        }
        return nullptr;
    }

    const uint8_t* translate(uint32_t vaddr, uint32_t size = 1) const {
        if (vaddr >= MEM1_BASE && (vaddr - MEM1_BASE) + size <= MEM1_SIZE) {
            return mem1_.data() + (vaddr - MEM1_BASE);
        }
        if (vaddr >= MEM2_BASE && (vaddr - MEM2_BASE) + size <= MEM2_SIZE) {
            return mem2_.data() + (vaddr - MEM2_BASE);
        }
        if (vaddr >= MMIO1_BASE && (vaddr - MMIO1_BASE) + size <= MMIO1_SIZE) {
            return mmio1_.data() + (vaddr - MMIO1_BASE);
        }
        // Uncached mirrors: 0xC0000000 -> MEM1, 0xD0000000 -> MEM2
        if (vaddr >= UNCACHED1_BASE && (vaddr - UNCACHED1_BASE) + size <= MEM1_SIZE) {
            return mem1_.data() + (vaddr - UNCACHED1_BASE);
        }
        if (vaddr >= UNCACHED2_BASE && (vaddr - UNCACHED2_BASE) + size <= MEM2_SIZE) {
            return mem2_.data() + (vaddr - UNCACHED2_BASE);
        }
        if (vaddr >= MMIO2_BASE && (vaddr - MMIO2_BASE) + size <= MMIO2_SIZE) {
            return mmio2_.data() + (vaddr - MMIO2_BASE);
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

    uint8_t read8(uint32_t vaddr) const {
        const uint8_t* p = translate(vaddr, 1);
        if (!p) throw_oob("read8", vaddr);
        return p[0];
    }

    uint16_t read16(uint32_t vaddr) const {
        const uint8_t* p = translate(vaddr, 2);
        if (!p) throw_oob("read16", vaddr);
        return (uint16_t(p[0]) << 8) | uint16_t(p[1]);
    }

    uint32_t read32(uint32_t vaddr) const {
        const uint8_t* p = translate(vaddr, 4);
        if (!p) throw_oob("read32", vaddr);
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
               (uint32_t(p[2]) << 8) | uint32_t(p[3]);
    }

    void write8(uint32_t vaddr, uint8_t val) {
        if ((vaddr & ~31u) == kGatherPipe && pipe_hook) return pipe_hook(*this, val, 1);
        uint8_t* p = translate(vaddr, 1);
        if (!p) throw_oob("write8", vaddr);
        p[0] = val;
    }

    void write16(uint32_t vaddr, uint16_t val) {
        if ((vaddr & ~31u) == kGatherPipe && pipe_hook) return pipe_hook(*this, val, 2);
        uint8_t* p = translate(vaddr, 2);
        if (!p) throw_oob("write16", vaddr);
        p[0] = uint8_t((val >> 8) & 0xFF);
        p[1] = uint8_t(val & 0xFF);
    }

    void write32(uint32_t vaddr, uint32_t val) {
        if ((vaddr & ~31u) == kGatherPipe && pipe_hook) return pipe_hook(*this, val, 4);
        uint8_t* p = translate(vaddr, 4);
        if (!p) throw_oob("write32", vaddr);
        p[0] = uint8_t((val >> 24) & 0xFF);
        p[1] = uint8_t((val >> 16) & 0xFF);
        p[2] = uint8_t((val >> 8) & 0xFF);
        p[3] = uint8_t(val & 0xFF);
        if (vaddr >= MMIO1_BASE) mmio_post_write32(vaddr, p);
    }

    uint64_t read64(uint32_t vaddr) const {
        return (uint64_t(read32(vaddr)) << 32) | uint64_t(read32(vaddr + 4));
    }

    void write64(uint32_t vaddr, uint64_t val) {
        write32(vaddr, uint32_t(val >> 32));
        write32(vaddr + 4, uint32_t(val & 0xFFFFFFFFu));
    }

    float read_f32(uint32_t vaddr) const { return std::bit_cast<float>(read32(vaddr)); }
    void write_f32(uint32_t vaddr, float v) { write32(vaddr, std::bit_cast<uint32_t>(v)); }
    double read_f64(uint32_t vaddr) const { return std::bit_cast<double>(read64(vaddr)); }
    void write_f64(uint32_t vaddr, double v) { write64(vaddr, std::bit_cast<uint64_t>(v)); }

    // GQR scale fields are 6-bit two's complement (-32..31)
    static int gqr_scale(uint32_t field) {
        const int v = int(field & 0x3Fu);
        return v >= 32 ? v - 64 : v;
    }

    float read_psq(uint32_t vaddr, uint32_t gqr, int slot) const {
        const uint32_t ld_type = (gqr >> 16) & 7u;
        const float scale = std::ldexp(1.0f, -gqr_scale(gqr >> 24));  // dequantize: value * 2^-scale
        switch (ld_type) {
            case 0: return read_f32(vaddr + uint32_t(slot) * 4u);
            case 4: return float(read8(vaddr + uint32_t(slot))) * scale;
            case 5: return float(read16(vaddr + uint32_t(slot) * 2u)) * scale;
            case 6: return float(int8_t(read8(vaddr + uint32_t(slot)))) * scale;
            case 7: return float(int16_t(read16(vaddr + uint32_t(slot) * 2u))) * scale;
            default: return read_f32(vaddr + uint32_t(slot) * 4u);
        }
    }

    static float sat(float v, float lo, float hi) { return v != v ? 0.0f : (v < lo ? lo : (v > hi ? hi : v)); }

    void write_psq(uint32_t vaddr, uint32_t gqr, int slot, float v) {
        const uint32_t st_type = gqr & 7u;
        const float scale = std::ldexp(1.0f, gqr_scale(gqr >> 8));  // quantize: value * 2^scale
        switch (st_type) {
            case 0: write_f32(vaddr + uint32_t(slot) * 4u, v); break;
            // Quantized stores saturate to the integer type's range (Broadway behavior)
            case 4: write8(vaddr + uint32_t(slot), uint8_t(sat(v * scale, 0.0f, 255.0f))); break;
            case 5: write16(vaddr + uint32_t(slot) * 2u, uint16_t(sat(v * scale, 0.0f, 65535.0f))); break;
            case 6: write8(vaddr + uint32_t(slot), uint8_t(int8_t(sat(v * scale, -128.0f, 127.0f)))); break;
            case 7: write16(vaddr + uint32_t(slot) * 2u, uint16_t(int16_t(sat(v * scale, -32768.0f, 32767.0f)))); break;
            default: write_f32(vaddr + uint32_t(slot) * 4u, v); break;
        }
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

    std::vector<uint8_t> mem1_;
    std::vector<uint8_t> mem2_;
    std::vector<uint8_t> mmio1_;
    std::vector<uint8_t> mmio2_;
};

}  // namespace swa
