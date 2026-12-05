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

// CJK chars break anywhere (no spaces in Japanese), everything else —
// Cyrillic/Latin translations — must wrap at word boundaries
static bool is_cjk_char(char32_t c) {
    return (c >= 0x3040 && c <= 0x30FF) ||    // kana + CJK punct (、。「)
           (c >= 0x3400 && c <= 0x4DBF) ||    // ideographs ext A
           (c >= 0x4E00 && c <= 0x9FFF) ||    // ideographs
           (c >= 0xF900 && c <= 0xFAFF);      // compat ideographs
}

bool Font::load(const std::string& ttf_path, float px, int line_h,
                Mode mode, int snap_thr) {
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
    mode_ = mode;
    snap_thr_ = snap_thr;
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
        if (mode_ == RENDER_BOLD || mode_ == RENDER_AA_BOLD) {
            // 3x3 max-dilate: 1px-thin TTF strokes grow to ~3px, matching
            // the original's dense bitmap UI font (RENDER_AA_BOLD keeps
            // the antialiased fringe — the NVL faux-bold, see text.h).
            int nw = gl.w + 2, nh = gl.h + 2;
            std::vector<uint8_t> dil((size_t)nw * nh, 0);
            for (int row = 0; row < nh; row++) {
                for (int c = 0; c < nw; c++) {
                    uint8_t m = 0;
                    for (int dy = -1; dy <= 1; dy++) {
                        for (int dx = -1; dx <= 1; dx++) {
                            int sy = row - 1 + dy, sx = c - 1 + dx;
                            if (sy >= 0 && sy < gl.h && sx >= 0 && sx < gl.w) {
                                uint8_t v = bmp[(size_t)sy * gl.w + sx];
                                if (v > m) m = v;
                            }
                        }
                    }
                    dil[(size_t)row * nw + c] = m;
                }
            }
            bmp = std::move(dil);
            gl.x0 -= 1;
            gl.y0 -= 1;
            gl.w = nw;
            gl.h = nh;
        }
        if (mode_ == RENDER_BOLD || mode_ == RENDER_CRISP) {
            // crisp bitmap look: double the alpha, then snap. Plain
            // thresholding at 128 eats 1px strokes of glyphs like 也
            // (rasterized at ~110 alpha); x2 keeps them solid while the
            // antialiasing fringe (<40) still drops out. BOLD keeps 160
            // (thick already); CRISP drops to 120 so undilated gothic
            // strokes survive at ~2px. The name-field mincho overrides to
            // 70 (load arg): its TTF outlines are lighter than MS Mincho's
            // embedded bitmaps, so the fringe is kept (~2.6px strokes).
            int thr = snap_thr_ ? snap_thr_
                      : (mode_ == RENDER_BOLD ? 160 : 120);
            for (auto& v : bmp) {
                int t = v * 2;
                if (t > 255) t = 255;
                v = t >= thr ? 255 : 0;
            }
        }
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
    size_t last_space = std::u32string::npos;  // word-wrap point in cur
    auto width_of = [&](const std::u32string& s) {
        int w = 0;
        for (char32_t ch : s) w += const_cast<Font*>(this)->char_advance(ch);
        return w;
    };
    auto push_line = [&]() {
        out.push_back(cur);
        cur.clear();
        cur_w = 0;
        last_space = std::u32string::npos;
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
            // word wrap: non-CJK text breaks at the last space instead of
            // mid-word («...мог управлять собс / твенным телом» defect);
            // a word longer than the line still force-breaks per char.
            // last_space == 0 (the fullwidth indent) must not wrap — the
            // finished line would be empty.
            if (!is_cjk_char(c) && last_space != std::u32string::npos &&
                last_space > 0) {
                std::u32string rest = cur.substr(last_space + 1);
                cur.resize(last_space);          // drop the space at the break
                out.push_back(cur);
                cur = rest;
                cur_w = width_of(rest);
                last_space = std::u32string::npos;
                // c is appended below into the new line
            } else {
                push_line();
            }
        }
        cur.push_back(c);
        cur_w += adv;
        if (c == U' ' || c == U'\u3000') last_space = cur.size() - 1;
    }
    if (!cur.empty()) out.push_back(cur);
    if (out.empty()) out.push_back({});
    return out;
}

} // namespace fgos
