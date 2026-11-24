// fgos-engine: audio — PCM playback, software mixer.
// No SDL_mixer dependency: keeps the Android port down to core SDL2.
// Output device runs at 44.1 kHz stereo (CD-DA native). Sources are
// resampled on the fly with a fixed-point Q8 step.
//
// FGOS sources: SE WAVs 22050 mono (Sound/), CD-DA BGM 44100 stereo
// (CDDA/trackNN.wav). Cross Channel sources: Ogg Vorbis 44100
// (se.pd payloads; voice.pd/bgm.pd same container) decoded by ogg.cpp.
//
// CC audio slots (WVP handler, cc.exe 0x4158c0): 0=voice, 1=BGM,
// 2/3=SE — each its own mixer channel; FGOS helpers map onto 1 and 2.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace fgos {

class Audio {
public:
    // CC slot numbers (Interpreter Host hooks route here); Movie is the
    // AVI player's own channel (the original plays the movie's ADPCM
    // track through MCI, independent of the game's CD/WAV players)
    enum Slot { Voice = 0, Bgm = 1, Se = 2, Se2 = 3, Movie = 4, N_SLOTS = 5 };

    bool init();
    void shutdown();
    ~Audio() { shutdown(); }

    // slot-aware entry point: sniffs RIFF/WAVE vs OggS and plays the
    // file on the given slot's channel. `loop` only honoured for BGM.
    bool play(Slot slot, const std::string& path, bool loop = false);
    void stop(Slot slot);
    // pre-decoded PCM (the AVI player's ADPCM track): takes the buffer
    bool play_pcm(Slot slot, std::vector<int16_t> samples, int rate, int ch,
                  bool loop = false);
    // playback position of a slot in source frames (0 if idle) and the
    // running state — the movie player syncs video to this clock
    uint64_t position_frames(Slot slot);
    bool slot_playing(Slot slot);
    bool has_device() const { return have_device_; }
    // fade the slot volume to 0 over `ms` (WVS uses a flag arg; the
    // original crossfades BGM — approximated by a hard stop for now)
    void stop(Slot slot, int /*ms*/) { stop(slot); }

    // FGOS compatibility API
    bool play_bgm(const std::string& wav_path, bool loop) {
        return play(Bgm, wav_path, loop);
    }
    bool play_se(const std::string& wav_path) { return play(Se, wav_path); }
    void stop_bgm() { stop(Bgm); }
    void stop_se() { stop(Se); }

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
    Channel ch_[N_SLOTS];               // CC slots 0..3 + movie
    void lock(); void unlock();
    friend void audio_callback_trampoline(void*, uint8_t*, int);
    void mix(uint8_t* stream, int len);
};

} // namespace fgos
