// fgos-engine: CP932 (Windows-31J) decoder — table-driven, no iconv, Android-safe.
#pragma once
#include <string>
#include <cstdint>
#include <cstddef>

namespace fgos {

std::u32string cp932_to_utf32(const char* p, size_t n);
inline std::u32string cp932_to_utf32(const std::string& s) {
    return cp932_to_utf32(s.data(), s.size());
}
std::string utf32_to_utf8(const std::u32string& s);

inline bool cp932_is_lead(uint8_t b) { return (b >= 0x81 && b <= 0x9F) || (b >= 0xE0 && b <= 0xFC); }
inline bool cp932_is_trail(uint8_t b) { return (b >= 0x40 && b <= 0x7E) || (b >= 0x80 && b <= 0xFC); }

} // namespace fgos
