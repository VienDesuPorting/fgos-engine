#include "movie.h"
#include "util.h"
#include <algorithm>
#include <cstring>

namespace fgos {

// ---- little-endian readers ----
static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
static int16_t s16(const uint8_t* p) { return (int16_t)rd16(p); }

// Walk one RIFF level, calling fn(id, body_off, body_size) per chunk /
// LIST body. fn returning true stops the walk.
template <typename FN>
static void riff_walk(const uint8_t* d, size_t len, size_t base, size_t end,
                      FN&& fn) {
    size_t pos = base;
    while (pos + 8 <= end && pos + 8 <= len) {
        const uint8_t* h = d + pos;
        uint32_t sz = rd32(h + 4);
        size_t body = pos + 8;
        if (body + sz > len) sz = (uint32_t)(len - body);   // truncated file
        if (fn(h, body, sz)) return;
        pos = body + sz + (sz & 1);
    }
}

bool MoviePlayer::open(const std::string& path) {
    data_ = slurp_file(path);
    if (data_.size() < 12 || std::memcmp(data_.data(), "RIFF", 4) != 0 ||
        std::memcmp(data_.data() + 8, "AVI ", 4) != 0)
        return false;
    const uint8_t* d = data_.data();
    const size_t len = data_.size();

    // ---- hdrl: avih + per-stream strl (strh, then strf) ----
    bool have_vid = false, have_aud = false;
    riff_walk(d, len, 12, len, [&](const uint8_t* h, size_t body, uint32_t sz) {
        if (std::memcmp(h, "LIST", 4) != 0 || std::memcmp(d + body, "hdrl", 4) != 0)
            return false;
        riff_walk(d, len, body + 4, body + sz,
                  [&](const uint8_t* h2, size_t b2, uint32_t s2) {
            if (std::memcmp(h2, "LIST", 4) != 0 || std::memcmp(d + b2, "strl", 4) != 0)
                return false;   // avih / anything else at hdrl level
            // strl children: strh (stream header), then strf (format)
            riff_walk(d, len, b2 + 4, b2 + s2,
                      [&](const uint8_t* h3, size_t b3, uint32_t s3) {
                if (!std::memcmp(h3, "strh", 4) && s3 >= 56) {
                    const uint8_t* p = d + b3;
                    uint32_t scale = rd32(p + 20), rate = rd32(p + 24);
                    if (!std::memcmp(p, "vids", 4)) {
                        have_vid = true;
                        frames_ = (int)rd32(p + 32);   // dwLength (frame count)
                        if (scale) fps_ = (double)rate / scale;
                    } else if (!std::memcmp(p, "auds", 4)) {
                        have_aud = true;
                    }
                } else if (!std::memcmp(h3, "strf", 4)) {
                    const uint8_t* p = d + b3;
                    if (have_vid && width_ == 0 && s3 >= 40) {   // BITMAPINFOHEADER
                        int w = (int)rd32(p + 4);
                        int hgt = (int)(int32_t)rd32(p + 8);
                        uint16_t bpp = rd16(p + 14);
                        uint32_t comp = rd32(p + 16);
                        // BI_RLE8 = compression 1, 8bpp, bottom-up DIB
                        if (bpp != 8 || comp != 1 || w <= 0 || hgt == 0) {
                            width_ = -1;
                            return false;
                        }
                        width_ = w;
                        height_ = hgt < 0 ? -hgt : hgt;
                        uint32_t clr = rd32(p + 32);   // biClrUsed
                        if (!clr || clr > 256) clr = 256;
                        size_t poff = b3 + rd32(p);    // palette at biSize
                        if (poff + clr * 4 <= b3 + s3)
                            pal_.assign(d + poff, d + poff + clr * 4);
                    } else if (have_aud && a_rate_ == 0 && s3 >= 20) {
                        uint16_t tag = rd16(p);
                        a_ch_ = rd16(p + 2);
                        a_rate_ = (int)rd32(p + 4);
                        a_align_ = rd16(p + 12);
                        a_spb_ = rd16(p + 18);         // MS ADPCM wSamplesPerBlock
                        if (tag != 2) { a_rate_ = -1; return false; }  // MS ADPCM only
                        if (s3 >= 50) {                // the 7 coefficient pairs
                            for (int k = 0; k < 7; k++) {
                                a_coef_[k][0] = s16(p + 22 + k * 4);
                                a_coef_[k][1] = s16(p + 24 + k * 4);
                            }
                        }
                    }
                }
                return false;
            });
            return false;
        });
        return true;   // hdrl handled — stop the outer walk
    });
    if (!have_vid || width_ <= 0) return false;
    idx_.assign((size_t)width_ * height_, 0);
    decoded_ = -1;

    // ---- movi: 00dc video chunks + 01wb audio chunks in file order ----
    riff_walk(d, len, 12, len, [&](const uint8_t* h, size_t body, uint32_t sz) {
        if (std::memcmp(h, "LIST", 4) != 0 || std::memcmp(d + body, "movi", 4) != 0)
            return false;
        size_t m_end = body + sz;
        size_t pos = body + 4;
        while (pos + 8 <= m_end && pos + 8 <= len) {
            const uint8_t* ch = d + pos;
            uint32_t csz = rd32(ch + 4);
            size_t cbody = pos + 8;
            if (cbody + csz > len) csz = (uint32_t)(len - cbody);
            if (!std::memcmp(ch, "00dc", 4) || !std::memcmp(ch, "00db", 4))
                vchunks_.push_back({(uint32_t)cbody, csz});
            else if (!std::memcmp(ch, "01wb", 4))
                achunks_.push_back({(uint32_t)cbody, csz});
            pos = cbody + csz + (csz & 1);
        }
        return true;
    });
    if (vchunks_.empty()) return false;
    if ((int)vchunks_.size() != frames_)   // trust the real chunk count
        frames_ = (int)vchunks_.size();

    // ---- idx1: keyframe flags (AVIIF_KEYFRAME 0x10) ----
    // All non-empty 00dc chunks in our two files are keyframes and the
    // empty ones are AVIIF_LASTFRAME repeats, but a future file (Cross
    // Channel) may carry true partial frames — walk from a keyframe then.
    key_.assign(vchunks_.size(), 0);
    bool have_idx = false;
    riff_walk(d, len, 12, len, [&](const uint8_t* h, size_t body, uint32_t sz) {
        if (std::memcmp(h, "idx1", 4) != 0) return false;
        size_t n = sz / 16;
        size_t vi = 0;
        for (size_t k = 0; k < n && vi < vchunks_.size(); k++) {
            const uint8_t* e = d + body + k * 16;
            if (std::memcmp(e, "00dc", 4) != 0 && std::memcmp(e, "00db", 4) != 0)
                continue;
            if (rd32(e + 4) & 0x10) key_[vi] = 1;
            vi++;
        }
        have_idx = vi == vchunks_.size();
        return true;
    });
    if (!have_idx && !vchunks_[0].size)
        key_[0] = 1;   // no usable index: sequential decode is still safe

    if (have_aud && a_rate_ > 0 && !achunks_.empty()) decode_audio();
    double v_dur = frames_ / fps_;
    double a_dur = pcm_rate ? (double)pcm.size() / pcm_ch / pcm_rate : 0.0;
    duration_s_ = v_dur > a_dur ? v_dur : a_dur;
    return true;
}

// ---- MS ADPCM (wFormatTag 2) ----
// Block layout (verified sample-exact against ffmpeg on both movies):
// the per-channel header fields are FIELD-INTERLEAVED, not consecutive —
// [predL][predR][deltaL:i16][deltaR:i16][s1L:i16][s1R:i16][s2L:i16]
// [s2R:i16] for stereo (14 B), [pred][delta:i16][s1:i16][s2:i16] for
// mono (7 B) — 7 bytes per channel, matching wSamplesPerBlock =
// (blockAlign/ch - 7) * 2 + 2. First two output samples are s2, s1.
// The nibble area then carries, per byte, one sample TIME — stereo packs
// L in the high nibble and R in the low; mono packs two consecutive
// samples (high first). Predictor divides by 256 truncating toward zero
// (a floor shift is off by one on negative sums — caught against the
// reference decode); delta adapts with the standard table, floor shift,
// minimum 16.
static const int ADAPT[16] = {230, 230, 230, 230, 307, 409, 512, 614,
                              768, 614, 512, 409, 307, 230, 230, 230};

void MoviePlayer::decode_audio() {
    // samples per block if the header did not carry it:
    // (blockAlign/ch - 7) * 2 + 2
    if (!a_spb_ && a_align_ >= a_ch_ * 7)
        a_spb_ = (a_align_ / a_ch_ - 7) * 2 + 2;
    if (!a_spb_ || a_ch_ < 1 || a_ch_ > 2) return;
    const int ch = a_ch_;
    const size_t hh = (size_t)7 * ch;      // header bytes
    pcm.clear();
    for (const Chunk& c : achunks_) {
        const uint8_t* p = data_.data() + c.off;
        size_t pos = 0;
        while (pos + (size_t)a_align_ <= c.size) {
            const uint8_t* blk = p + pos;
            int cidx[2] = {0, 0}, delta[2] = {16, 16};
            int16_t s1[2] = {0, 0}, s2[2] = {0, 0};
            bool bad = false;
            for (int ci = 0; ci < ch; ci++) {
                cidx[ci] = blk[ci];                        // predictors
                delta[ci] = s16(blk + ch + 2 * ci);        // deltas (i16)
                s1[ci] = s16(blk + 3 * ch + 2 * ci);       // samp1s
                s2[ci] = s16(blk + 5 * ch + 2 * ci);       // samp2s
                if (cidx[ci] > 6) bad = true;
                if (delta[ci] < 16) delta[ci] = 16;
            }
            if (bad) { pos += a_align_; continue; }
            // times 0/1 output s2 then s1
            for (int t = 0; t < 2 && t < a_spb_; t++)
                for (int ci = 0; ci < ch; ci++)
                    pcm.push_back(t ? s1[ci] : s2[ci]);
            // nibble area: stereo packs one sample TIME per byte (L high,
            // R low); mono packs two consecutive samples (high first)
            const uint8_t* q = blk + hh;
            size_t nib = (size_t)a_align_ - hh;
            size_t pushed = (size_t)2 * ch;      // header samples so far
            const size_t want = (size_t)a_spb_ * ch;
            auto nibble = [&](int ci, int nb) {
                if (pushed >= want) return;
                int32_t prod = (int32_t)s1[ci] * a_coef_[cidx[ci]][0] +
                               (int32_t)s2[ci] * a_coef_[cidx[ci]][1];
                int32_t predictor = prod / 256;              // trunc to zero
                int32_t samp = predictor +
                    (int32_t)(nb & 8 ? nb - 16 : nb) * delta[ci];
                if (samp > 32767) samp = 32767;
                if (samp < -32768) samp = -32768;
                pcm.push_back((int16_t)samp);
                s2[ci] = s1[ci];
                s1[ci] = (int16_t)samp;
                delta[ci] = (ADAPT[nb] * delta[ci]) >> 8;
                if (delta[ci] < 16) delta[ci] = 16;
                pushed++;
            };
            for (size_t k = 0; k < nib && pushed < want; k++) {
                uint8_t b = q[k];
                if (ch == 2) {
                    nibble(0, b >> 4);
                    nibble(1, b & 0x0F);
                } else {
                    nibble(0, b >> 4);
                    nibble(0, b & 0x0F);
                }
            }
            pos += a_align_;
        }
    }
    pcm_rate = a_rate_;
    pcm_ch = ch;
}

// ---- RLE8 (BI_RLE8, compression 1) ----
// Bottom-up DIB: the first encoded row is the LAST screen row. Escapes:
// 00 00 end of row, 00 01 end of bitmap, 00 02 dx dy delta,
// 00 nn(>=3) literal nn bytes (word padded), aa bb run of aa x bb.
// Rows the stream never reaches keep their previous content — that is
// how partial "delta" frames work in this codec.
void MoviePlayer::decode_rle8(const uint8_t* p, size_t n) {
    const int w = width_, h = height_;
    uint8_t* buf = idx_.data();
    size_t i = 0;
    int x = 0, row = 0;                 // row in DIB order (0 = bottom)
    while (i + 2 <= n) {
        uint8_t a = p[i], b = p[i + 1];
        i += 2;
        if (a) {                        // encoded run
            int cnt = a;
            if (x + cnt > w) cnt = w - x;
            if (cnt > 0)
                std::memset(buf + (size_t)(h - 1 - row) * w + x, b, (size_t)cnt);
            x += cnt;
        } else if (b == 0) {            // end of row
            if (++row >= h) return;     // extra EOLs: ignore
            x = 0;
        } else if (b == 1) {            // end of bitmap
            return;
        } else if (b == 2) {            // delta (skip rows/pixels)
            if (i + 2 > n) return;
            x += p[i];
            row += p[i + 1];
            i += 2;
            if (x > w) x = w;
            if (row >= h) return;
        } else {                        // absolute run
            int cnt = b;
            int put = x + cnt > w ? w - x : cnt;
            for (int k = 0; k < put && i < n; k++)
                buf[(size_t)(h - 1 - row) * w + x + k] = p[i++];
            i += (size_t)(cnt - put);   // skip what fell off the row
            if (cnt & 1) i++;           // word padding
            x += cnt;
        }
    }
}

void MoviePlayer::decode_frame(int n, std::vector<uint32_t>& out) {
    if (n < 0) n = 0;
    if (n >= frames_) n = frames_ - 1;
    if (n != decoded_) {
        // forward step: continue from the cached frame (the common case —
        // one frame per tick). Any other jump restarts at the nearest
        // keyframe <= n so partial frames accumulate correctly.
        size_t from = 0;
        if (decoded_ >= 0 && decoded_ < n) {
            from = (size_t)decoded_ + 1;
        } else {
            for (int k = n; k > 0; k--)
                if (key_[(size_t)k] && vchunks_[(size_t)k].size) {
                    from = (size_t)k;
                    break;
                }
        }
        for (size_t k = from; k <= (size_t)n; k++)
            if (vchunks_[k].size)               // empty = "unchanged"
                decode_rle8(data_.data() + vchunks_[k].off, vchunks_[k].size);
        decoded_ = n;
    }
    out.resize((size_t)width_ * height_);
    const uint8_t* src = idx_.data();
    for (int y = 0; y < height_; y++) {
        // idx_ is screen-ordered (row 0 = top): decode_rle8 wrote DIB
        // row 0 into buffer row h-1, so buffer row y is screen row y
        const uint8_t* srow = src + (size_t)y * width_;
        uint32_t* drow = out.data() + (size_t)y * width_;
        for (int x = 0; x < width_; x++) {
            // RGBQUAD = B,G,R,reserved — into an ARGB8888 word
            const uint8_t* q = pal_.empty() ? nullptr : pal_.data() + srow[x] * 4;
            drow[x] = q ? 0xFF000000u | ((uint32_t)q[2] << 16) |
                               ((uint32_t)q[1] << 8) | q[0]
                        : 0xFF000000u | ((uint32_t)srow[x] * 0x010101u);
        }
    }
}

} // namespace fgos
