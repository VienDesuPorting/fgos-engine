#include "bmp.h"
#include <cstring>

namespace fgos {

static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool BmpImage::load(const uint8_t* p, size_t n) {
    if (n < 54 || p[0] != 'B' || p[1] != 'M') return false;
    uint32_t off_bits = rd32(p + 10);
    uint32_t hdr_size = rd32(p + 14);
    if (hdr_size < 40 || 14 + hdr_size > n) return false;
    int32_t iw = (int32_t)rd32(p + 18);
    int32_t ih = (int32_t)rd32(p + 22);
    uint16_t planes = rd16(p + 26);
    uint16_t bpp = rd16(p + 28);
    uint32_t compression = rd32(p + 30);
    if (planes != 1 || compression != 0 /* BI_RGB */) return false;
    if (iw <= 0 || ih == 0) return false;

    bool bottom_up = ih > 0;
    w = iw;
    h = ih;
    int height = bottom_up ? ih : -ih;

    size_t row_bytes = ((size_t)iw * bpp + 31) / 32 * 4;
    size_t need = off_bits + row_bytes * (size_t)height;
    if (need > n) return false;

    rgba.assign((size_t)iw * height, 0xFF000000);

    if (bpp == 24 || bpp == 32) {
        int px = bpp / 8;
        for (int y = 0; y < height; y++) {
            const uint8_t* row = p + off_bits + row_bytes * (bottom_up ? (height - 1 - y) : y);
            uint32_t* dst = &rgba[(size_t)y * iw];
            for (int x = 0; x < iw; x++) {
                const uint8_t* q = row + (size_t)x * px;
                // BMP stores B,G,R — build an ARGB8888 *value* (SDL surface
                // semantics). We used to emit B<<16|R here, which memcpy'd
                // into ARGB8888 surfaces as an R/B channel swap (all CG and
                // UI sprites rendered with swapped red/blue before the fix;
                // caught by the toolbar pixel match).
                dst[x] = 0xFF000000u | ((uint32_t)q[2] << 16) | ((uint32_t)q[1] << 8) | q[0];
            }
        }
        return true;
    }
    if (bpp == 8) {
        // palette directly follows the info header
        size_t pal_off = 14 + hdr_size;
        if (pal_off + 1024 > n) return false;
        uint32_t pal[256];
        for (int i = 0; i < 256; i++) {
            const uint8_t* q = p + pal_off + (size_t)i * 4;
            pal[i] = 0xFF000000u | ((uint32_t)q[2] << 16) | ((uint32_t)q[1] << 8) | q[0];
        }
        for (int y = 0; y < height; y++) {
            const uint8_t* row = p + off_bits + row_bytes * (bottom_up ? (height - 1 - y) : y);
            uint32_t* dst = &rgba[(size_t)y * iw];
            for (int x = 0; x < iw; x++) dst[x] = pal[row[x]];
        }
        return true;
    }
    return false; // 1/4 bpp not present in FGOS assets
}

} // namespace fgos
