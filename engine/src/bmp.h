// fgos-engine: minimal BMP decoder (the formats actually stored in FGF: 8/24/32 bpp, BI_RGB).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fgos {

struct BmpImage {
    int w = 0, h = 0;               // h > 0 = bottom-up, h < 0 = top-down
    std::vector<uint32_t> rgba;     // ARGB8888 values (SDL semantics), top-down after load()

    bool load(const uint8_t* p, size_t n);
    bool valid() const { return w > 0 && h > 0; }
    int width() const { return w; }
    int height() const { return h < 0 ? -h : h; }
    bool is_stub() const { return width() <= 1 && height() <= 1; } // 1x1 placeholder slots in event.fgf
};

} // namespace fgos
