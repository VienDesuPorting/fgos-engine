// fgos-engine: AVI playback — the "mini stack" (no FFmpeg / pl_mpeg).
//
// The two movies shipped with Sadistic Medicine are 1997-flavour AVI:
//   opening.avi — 320x240, 15 fps, 900 frames (60 s), RLE8 video +
//                 MS ADPCM stereo 22050 Hz (blockAlign 1024), one 22528-
//                 byte audio chunk interleaved per ~15 frames
//   ending.avi  — 640x480, 15 fps, 3420 frames (228 s), RLE8 video +
//                 MS ADPCM mono 22050 Hz (blockAlign 512)
// LOGO.AVI belongs to the launcher Main.exe and is never touched by the
// game engine (verified: Fgos.exe references only "opening.avi" and the
// MVP "%s.avi" pattern).
//
// Original semantics (Fgos.exe disassembly):
//   - WinMain creates the main "SadisticMedicine" (class FGOS) window,
//     then a child window of class "MOVIE", 320x240 at (160,120) — the
//     video's native size, centered — and plays "opening.avi" through a
//     blocking GetMessage pump (@0x40957d, classes registered @0x408fa7,
//     WndProc 0x409ab0). MCI open is MCI_OPEN(element, device auto-
//     selected by the .avi extension), then MCI_WINDOW + MCI_PLAY
//     (MCI_NOTIFY) @0x40b8e0.
//   - The script command "MVP <name>" (opcode 24) goes sprintf("%s.avi")
//     and opens a class "MOVIE2" window, 640x480 at (0,0) — fullscreen —
//     without its own pump; app state 4 gates input until the end
//     (@0x410840, WndProc 0x409b70).
//   - Both WndProcs finish on MM_MCINOTIFY (natural end) or
//     WM_LBUTTONDOWN (skip): DestroyWindow + MCI stop/close + a private
//     message to the main window (0x401 for the opening, 0x402 for MVP).
//   So: video renders 1:1 (no scaling anywhere — the window rects equal
//   the movie size), LMB skips, and the movie's own ADPCM track is the
//   sound. That is exactly what this player reproduces.
//
// Port notes: MS ADPCM (wFormatTag 2), not IMA — the audio strf is 50
// bytes = WAVEFORMATEX(18) + 32 bytes of the MS ADPCM extension
// (wSamplesPerBlock + 7 coefficient pairs). RLE8 frames are independent
// bitmaps (zero-size 00dc chunks = "unchanged from previous"), so random
// access and frame dropping are trivial.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fgos {

class MoviePlayer {
public:
    bool open(const std::string& path);   // parse + index + decode audio

    int width() const { return width_; }
    int height() const { return height_; }
    double fps() const { return fps_; }
    int frame_count() const { return frames_; }
    // seconds the movie lasts (longest of the two streams — MCI waits
    // for both; our files carry slightly more audio than video)
    double duration() const { return duration_s_; }
    bool ok() const { return frames_ > 0 && width_ > 0; }

    // Decode frame n (0-based; a zero-size frame keeps the previous
    // image). Writes width*height ARGB pixels (0xAABBGGRR, matching
    // SDL_PIXELFORMAT_ARGB8888) into out. Random access is safe: every
    // RLE8 chunk is a complete bitmap.
    void decode_frame(int n, std::vector<uint32_t>& out);

    // the movie's audio, decoded to interleaved s16 at its native rate
    std::vector<int16_t> pcm;
    int pcm_rate = 0, pcm_ch = 0;

private:
    struct Chunk { uint32_t off, size; };
    std::vector<uint8_t> data_;          // whole file
    std::vector<Chunk> vchunks_;         // 00dc per frame (size 0 = repeat)
    std::vector<Chunk> achunks_;         // 01wb, in interleave order
    std::vector<uint8_t> pal_;           // 256 RGBQUADs (BGRA)
    int width_ = 0, height_ = 0;
    double fps_ = 15.0;
    int frames_ = 0;
    double duration_s_ = 0.0;
    // MS ADPCM format
    int a_ch_ = 0, a_rate_ = 0, a_align_ = 0, a_spb_ = 0;
    // standard coefficient table (mmreg.h); the file's strf carries its
    // own copy, read over these
    int16_t a_coef_[7][2] = {{256, 0},   {512, -256}, {0, 0},   {192, 64},
                             {240, 0},   {460, -208}, {392, -232}};
    // keyframe flags from idx1 (AVIIF_KEYFRAME), one byte per frame
    std::vector<uint8_t> key_;
    // decode scratch
    std::vector<uint8_t> idx_;           // current 8bpp frame
    int decoded_ = -1;                   // frame currently in idx_
    void decode_audio();
    void decode_rle8(const uint8_t* p, size_t n);
};

} // namespace fgos
