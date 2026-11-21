// fgos-engine: text — TTF glyph atlas (stb_truetype), wrapping with kinsoku.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fgos {

class Font {
public:
    // line_h: fixed line pitch in px (0 = auto, px*1.25). The PC original
    // uses a 30px pitch for its 22-23px NVL text — pass it explicitly.
    bool load(const std::string& ttf_path, float px, int line_h = 0);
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
    std::vector<std::u32string> wrap(const std::u32string& text, int max_width) const;

private:
    float px_ = 24;
    int line_h_ = 0, asc_ = 0;
    std::vector<uint8_t> atlas_;
    int atlas_w_ = 0, atlas_h_ = 0;
    std::vector<Glyph> glyphs_;      // parallel to cache keys
    std::vector<char32_t> keys_;
    int next_x_ = 0, next_y_ = 0;    // atlas cursor
    void* stb_ = nullptr;            // stbtt_fontinfo (opaque to header users)
    void* stb_kern_ = nullptr;
};

} // namespace fgos
