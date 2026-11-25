#include "SoundFx.h"

#include <Windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

constexpr int kSampleRate = 44100;
constexpr float kMasterVolume = 0.55f;
constexpr double kPi = 3.14159265358979323846;

bool g_enabled = true;

// One partial: a sine sweeping from f0 to f1, starting at `start` seconds,
// with a quick attack and an exponential decay over `length` seconds.
struct Tone {
    double f0;
    double f1;
    double start;
    double length;
    double amplitude;
    double harmonic = 0.0;  // amount of 2nd harmonic, for a brighter "click"
};

std::vector<uint8_t> Synthesize(const std::vector<Tone>& tones) {
    double total = 0.0;
    for (const Tone& t : tones) {
        total = (std::max)(total, t.start + t.length);
    }
    const size_t samples = static_cast<size_t>((total + 0.01) * kSampleRate);
    std::vector<float> mix(samples, 0.0f);

    for (const Tone& t : tones) {
        double phase = 0.0;
        const size_t first = static_cast<size_t>(t.start * kSampleRate);
        const size_t count = static_cast<size_t>(t.length * kSampleRate);
        for (size_t i = 0; i < count && first + i < samples; ++i) {
            const double time = static_cast<double>(i) / kSampleRate;
            const double progress = time / t.length;
            const double frequency = t.f0 + (t.f1 - t.f0) * progress;
            phase += 2.0 * kPi * frequency / kSampleRate;
            const double attack = (std::min)(1.0, time / 0.003);           // 3 ms, no click
            const double decay = std::exp(-5.0 * progress);                 // fades out smoothly
            const double tail = progress > 0.85 ? (1.0 - progress) / 0.15 : 1.0;  // hard zero at the end
            const double wave = std::sin(phase) + t.harmonic * std::sin(2.0 * phase);
            mix[first + i] += static_cast<float>(wave * attack * decay * tail * t.amplitude);
        }
    }

    // 16-bit mono PCM in a RIFF/WAVE container, so PlaySound can use it from memory.
    const uint32_t dataBytes = static_cast<uint32_t>(samples * 2);
    std::vector<uint8_t> wav(44 + dataBytes);
    auto put32 = [&](size_t at, uint32_t v) { std::memcpy(&wav[at], &v, 4); };
    auto put16 = [&](size_t at, uint16_t v) { std::memcpy(&wav[at], &v, 2); };
    std::memcpy(&wav[0], "RIFF", 4);
    put32(4, 36 + dataBytes);
    std::memcpy(&wav[8], "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1);  // PCM
    put16(22, 1);  // mono
    put32(24, kSampleRate);
    put32(28, kSampleRate * 2);
    put16(32, 2);
    put16(34, 16);
    std::memcpy(&wav[36], "data", 4);
    put32(40, dataBytes);
    for (size_t i = 0; i < samples; ++i) {
        const float v = (std::max)(-1.0f, (std::min)(1.0f, mix[i] * kMasterVolume));
        put16(44 + i * 2, static_cast<uint16_t>(static_cast<int16_t>(v * 32000.0f)));
    }
    return wav;
}

std::vector<Tone> Recipe(SoundFx::Sound sound) {
    using S = SoundFx::Sound;
    switch (sound) {
    case S::Move:      // soft, short tick
        return {{1900, 1750, 0.0, 0.030, 0.22, 0.25}};
    case S::Select:    // two notes going up
        return {{660, 680, 0.0, 0.070, 0.30}, {990, 1000, 0.045, 0.110, 0.30, 0.15}};
    case S::Back:      // two notes going down
        return {{990, 980, 0.0, 0.065, 0.26}, {660, 640, 0.045, 0.100, 0.26}};
    case S::MenuOpen:  // quick rising pop
        return {{520, 820, 0.0, 0.075, 0.30, 0.2}};
    case S::Launch:    // bright arpeggio
        return {{523, 523, 0.000, 0.240, 0.20}, {659, 659, 0.045, 0.240, 0.20},
                {784, 784, 0.090, 0.260, 0.20}, {1047, 1047, 0.135, 0.320, 0.22, 0.1}};
    case S::Open:      // airy swell up
        return {{400, 900, 0.0, 0.140, 0.24}, {1800, 1900, 0.06, 0.120, 0.08}};
    case S::Close:     // swell down
        return {{900, 420, 0.0, 0.120, 0.22}};
    case S::Error:     // two low buzzes
        return {{196, 190, 0.0, 0.080, 0.32, 0.5}, {196, 185, 0.11, 0.090, 0.32, 0.5}};
    }
    return {};
}

}  // namespace

namespace SoundFx {

void Play(Sound sound) {
    if (!g_enabled) {
        return;
    }
    // Built on first use and kept alive: PlaySound(SND_ASYNC | SND_MEMORY) reads
    // the buffer while it plays.
    static std::vector<uint8_t> cache[8];
    std::vector<uint8_t>& wav = cache[static_cast<int>(sound)];
    if (wav.empty()) {
        wav = Synthesize(Recipe(sound));
    }
    PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

void SetEnabled(bool enabled) {
    g_enabled = enabled;
    if (!enabled) {
        PlaySoundW(nullptr, nullptr, 0);
    }
}

bool Enabled() {
    return g_enabled;
}

}  // namespace SoundFx
