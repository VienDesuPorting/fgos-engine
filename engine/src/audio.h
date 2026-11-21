// fgos-engine: audio — PCM WAV playback, 2-channel software mixer (BGM loop + SE).
// No SDL_mixer / SDL2_ttf dependencies: keeps the Android port down to core SDL2.
// Output device runs at 44.1 kHz stereo (CD-DA native). Sources are resampled
// on the fly with a fixed-point Q8 step: SE WAVs are 22050 mono, CD-DA BGM
// (CDDA/trackNN.wav) is 44100 stereo.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fgos {

class Audio {
public:
    bool init();
    void shutdown();
    ~Audio() { shutdown(); }

    // path -> PCM loaded into a channel. BGM honours `loop`, SE plays once.
    bool play_bgm(const std::string& wav_path, bool loop);
    bool play_se(const std::string& wav_path);
    void stop_bgm();
    void stop_se();

    // helper: "sound/%02d.wav"-style name used by FGOS (single digits are 0-padded)
    static std::string wav_name(int n) {
        char buf[16];
        if (n < 10) std::snprintf(buf, sizeof buf, "0%d.wav", n);
        else std::snprintf(buf, sizeof buf, "%d.wav", n);
        return buf;
    }

private:
    struct Channel {
        std::vector<int16_t> samples;   // interleaved at native rate/ch
        int rate = 44100, ch = 2;
        uint64_t pos_q8 = 0;            // play position in source frames << 8
        uint32_t step_q8 = 256;         // source frames per output frame << 8
        bool loop = false;
        bool playing = false;
        size_t frames() const { return ch ? samples.size() / ch : 0; }
    };
    void* device_ = nullptr;
    bool have_device_ = false;
    int out_rate_ = 44100;              // actual device rate after init
    Channel bgm_, se_;
    void lock(); void unlock();
    friend void audio_callback_trampoline(void*, uint8_t*, int);
    void mix(uint8_t* stream, int len);
};

} // namespace fgos
