#include "ax_hle.hpp"

#include "dynlib.hpp"
#include "gfx_config.hpp"
#include "gx_gl.hpp"
#include "os_sched.hpp"
#include "sdk_hle.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace swa {

namespace {

// AX (RVL SDK) layout in this build
constexpr uint32_t kAXOutNewFrame = 0x8040456Cu;
constexpr uint32_t kAXDSPResumeCallback = 0x80404888u;  // marks the DSP ready for the next frame
constexpr uint32_t kPBArray = 0x807B86C0u;              // DSP-side AXPB[96]
constexpr uint32_t kNumVoices = 96u;
constexpr uint32_t kPBSize = 0x140u;
constexpr uint32_t kSamplesPerFrame = 96u;              // 3 ms at 32 kHz

// AXPB (Wii) field offsets
constexpr uint32_t PB_RUNNING = 0x10, PB_IS_STREAM = 0x12, PB_MIX_MAIN_L = 0x14, PB_MIX_MAIN_R = 0x18;
constexpr uint32_t PB_VOL = 0x6A, PB_VOL_DELTA = 0x6C;
constexpr uint32_t PB_LOOPING = 0x6E, PB_FORMAT = 0x70, PB_LOOP_ADDR = 0x72, PB_END_ADDR = 0x76, PB_CUR_ADDR = 0x7A;
constexpr uint32_t PB_COEFS = 0x7E, PB_PRED_SCALE = 0xA0, PB_YN1 = 0xA2, PB_YN2 = 0xA4;
constexpr uint32_t PB_RATIO = 0xA6, PB_FRAC = 0xAA, PB_LAST_SAMPLES = 0xAC;
constexpr uint32_t PB_LOOP_PRED_SCALE = 0xB4, PB_LOOP_YN1 = 0xB6, PB_LOOP_YN2 = 0xB8;
constexpr uint16_t FMT_ADPCM = 0x00, FMT_PCM16 = 0x0A, FMT_PCM8 = 0x19;

RecompFunc g_lifted_new_frame = nullptr;

inline uint16_t be16(const uint8_t* p) {
    uint16_t v;
    std::memcpy(&v, p, 2);
    return __builtin_bswap16(v);
}
inline uint32_t be32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return __builtin_bswap32(v);
}
inline void put_be16(uint8_t* p, uint16_t v) {
    const uint16_t b = __builtin_bswap16(v);
    std::memcpy(p, &b, 2);
}
inline void put_be32(uint8_t* p, uint32_t v) {
    const uint32_t b = __builtin_bswap32(v);
    std::memcpy(p, &b, 4);
}
inline uint32_t rd32h(WiiMemory& m, uint32_t a) { return (uint32_t(m.read16(a)) << 16) | m.read16(a + 2); }
inline void wr32h(WiiMemory& m, uint32_t a, uint32_t v) {
    m.write16(a, uint16_t(v >> 16));
    m.write16(a + 2, uint16_t(v));
}
inline uint32_t to_virtual(uint32_t phys_byte) { return (phys_byte & 0x3FFFFFFFu) | 0x80000000u; }

// --- SDL audio output (dlopen'ed, queue based) ---------------------------------------------------
struct SdlAudioSpec {
    int freq;
    uint16_t format;
    uint8_t channels;
    uint8_t silence;
    uint16_t samples;
    uint16_t padding;
    uint32_t size;
    void* callback;
    void* userdata;
};
constexpr uint32_t kAudioBatchFrames = 4u;  // 4 * 96 = 384 stereo samples (12 ms, < 512-sample SDL period)
struct Audio {
    bool tried = false;
    uint32_t dev = 0;
    int (*QueueAudio)(uint32_t, const void*, uint32_t) = nullptr;
    uint32_t (*GetQueuedAudioSize)(uint32_t) = nullptr;
    std::array<int16_t, kSamplesPerFrame * 2u * kAudioBatchFrames> batch{};
    uint32_t batch_samples = 0;
} g_audio;

void audio_init() {
    g_audio.tried = true;
    if (const char* e = std::getenv("SWA_NO_AUDIO"); e && e[0] == '1') return;
    static swa::DynLib s_lib;
    if (!s_lib.open_sdl2()) return;
    auto init_sub = s_lib.sym<int (*)(uint32_t)>("SDL_InitSubSystem");
    auto open_dev = s_lib.sym<uint32_t (*)(const char*, int, const SdlAudioSpec*, SdlAudioSpec*, int)>("SDL_OpenAudioDevice");
    auto pause = s_lib.sym<void (*)(uint32_t, int)>("SDL_PauseAudioDevice");
    g_audio.QueueAudio = s_lib.sym<int (*)(uint32_t, const void*, uint32_t)>("SDL_QueueAudio");
    g_audio.GetQueuedAudioSize = s_lib.sym<uint32_t (*)(uint32_t)>("SDL_GetQueuedAudioSize");
    if (!init_sub || !open_dev || !pause || !g_audio.QueueAudio || !g_audio.GetQueuedAudioSize) return;
#ifdef _WIN32
    _putenv_s("SDL_NO_SIGNAL_HANDLERS", "1");
#else
    setenv("SDL_NO_SIGNAL_HANDLERS", "1", 1);
#endif
    if (init_sub(0x10u) != 0) return;  // SDL_INIT_AUDIO
    SdlAudioSpec want{};
    want.freq = 32000;
    want.format = 0x8010;  // AUDIO_S16LSB
    want.channels = 2;
    want.samples = 512;
    SdlAudioSpec have{};
    g_audio.dev = open_dev(nullptr, 0, &want, &have, 0);
    if (g_audio.dev) {
        pause(g_audio.dev, 0);
        std::cout << "[AX] audio output 32 kHz stereo\n";
    }
}

void audio_push(const int16_t* stereo, uint32_t count) {
    if (!g_audio.tried) audio_init();
    if (!g_audio.dev || gxgl::turbo_speed() > 1) {
        g_audio.batch_samples = 0;
        return;  // muted while fast-forwarding
    }
    std::memcpy(g_audio.batch.data() + g_audio.batch_samples, stereo, count * sizeof(int16_t));
    g_audio.batch_samples += count;
    if (g_audio.batch_samples < g_audio.batch.size()) return;
    const uint32_t n = g_audio.batch_samples;
    g_audio.batch_samples = 0;
    // Keep latency bounded (~100 ms): drop batch if the host consumes slower than the game produces
    if (g_audio.GetQueuedAudioSize(g_audio.dev) > 32000u * 4u / 10u) return;
    g_audio.QueueAudio(g_audio.dev, g_audio.batch.data(), n * sizeof(int16_t));
}

// --- Voice processing (what the AX DSP ucode does for one frame) ---------------------------------

struct Voice {
    WiiMemory& m;
    uint32_t pb;
    uint16_t format;
    uint32_t cur, end, loop;
    bool looping, stream;
    bool running = true;
    uint16_t ps = 0;
    int16_t yn1 = 0, yn2 = 0;
    int16_t coefs[16]{};
    int32_t c1 = 0, c2 = 0, scale = 1;
    const uint8_t* raw = nullptr;
    uint32_t raw_base = 0, raw_end = 0;

    [[gnu::always_inline]] inline void refresh_ps() {
        const int32_t pred = (ps >> 4) & 7;
        scale = 1 << (ps & 15);
        c1 = coefs[pred * 2];
        c2 = coefs[pred * 2 + 1];
    }

    void init_cache(const uint8_t* pb_ptr) {
        if (format == FMT_ADPCM) {
            if (const uint8_t* cp = pb_ptr ? (pb_ptr + PB_COEFS) : m.translate(pb + PB_COEFS, 32)) {
                for (int i = 0; i < 16; ++i) {
                    coefs[i] = int16_t(be16(cp + i * 2));
                }
            } else {
                for (int i = 0; i < 16; ++i) coefs[i] = int16_t(m.read16(pb + PB_COEFS + uint32_t(i) * 2u));
            }
            refresh_ps();
        }
        const uint32_t lo_addr = looping && loop < cur ? loop : cur;
        const uint32_t hi_addr = end;
        const uint32_t shift = (format == FMT_ADPCM) ? 1u : 0u;
        const uint32_t mult = (format == FMT_PCM16) ? 2u : 1u;
        const uint32_t lo_byte = (lo_addr >> shift) * mult;
        const uint32_t hi_byte = ((hi_addr >> shift) + 1u) * mult;
        if (hi_byte >= lo_byte) {
            const uint32_t va = to_virtual(lo_byte);
            if (const uint8_t* p = m.translate(va, hi_byte - lo_byte)) {
                raw = p;
                raw_base = lo_byte;
                raw_end = hi_byte;
            }
        }
    }

    [[gnu::always_inline]] inline uint8_t read_u8(uint32_t phys_byte) const {
        if (__builtin_expect(raw != nullptr && phys_byte >= raw_base && phys_byte < raw_end, 1))
            return raw[phys_byte - raw_base];
        return m.read8(to_virtual(phys_byte));
    }

    [[gnu::always_inline]] inline int16_t read_s16(uint32_t phys_byte) const {
        if (__builtin_expect(raw != nullptr && phys_byte >= raw_base && phys_byte + 1u < raw_end, 1))
            return int16_t(be16(raw + (phys_byte - raw_base)));
        return int16_t(m.read16(to_virtual(phys_byte)));
    }

    [[gnu::always_inline]] inline void advance_cursor() {
        if (__builtin_expect(cur < end, 1)) {
            ++cur;
            return;
        }
        if (looping) {
            cur = loop;
            if (format == FMT_ADPCM && !stream) {
                ps = m.read16(pb + PB_LOOP_PRED_SCALE);
                yn1 = int16_t(m.read16(pb + PB_LOOP_YN1));
                yn2 = int16_t(m.read16(pb + PB_LOOP_YN2));
                refresh_ps();
            }
        } else {
            running = false;
            cur = end;
        }
    }

    [[gnu::always_inline]] inline int16_t next_adpcm() {
        if (__builtin_expect((cur & 15u) == 0u, 0)) {
            ps = read_u8(cur >> 1);
            cur += 2;
            refresh_ps();
        }
        const uint8_t byte = read_u8(cur >> 1);
        int32_t nib = (cur & 1u) ? (byte & 15) : (byte >> 4);
        if (nib >= 8) nib -= 16;
        int32_t s = ((scale * nib) << 11) + 1024 + c1 * yn1 + c2 * yn2;
        s >>= 11;
        s = std::clamp(s, -32768, 32767);
        yn2 = yn1;
        yn1 = int16_t(s);
        advance_cursor();
        return int16_t(s);
    }

    [[gnu::always_inline]] inline int16_t next_pcm16() {
        const int16_t s = read_s16(cur * 2u);
        advance_cursor();
        return s;
    }

    [[gnu::always_inline]] inline int16_t next_pcm8() {
        const int16_t s = int16_t(int32_t(int8_t(read_u8(cur))) << 8);
        advance_cursor();
        return s;
    }
};

[[gnu::hot]] void dsp_frame(WiiMemory& mem) {
    std::array<int32_t, kSamplesPerFrame> mix_l{};
    std::array<int32_t, kSamplesPerFrame> mix_r{};
    const int32_t master_q = std::clamp(gfx::vol_master_atomic(), 0, 100);
    const int32_t music_gain = (master_q * std::clamp(gfx::vol_music_atomic(), 0, 100)) / 100;
    const int32_t sfx_gain = (master_q * std::clamp(gfx::vol_sfx_atomic(), 0, 100)) / 100;
    uint8_t* const pb_base = mem.translate(kPBArray, kNumVoices * kPBSize);
    for (uint32_t v = 0; v < kNumVoices; ++v) {
        const uint32_t pb = kPBArray + v * kPBSize;
        uint8_t* const pb_ptr = pb_base ? (pb_base + v * kPBSize) : nullptr;
        const uint16_t is_run = pb_ptr ? be16(pb_ptr + PB_RUNNING) : mem.read16(pb + PB_RUNNING);
        if (is_run != 1) continue;
        const uint16_t fmt = pb_ptr ? be16(pb_ptr + PB_FORMAT) : mem.read16(pb + PB_FORMAT);
        if (fmt != FMT_ADPCM && fmt != FMT_PCM16 && fmt != FMT_PCM8) continue;
        Voice voice{mem, pb, fmt,
                    pb_ptr ? be32(pb_ptr + PB_CUR_ADDR) : rd32h(mem, pb + PB_CUR_ADDR),
                    pb_ptr ? be32(pb_ptr + PB_END_ADDR) : rd32h(mem, pb + PB_END_ADDR),
                    pb_ptr ? be32(pb_ptr + PB_LOOP_ADDR) : rd32h(mem, pb + PB_LOOP_ADDR),
                    (pb_ptr ? be16(pb_ptr + PB_LOOPING) : mem.read16(pb + PB_LOOPING)) != 0,
                    (pb_ptr ? be16(pb_ptr + PB_IS_STREAM) : mem.read16(pb + PB_IS_STREAM)) != 0};
        voice.ps = pb_ptr ? be16(pb_ptr + PB_PRED_SCALE) : mem.read16(pb + PB_PRED_SCALE);
        voice.yn1 = int16_t(pb_ptr ? be16(pb_ptr + PB_YN1) : mem.read16(pb + PB_YN1));
        voice.yn2 = int16_t(pb_ptr ? be16(pb_ptr + PB_YN2) : mem.read16(pb + PB_YN2));
        voice.init_cache(pb_ptr);
        const uint32_t ratio = pb_ptr ? be32(pb_ptr + PB_RATIO) : rd32h(mem, pb + PB_RATIO);
        uint32_t frac = pb_ptr ? be16(pb_ptr + PB_FRAC) : mem.read16(pb + PB_FRAC);
        int16_t last = int16_t(pb_ptr ? be16(pb_ptr + PB_LAST_SAMPLES + 6) : mem.read16(pb + PB_LAST_SAMPLES + 6));
        uint32_t vol = pb_ptr ? be16(pb_ptr + PB_VOL) : mem.read16(pb + PB_VOL);
        const int16_t vol_delta = int16_t(pb_ptr ? be16(pb_ptr + PB_VOL_DELTA) : mem.read16(pb + PB_VOL_DELTA));
        const bool is_music = voice.stream || (voice.format == FMT_PCM16);
        const int32_t vgain = is_music ? music_gain : sfx_gain;
        const int32_t main_l = (int32_t(pb_ptr ? be16(pb_ptr + PB_MIX_MAIN_L) : mem.read16(pb + PB_MIX_MAIN_L)) * vgain) / 100;
        const int32_t main_r = (int32_t(pb_ptr ? be16(pb_ptr + PB_MIX_MAIN_R) : mem.read16(pb + PB_MIX_MAIN_R)) * vgain) / 100;
        const auto run_fmt = [&](auto&& next_fn) {
            for (uint32_t i = 0; i < kSamplesPerFrame && voice.running; ++i) {
                frac += ratio;
                while (frac >= 0x10000u && voice.running) {
                    frac -= 0x10000u;
                    last = next_fn();
                }
                const int32_t s = (int32_t(last) * int32_t(vol)) >> 15;
                mix_l[i] += int32_t((int64_t(s) * main_l) >> 15);
                mix_r[i] += int32_t((int64_t(s) * main_r) >> 15);
                vol = uint32_t(std::clamp<int32_t>(int32_t(vol) + vol_delta, 0, 0xFFFF));
            }
        };
        if (voice.format == FMT_ADPCM) run_fmt([&] { return voice.next_adpcm(); });
        else if (voice.format == FMT_PCM16) run_fmt([&] { return voice.next_pcm16(); });
        else run_fmt([&] { return voice.next_pcm8(); });
        if (pb_ptr) {
            put_be32(pb_ptr + PB_CUR_ADDR, voice.cur);
            put_be16(pb_ptr + PB_FRAC, uint16_t(frac));
            put_be16(pb_ptr + PB_LAST_SAMPLES + 6, uint16_t(last));
            put_be16(pb_ptr + PB_PRED_SCALE, voice.ps);
            put_be16(pb_ptr + PB_YN1, uint16_t(voice.yn1));
            put_be16(pb_ptr + PB_YN2, uint16_t(voice.yn2));
            put_be16(pb_ptr + PB_VOL, uint16_t(vol));
            if (!voice.running) put_be16(pb_ptr + PB_RUNNING, 0);
        } else {
            wr32h(mem, pb + PB_CUR_ADDR, voice.cur);
            mem.write16(pb + PB_FRAC, uint16_t(frac));
            mem.write16(pb + PB_LAST_SAMPLES + 6, uint16_t(last));
            mem.write16(pb + PB_PRED_SCALE, voice.ps);
            mem.write16(pb + PB_YN1, uint16_t(voice.yn1));
            mem.write16(pb + PB_YN2, uint16_t(voice.yn2));
            mem.write16(pb + PB_VOL, uint16_t(vol));
            if (!voice.running) mem.write16(pb + PB_RUNNING, 0);
        }
    }
    std::array<int16_t, kSamplesPerFrame * 2> out;
    for (uint32_t i = 0; i < kSamplesPerFrame; ++i) {
        out[i * 2] = int16_t(std::clamp(mix_l[i], -32768, 32767));
        out[i * 2 + 1] = int16_t(std::clamp(mix_r[i], -32768, 32767));
    }
    audio_push(out.data(), uint32_t(out.size()));
}

void ax_dsp_resume_irq(PPCContext& ictx, WiiMemory& m, uint64_t) {
    swa_call(ictx, m, kAXDSPResumeCallback);
}

// __AXOutNewFrame: the lifted code syncs PBs and sends the command list; the "DSP" then renders
// the frame here and reports completion through the task's resume callback.
void hle_ax_out_new_frame(PPCContext& ctx, WiiMemory& mem) {
    g_lifted_new_frame(ctx, mem);
    dsp_frame(mem);
    sched_post_interrupt(&ax_dsp_resume_irq, 0);
}

}  // namespace

void ax_register_hle() {
    g_lifted_new_frame = swa_get_func(kAXOutNewFrame);
    swa_register_func(kAXOutNewFrame, &hle_ax_out_new_frame);
}

}  // namespace swa
