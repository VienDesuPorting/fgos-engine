#include "cp932.h"
#include "cp932_table.inc"
#include <algorithm>
#include <vector>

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

// CP1251 high half (0x80-0xFF) -> Unicode, generated from the reference
// codec (python bytes(range(256)).decode('cp1251')). 0x98 is undefined.
static const char32_t CP1251_TO_UNI[128] = {
    0x0402, 0x0403, 0x201A, 0x0453, 0x201E, 0x2026, 0x2020, 0x2021,
    0x20AC, 0x2030, 0x0409, 0x2039, 0x040A, 0x040C, 0x040B, 0x040F,
    0x0452, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0xFFFD, 0x2122, 0x0459, 0x203A, 0x045A, 0x045C, 0x045B, 0x045F,
    0x00A0, 0x040E, 0x045E, 0x0408, 0x00A4, 0x0490, 0x00A6, 0x00A7,
    0x0401, 0x00A9, 0x0404, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x0407,
    0x00B0, 0x00B1, 0x0406, 0x0456, 0x0491, 0x00B5, 0x00B6, 0x00B7,
    0x0451, 0x2116, 0x0454, 0x00BB, 0x0458, 0x0405, 0x0455, 0x0457,
    0x0410, 0x0411, 0x0412, 0x0413, 0x0414, 0x0415, 0x0416, 0x0417,
    0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E, 0x041F,
    0x0420, 0x0421, 0x0422, 0x0423, 0x0424, 0x0425, 0x0426, 0x0427,
    0x0428, 0x0429, 0x042A, 0x042B, 0x042C, 0x042D, 0x042E, 0x042F,
    0x0430, 0x0431, 0x0432, 0x0433, 0x0434, 0x0435, 0x0436, 0x0437,
    0x0438, 0x0439, 0x043A, 0x043B, 0x043C, 0x043D, 0x043E, 0x043F,
    0x0440, 0x0441, 0x0442, 0x0443, 0x0444, 0x0445, 0x0446, 0x0447,
    0x0448, 0x0449, 0x044A, 0x044B, 0x044C, 0x044D, 0x044E, 0x044F,
};

std::u32string cp1251_to_utf32(const char* p, size_t n) {
    std::u32string out;
    out.reserve(n);
    for (size_t i = 0; i < n; i++) {
        uint8_t b = (uint8_t)p[i];
        out.push_back(b < 0x80 ? (char32_t)b : CP1251_TO_UNI[b - 0x80]);
    }
    return out;
}

std::u32string decode_text(const std::string& s, Enc e) {
    if (e == Enc::CP1251) return cp1251_to_utf32(s);
    if (e == Enc::UTF8) return utf8_to_utf32(s);
    return cp932_to_utf32(s);
}

// UTF-8 BOM (EF BB BF) on the de-obfuscated buffer marks a script
// produced by psf_translate.py rebuild --enc utf8: the whole file is
// UTF-8 regardless of what the CP932/CP1251 heuristics would say.
static bool has_utf8_bom(const std::string& raw) {
    return raw.size() >= 3 && (uint8_t)raw[0] == 0xEF &&
           (uint8_t)raw[1] == 0xBB && (uint8_t)raw[2] == 0xBF;
}

Enc detect_encoding(const std::string& raw) {
    if (has_utf8_bom(raw)) return Enc::UTF8;
    int kana_leads = 0, cyr = 0;
    for (size_t i = 0; i < raw.size(); i++) {
        uint8_t b = (uint8_t)raw[i];
        if (b < 0x80) continue;
        if ((b == 0x82 || b == 0x83) && i + 1 < raw.size() &&
            cp932_is_trail((uint8_t)raw[i + 1])) {
            kana_leads++;
            i++;                       // skip the trail byte
        } else if (b >= 0xC0) {
            cyr++;
        }
    }
    if (kana_leads >= 3) return Enc::CP932;
    if (cyr > 0) return Enc::CP1251;
    return Enc::CP932;
}

std::u32string utf8_to_utf32(const char* p, size_t n) {
    std::u32string out;
    out.reserve(n);
    size_t i = 0;
    while (i < n) {
        uint8_t b = (uint8_t)p[i];
        if (b < 0x80) {
            out.push_back((char32_t)b);
            i += 1;
        } else if ((b & 0xE0) == 0xC0 && i + 1 < n &&
                   ((uint8_t)p[i + 1] & 0xC0) == 0x80) {
            out.push_back(((char32_t)(b & 0x1F) << 6) |
                          (char32_t)((uint8_t)p[i + 1] & 0x3F));
            i += 2;
        } else if ((b & 0xF0) == 0xE0 && i + 2 < n &&
                   ((uint8_t)p[i + 1] & 0xC0) == 0x80 &&
                   ((uint8_t)p[i + 2] & 0xC0) == 0x80) {
            out.push_back(((char32_t)(b & 0x0F) << 12) |
                          ((char32_t)((uint8_t)p[i + 1] & 0x3F) << 6) |
                          (char32_t)((uint8_t)p[i + 2] & 0x3F));
            i += 3;
        } else if ((b & 0xF8) == 0xF0 && i + 3 < n &&
                   ((uint8_t)p[i + 1] & 0xC0) == 0x80 &&
                   ((uint8_t)p[i + 2] & 0xC0) == 0x80 &&
                   ((uint8_t)p[i + 3] & 0xC0) == 0x80) {
            out.push_back(((char32_t)(b & 0x07) << 18) |
                          ((char32_t)((uint8_t)p[i + 1] & 0x3F) << 12) |
                          ((char32_t)((uint8_t)p[i + 2] & 0x3F) << 6) |
                          (char32_t)((uint8_t)p[i + 3] & 0x3F));
            i += 4;
        } else {
            out.push_back(0xFFFD);    // invalid byte / truncated sequence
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

std::string utf32_to_cp932(const std::u32string& s) {
    // Reverse map over the flat decode table: cp932 code -> unicode. Built
    // once on first use (23375 entries, UCS-2). Unmapped -> '?'.
    struct Rev {
        std::vector<std::pair<char32_t, uint16_t>> pairs;
        Rev() {
            pairs.reserve(23375);
            for (unsigned i = 0; i < DBL_SIZE + KANA_SIZE; i++) {
                unsigned short u = CP932_TO_UNI[i];
                if (!u) continue;
                // index -> CP932 bytes: [0, DBL_SIZE) double-byte,
                // [DBL_SIZE, +KANA) halfwidth katakana 0xA1..
                uint16_t code;
                if (i < DBL_SIZE) {
                    unsigned lead = i / 188, trail = i % 188;
                    uint8_t l = (uint8_t)(lead + 0x81);
                    uint8_t t = trail < 63 ? (uint8_t)(trail + 0x40)
                                           : (uint8_t)(trail - 63 + 0x80);
                    code = (uint16_t)((l << 8) | t);
                } else {
                    code = (uint16_t)(0xA1 + (i - DBL_SIZE));
                }
                pairs.push_back({(char32_t)u, code});
            }
            std::sort(pairs.begin(), pairs.end());
        }
        bool lookup(char32_t u, uint16_t& code) const {
            auto it = std::lower_bound(pairs.begin(), pairs.end(), u,
                [](const std::pair<char32_t, uint16_t>& p, char32_t v) {
                    return p.first < v;
                });
            if (it == pairs.end() || it->first != u) return false;
            code = it->second;
            return true;
        }
    };
    static const Rev rev;

    std::string out;
    out.reserve(s.size() * 2);
    for (char32_t c : s) {
        if (c < 0x80) {
            out += (char)c;
            continue;
        }
        uint16_t code;
        if (rev.lookup(c, code)) {
            if (code < 0x80) out += (char)code;              // (not produced)
            else if (code < 0x100) out += (char)code;        // halfwidth kana
            else {
                out += (char)(code >> 8);
                out += (char)(code & 0xFF);
            }
        } else {
            out += '?';
        }
    }
    return out;
}


} // namespace fgos
