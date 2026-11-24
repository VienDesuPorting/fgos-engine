#include "ogg.h"
#include <cstring>

// stb_vorbis two-include pattern: declarations first, then the sole
// compiled implementation (see stb docs / third_party/stb_vorbis.c:456).
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
#undef STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"

namespace fgos {

bool ogg_decode(const uint8_t* data, size_t n, int& rate, int& ch,
                std::vector<int16_t>& out) {
    if (n < 4 || std::memcmp(data, "OggS", 4) != 0) return false;
    int err = 0;
    stb_vorbis* v = stb_vorbis_open_memory(data, (int)n, &err, nullptr);
    if (!v) return false;
    stb_vorbis_info info = stb_vorbis_get_info(v);
    rate = info.sample_rate;
    ch = info.channels;
    out.clear();
    // decode in chunks; stb_vorbis returns interleaved int16 samples
    const int CHUNK = 4096;                    // frames per get_frame_short
    std::vector<int16_t> buf((size_t)CHUNK * (size_t)ch);
    int got = 0;
    while ((got = stb_vorbis_get_frame_short_interleaved(v, ch, buf.data(),
                                                         (int)buf.size())) > 0) {
        out.insert(out.end(), buf.begin(), buf.begin() + (size_t)got * (size_t)ch);
    }
    stb_vorbis_close(v);
    return !out.empty();
}

} // namespace fgos
