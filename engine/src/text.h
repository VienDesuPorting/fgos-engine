// fgos-engine: text — TTF glyph atlas (stb_truetype), wrapping with kinsoku.
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <deque>
#include <unordered_map>

namespace fgos {

class Font {
public:
    // Bake-time rendering modes:
    //   RENDER_AA    — plain antialiased glyphs (main NVL text).
    //   RENDER_BOLD  — 3x3 max-dilate + alpha x2 + snap: the name-entry
    //                  fields use the original's dense bitmap mincho.
    //   RENDER_CRISP — alpha x2 + snap only (no dilation): the candidate
    //                  table's gothic glyphs (uniform ~2px strokes).
    //   RENDER_AA_BOLD — 3x3 max-dilate like RENDER_BOLD but with the
    //                  antialiasing kept (no alpha snap): faux-bold for
    //                  the NVL font (--font-bold) — the snap stage would
    //                  look rough at 24px outline sizes.
    enum Mode { RENDER_AA, RENDER_BOLD, RENDER_CRISP, RENDER_AA_BOLD };
    // line_h: fixed line pitch in px (0 = auto, px*1.25). The PC original
    // uses a 30px pitch for its 22-23px NVL text — pass it explicitly.
    // snap_thr: snap threshold for BOLD/CRISP on the doubled alpha
    //           (0 = mode default: BOLD 160, CRISP 120). The name-entry
    //           field mincho uses 70 — MS Mincho's embedded small-size
    //           bitmaps are heavier than IPA Mincho outlines, so the
    //           AA fringe is kept to reach the reference ~2.6px strokes.
    bool load(const std::string& ttf_path, float px, int line_h = 0,
              Mode mode = RENDER_AA, int snap_thr = 0);
    bool ok() const { return !atlas_.empty(); }
    float size() const { return px_; }
    int line_height() const { return line_h_; }
    int ascent() const { return asc_; }

    struct Glyph {
        int x0, y0, w, h;      // drawing offset and size
        int advance;           // horizontal advance
        int ax, ay;            // atlas position
    };
    const Glyph* glyph(char32_t cp);

    // RGBA8 atlas, row-major; glyph pixels are white with alpha (tint at draw time)
    const uint8_t* atlas_data() const { return atlas_.data(); }
    int atlas_w() const { return atlas_w_; }
    int atlas_h() const { return atlas_h_; }

    // advance of one char (fullwidth chars are ~px wide)
    int char_advance(char32_t cp);

    // Wrap u32 text into lines that fit max_width (kinsoku: never start a line
    // with closing punctuation). Existing '\n' force a break.
    // Non-const: wrapping may lazily bake glyphs (char_advance), like every
    // other glyph consumer — the old const + const_cast pair was a lie.
    std::vector<std::u32string> wrap(const std::u32string& text, int max_width);

private:
    float px_ = 24;
    int line_h_ = 0, asc_ = 0;
    int mode_ = RENDER_AA;
    int snap_thr_ = 0;                 // 0 = mode default (BOLD 160 / CRISP 120)
    std::vector<uint8_t> atlas_;
    int atlas_w_ = 0, atlas_h_ = 0;
    // deque: Glyph pointers handed out stay valid as new glyphs are baked
    // (std::vector reallocates — a latent dangling-pointer hazard when a
    // caller holds a const Glyph* across another glyph() call).
    // key_index_: O(1) lookup — the old linear keys_ scan went over every
    // baked glyph per character, per frame.
    std::deque<Glyph> glyphs_;
    std::unordered_map<char32_t, size_t> key_index_;
    int next_x_ = 0, next_y_ = 0;    // atlas cursor
    void* stb_ = nullptr;            // stbtt_fontinfo (opaque to header users)
    void* stb_kern_ = nullptr;
};

} // namespace fgos
