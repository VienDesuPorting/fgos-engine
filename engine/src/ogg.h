// fgos-engine: Ogg Vorbis decoder (se.pd / voice.pd / bgm.pd payloads)
// via stb_vorbis (public domain, third_party/stb_vorbis.c — same family
// as stb_truetype). No system codec dependency, Android-safe.
#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>

namespace fgos {

// Decode an entire Ogg Vorbis stream to interleaved PCM16.
// Returns false on parse error. rate/ch describe the output layout.
bool ogg_decode(const uint8_t* data, size_t n, int& rate, int& ch,
                std::vector<int16_t>& out);

inline bool ogg_decode(const std::vector<uint8_t>& d, int& rate, int& ch,
                       std::vector<int16_t>& out) {
    return ogg_decode(d.data(), d.size(), rate, ch, out);
}

} // namespace fgos
