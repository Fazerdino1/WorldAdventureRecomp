#include "ui_graphics_menu.hpp"

#include "freecam.hpp"
#include "gfx_config.hpp"
#include "gl_api.hpp"
#include "gx_gl.hpp"
#include "input_remap.hpp"
#include "ui_game_assets.hpp"
#include "ui_text.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H
#include <png.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace swa::ui {

namespace {

using glapi::gl;
using clk = std::chrono::steady_clock;

// ---------------------------------------------------------------------------------------------
// Drawing: one batch of quads, rounded boxes / glyphs / soft ribbons / game images decided per vertex

struct UiVertex {
    float x, y;    // window pixels, y down
    float lx, ly;  // position inside the shape (pixels from its center)
    float hw, hh;  // shape half size
    float radius, border;
    float fill[4];
    float bcol[4];
    float u, v;
    float kind;  // 0 box, 1 glyph, 3 game image
};

const char* kUiVs = R"(#version 430 core
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_local;
layout(location = 2) in vec2 a_half;
layout(location = 3) in vec2 a_shape;
layout(location = 4) in vec4 a_fill;
layout(location = 5) in vec4 a_bcol;
layout(location = 6) in vec2 a_uv;
layout(location = 7) in float a_kind;
uniform vec2 u_screen;
out vec2 v_local;
flat out vec2 v_half;
flat out vec2 v_shape;
out vec4 v_fill;
flat out vec4 v_bcol;
out vec2 v_uv;
flat out int v_kind;
void main() {
    gl_Position = vec4(a_pos.x / u_screen.x * 2.0 - 1.0, 1.0 - a_pos.y / u_screen.y * 2.0, 0.0, 1.0);
    v_local = a_local;
    v_half = a_half;
    v_shape = a_shape;
    v_fill = a_fill;
    v_bcol = a_bcol;
    v_uv = a_uv;
    v_kind = int(a_kind + 0.5);
}
)";

const char* kUiFs = R"(#version 430 core
in vec2 v_local;
flat in vec2 v_half;
flat in vec2 v_shape;
in vec4 v_fill;
flat in vec4 v_bcol;
in vec2 v_uv;
flat in int v_kind;
out vec4 frag;
uniform sampler2D u_font;
uniform sampler2D u_img;
float round_box(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + r;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}
void main() {
    if (v_kind == 1) {
        frag = vec4(v_fill.rgb, v_fill.a * texture(u_font, v_uv).r);
    } else if (v_kind == 3) {
        frag = v_fill * texture(u_img, v_uv);
    } else {
        float d = round_box(v_local, v_half, v_shape.x);
        float outer = clamp(0.5 - d, 0.0, 1.0);
        vec4 c = v_fill;
        if (v_shape.y > 0.0) c = mix(v_bcol, v_fill, clamp(0.5 - (d + v_shape.y), 0.0, 1.0));
        frag = vec4(c.rgb, c.a * outer);
    }
}
)";

struct Rgba {
    float r, g, b, a;
};
constexpr Rgba hex(uint32_t c, float a = 1.0f) {
    return {float((c >> 16) & 255) / 255.0f, float((c >> 8) & 255) / 255.0f, float(c & 255) / 255.0f, a};
}
Rgba lerp(Rgba a, Rgba b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}
Rgba fade(Rgba c, float a) { return {c.r, c.g, c.b, c.a * a}; }

// Colors measured on the game's Options screen
const Rgba kFrame = hex(0x00A5BB);                                // sub-window outline
const Rgba kWinTop = hex(0x00090F), kWinBottom = hex(0x002737);   // sub-window background
const Rgba kUnderline = hex(0x00B5CE), kUnderline2 = hex(0x00727D);
const Rgba kTitleBlock = hex(0x7F8687), kTitle = hex(0xF4F5F5);
const Rgba kButtonBorder = hex(0x00B5B5), kButtonTop = hex(0x071A1D), kButtonBottom = hex(0x0F323D);
const Rgba kSelTop = hex(0x147584), kSelBottom = hex(0x1E8898), kSelShine = hex(0x4AC8DE);
const Rgba kBracket = hex(0x07EDD3);
const Rgba kLabelTop = hex(0xA9D3EA), kLabelMid = hex(0x4A84A0), kLabelBottom = hex(0x7DB9D2);
const Rgba kLabelSelTop = hex(0xF2FDFF), kLabelSelMid = hex(0x63BCD0), kLabelSelBottom = hex(0xC6F2FC);
const Rgba kLabelOutline = hex(0x002131);
const Rgba kHelpText = hex(0xCFEFF7), kLocked = hex(0x6F8790), kWarn = hex(0xFFD24A), kWhite = hex(0xFFFFFF);

std::vector<UiVertex> g_verts;
GLuint g_prog = 0, g_vao = 0, g_vbo = 0;
GLint g_u_screen = -1, g_u_font = -1, g_u_img = -1;
bool g_gl_ready = false, g_gl_failed = false;
int g_scissor[4] = {0, 0, 0, 0};  // GL scissor rect of the batch (w = 0: none)

void push(float x, float y, float lx, float ly, float hw, float hh, float radius, float border, Rgba fill, Rgba bcol,
          float u, float v, float kind) {
    g_verts.push_back({x, y, lx, ly, hw, hh, radius, border, {fill.r, fill.g, fill.b, fill.a},
                       {bcol.r, bcol.g, bcol.b, bcol.a}, u, v, kind});
}

// Rounded box with a vertical gradient (top -> bottom); border = outline width (0 for none)
void box_v(float x, float y, float w, float h, float radius, Rgba top, Rgba bottom, float border = 0.0f,
           Rgba bcol = {}) {
    const float pad = 1.5f;  // room for the antialiased edge
    const float hw = w * 0.5f, hh = h * 0.5f, cx = x + hw, cy = y + hh;
    const auto corner = [&](float px, float py) {
        const Rgba f = lerp(top, bottom, (py - y) / std::max(h, 1.0f));
        push(px, py, px - cx, py - cy, hw, hh, std::min(radius, std::min(hw, hh)), border, f, bcol, 0, 0, 0);
    };
    const float x0 = x - pad, y0 = y - pad, x1 = x + w + pad, y1 = y + h + pad;
    corner(x0, y0); corner(x1, y0); corner(x1, y1);
    corner(x0, y0); corner(x1, y1); corner(x0, y1);
}
void box(float x, float y, float w, float h, float radius, Rgba fill, float border = 0.0f, Rgba bcol = {}) {
    box_v(x, y, w, h, radius, fill, fill, border, bcol);
}

// Textured quad from the game image atlas (uv in [0,1]), modulated by col
void image(float x, float y, float w, float h, float u0, float v0, float u1, float v1, Rgba col) {
    push(x, y, 0, 0, 0, 0, 0, 0, col, {}, u0, v0, 3);
    push(x + w, y, 0, 0, 0, 0, 0, 0, col, {}, u1, v0, 3);
    push(x + w, y + h, 0, 0, 0, 0, 0, 0, col, {}, u1, v1, 3);
    push(x, y, 0, 0, 0, 0, 0, 0, col, {}, u0, v0, 3);
    push(x + w, y + h, 0, 0, 0, 0, 0, 0, col, {}, u1, v1, 3);
    push(x, y + h, 0, 0, 0, 0, 0, 0, col, {}, u0, v1, 3);
}

// ---------------------------------------------------------------------------------------------
// Font atlases (FreeType): every code point the translations use, from the font or its CJK fallback

struct Glyph {
    float u0, v0, u1, v1;
    int w, h, bx, by, adv;
};
struct Font {
    Font(const char* e, const char* p) : env(e), pattern(p) {}
    const char* env;      // variable naming a font file
    const char* pattern;  // fontconfig pattern otherwise
    std::unordered_map<uint32_t, Glyph> glyphs;
    GLuint tex = 0;
    int px = 0;  // pixel size the atlas was built at
    bool failed = false;
};
// The game's sub-window titles and help words: a plain rounded sans
Font g_sans{"SWA_UI_FONT", "Noto Sans:semibold"};
// The game's buttons and rows use an extended techno face (pre-rendered in its textures); a heavy wide sans
// stands in for it. SWA_UI_ENTRY_FONT picks another file (e.g. a techno font).
Font g_tech{"SWA_UI_ENTRY_FONT", "Red Hat Display:black"};
Font* g_cur = &g_sans;  // font of the text being batched (one atlas per draw call)

struct FontFile {
    std::string path;
    long index = 0;
};

FontFile match_font(const char* pattern) {
    const std::string cmd = std::string("fc-match -f '%{file}|%{index}' '") + pattern + "' 2>/dev/null";
    FontFile f;
    if (FILE* p = popen(cmd.c_str(), "r")) {
        char buf[600] = {};
        const size_t n = std::fread(buf, 1, sizeof(buf) - 1, p);
        pclose(p);
        const std::string s(buf, n);
        const size_t bar = s.rfind('|');
        if (bar != std::string::npos && bar > 0) {
            f.path = s.substr(0, bar);
            f.index = std::atol(s.c_str() + bar + 1);
        }
    }
    return f;
}

FontFile find_font(const Font& f) {
    if (const char* e = std::getenv(f.env)) return {e, 0};
    FontFile m = match_font(f.pattern);
    if (!m.path.empty()) return m;
    for (const char* p : {"/usr/share/fonts/google-noto/NotoSans-Bold.ttf",
                          "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
                          "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf",
                          "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Bold.ttf"})
        if (FILE* t = std::fopen(p, "rb")) {
            std::fclose(t);
            return {p, 0};
        }
    return {};
}

// Arrows and markers drawn as text
constexpr uint32_t kArrowL = 0x25C0, kArrowR = 0x25B6, kArrowU = 0x25B2, kArrowD = 0x25BC;

bool build_font(Font& f, int px) {
    if (f.failed) return false;
    if (f.tex && f.px == px) return true;
    static const FontFile cjk = [] {
        if (const char* e = std::getenv("SWA_UI_CJK_FONT")) return FontFile{e, 0};
        return match_font("Noto Sans CJK JP:bold");
    }();
    const FontFile file = find_font(f);
    FT_Library lib;
    if (file.path.empty() || FT_Init_FreeType(&lib) != 0) {
        std::cerr << "[Menu] no font found (set " << f.env << "=/path/font.ttf), text disabled\n";
        f.failed = true;
        return false;
    }
    FT_Face face = nullptr, fallback = nullptr;
    if (FT_New_Face(lib, file.path.c_str(), file.index, &face) != 0) {
        std::cerr << "[Menu] cannot load font " << file.path << "\n";
        FT_Done_FreeType(lib);
        f.failed = true;
        return false;
    }
    FT_Set_Pixel_Sizes(face, 0, FT_UInt(px));
    if (!cjk.path.empty() && FT_New_Face(lib, cjk.path.c_str(), cjk.index, &fallback) == 0)
        FT_Set_Pixel_Sizes(fallback, 0, FT_UInt(px));

    std::vector<uint32_t> cps = text_codepoints();
    for (uint32_t c : {kArrowL, kArrowR, kArrowU, kArrowD}) cps.push_back(c);
    const int aw = 2048;
    int x = 1, y = 1, row_h = 0, ah = 1;
    struct Bitmap {
        std::vector<uint8_t> px;
        int w, h, x, y;
    };
    std::vector<std::pair<uint32_t, Bitmap>> bitmaps;
    f.glyphs.clear();
    for (uint32_t c : cps) {
        FT_Face src = face;
        if (FT_Get_Char_Index(face, c) == 0) {
            if (!fallback || FT_Get_Char_Index(fallback, c) == 0) continue;
            src = fallback;
        }
        if (FT_Load_Char(src, c, FT_LOAD_RENDER) != 0) continue;
        const FT_GlyphSlot s = src->glyph;
        Glyph g{};
        g.w = int(s->bitmap.width);
        g.h = int(s->bitmap.rows);
        g.bx = s->bitmap_left;
        g.by = s->bitmap_top;
        g.adv = int(s->advance.x >> 6);
        if (x + g.w + 1 >= aw) {
            x = 1;
            y += row_h + 1;
            row_h = 0;
        }
        Bitmap b{std::vector<uint8_t>(size_t(g.w) * g.h), g.w, g.h, x, y};
        for (int r = 0; r < g.h; ++r)
            std::memcpy(&b.px[size_t(r) * g.w], s->bitmap.buffer + r * s->bitmap.pitch, size_t(g.w));
        x += g.w + 1;
        row_h = std::max(row_h, g.h);
        ah = y + row_h + 1;
        f.glyphs[c] = g;
        bitmaps.emplace_back(c, std::move(b));
    }
    if (fallback) FT_Done_Face(fallback);
    FT_Done_Face(face);
    FT_Done_FreeType(lib);
    std::vector<uint8_t> atlas(size_t(aw) * ah, 0);
    for (const auto& [c, b] : bitmaps) {
        for (int r = 0; r < b.h; ++r) std::memcpy(&atlas[size_t(b.y + r) * aw + b.x], &b.px[size_t(r) * b.w], size_t(b.w));
        Glyph& g = f.glyphs[c];
        g.u0 = float(b.x) / aw;
        g.v0 = float(b.y) / ah;
        g.u1 = float(b.x + b.w) / aw;
        g.v1 = float(b.y + b.h) / ah;
    }
    if (!f.tex) gl.GenTextures(1, &f.tex);
    gl.BindTexture(GL_TEXTURE_2D, f.tex);
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_R8, aw, ah, 0, GL_RED, GL_UNSIGNED_BYTE, atlas.data());
    gl.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl.GenerateMipmap(GL_TEXTURE_2D);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    f.px = px;
    return true;
}

// Next code point of a UTF-8 string (advances p)
uint32_t next_cp(const char*& p) {
    uint32_t c = static_cast<unsigned char>(*p++);
    const int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    c &= extra == 3 ? 0x07u : extra == 2 ? 0x0Fu : extra == 1 ? 0x1Fu : 0x7Fu;
    for (int i = 0; i < extra && (static_cast<unsigned char>(*p) & 0xC0) == 0x80; ++i)
        c = c << 6 | (static_cast<unsigned char>(*p++) & 0x3Fu);
    return c;
}

const Glyph* glyph(uint32_t c) {
    const auto it = g_cur->glyphs.find(c);
    return it == g_cur->glyphs.end() ? nullptr : &it->second;
}

bool has_glyph(uint32_t c) { return glyph(c) != nullptr; }

float text_width(const std::string& s, float size, float stretch = 1.0f) {
    if (!g_cur->px) return 0.0f;
    const float k = size / float(g_cur->px);
    float w = 0;
    for (const char* p = s.c_str(); *p;)
        if (const Glyph* g = glyph(next_cp(p))) w += float(g->adv) * k * stretch;
    return w;
}

// Text with its baseline at y, colored top -> mid -> bottom over the cap height (mid at its middle);
// stretch widens the glyphs.
void text_grad3(float x, float y, const std::string& s, float size, Rgba top, Rgba mid, Rgba bottom,
                float stretch = 1.0f) {
    if (!g_cur->px) return;
    const float k = size / float(g_cur->px), cap = size * 0.72f, ym = y - cap * 0.5f;
    const auto col = [&](float py) {
        return py < ym ? lerp(top, mid, (py - (y - cap)) / (cap * 0.5f)) : lerp(mid, bottom, (py - ym) / (cap * 0.5f));
    };
    const auto quad = [&](float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1) {
        const Rgba c0 = col(y0), c1 = col(y1);
        push(x0, y0, 0, 0, 0, 0, 0, 0, c0, {}, u0, v0, 1);
        push(x1, y0, 0, 0, 0, 0, 0, 0, c0, {}, u1, v0, 1);
        push(x1, y1, 0, 0, 0, 0, 0, 0, c1, {}, u1, v1, 1);
        push(x0, y0, 0, 0, 0, 0, 0, 0, c0, {}, u0, v0, 1);
        push(x1, y1, 0, 0, 0, 0, 0, 0, c1, {}, u1, v1, 1);
        push(x0, y1, 0, 0, 0, 0, 0, 0, c1, {}, u0, v1, 1);
    };
    for (const char* p = s.c_str(); *p;) {
        const Glyph* g = glyph(next_cp(p));
        if (!g) continue;
        if (g->w > 0 && g->h > 0) {
            const float x0 = x + float(g->bx) * k * stretch, y0 = y - float(g->by) * k;
            const float x1 = x0 + float(g->w) * k * stretch, y1 = y0 + float(g->h) * k;
            if (y0 < ym && y1 > ym) {  // split at the middle stop
                const float vm = g->v0 + (g->v1 - g->v0) * (ym - y0) / (y1 - y0);
                quad(x0, y0, x1, ym, g->u0, g->v0, g->u1, vm);
                quad(x0, ym, x1, y1, g->u0, vm, g->u1, g->v1);
            } else {
                quad(x0, y0, x1, y1, g->u0, g->v0, g->u1, g->v1);
            }
        }
        x += float(g->adv) * k * stretch;
    }
}

void text(float x, float y, const std::string& s, float size, Rgba col, float stretch = 1.0f) {
    text_grad3(x, y, s, size, col, col, col, stretch);
}

// Chrome label with a dark outline, like the game's button and row texts (outline: 12 offset copies)
void text_chrome(float x, float y, const std::string& s, float size, Rgba top, Rgba mid, Rgba bottom, Rgba outline,
                 float ow, float stretch) {
    for (int i = 0; i < 12; ++i) {
        const float a = float(i) * 6.2831853f / 12.0f;
        text(x + std::cos(a) * ow, y + std::sin(a) * ow, s, size, outline, stretch);
    }
    text_grad3(x, y, s, size, top, mid, bottom, stretch);
}

// ---------------------------------------------------------------------------------------------
// The game's help-bar words and icons (ui_option_key / ui_option_key02 of ui_option_wii.onz), packed in
// one atlas: key at x 0, key02 at x 256

GLuint g_img_tex = 0;
bool g_img_ok = false, g_img_tried = false;
constexpr float kImgW = 384.0f, kImgH = 128.0f;
GLuint g_pad_xbox_tex = 0, g_pad_ps_tex = 0;
int g_pad_xbox_w = 1, g_pad_xbox_h = 1, g_pad_ps_w = 1, g_pad_ps_h = 1;

GLuint load_ui_png(const char* path, int& out_w, int& out_h) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return 0;
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    png_infop info = png ? png_create_info_struct(png) : nullptr;
    if (!png || !info || setjmp(png_jmpbuf(png))) {
        if (png) png_destroy_read_struct(&png, &info, nullptr);
        std::fclose(f);
        return 0;
    }
    png_init_io(png, f);
    png_read_info(png, info);
    const int w = int(png_get_image_width(png, info));
    const int h = int(png_get_image_height(png, info));
    const png_byte ct = png_get_color_type(png, info);
    const png_byte bd = png_get_bit_depth(png, info);
    if (bd == 16) png_set_strip_16(png);
    if (ct == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (ct == PNG_COLOR_TYPE_GRAY && bd < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (ct == PNG_COLOR_TYPE_RGB || ct == PNG_COLOR_TYPE_GRAY || ct == PNG_COLOR_TYPE_PALETTE)
        png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
    if (ct == PNG_COLOR_TYPE_GRAY || ct == PNG_COLOR_TYPE_GRAY_ALPHA) png_set_gray_to_rgb(png);
    png_read_update_info(png, info);
    std::vector<uint8_t> rgba(size_t(w) * h * 4u);
    std::vector<png_bytep> rows{size_t(h)};
    for (int y = 0; y < h; ++y) rows[y] = rgba.data() + size_t(y) * w * 4u;
    png_read_image(png, rows.data());
    png_destroy_read_struct(&png, &info, nullptr);
    std::fclose(f);

    GLuint tex = 0;
    gl.GenTextures(1, &tex);
    gl.BindTexture(GL_TEXTURE_2D, tex);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    out_w = w;
    out_h = h;
    return tex;
}

void load_game_images() {
    if (g_img_tried) return;
    g_img_tried = true;
    GameImage key, key02;
    const char* arc = "one_wii/option/ui_option_wii.onz";
    if (!load_game_image(arc, "ui_option_key.gvr", key) || !load_game_image(arc, "ui_option_key02.gvr", key02) ||
        key.w != 256 || key.h != 128 || key02.w != 128 || key02.h != 128) {
        std::cerr << "[Menu] game help-bar textures unavailable, drawn as text\n";
        return;
    }
    std::vector<uint8_t> atlas(size_t(kImgW) * size_t(kImgH) * 4, 0);
    for (int y = 0; y < 128; ++y) {
        std::memcpy(&atlas[(size_t(y) * 384) * 4], &key.rgba[size_t(y) * 256 * 4], 256 * 4);
        std::memcpy(&atlas[(size_t(y) * 384 + 256) * 4], &key02.rgba[size_t(y) * 128 * 4], 128 * 4);
    }
    gl.GenTextures(1, &g_img_tex);
    gl.BindTexture(GL_TEXTURE_2D, g_img_tex);
    gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 384, 128, 0, GL_RGBA, GL_UNSIGNED_BYTE, atlas.data());
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    g_img_ok = true;
}

// Texel rectangle of the atlas drawn at (x, y top) with k pixels per texel
void game_sprite(float x, float y, int tx, int ty, int tw, int th, float k, Rgba col = kWhite) {
    image(x, y, float(tw) * k, float(th) * k, float(tx) / kImgW, float(ty) / kImgH, float(tx + tw) / kImgW,
          float(ty + th) / kImgH, col);
}

bool init_gl() {
    if (g_gl_ready || g_gl_failed) return g_gl_ready;
    g_prog = glapi::build_program("menu", kUiVs, kUiFs);
    if (!g_prog) {
        g_gl_failed = true;
        return false;
    }
    g_u_screen = gl.GetUniformLocation(g_prog, "u_screen");
    g_u_font = gl.GetUniformLocation(g_prog, "u_font");
    g_u_img = gl.GetUniformLocation(g_prog, "u_img");
    gl.GenVertexArrays(1, &g_vao);
    gl.BindVertexArray(g_vao);
    gl.GenBuffers(1, &g_vbo);
    gl.BindBuffer(GL_ARRAY_BUFFER, g_vbo);
    const GLsizei stride = sizeof(UiVertex);
    const auto attr = [&](GLuint i, GLint n, size_t off) {
        gl.EnableVertexAttribArray(i);
        gl.VertexAttribPointer(i, n, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void*>(off));
    };
    attr(0, 2, offsetof(UiVertex, x));
    attr(1, 2, offsetof(UiVertex, lx));
    attr(2, 2, offsetof(UiVertex, hw));
    attr(3, 2, offsetof(UiVertex, radius));
    attr(4, 4, offsetof(UiVertex, fill));
    attr(5, 4, offsetof(UiVertex, bcol));
    attr(6, 2, offsetof(UiVertex, u));
    attr(7, 1, offsetof(UiVertex, kind));
    load_game_images();
    g_pad_xbox_tex = load_ui_png("textures/ui_pad_xbox.png", g_pad_xbox_w, g_pad_xbox_h);
    g_pad_ps_tex = load_ui_png("textures/ui_pad_ps.png", g_pad_ps_w, g_pad_ps_h);
    if (!g_pad_xbox_tex) std::cerr << "[Menu] failed to load textures/ui_pad_xbox.png\n";
    if (!g_pad_ps_tex) std::cerr << "[Menu] failed to load textures/ui_pad_ps.png\n";
    g_gl_ready = true;
    return true;
}

void flush(int dw, int dh);

void draw_custom_tex(int dw, int dh, GLuint tex, float x, float y, float w, float h, float a) {
    if (!tex) return;
    flush(dw, dh);
    image(x, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, fade(kWhite, a));
    const GLuint keep = g_img_tex;
    g_img_tex = tex;
    flush(dw, dh);
    g_img_tex = keep;
}

void flush(int dw, int dh) {
    if (g_verts.empty()) return;
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl.Viewport(0, 0, dw, dh);
    gl.Disable(GL_DEPTH_TEST);
    if (g_scissor[2] > 0) {
        gl.Enable(GL_SCISSOR_TEST);
        gl.Scissor(g_scissor[0], g_scissor[1], g_scissor[2], g_scissor[3]);
    } else {
        gl.Disable(GL_SCISSOR_TEST);
    }
    gl.Disable(GL_CULL_FACE);
    gl.ColorMask(1, 1, 1, 1);
    gl.Enable(GL_BLEND);
    gl.BlendEquation(GL_FUNC_ADD);
    gl.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    gl.UseProgram(g_prog);
    gl.Uniform2f(g_u_screen, float(dw), float(dh));
    gl.Uniform1i(g_u_font, 0);
    gl.Uniform1i(g_u_img, 1);
    gl.ActiveTexture(GL_TEXTURE1);
    gl.BindTexture(GL_TEXTURE_2D, g_img_tex);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, g_cur->tex);
    gl.BindVertexArray(g_vao);
    gl.BindBuffer(GL_ARRAY_BUFFER, g_vbo);
    gl.BufferData(GL_ARRAY_BUFFER, GLsizeiptr(g_verts.size() * sizeof(UiVertex)), g_verts.data(), GL_STREAM_DRAW);
    gl.DrawArrays(GL_TRIANGLES, 0, GLsizei(g_verts.size()));
    gl.Disable(GL_BLEND);
    gl.Disable(GL_SCISSOR_TEST);
    g_verts.clear();
}

// Switches the font of the batched text (flushes what was batched with the other atlas)
int g_dw = 0, g_dh = 0;
float g_H = 720.0f;  // height of the game's 4:3 image, the unit of every measurement below
void use_font(Font& f) {
    if (g_cur != &f) flush(g_dw, g_dh);
    g_cur = &f;
    build_font(f, std::max(12, int(std::lround(g_H * (&f == &g_tech ? 0.05f : 0.045f)))));
}

// ---------------------------------------------------------------------------------------------
// Menu state and navigation

std::atomic<bool> g_open{false};
std::atomic<bool> g_hold_block{false};  // menu closed but a button it used is still held
// Entry under the game's Options menu: the Options screen reports its cursor every frame it updates
constexpr int kControllerRow = 5;  // "Paramètres manette" row of the PAL Options menu
constexpr int kRumbleRow = 6;      // last row of the PAL Options menu
std::atomic<int> g_opt_cursor{-1};
std::atomic<int> g_opt_state{0};
std::atomic<bool> g_opt_animating{false};
std::atomic<int64_t> g_opt_seen_ms{-100000};
std::atomic<bool> g_entry_focus{false};    // the injected row has the cursor (the game sees no input)
std::atomic<bool> g_in_options{false};     // menu opened from the injected row: sub-window beside the game's list
std::atomic<bool> g_pad_menu_open{false};  // native Xbox / PlayStation selector over "Paramètres manette"
int g_pad_row = 0;                         // 0 = Xbox, 1 = PlayStation

int active_pad_index() {
    const int ci = gfx::get().controller_icons;
    if (ci == 1) return 0;
    if (ci == 2) return 1;
    return gxgl::pad_type() == gxgl::PadType::PlayStation ? 1 : 0;
}

void apply_pad_choice(int row) {
    for (const auto& o : gfx::options()) {
        if (std::strcmp(o.key, "controller_icons") == 0) {
            gfx::set(o, row == 0 ? 1 : 2);
            break;
        }
    }
}

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(clk::now().time_since_epoch()).count();
}
bool options_screen_shown() { return now_ms() - g_opt_seen_ms.load() < 150; }
bool entry_shown() { return options_screen_shown() && !g_opt_animating.load(); }

int g_tab = 0;
int g_row = 0;  // -1: category strip, 0..n-1 options, n: Default Settings
int g_scroll = 0;
int g_rebind_row = -1;  // >= 0 while waiting for key or pad button in Controls tab
bool g_preview = false;  // F1 menu: only the selected row over the game, to judge a setting live
clk::time_point g_reset_armed{};
clk::time_point g_start = clk::now();
clk::time_point g_flash{};  // last value change (brief highlight)

struct HitRect {
    enum Kind { kTab, kRow, kEntry, kPadRow } kind;
    float x, y, w, h;
    int idx;
};
std::vector<HitRect> g_hits;

std::vector<const gfx::OptionDesc*> tab_options(int tab) {
    std::vector<const gfx::OptionDesc*> v;
    for (const auto& o : gfx::options())
        if (o.tab == tab) v.push_back(&o);
    return v;
}

int tab_row_count(int tab) {
    return (tab == gfx::kTabControls) ? int(input::kActCount) : int(tab_options(tab).size());
}

void set_open(bool open, bool in_options = false) {
    if (open) g_in_options = in_options;
    if (g_open.exchange(open) == open) return;
    g_hold_block = true;  // whatever opened / closed the menu must be released before the game sees input
    g_reset_armed = {};
    g_rebind_row = -1;
    g_preview = false;
    if (open) g_row = 0;
    std::cout << "[Menu] Graphics Settings " << (open ? "opened" : "closed") << "\n";
}

void move_row(int d) {
    const int n = tab_row_count(g_tab);  // + Default/Reset row
    g_row = std::clamp(g_row + d, -1, n);
    g_reset_armed = {};
}

void change_tab(int d) {
    g_tab = (g_tab + d + gfx::kTabCount) % gfx::kTabCount;
    g_scroll = 0;
    g_rebind_row = -1;
    if (g_row >= 0) g_row = 0;
    g_reset_armed = {};
}

void reset_pressed() {
    const clk::time_point now = clk::now();
    if (now - g_reset_armed < std::chrono::seconds(3)) {
        if (g_tab == gfx::kTabControls) input::reset_defaults();
        else gfx::reset_defaults();
        g_reset_armed = {};
        g_flash = now;
        std::cout << "[Menu] settings reset to defaults\n";
    } else {
        g_reset_armed = now;
    }
}

void change_value(int d, bool wrap) {
    if (g_row < 0) {
        change_tab(d);
        return;
    }
    if (g_tab == gfx::kTabControls) {
        if (g_row >= int(input::kActCount)) {
            if (wrap) reset_pressed();
        } else if (wrap) {
            g_rebind_row = g_row;
        }
        return;
    }
    const auto opts = tab_options(g_tab);
    if (g_row >= int(opts.size())) {
        if (wrap) reset_pressed();  // Default Settings: A twice
        return;
    }
    const gfx::OptionDesc& o = *opts[size_t(g_row)];
    if (gfx::locked(o)) return;
    const int cur = gfx::get().*o.field;
    int v = cur + d * o.step;
    if (v > o.max) v = wrap ? o.min : o.max;
    if (v < o.min) v = wrap ? o.max : o.min;
    if (v != cur) {
        gfx::set(o, v);
        g_flash = clk::now();
    }
}

void close_menu() {
    const bool back_to_entry = g_in_options.load() && options_screen_shown();
    set_open(false);
    if (!back_to_entry) g_entry_focus = false;  // B in the sub-window returns to the injected row
}

// Scancodes (SDL2)
constexpr int kF1 = 58, kRight = 79, kLeft = 80, kDown = 81, kUp = 82, kEnter = 40, kEsc = 41, kBackspace = 42,
              kSpace = 44, kQ = 20, kE = 8, kR = 21, kP = 19, kPgUp = 75, kPgDn = 78, kKpEnter = 88, kX = 27, kC = 6,
              kW = 26, kI = 12, kS = 22, kK = 14;

}  // namespace

bool is_open() { return g_open.load(); }

bool entry_focused() { return g_entry_focus.load(); }

void note_option_screen(int cursor, int state, bool animating) {
    g_opt_cursor = cursor;
    g_opt_state = state;
    g_opt_animating = animating;
    g_opt_seen_ms = now_ms();
}

bool captures_input() {
    // Down on the game's last row (Rumble) moves to the injected row: that press never reaches the game.
    // Pad D-pad / left stick, keyboard arrows / S (stick) and K (D-pad). Only from the row list (state 0).
    const bool down = gxgl::pad_button(12) || gxgl::pad_axis(1) > 0.5f || gxgl::key_held(kDown) ||
                      gxgl::key_held(kS) || gxgl::key_held(kK);
    const bool accept = gxgl::pad_button(0) || gxgl::key_held(kEnter) || gxgl::key_held(kKpEnter) ||
                        gxgl::key_held(kSpace) || gxgl::key_held(kX);
    static bool prev_down = true;
    static bool prev_accept = true;
    if (!options_screen_shown()) {
        g_entry_focus = false;
        g_pad_menu_open = false;
    } else if (!g_open.load() && !g_entry_focus.load() && !g_pad_menu_open.load() && entry_shown() &&
               g_opt_state.load() == 0) {
        if (g_opt_cursor.load() == kRumbleRow && down && !prev_down) {
            g_entry_focus = true;
        } else if (g_opt_cursor.load() == kControllerRow && accept && !prev_accept) {
            g_pad_menu_open = true;
            g_pad_row = active_pad_index();
            g_hold_block = true;
        }
    }
    prev_down = down;
    prev_accept = accept;
    return g_open.load() || g_hold_block.load() || g_entry_focus.load() || g_pad_menu_open.load();
}

namespace {
void leave_entry() {
    g_entry_focus = false;
    g_hold_block = true;  // the Up / B that left must be released before the game sees input
}
}  // namespace

bool is_rebinding() { return g_open.load() && g_tab == gfx::kTabControls && g_rebind_row >= 0; }

void on_rebind_key(int sc) {
    if (!is_rebinding()) return;
    if (sc != kEsc) {
        input::set_key(g_rebind_row, sc);
        g_flash = clk::now();
    }
    g_rebind_row = -1;
}

void on_mouse_wheel(int dy) {
    if (!g_open.load() || dy == 0) return;
    move_row(dy > 0 ? -1 : 1);
}

void on_mouse_click(int x, int y, int button) {
    if (button != 1 && button != 3) return;
    if (g_open.load() && button == 3) {
        if (g_rebind_row >= 0) g_rebind_row = -1;
        else close_menu();
        return;
    }
    const float fx = float(x), fy = float(y);
    for (const HitRect& r : g_hits) {
        if (fx < r.x || fx > r.x + r.w || fy < r.y || fy > r.y + r.h) continue;
        if (r.kind == HitRect::kTab) {
            g_tab = r.idx;
            g_scroll = 0;
            g_row = -1;
            g_rebind_row = -1;
            return;
        }
        if (r.kind == HitRect::kRow) {
            g_row = r.idx;
            g_rebind_row = -1;
            if (g_tab == gfx::kTabControls) {
                change_value(1, true);
            } else {
                const bool right_half = fx > r.x + r.w * 0.5f;
                change_value(button == 3 ? -1 : (right_half ? 1 : -1), true);
            }
            return;
        }
        if (r.kind == HitRect::kEntry) {
            g_entry_focus = true;
            set_open(true, true);
            return;
        }
        if (r.kind == HitRect::kPadRow) {
            g_pad_menu_open = true;
            g_pad_row = r.idx;
            apply_pad_choice(r.idx);
            g_flash = clk::now();
            return;
        }
    }
}

void on_key(int sc, bool repeat) {
    if (sc == kF1 && !repeat) {
        if (g_open.load()) close_menu();
        else set_open(true, g_entry_focus.load());
        return;
    }
    if (!g_open.load()) {
        if (g_pad_menu_open.load() && !repeat) {
            if (sc == kUp || sc == kW || sc == kI || sc == kDown || sc == kS || sc == kK) {
                g_pad_row = 1 - g_pad_row;
            } else if (sc == kEnter || sc == kKpEnter || sc == kSpace || sc == kX) {
                apply_pad_choice(g_pad_row);
                g_flash = clk::now();
            } else if (sc == kEsc || sc == kBackspace || sc == kC) {
                g_pad_menu_open = false;
                g_hold_block = true;
            }
            return;
        }
        if (g_entry_focus.load() && !repeat) {
            if (sc == kEnter || sc == kKpEnter || sc == kSpace || sc == kX) set_open(true, true);
            else if (sc == kUp || sc == kW || sc == kI || sc == kEsc || sc == kBackspace || sc == kC) leave_entry();
        }
        return;
    }
    switch (sc) {
        case kUp: case kW: case kI: move_row(-1); break;
        case kDown: case kS: case kK: move_row(1); break;
        case kLeft: change_value(-1, false); break;
        case kRight: change_value(1, false); break;
        case kEnter: case kKpEnter: case kSpace: case kX: if (!repeat) change_value(1, true); break;
        case kQ: case kPgUp: if (!repeat) change_tab(-1); break;
        case kE: case kPgDn: if (!repeat) change_tab(1); break;
        case kR: if (!repeat) reset_pressed(); break;
        case kP: if (!repeat && !g_in_options.load()) g_preview = !g_preview; break;
        case kEsc: case kBackspace: case kC: if (!repeat) close_menu(); break;
        default: break;
    }
}

void update() {
    // SDL GameController buttons: A 0, B 1, X 2, Y 3, Start 6, L3 7, R3 8, LB 9, RB 10, D-pad 11-14
    bool now_b[15];
    bool any = false;
    for (int i = 0; i < 15; ++i) {
        now_b[i] = gxgl::pad_button(i);
        any = any || now_b[i];
    }
    const float lx = gxgl::pad_axis(0), ly = gxgl::pad_axis(1);
    any = any || gxgl::pad_axis(4) > 0.3f || gxgl::pad_axis(5) > 0.3f || std::fabs(lx) > 0.3f || std::fabs(ly) > 0.3f;
    static bool prev_b[15] = {};
    const auto pressed = [&](int i) { return now_b[i] && !prev_b[i]; };

    // The Options screen went away under the sub-window (or the row): nothing to return to
    if (g_open.load() && g_in_options.load() && !options_screen_shown()) close_menu();

    static bool prev_up = true, prev_down_pad = true;
    const bool up = now_b[11] || ly < -0.5f;
    const bool down_pad = now_b[12] || ly > 0.5f;
    if (now_b[7] && now_b[8] && (pressed(7) || pressed(8))) {
        g_pad_menu_open = false;
        if (g_open.load()) close_menu();
        else set_open(true, g_entry_focus.load());
    } else if (!g_open.load() && g_pad_menu_open.load()) {
        if ((up && !prev_up) || (down_pad && !prev_down_pad)) g_pad_row = 1 - g_pad_row;
        if (pressed(0)) {
            apply_pad_choice(g_pad_row);
            g_flash = clk::now();
        } else if (pressed(1) || pressed(6)) {
            g_pad_menu_open = false;
            g_hold_block = true;
        }
    } else if (!g_open.load() && g_entry_focus.load()) {  // injected Options row
        if (pressed(0)) set_open(true, true);
        else if (pressed(1) || (up && !prev_up)) leave_entry();
    } else if (g_open.load()) {
        if (g_rebind_row >= 0) {
            for (int i = 0; i < 15; ++i) {
                if (pressed(i)) {
                    input::set_pad(g_rebind_row, i);
                    g_rebind_row = -1;
                    g_flash = clk::now();
                    std::memcpy(prev_b, now_b, sizeof(prev_b));
                    return;
                }
            }
            if (gxgl::pad_axis(4) > 0.6f) {
                input::set_pad(g_rebind_row, -1);
                g_rebind_row = -1;
                g_flash = clk::now();
                std::memcpy(prev_b, now_b, sizeof(prev_b));
                return;
            }
            if (gxgl::pad_axis(5) > 0.6f) {
                input::set_pad(g_rebind_row, -2);
                g_rebind_row = -1;
                g_flash = clk::now();
                std::memcpy(prev_b, now_b, sizeof(prev_b));
                return;
            }
        }
        if (pressed(1) || pressed(6)) close_menu();
        if (pressed(0)) change_value(1, true);
        if (pressed(9)) change_tab(-1);
        if (pressed(10)) change_tab(1);
        if (pressed(3)) reset_pressed();
        if (pressed(2) && !g_in_options.load()) g_preview = !g_preview;
        // D-pad / left stick with auto-repeat
        int dir = -1;  // 0 up, 1 down, 2 left, 3 right
        if (now_b[11] || ly < -0.5f) dir = 0;
        else if (now_b[12] || ly > 0.5f) dir = 1;
        else if (now_b[13] || lx < -0.5f) dir = 2;
        else if (now_b[14] || lx > 0.5f) dir = 3;
        static int held_dir = -1;
        static clk::time_point next_repeat{};
        const clk::time_point now = clk::now();
        bool fire = false;
        if (dir != held_dir) {
            held_dir = dir;
            fire = dir >= 0;
            next_repeat = now + std::chrono::milliseconds(380);
        } else if (dir >= 0 && now >= next_repeat) {
            fire = true;
            next_repeat = now + std::chrono::milliseconds(90);
        }
        if (fire) {
            if (dir == 0) move_row(-1);
            else if (dir == 1) move_row(1);
            else change_value(dir == 2 ? -1 : 1, false);
        }
    }
    std::memcpy(prev_b, now_b, sizeof(prev_b));
    prev_up = up;
    prev_down_pad = down_pad;

    // Keyboard keys the game also reads (stick, A, B, +, -) count as held too
    for (int sc : {kUp, kDown, kLeft, kRight, kEnter, kSpace, kBackspace, kX, kC, kW, kS, kK, kI})
        any = any || gxgl::key_held(sc);
    if (!g_open.load() && g_hold_block.load() && !any) g_hold_block = false;
}

namespace {

// ---------------------------------------------------------------------------------------------
// Drawing in the game's style. Every size is in units of H, the height of the game's 4:3 image,
// measured on the PAL Options screen (958 px high captures).

float g_vx = 0, g_vy = 0;  // top-left of the game image
float g_aspect = 4.0f / 3.0f;
float X(float u) { return g_vx + u * g_H; }
float Y(float u) { return g_vy + u * g_H; }
float S(float u) { return u * g_H; }

// The game's bracket "[ ]" around the selected choice
void brackets(float x, float y, float w, float h, float a) {
    const float bw = S(0.0062f), stub = S(0.0085f), sh = S(0.0045f), in = S(0.004f);
    for (int side = 0; side < 2; ++side) {
        const float bx = side == 0 ? x + in : x + w - in - bw;
        const float sx = side == 0 ? bx : bx + bw - stub;
        box(bx - S(0.003f), y + S(0.004f), bw + S(0.006f), h - S(0.008f), S(0.004f), fade(kBracket, 0.25f * a));
        box(bx, y + S(0.006f), bw, h - S(0.012f), S(0.0015f), fade(kBracket, a));
        box(sx, y + S(0.006f), stub, sh, S(0.0015f), fade(kBracket, a));
        box(sx, y + h - S(0.006f) - sh, stub, sh, S(0.0015f), fade(kBracket, a));
    }
}

// A choice button of the game's sub-windows: cyan outline, dark two-tone body; the selected one gets a
// lighter teal bar and, while the window has the controls, the brackets.
void button(float x, float y, float w, float h, bool selected, bool focus, float a) {
    box_v(x, y, w, h, S(0.008f), fade(kButtonTop, 0.96f * a), fade(kButtonBottom, 0.96f * a), S(0.0022f),
          fade(kButtonBorder, a));
    box(x + S(0.0022f), y + h * 0.48f, w - S(0.0044f), h * 0.52f - S(0.0022f), S(0.006f), fade(hex(0x0F323D), 0.5f * a));
    if (selected) {
        const float ix = x + S(0.0125f), iy = y + S(0.0075f), iw = w - S(0.025f), ih = h - S(0.015f);
        box_v(ix, iy, iw, ih, S(0.004f), fade(kSelTop, a), fade(kSelBottom, a));
        box(ix + S(0.004f), iy + ih - S(0.005f), iw - S(0.008f), S(0.002f), S(0.001f), fade(kSelShine, 0.45f * a));
        if (focus) brackets(x, y, w, h, a);
    }
}

void label(float x, float base, const std::string& s, float size, bool selected, float a, float stretch = 1.12f) {
    const float ow = std::max(1.2f, S(0.0021f));
    if (selected)
        text_chrome(x, base, s, size, fade(kLabelSelTop, a), fade(kLabelSelMid, a), fade(kLabelSelBottom, a),
                    fade(kLabelOutline, a), ow, stretch);
    else
        text_chrome(x, base, s, size, fade(kLabelTop, a), fade(kLabelMid, a), fade(kLabelBottom, a),
                    fade(kLabelOutline, a), ow, stretch);
}

// Fits a label into a width: the game's wide lettering, narrowed for long translations
float fit_stretch(const std::string& s, float size, float max_w, float wanted = 1.12f) {
    const float w = text_width(s, size);
    return w > 0.0f ? std::min(wanted, max_w / w) : wanted;
}

// Wraps text to lines no wider than max_w (spaces, or any character for Japanese)
std::vector<std::string> wrap(const std::string& s, float size, float max_w) {
    std::vector<std::string> lines;
    std::string line, word;
    const auto flush_word = [&] {
        if (word.empty()) return;
        const std::string cand = line.empty() ? word : line + " " + word;
        if (!line.empty() && text_width(cand, size) > max_w) {
            lines.push_back(line);
            line = word;
        } else {
            line = cand;
        }
        word.clear();
    };
    for (const char* p = s.c_str(); *p;) {
        const char* start = p;
        const uint32_t c = next_cp(p);
        if (c == ' ') {
            flush_word();
        } else if (c >= 0x3000) {  // CJK: a break is allowed after any character
            word.append(start, p);
            if (text_width(line + word, size) > max_w && !line.empty()) {
                lines.push_back(line);
                line.clear();
            }
            line += word;
            word.clear();
        } else {
            word.append(start, p);
        }
    }
    flush_word();
    if (!line.empty()) lines.push_back(line);
    return lines;
}

struct Window {
    float x0, y0, x1, y1;  // frame, in H units
    float right;           // right edge of the content
    int visible;           // option rows shown at once
    bool attached;         // beside the game's row list: open to the right like the game's sub-window
};

void draw_window(const Window& w, bool focus, float a, clk::time_point now) {
    const gfx::GfxConfig cfg = gfx::get();
    const bool is_ctrl = (g_tab == gfx::kTabControls);
    const auto opts = tab_options(g_tab);
    const int n = is_ctrl ? int(input::kActCount) : int(opts.size());
    g_row = std::clamp(g_row, -1, n);

    // Frame and body
    const float fx = X(w.x0), fy = Y(w.y0), fw = S(w.x1 - w.x0), fh = S(w.y1 - w.y0);
    const float lw = std::max(1.5f, S(0.0028f));
    box(fx - S(0.004f), fy - S(0.004f), fw + S(0.008f), fh + S(0.008f), S(0.016f), {0, 0, 0, 0}, S(0.005f),
        fade(kFrame, 0.18f * a));
    box_v(fx, fy, fw, fh, S(0.012f), fade(kWinTop, 0.97f * a), fade(kWinBottom, 0.97f * a), lw, fade(kFrame, a));

    // Title: grey block, white title, cyan double underline
    const float left = w.x0 + 0.048f;
    box(X(left), Y(w.y0 + 0.0595f), S(0.0125f), S(0.0334f), 0.0f, fade(kTitleBlock, a));
    use_font(g_sans);
    const std::string title = tr("Graphics Settings");
    text(X(w.x0 + 0.0877f), Y(w.y0 + 0.0915f), title, S(0.036f), fade(kTitle, a),
         fit_stretch(title, S(0.036f), S(w.right - w.x0 - 0.10f), 1.04f));
    const float ul_x = X(w.x0 + 0.042f), ul_w = (w.attached ? fx + fw : X(w.x1 - 0.004f)) - ul_x;
    box(ul_x, Y(w.y0 + 0.095f), ul_w, S(0.0021f), 0.0f, fade(kUnderline, a));
    box(ul_x, Y(w.y0 + 0.0971f), ul_w, S(0.0021f), 0.0f, fade(kUnderline2, a));

    // Category strip (row -1): three small buttons, LB / RB or Left / Right on it
    use_font(g_tech);
    {
        const float y = Y(w.y0 + 0.123f), h = S(0.038f), gap = S(0.012f);
        const float tw = (S(w.right - left) - gap * float(gfx::kTabCount - 1)) / float(gfx::kTabCount);
        for (int t = 0; t < gfx::kTabCount; ++t) {
            const float x = X(left) + float(t) * (tw + gap);
            const bool sel = t == g_tab;
            button(x, y, tw, h, sel, focus && g_row == -1 && sel, a);
            if (focus) g_hits.push_back({HitRect::kTab, x, y, tw, h, t});
            const std::string name = tr(gfx::tab_name(t));
            const float size = S(0.024f), st = fit_stretch(name, size, tw - S(0.04f));
            label(x + (tw - text_width(name, size, st)) * 0.5f, y + h * 0.5f + size * 0.36f, name, size, sel, a, st);
        }
    }

    // Option rows, then Default Settings
    const float row_y0 = w.y0 + 0.174f, pitch = 0.057f, rh = 0.048f;
    const int total = n + 1;
    const int sel_row = std::max(g_row, 0);
    if (sel_row < g_scroll) g_scroll = sel_row;
    if (sel_row >= g_scroll + w.visible) g_scroll = sel_row - w.visible + 1;
    g_scroll = std::clamp(g_scroll, 0, std::max(0, total - w.visible));
    const float rx = X(left), rw = S(w.right - left);
    for (int i = g_scroll; i < total && i < g_scroll + w.visible; ++i) {
        const float y = Y(row_y0 + float(i - g_scroll) * pitch), h = S(rh);
        const bool sel = focus && i == g_row;
        button(rx, y, rw, h, sel, sel, a);
        if (focus) g_hits.push_back({HitRect::kRow, rx, y, rw, h, i});
        const float size = S(0.027f), base = y + h * 0.5f + size * 0.36f;
        if (i == n) {
            const std::string s = tr(is_ctrl ? "Reset Controls" : "Default Settings");
            const float st = fit_stretch(s, size, rw - S(0.06f));
            label(rx + (rw - text_width(s, size, st)) * 0.5f, base, s, size, sel, a, st);
            continue;
        }
        if (is_ctrl) {
            const std::string name = input::action_label(i);
            std::string v;
            if (g_rebind_row == i) {
                v = tr("Press any key or button...");
            } else {
                const gxgl::PadType pt = (cfg.controller_icons == 2 || (cfg.controller_icons == 0 && gxgl::pad_type() == gxgl::PadType::PlayStation))
                                             ? gxgl::PadType::PlayStation : gxgl::PadType::Xbox;
                v = std::string(input::scancode_name(input::key_code(i))) + "  /  " +
                    input::pad_btn_name(input::pad_code(i), pt);
            }
            const float vst = fit_stretch(v, size, rw * 0.48f);
            const float vw = text_width(v, size, vst);
            const float vx = rx + rw - S(0.035f) - vw;
            const float st = fit_stretch(name, size, vx - rx - S(0.06f));
            label(rx + S(0.03f), base, name, size, sel, a, st);
            if (g_rebind_row == i) text(vx, base, v, size, fade(kWarn, a), vst);
            else label(vx, base, v, size, sel, a, vst);
            continue;
        }
        const gfx::OptionDesc& o = *opts[size_t(i)];
        const bool lock = gfx::locked(o);
        char val[64];
        gfx::format_value(o, cfg.*o.field, val, sizeof(val));
        std::string v = tr(val);
        if (lock) v += " (env)";
        // value on the right, its arrows while selected; the label takes what is left
        const float vst = fit_stretch(v, size, rw * 0.42f);
        const float vw = text_width(v, size, vst);
        const float arrow = S(0.022f);
        const float vx = rx + rw - S(0.035f) - (sel ? arrow : 0.0f) - vw;
        const std::string name = tr(o.label);
        const float st = fit_stretch(name, size, vx - rx - S(0.06f));
        label(rx + S(0.03f), base, name, size, sel, a, st);
        if (lock) text(vx, base, v, size, fade(kLocked, a), vst);
        else label(vx, base, v, size, sel, a, vst);
        if (sel && !lock) {
            const std::string l = has_glyph(kArrowL) ? "◀" : "<", r = has_glyph(kArrowR) ? "▶" : ">";
            const float as = S(0.018f);
            text(vx - arrow, base - S(0.002f), l, as, fade(kBracket, a));
            text(rx + rw - S(0.035f) - text_width(r, as) + S(0.004f), base - S(0.002f), r, as, fade(kBracket, a));
        }
    }
    // More rows above / below
    if (g_scroll > 0 || g_scroll + w.visible < total) {
        const float ax = X(w.right) + S(0.012f), as = S(0.02f);
        if (g_scroll > 0 && has_glyph(kArrowU)) text(ax, Y(row_y0) + as, "▲", as, fade(kFrame, a));
        if (g_scroll + w.visible < total && has_glyph(kArrowD))
            text(ax, Y(row_y0 + float(w.visible - 1) * pitch + rh), "▼", as, fade(kFrame, a));
    }

    // Description of the selected row
    use_font(g_sans);
    std::string d;
    Rgba dc = kHelpText;
    if (focus) {
        if (g_row < 0) {
            d = std::string(tr("Category")) + " :  LB / RB  " + (has_glyph(kArrowL) ? "◀ ▶" : "< >");
        } else if (g_row == n) {
            const bool armed = now - g_reset_armed < std::chrono::seconds(3);
            d = armed ? tr("Press again to confirm.") : tr("Restores every graphics setting to its default.");
            if (armed) dc = kWarn;
        } else if (is_ctrl) {
            d = (g_rebind_row == g_row) ? tr("Press any key or button...") : std::string(input::action_label(g_row)) + " : A / Enter";
        } else {
            const gfx::OptionDesc& o = *opts[size_t(g_row)];
            d = tr(o.help);
            if (gfx::locked(o)) d += std::string("  ") + tr("Forced by an SWA_ environment variable.");
        }
    }
    const float ds = S(0.021f);
    const float dy = row_y0 + float(w.visible - 1) * pitch + rh + 0.032f;
    int line_no = 0;
    for (const std::string& line : wrap(d, ds, S(w.right - left))) {
        if (line_no == 2) break;
        text(X(left), Y(dy + 0.027f * float(line_no++)), line, ds, fade(dc, a));
    }
}

void draw_controller_subwindow(int dw, int dh, bool focus, float a) {
    const float x0 = (g_aspect >= 1.55f) ? 0.805f : 0.618f;
    const float x1 = (g_aspect >= 1.55f) ? (g_aspect + 0.04f) : 1.36f;
    const float right_u = (g_aspect >= 1.55f) ? (g_aspect - 0.05f) : 1.219f;
    const float y0 = 0.2745f, y1 = 0.741f;
    const float fx = X(x0), fy = Y(y0), fw = S(x1 - x0), fh = S(y1 - y0);
    const float lw = std::max(1.5f, S(0.0028f));

    // Opaque frame covering the legacy Wii/Classic/GameCube sub-panel
    box(fx - S(0.004f), fy - S(0.004f), fw + S(0.008f), fh + S(0.008f), S(0.016f), {0, 0, 0, 0}, S(0.005f),
        fade(kFrame, 0.18f * a));
    box_v(fx, fy, fw, fh, S(0.012f), fade(kWinTop, 0.99f * a), fade(kWinBottom, 0.99f * a), lw, fade(kFrame, a));

    const float left = x0 + 0.048f;
    box(X(left), Y(y0 + 0.0595f), S(0.0125f), S(0.0334f), 0.0f, fade(kTitleBlock, a));
    use_font(g_sans);
    const std::string title = tr("Controller Settings");
    text(X(x0 + 0.0877f), Y(y0 + 0.0915f), title, S(0.036f), fade(kTitle, a),
         fit_stretch(title, S(0.036f), S(right_u - x0 - 0.10f), 1.04f));
    const float ul_x = X(x0 + 0.042f), ul_w = (fx + fw) - ul_x;
    box(ul_x, Y(y0 + 0.095f), ul_w, S(0.0021f), 0.0f, fade(kUnderline, a));
    box(ul_x, Y(y0 + 0.0971f), ul_w, S(0.0021f), 0.0f, fade(kUnderline2, a));

    const int active_idx = active_pad_index();
    const float rx = X(left), rw = S(right_u - left);
    const float row_y0 = y0 + 0.135f, pitch = 0.132f, rh = 0.112f;
    const char* const labels[2] = {"Xbox Controller", "PlayStation Controller"};
    const GLuint texs[2] = {g_pad_xbox_tex, g_pad_ps_tex};
    const int tws[2] = {g_pad_xbox_w, g_pad_ps_w};
    const int ths[2] = {g_pad_xbox_h, g_pad_ps_h};

    use_font(g_tech);
    for (int i = 0; i < 2; ++i) {
        const float y = Y(row_y0 + float(i) * pitch), h = S(rh);
        const bool is_active = (i == active_idx);
        const bool is_sel = focus ? (i == g_pad_row) : is_active;
        button(rx, y, rw, h, is_active, focus && is_sel, a);
        g_hits.push_back({HitRect::kPadRow, rx, y, rw, h, i});
        const float size = S(0.030f), base = y + h * 0.5f + size * 0.36f;
        const float icon_box_w = S(0.135f), icon_box_h = h - S(0.018f);
        const float icon_box_x = rx + rw - S(0.025f) - icon_box_w;
        const float icon_box_y = y + S(0.009f);
        const std::string name = tr(labels[i]);
        const float st = fit_stretch(name, size, icon_box_x - rx - S(0.055f));
        label(rx + S(0.035f), base, name, size, is_sel || is_active, a, st);

        // Subtle dark plate behind the controller icon
        box_v(icon_box_x, icon_box_y, icon_box_w, icon_box_h, S(0.008f),
              fade(hex(0x091A22), 0.85f * a), fade(hex(0x102E3B), 0.85f * a),
              std::max(1.0f, S(0.0018f)), fade(kButtonBorder, 0.7f * a));

        if (texs[i]) {
            const float pad = S(0.006f);
            const float avail_w = icon_box_w - 2.0f * pad, avail_h = icon_box_h - 2.0f * pad;
            const float aspect = float(std::max(1, tws[i])) / float(std::max(1, ths[i]));
            float iw = avail_w, ih = iw / aspect;
            if (ih > avail_h) {
                ih = avail_h;
                iw = ih * aspect;
            }
            const float ix = icon_box_x + (icon_box_w - iw) * 0.5f;
            const float iy = icon_box_y + (icon_box_h - ih) * 0.5f;
            draw_custom_tex(dw, dh, texs[i], ix, iy, iw, ih, a);
        }
    }
}

// The game's help bar (Options screen, bottom): D-pad Select, A Accept, B Back, from its own textures
void help_bar(float a) {
    const Lang lang = language();
    static const int cell[kLangCount][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}, {0, 2}, {1, 2}};  // col, row
    const int c = cell[lang][0], r = cell[lang][1];
    const float k = S(0.00205f), cy = Y(0.904f), hx = (g_aspect - 4.0f / 3.0f) * 0.5f;
    if (g_img_ok) {
        game_sprite(X(0.308f + hx), cy - 13.0f * k, 256 + 41, 102, 24, 26, k, fade(kWhite, a));          // D-pad
        game_sprite(X(0.352f + hx), cy - 16.0f * k, 256 + c * 64, r * 32, 64, 32, k, fade(kWhite, a));  // Select
        game_sprite(X(0.585f + hx), cy - 12.0f * k, 49, 96, 20, 24, k, fade(kWhite, a));                // A
        game_sprite(X(0.629f + hx), cy - 16.0f * k, c * 64, r * 32, 64, 32, k, fade(kWhite, a));         // Accept
        game_sprite(X(0.889f + hx), cy - 12.0f * k, 75, 96, 20, 24, k, fade(kWhite, a));                // B
        game_sprite(X(0.931f + hx), cy - 16.0f * k, 128 + c * 64, r * 32, 64, 32, k, fade(kWhite, a));   // Back
        return;
    }
    use_font(g_sans);
    const float size = S(0.034f);
    const auto item = [&](float x, const char* key, const char* word) {
        box(X(x), cy - S(0.019f), S(0.038f), S(0.038f), S(0.019f), {0, 0, 0, 0}, S(0.003f), fade(kWhite, a));
        text(X(x) + (S(0.038f) - text_width(key, size * 0.7f)) * 0.5f, cy + size * 0.25f, key, size * 0.7f, fade(kWhite, a));
        text(X(x + 0.05f), cy + size * 0.36f, tr(word), size, fade(kWhite, a));
    };
    item(0.308f + hx, "+", "Select");
    item(0.585f + hx, "A", "Accept");
    item(0.889f + hx, "B", "Back");
}

}  // namespace

void draw(int dw, int dh) {
    const bool open = g_open.load();
    const clk::time_point now = clk::now();
    const bool hint = !open && now - g_start < std::chrono::seconds(8);
    const bool entry = entry_shown();
    const bool attached = (open && g_in_options.load()) || (!open && g_entry_focus.load());
    const gfx::GfxConfig cfg_osd = gfx::get();
    const bool show_osd = (cfg_osd.show_fps != 0) && !freecam::active();
    const bool photo = freecam::active();
    if ((!open && !hint && !entry && !show_osd && !photo) || dw <= 0 || dh <= 0 || !init_gl()) return;
    g_hits.clear();

    // The game's active image inside the window (4:3, 16:9, or Fill Window)
    const int ar = gfx::get().aspect_ratio;
    float vw = float(dw), vh = float(dh);
    if (ar != 2) {
        const float aspect = (ar == 0) ? (4.0f / 3.0f) : (16.0f / 9.0f);
        vh = vw / aspect;
        if (vh > float(dh)) {
            vh = float(dh);
            vw = vh * aspect;
        }
    }
    g_dw = dw;
    g_dh = dh;
    g_vx = (float(dw) - vw) * 0.5f;
    g_vy = (float(dh) - vh) * 0.5f;
    g_H = vh;
    g_aspect = vw / std::max(1.0f, vh);
    g_scissor[0] = int(g_vx);
    g_scissor[1] = int(float(dh) - (g_vy + vh));
    g_scissor[2] = int(vw);
    g_scissor[3] = int(vh);

    static clk::time_point last = now;
    const float dt = std::chrono::duration<float>(now - last).count();
    last = now;

    if (entry) {
        // Row under the game's Options list, drawn like the game's rows: rows every 0.0967 H from 0.2156 H,
        // 0.08 H high, panel from the left edge to 0.574 H (selected: 0.637 H, label shifted right), glossy
        // split at half height, cyan border, chrome label after a short bar. SWA_OPTION_ENTRY="top,right"
        // overrides the slot.
        static float top_f = 0.2156f + 4.0f * 0.0967f, right_f = 0.574f;
        static const bool parsed = [] {
            if (const char* e = std::getenv("SWA_OPTION_ENTRY")) std::sscanf(e, "%f,%f", &top_f, &right_f);
            return true;
        }();
        (void)parsed;
        // Selection slides in like the game's rows (~0.1 s)
        static float t = 0.0f;
        t = std::clamp(t + (g_entry_focus.load() ? dt : -dt) / 0.1f, 0.0f, 1.0f);

        const float y = Y(top_f), h = S(0.0799f);
        const float right = X(right_f + t * 0.063f);
        const float x = X(-0.05f);  // runs off the left edge of the image
        g_hits.push_back({HitRect::kEntry, 0.0f, y, right, h, 0});
        const float r = S(0.011f), bw = std::max(1.5f, S(0.0026f));
        const Rgba border = lerp(hex(0x009EA0), hex(0x8DCFD8), t);
        // bottom half, then the top half over it
        box_v(x, y, right - x, h, r, lerp(hex(0x0F2B36), hex(0x03667C), t), lerp(hex(0x0D3A46), hex(0x2A8494), t), bw,
              border);
        box_v(x, y + bw, right - x - bw, h * 0.5f - bw, std::max(0.0f, r - bw), lerp(hex(0x07141F), hex(0x9BDEE7), t),
              lerp(hex(0x071C20), hex(0x68BBC4), t));
        if (t > 0.0f)  // soft white rim of the selected row
            box(right - bw * 0.5f, y + r, bw, h - 2.0f * r, bw * 0.5f, {1.0f, 1.0f, 1.0f, 0.55f * t});

        use_font(g_tech);
        // cap height of the game's labels (0.036 H); the game's labels end before 0.55 H
        const float size = S(0.046f), ow = std::max(1.5f, S(0.0026f));
        const std::string lbl = tr("Graphics Settings");
        const float text_x = X(0.1115f + t * 0.06f);
        const float stretch = fit_stretch(lbl, size, X(0.545f + t * 0.06f) - text_x, 1.1f);
        const float base = y + S(0.0578f);
        const float bar_x = X(0.0883f + t * 0.06f);
        const Rgba outline = lerp(hex(0x002131), hex(0x03657C), t);
        const Rgba top_c = lerp(hex(0x94C6DE), hex(0xF7F7F7), t), bot_c = lerp(hex(0x5792AB), hex(0x90BDCF), t);
        const Rgba mid_c = lerp(hex(0x3F7690), hex(0xBFE2EC), t);
        // short bar before the label, as on every game row
        const float bar_w = S(0.0085f), bar_y = y + S(0.022f), bar_h = S(0.042f);
        box(bar_x - ow, bar_y - ow, bar_w + 2.0f * ow, bar_h + 2.0f * ow, ow, outline);
        box_v(bar_x, bar_y, bar_w, bar_h, 0.0f, top_c, bot_c);
        text_chrome(text_x, base, lbl, size, top_c, mid_c, bot_c, outline, ow, stretch);
    }

    // Sub-window beside the game's list, as the game shows one for its highlighted row (its frame continues
    // past the right edge of the image): a preview while the row is highlighted, the controls once A is
    // pressed. Fades in like the game's (~0.12 s).
    static float win_a = 0.0f;
    win_a = attached && entry ? std::clamp(win_a + dt / 0.12f, 0.0f, 1.0f) : 0.0f;
    if (attached) {
        if (entry) {
            const Window aw = (g_aspect >= 1.55f)
                                  ? Window{0.805f, 0.2745f, g_aspect + 0.04f, 0.741f, g_aspect - 0.05f, 4, true}
                                  : Window{0.618f, 0.2745f, 1.36f, 0.741f, 1.219f, 4, true};
            draw_window(aw, open, win_a, now);
        }
        flush(dw, dh);
        g_scissor[2] = 0;
        return;
    }
    if (entry && !g_entry_focus.load() && !open && g_opt_cursor.load() == kControllerRow) {
        draw_controller_subwindow(dw, dh, g_pad_menu_open.load(), 1.0f);
        flush(dw, dh);
        g_scissor[2] = 0;
        return;
    }
    flush(dw, dh);
    g_scissor[2] = 0;

    if (hint && !open) {
        use_font(g_sans);
        const std::string msg = std::string("F1 / L3+R3 :  ") + tr("Graphics Settings");
        const float size = S(0.026f), w = text_width(msg, size) + S(0.05f), h = S(0.05f);
        const float x = float(dw) - w - S(0.025f), y = S(0.025f);
        button(x, y, w, h, false, false, 1.0f);
        text(x + S(0.025f), y + h * 0.5f + size * 0.36f, msg, size, kTitle);
        flush(dw, dh);
        return;
    }
    if (!open) {
        if (show_osd) {
            use_font(g_sans);
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.1f FPS  |  %.1f ms", double(gxgl::current_fps()),
                          double(gxgl::current_frametime_ms()));
            const float size = S(0.022f), pw = text_width(buf, size) + S(0.03f), ph = S(0.038f);
            const float px = (cfg_osd.show_fps == 1) ? S(0.02f) : (float(dw) - pw - S(0.02f));
            const float py = S(0.02f);
            box(px, py, pw, ph, S(0.008f), {0.0f, 0.05f, 0.09f, 0.72f}, 1.0f, fade(kFrame, 0.7f));
            text(px + S(0.015f), py + ph * 0.5f + size * 0.35f, buf, size, kTitle);
        }
        if (photo) {
            use_font(g_sans);
            const std::string pmsg = std::string(tr("Photo Mode (F2)")) +
                                     (freecam::frozen() ? "  [PAUSE]  " : "  ") +
                                     "|  F3: Pause  |  F12: Capture  |  WASD + Stick";
            const float size = S(0.021f), pw = text_width(pmsg, size) + S(0.035f), ph = S(0.038f);
            const float px = S(0.02f), py = float(dh) - ph - S(0.02f);
            box(px, py, pw, ph, S(0.008f), {0.0f, 0.05f, 0.09f, 0.78f}, 1.0f, fade(kFrame, 0.85f));
            text(px + S(0.0175f), py + ph * 0.5f + size * 0.35f, pmsg, size, kTitle);
        }
        flush(dw, dh);
        return;
    }

    // Opened over the game (F1 / L3+R3): the game dimmed, a full window in the middle, the game's help bar
    const float cx = g_aspect * 0.5f;
    if (g_preview) {  // the game stays visible: the selected row only
        const auto opts = tab_options(g_tab);
        if (g_row >= 0 && g_row < int(opts.size())) {
            const Window w{cx - 0.4667f, 0.62f, cx + 0.4667f, 0.76f, cx + 0.4187f, 1, false};
            const int keep = g_scroll;
            g_scroll = g_row;
            box_v(X(w.x0), Y(w.y0), S(w.x1 - w.x0), S(w.y1 - w.y0), S(0.012f), fade(kWinTop, 0.9f),
                  fade(kWinBottom, 0.9f), std::max(1.5f, S(0.0028f)), kFrame);
            const float rx = X(w.x0 + 0.03f), rw = S(w.x1 - w.x0 - 0.06f), y = Y(w.y0 + 0.045f), h = S(0.048f);
            const gfx::OptionDesc& o = *opts[size_t(g_row)];
            button(rx, y, rw, h, true, true, 1.0f);
            use_font(g_tech);
            char val[64];
            gfx::format_value(o, gfx::get().*o.field, val, sizeof(val));
            const float size = S(0.027f), base = y + h * 0.5f + size * 0.36f;
            const std::string v = tr(val);
            label(rx + S(0.03f), base, tr(o.label), size, true, 1.0f);
            label(rx + rw - S(0.06f) - text_width(v, size, 1.12f), base, v, size, true, 1.0f);
            g_scroll = keep;
        } else {
            g_preview = false;
        }
        box_v(0, Y(0.85f), float(dw), float(dh) - Y(0.85f), 0.0f, {0, 0, 0, 0}, {0, 0, 0, 0.85f});
        help_bar(1.0f);
        flush(dw, dh);
        return;
    }
    box(0, 0, float(dw), float(dh), 0.0f, {0.0f, 0.02f, 0.04f, 0.72f});
    box_v(0, Y(0.85f), float(dw), float(dh) - Y(0.85f), 0.0f, {0, 0, 0, 0}, {0, 0, 0, 0.85f});
    const Window w{cx - 0.42f, 0.15f, cx + 0.42f, 0.15f + 0.170f + 5.0f * 0.057f + 0.048f + 0.11f, cx + 0.372f, 6, false};
    draw_window(w, true, 1.0f, now);
    help_bar(1.0f);
    flush(dw, dh);
}

}  // namespace swa::ui
