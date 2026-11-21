#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#include "text.h"
#include "util.h"
#include <cstring>
#include <algorithm>
#include <unordered_map>

namespace fgos {

// chars that must not start a line (Japanese kinsoku, closing punctuation)
static bool is_kinsoku_close(char32_t c) {
    switch (c) {
    case U'」': case U'』': case U'）': case U'】': case U'〕':
    case U'。': case U'、': case U'，': case U'！': case U'？':
    case U'…': case U'・': case U'ー': case U'～':
        return true;
    default:
        return false;
    }
}

bool Font::load(const std::string& ttf_path, float px, int line_h) {
    std::vector<uint8_t> data = slurp_file(ttf_path);
    if (data.empty()) return false;
    // GetFontOffsetForIndex returns 0 for plain TTF/OTF and the first font
    // offset for .ttc collections (Noto CJK etc.); upstream Noto ttcs carry
    // the JP face at index 0.
    int offset = stbtt_GetFontOffsetForIndex(data.data(), 0);
    if (offset < 0) return false;
    stbtt_fontinfo* fi = new stbtt_fontinfo();
    if (!stbtt_InitFont(fi, data.data(), offset)) { delete fi; return false; }
    // keep the font file alive for glyph baking
    static std::unordered_map<const stbtt_fontinfo*, std::vector<uint8_t>> keep;
    keep[fi] = std::move(data);
    stb_ = fi;
    px_ = px;
    float scale = stbtt_ScaleForPixelHeight(fi, px);
    int d1, d2, d3;
    stbtt_GetFontVMetrics(fi, &asc_, &d1, &d2);
    asc_ = (int)(asc_ * scale);
    line_h_ = line_h > 0 ? line_h : (int)(px * 1.25f);
    d3 = 0; (void)d3;
    return true;
}

const Font::Glyph* Font::glyph(char32_t cp) {
    for (size_t i = 0; i < keys_.size(); i++)
        if (keys_[i] == cp) return &glyphs_[i];
    stbtt_fontinfo* fi = (stbtt_fontinfo*)stb_;
    if (!fi) return nullptr;
    int g = stbtt_FindGlyphIndex(fi, (int)cp);
    if (g == 0) g = stbtt_FindGlyphIndex(fi, 0x25A1); // fallback white square
    float scale = stbtt_ScaleForPixelHeight(fi, px_);
    int x0, y0, x1, y1, adv, lsb;
    stbtt_GetGlyphHMetrics(fi, g, &adv, &lsb);
    stbtt_GetGlyphBitmapBox(fi, g, scale, scale, &x0, &y0, &x1, &y1);
    Glyph gl;
    gl.x0 = x0; gl.y0 = y0;
    gl.w = x1 - x0; gl.h = y1 - y0;
    gl.advance = (int)(adv * scale);
    // rasterize into a temp buffer
    if (gl.w > 0 && gl.h > 0) {
        std::vector<uint8_t> bmp((size_t)gl.w * gl.h);
        stbtt_MakeGlyphBitmap(fi, bmp.data(), gl.w, gl.h, gl.w, scale, scale, g);
        // append to atlas (right edge, grow height)
        const int pad = 1;
        if (atlas_w_ == 0) { atlas_w_ = 1024; atlas_h_ = 0; atlas_.clear(); }
        if (gl.w + pad > atlas_w_) { gl.w = std::max(0, atlas_w_ - pad); } // guard
        int nx = next_x_, ny = next_y_;
        if (nx + gl.w + pad > atlas_w_) { nx = 0; ny = atlas_h_; }
        gl.ax = nx; gl.ay = ny;
        size_t need = (size_t)(ny + gl.h + pad) * atlas_w_;
        if (atlas_.size() < need) {
            size_t old = atlas_.size();
            atlas_.resize(need, 0);
            (void)old;
        }
        for (int row = 0; row < gl.h; row++) {
            uint8_t* dst = &atlas_[(size_t)(ny + row) * atlas_w_ + nx];
            const uint8_t* src = &bmp[(size_t)row * gl.w];
            for (int c = 0; c < gl.w; c++) dst[c] = src[c];
        }
        atlas_h_ = std::max(atlas_h_, ny + gl.h + pad);
        next_x_ = nx + gl.w + pad;
        next_y_ = ny;
    } else {
        gl.ax = gl.ay = 0;
    }
    keys_.push_back(cp);
    glyphs_.push_back(gl);
    return &glyphs_.back();
}

int Font::char_advance(char32_t cp) {
    const Glyph* g = glyph(cp);
    return g ? g->advance : (int)px_;
}

std::vector<std::u32string> Font::wrap(const std::u32string& text, int max_width) const {
    std::vector<std::u32string> out;
    std::u32string cur;
    int cur_w = 0;
    auto push_line = [&]() {
        out.push_back(cur);
        cur.clear();
        cur_w = 0;
    };
    for (size_t i = 0; i < text.size(); i++) {
        char32_t c = text[i];
        if (c == U'\n') { push_line(); continue; }
        int adv = const_cast<Font*>(this)->char_advance(c);
        if (cur_w + adv > max_width && !cur.empty()) {
            // kinsoku: pull one closing punctuation onto the finished line
            if (is_kinsoku_close(c) && i + 1 < text.size()) {
                cur.push_back(c);
                push_line();
                continue;
            }
            push_line();
        }
        cur.push_back(c);
        cur_w += adv;
    }
    if (!cur.empty()) out.push_back(cur);
    if (out.empty()) out.push_back({});
    return out;
}

} // namespace fgos
