#pragma once

#include <array>
#include <cstdint>

namespace swa {

/// PowerPC Broadway/Gekko CPU register context for recompiled functions.
struct PPCContext {
    std::array<uint32_t, 32> r{};
    std::array<uint8_t, 8> cr{};  // bit 3=LT(8), 2=GT(4), 1=EQ(2), 0=SO(1)
    uint32_t lr = 0;
    uint32_t ctr = 0;
    uint32_t xer = 0;
    uint32_t msr = 0;
    uint32_t fpscr = 0;
    std::array<uint32_t, 8> gqr{};  // Graphics Quantization Registers (SPR 912..919)
    std::array<double, 32> f{};
    std::array<float, 32> ps1{};  // Paired-single upper slot (ps0 stored as float(f[i]))

    uint32_t get_cr() const {
        uint32_t v = 0;
        for (int i = 0; i < 8; ++i) v |= (uint32_t(cr[i] & 0xF) << (28 - i * 4));
        return v;
    }

    void set_cr(uint32_t v) {
        for (int i = 0; i < 8; ++i) cr[i] = uint8_t((v >> (28 - i * 4)) & 0xF);
    }

    void set_cr0(int32_t val) {
        uint8_t bits = (xer >> 31) & 1;
        if (val < 0) bits |= 8;
        else if (val > 0) bits |= 4;
        else bits |= 2;
        cr[0] = bits;
    }

    void cmp_s(uint32_t crf, int32_t a, int32_t b) {
        uint8_t bits = (xer >> 31) & 1;
        if (a < b) bits |= 8;
        else if (a > b) bits |= 4;
        else bits |= 2;
        cr[crf & 7] = bits;
    }

    void cmp_u(uint32_t crf, uint32_t a, uint32_t b) {
        uint8_t bits = (xer >> 31) & 1;
        if (a < b) bits |= 8;
        else if (a > b) bits |= 4;
        else bits |= 2;
        cr[crf & 7] = bits;
    }

    void cmp_f(uint32_t crf, double a, double b) {
        uint8_t bits = 0;
        if (a < b) bits = 8;
        else if (a > b) bits = 4;
        else if (a == b) bits = 2;
        else bits = 1;  // NaN / unordered
        cr[crf & 7] = bits;
    }
};

/// Reports the first floating-point instructions that produced a NaN (NaN-origin hunting).
void swa_nan_hit(uint32_t pc, double value);

}  // namespace swa

// Broadway runs with FPSCR.NI=1 (set by OSInit via PPCSetFpNonIEEEMode): denormal results and
// inputs are treated as zero. The x86 equivalent is MXCSR FTZ|DAZ, per host thread running guest code.
#include <bit>
#include <xmmintrin.h>
inline void swa_enable_non_ieee_mode() { _mm_setcsr(_mm_getcsr() | 0x8040u); }

// Emitted by the lifter after FP arithmetic; disabled by default for maximum FP/I-cache speed
// (compile with -DSWA_ENABLE_NAN_LOG to enable SWA_NAN_LOG NaN-origin hunting).
#ifdef SWA_ENABLE_NAN_LOG
#define SWA_FCHK(pc, rd) \
    do { \
        if (__builtin_expect((std::bit_cast<uint64_t>(ctx.f[rd]) & 0x7FF0000000000000ull) == 0x7FF0000000000000ull, 0)) ::swa::swa_nan_hit((pc), ctx.f[rd]); \
    } while (0)
#else
#define SWA_FCHK(pc, rd) ((void)0)
#endif
