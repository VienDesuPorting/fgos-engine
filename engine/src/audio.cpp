#include "audio.h"
#include "util.h"
#include <cstring>
#include <vector>
#include <SDL.h>

namespace fgos {

// ---- minimal RIFF/WAVE PCM parser (game files: PCM16 mono 22050 Hz) ----
static bool parse_wav(const std::vector<uint8_t>& d, int& rate, int& ch, int& bits,
                      std::vector<int16_t>& out) {
    if (d.size() < 12 || std::memcmp(d.data(), "RIFF", 4) != 0 ||
        std::memcmp(d.data() + 8, "WAVE", 4) != 0)
        return false;
    size_t i = 12;
    const uint8_t* p = d.data();
    bool have_fmt = false;
    while (i + 8 <= d.size()) {
        uint32_t sz = p[i + 4] | (p[i + 5] << 8) | (p[i + 6] << 16) | ((uint32_t)p[i + 7] << 24);
        const uint8_t* body = p + i + 8;
        if (!std::memcmp(p + i, "fmt ", 4) && sz >= 16) {
            uint16_t fmt = body[0] | (body[1] << 8);
            ch = body[2] | (body[3] << 8);
            rate = body[4] | (body[5] << 8) | (body[6] << 16) | ((uint32_t)body[7] << 24);
            bits = body[14] | (body[15] << 8);
            if (fmt != 1 /* PCM */) return false;
            have_fmt = true;
        } else if (!std::memcmp(p + i, "data", 4)) {
            if (!have_fmt) return false;
            size_t bytes = std::min<size_t>(sz, d.size() - (i + 8));
            if (bits == 16) {
                out.resize(bytes / 2);
                std::memcpy(out.data(), body, out.size() * 2);
            } else if (bits == 8) {
                out.resize(bytes);
                for (size_t k = 0; k < bytes; k++)
                    out[k] = (int16_t)(((int)p[i + 8 + k] - 128) << 8);
            } else return false;
            return true;
        }
        i += 8 + sz + (sz & 1);
    }
    return false;
}

bool Audio::init() {
    SDL_InitSubSystem(SDL_INIT_AUDIO);
    SDL_AudioSpec want{}, have{};
    want.freq = 44100;             // CD-DA native rate
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 2048;
    want.callback = [](void* ud, uint8_t* stream, int len) {
        static_cast<Audio*>(ud)->mix(stream, len);
    };
    want.userdata = this;
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(
        nullptr, 0, &want, &have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
    if (!dev) {
        SDL_Log("Audio: no device (%s) — continuing silent", SDL_GetError());
        return false; // headless / CI environments: fine
    }
    device_ = (void*)(intptr_t)dev;
    have_device_ = true;
    out_rate_ = have.freq;
    if (out_rate_ != want.freq)
        SDL_Log("Audio: device gave %d Hz, resampling", out_rate_);
    SDL_PauseAudioDevice(dev, 0);
    return true;
}

void Audio::shutdown() {
    if (have_device_) {
        SDL_CloseAudioDevice((SDL_AudioDeviceID)(intptr_t)device_);
        have_device_ = false;
    }
}

void Audio::lock() { if (have_device_) SDL_LockAudioDevice((SDL_AudioDeviceID)(intptr_t)device_); }
void Audio::unlock() { if (have_device_) SDL_UnlockAudioDevice((SDL_AudioDeviceID)(intptr_t)device_); }

bool Audio::play_bgm(const std::string& path, bool loop) {
    int rate, ch, bits;
    std::vector<int16_t> smp;
    if (!parse_wav(slurp_file(path), rate, ch, bits, smp)) return false;
    lock();
    bgm_.samples = std::move(smp);
    bgm_.rate = rate; bgm_.ch = ch;
    bgm_.step_q8 = out_rate_ ? (uint32_t)(((uint64_t)rate << 8) / out_rate_) : 256;
    bgm_.pos_q8 = 0;
    bgm_.loop = loop;
    bgm_.playing = true;
    unlock();
    return true;
}

bool Audio::play_se(const std::string& path) {
    int rate, ch, bits;
    std::vector<int16_t> smp;
    if (!parse_wav(slurp_file(path), rate, ch, bits, smp)) return false;
    lock();
    se_.samples = std::move(smp);
    se_.rate = rate; se_.ch = ch;
    se_.step_q8 = out_rate_ ? (uint32_t)(((uint64_t)rate << 8) / out_rate_) : 256;
    se_.pos_q8 = 0;
    se_.loop = false;
    se_.playing = true;
    unlock();
    return true;
}

void Audio::stop_bgm() { lock(); bgm_.playing = false; bgm_.samples.clear(); unlock(); }
void Audio::stop_se() { lock(); se_.playing = false; se_.samples.clear(); unlock(); }

void Audio::mix(uint8_t* stream, int len) {
    std::memset(stream, 0, (size_t)len);
    const int frames = len / 4;   // stereo s16 output
    int16_t* out = (int16_t*)stream;
    for (int ci = 0; ci < 2; ci++) {
        Channel& c = ci == 0 ? bgm_ : se_;
        const size_t nframes = c.frames();
        if (!c.playing || !nframes) continue;
        for (int k = 0; k < frames; k++) {
            size_t s = (size_t)(c.pos_q8 >> 8);
            if (s >= nframes) {
                if (c.loop) { c.pos_q8 = 0; s = 0; }
                else { c.playing = false; break; }
            }
            const int16_t* src = &c.samples[s * c.ch];
            for (int oc = 0; oc < 2; oc++) {
                int v = out[k * 2 + oc] + src[c.ch == 2 ? oc : 0];
                out[k * 2 + oc] = (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
            }
            c.pos_q8 += c.step_q8;
        }
    }
}

} // namespace fgos
