// fgos-engine: text codecs — CP932 (Windows-31J) and CP1251, table-driven,
// no iconv, Android-safe. CP1251 covers the Cross Channel russian patch
// (russcr/*.dsf, plain CP1251 text — see FORMATS.md §10).
#pragma once
#include <string>
#include <cstdint>
#include <cstddef>

namespace fgos {

// Script text encoding. Auto = sniff per file (see detect_encoding).
enum class Enc {
    Auto,    // per-file detection
    CP932,   // original Japanese (SM .psf, CC script.pd)
    CP1251,  // russian CC patch (russcr .dsf/.def)
    UTF8,    // psf_translate.py rebuild --enc utf8: UTF-8 with BOM,
             // mixed Japanese + any language in one file (BOM stripped
             // on load; the BOM is what marks the file as UTF-8)
};

std::u32string cp932_to_utf32(const char* p, size_t n);
inline std::u32string cp932_to_utf32(const std::string& s) {
    return cp932_to_utf32(s.data(), s.size());
}
std::u32string cp1251_to_utf32(const char* p, size_t n);
inline std::u32string cp1251_to_utf32(const std::string& s) {
    return cp1251_to_utf32(s.data(), s.size());
}
// UTF-8 -> UTF-32 (tolerant: invalid sequences -> U+FFFD). BOM must be
// stripped by the caller (PSF::load does).
std::u32string utf8_to_utf32(const char* p, size_t n);
inline std::u32string utf8_to_utf32(const std::string& s) {
    return utf8_to_utf32(s.data(), s.size());
}
// dispatch by encoding (Auto resolves to CP932 — decide beforehand)
std::u32string decode_text(const std::string& s, Enc e);
std::string utf32_to_utf8(const std::u32string& s);
// UTF-32 -> CP932 bytes (reverse table, built once lazily). Text that came
// from CP932 round-trips; unmappable codepoints become '?'. Used by the
// .SAV writer (G_TEXT*/G_NAME* hold CP932 payload strings).
std::string utf32_to_cp932(const std::u32string& s);

// Heuristic per-file sniff: Japanese VN text always contains hiragana/
// katakana CP932 lead bytes (0x82/0x83) with valid trails; CP1251 Cyrillic
// lives in 0xC0-0xFF and produces such pairs only from rare punctuation
// (e.g. 0x96 '—' before a capital). >=3 kana leads => CP932, any 0xC0-0xFF
// => CP1251, pure ASCII => CP932 (commands are ASCII; encoding is moot).
Enc detect_encoding(const std::string& raw);

inline bool cp932_is_lead(uint8_t b) { return (b >= 0x81 && b <= 0x9F) || (b >= 0xE0 && b <= 0xFC); }
inline bool cp932_is_trail(uint8_t b) { return (b >= 0x40 && b <= 0x7E) || (b >= 0x80 && b <= 0xFC); }

} // namespace fgos
