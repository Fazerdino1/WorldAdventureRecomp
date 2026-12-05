#include "ui_game_assets.hpp"

#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <unordered_map>

namespace swa::ui {

namespace {

std::mutex g_mutex;
std::string g_data_dir = "extracted/DATA";
std::unordered_map<std::string, std::vector<uint8_t>> g_archives;  // decompressed .onz, by path

uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

// Nintendo LZ77 type 0x11
bool lz11(const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
    if (in.size() < 4 || in[0] != 0x11) return false;
    size_t size = in[1] | in[2] << 8 | in[3] << 16, p = 4;
    if (size == 0) {
        if (in.size() < 8) return false;
        size = le32(&in[4]);
        p = 8;
    }
    out.clear();
    out.reserve(size);
    while (out.size() < size) {
        if (p >= in.size()) return false;
        const uint8_t flags = in[p++];
        for (int b = 0; b < 8 && out.size() < size; ++b) {
            if (!(flags & (0x80 >> b))) {
                if (p >= in.size()) return false;
                out.push_back(in[p++]);
                continue;
            }
            if (p + 1 >= in.size()) return false;
            const uint8_t b1 = in[p];
            size_t len, disp;
            if ((b1 >> 4) == 0) {
                if (p + 2 >= in.size()) return false;
                len = (size_t((b1 & 0xF) << 4) | (in[p + 1] >> 4)) + 0x11;
                disp = (size_t((in[p + 1] & 0xF) << 8) | in[p + 2]) + 1;
                p += 3;
            } else if ((b1 >> 4) == 1) {
                if (p + 3 >= in.size()) return false;
                len = (size_t((b1 & 0xF) << 12) | size_t(in[p + 1]) << 4 | (in[p + 2] >> 4)) + 0x111;
                disp = (size_t((in[p + 2] & 0xF) << 8) | in[p + 3]) + 1;
                p += 4;
            } else {
                len = size_t(b1 >> 4) + 1;
                disp = (size_t((b1 & 0xF) << 8) | in[p + 1]) + 1;
                p += 2;
            }
            if (disp > out.size()) return false;
            for (size_t i = 0; i < len && out.size() < size; ++i) out.push_back(out[out.size() - disp]);
        }
    }
    return true;
}

void rgb5a3(uint16_t v, uint8_t* o) {
    if (v & 0x8000) {
        const int r = (v >> 10) & 31, g = (v >> 5) & 31, b = v & 31;
        o[0] = uint8_t(r << 3 | r >> 2); o[1] = uint8_t(g << 3 | g >> 2); o[2] = uint8_t(b << 3 | b >> 2); o[3] = 255;
    } else {
        const int a = (v >> 12) & 7;
        o[0] = uint8_t(((v >> 8) & 15) * 17); o[1] = uint8_t(((v >> 4) & 15) * 17); o[2] = uint8_t((v & 15) * 17);
        o[3] = uint8_t(a << 5 | a << 2 | a >> 1);
    }
}
void rgb565(uint16_t v, uint8_t* o) {
    const int r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
    o[0] = uint8_t(r << 3 | r >> 2); o[1] = uint8_t(g << 2 | g >> 4); o[2] = uint8_t(b << 3 | b >> 2); o[3] = 255;
}
void ia8(uint16_t v, uint8_t* o) {
    o[0] = o[1] = o[2] = uint8_t(v & 255);
    o[3] = uint8_t(v >> 8);
}

// GVR texture (GCIX header, then GVRT): CI4 / CI8 with an internal palette, RGB565, RGB5A3
bool decode_gvr(const uint8_t* d, size_t n, GameImage& out) {
    size_t t = 0;
    while (t + 16 <= n && std::memcmp(d + t, "GVRT", 4) != 0) ++t;
    if (t + 16 > n) return false;
    const uint8_t pal_fmt = d[t + 10] >> 4, fmt = d[t + 11];
    const int w = be16(d + t + 12), h = be16(d + t + 14);
    size_t p = t + 16;
    uint8_t pal[256][4] = {};
    if (fmt == 8 || fmt == 9) {
        const int count = fmt == 8 ? 16 : 256;
        if (p + size_t(count) * 2 > n) return false;
        for (int i = 0; i < count; ++i) {
            const uint16_t v = be16(d + p + size_t(i) * 2);
            if (pal_fmt == 0) ia8(v, pal[i]);
            else if (pal_fmt == 1) rgb565(v, pal[i]);
            else rgb5a3(v, pal[i]);
        }
        p += size_t(count) * 2;
    } else if (fmt != 4 && fmt != 5) {
        return false;
    }
    const int bw = fmt == 8 ? 8 : (fmt == 9 ? 8 : 4), bh = fmt == 8 ? 8 : 4;
    const size_t block_bytes = 32;
    const size_t blocks = size_t((w + bw - 1) / bw) * size_t((h + bh - 1) / bh);
    if (p + blocks * block_bytes > n) return false;
    out.w = w;
    out.h = h;
    out.rgba.assign(size_t(w) * h * 4, 0);
    for (int by = 0; by < h; by += bh)
        for (int bx = 0; bx < w; bx += bw) {
            const uint8_t* blk = d + p;
            p += block_bytes;
            for (int y = 0; y < bh; ++y)
                for (int x = 0; x < bw; ++x) {
                    const int k = y * bw + x;
                    uint8_t px[4];
                    if (fmt == 8) std::memcpy(px, pal[(k & 1) ? (blk[k / 2] & 15) : (blk[k / 2] >> 4)], 4);
                    else if (fmt == 9) std::memcpy(px, pal[blk[k]], 4);
                    else if (fmt == 4) rgb565(be16(blk + k * 2), px);
                    else rgb5a3(be16(blk + k * 2), px);
                    if (bx + x < w && by + y < h) std::memcpy(&out.rgba[(size_t(by + y) * w + bx + x) * 4], px, 4);
                }
        }
    return true;
}

}  // namespace

void set_game_data_dir(const std::string& dir) {
    std::lock_guard lk(g_mutex);
    g_data_dir = dir;
}

bool load_game_image(const char* onz_path, const char* name, GameImage& out) {
    std::lock_guard lk(g_mutex);
    auto it = g_archives.find(onz_path);
    if (it == g_archives.end()) {
        std::vector<uint8_t> arc;
        const std::string path = g_data_dir + "/files/" + onz_path;
        std::ifstream f(path, std::ios::binary);
        const std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (!lz11(raw, arc)) {
            std::cerr << "[Menu] cannot read game file " << path << "\n";
            arc.clear();
        }
        it = g_archives.emplace(onz_path, std::move(arc)).first;
    }
    const std::vector<uint8_t>& a = it->second;
    // "one" archive: "one.8\0\0\0", then 64-byte entries (56-byte name, offset, size; little endian)
    if (a.size() < 8 || std::memcmp(a.data(), "one.", 4) != 0) return false;
    for (size_t e = 8; e + 64 <= a.size() && a[e] != 0; e += 64) {
        if (std::strncmp(reinterpret_cast<const char*>(&a[e]), name, 56) != 0) continue;
        const uint32_t off = le32(&a[e + 56]), size = le32(&a[e + 60]);
        if (size_t(off) + size > a.size()) return false;
        return decode_gvr(&a[off], size, out);
    }
    return false;
}

}  // namespace swa::ui
