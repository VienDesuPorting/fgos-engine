#include "cp932.h"
#include "cp932_table.inc"

namespace fgos {

std::u32string cp932_to_utf32(const char* p, size_t n) {
    std::u32string out;
    out.reserve(n);
    for (size_t i = 0; i < n;) {
        uint8_t b = (uint8_t)p[i];
        if (b < 0x80) {                    // ASCII
            out.push_back((char32_t)b);
            i += 1;
        } else if (b >= 0xA1 && b <= 0xDF) { // halfwidth katakana
            out.push_back((char32_t)CP932_TO_UNI[DBL_SIZE + (b - 0xA1)]);
            i += 1;
        } else if (cp932_is_lead(b) && i + 1 < n && cp932_is_trail((uint8_t)p[i + 1])) {
            uint8_t t = (uint8_t)p[i + 1];
            unsigned idx = (unsigned)(b - 0x81) * 188 +
                           (t <= 0x7E ? t - 0x40 : t - 0x80 + 63);
            char32_t ch = (char32_t)CP932_TO_UNI[idx];
            out.push_back(ch ? ch : 0xFFFD);
            i += 2;
        } else {
            out.push_back(0xFFFD);
            i += 1;
        }
    }
    return out;
}

std::string utf32_to_utf8(const std::u32string& s) {
    std::string out;
    out.reserve(s.size());
    for (char32_t c : s) {
        if (c < 0x80) out += (char)c;
        else if (c < 0x800) {
            out += (char)(0xC0 | (c >> 6));
            out += (char)(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += (char)(0xE0 | (c >> 12));
            out += (char)(0x80 | ((c >> 6) & 0x3F));
            out += (char)(0x80 | (c & 0x3F));
        } else {
            out += (char)(0xF0 | (c >> 18));
            out += (char)(0x80 | ((c >> 12) & 0x3F));
            out += (char)(0x80 | ((c >> 6) & 0x3F));
            out += (char)(0x80 | (c & 0x3F));
        }
    }
    return out;
}

} // namespace fgos
