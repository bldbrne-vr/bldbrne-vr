// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "core/vr/seqlock.h"

namespace VR::WatchAudio {

// Signed by ear (left negative). The face is in game units relative to the render eye.
// Remove alternating stereo's offset so both eyes give the same distance. The ears
// are slightly behind and below the eye midpoint. Ignore the centreline (drinking).
constexpr float Full = 0.08f, Enter = 0.18f, Exit = 0.22f;
inline float EarLevel(float x, float y, float z, float scale, int eye, float ipd) {
    // A lowered hand cannot reach either ear, regardless of eye or IPD.
    const float dy = y + 0.035f * scale;
    if (std::abs(dy) >= Exit * scale) return 0;
    if (eye >= 0) {
        x += (eye == 0 ? -0.5f : 0.5f) * ipd * scale;
    }
    const float side = std::abs(x);
    if (!(scale > 0 && side > 0.05f * scale && side < (0.085f + Exit) * scale)) {
        return 0;
    }
    const float dx = side - 0.085f * scale, dz = z + 0.075f * scale;
    const float d2 = dx * dx + dy * dy + dz * dz;
    const float outer = Exit * Exit * scale * scale;
    if (!(d2 < outer)) {
        return 0;
    }
    // Only a nearby watch needs a distance. Fade at the centreline too, so a
    // wrist moving across the face cannot jump straight from loud to silent.
    const float t = (Exit * scale - std::sqrt(d2)) / ((Exit - Full) * scale);
    const float lateral = (side - 0.05f * scale) / (0.035f * scale);
    return std::copysign(std::clamp(std::min(t, lateral), 0.0f, 1.0f), x);
}

enum class Sound : std::uint8_t { Hunter, Brass, Surgical };

constexpr Sound ForGlove(int glove) {
    switch (glove) {
    case 122000: // Choir instrument
    case 132000: // Pocket watches
    case 222000:
    case 352000:
    case 372000:
        return Sound::Brass;
    case 112000: // Surgical gloves and the other ampoule case
    case 342000:
        return Sound::Surgical;
    default:
        return Sound::Hunter;
    }
}

constexpr unsigned WhisperChance(int insight) {
    if (insight < 50 || insight > 99) return 0;
    return insight == 99 ? 90 : insight >= 60 ? 70 : 40;
}

struct GripOffset {
    float x{}, y{}, z{}; // tracking metres relative to the head
};

constexpr auto StaleNs = 100'000'000;

// Only the presenter publishes. Ticks and whispers have independent start times
// so a delayed buffer can never replace a tick with a whisper or replay either.
struct Cue {
    std::int64_t ns{}, tick_ns{}, whisper_ns{};
    float level{};
    Sound sound{};
    bool tock{};
    std::uint8_t take{};
    bool latch{}, muffled{};

    bool Active(std::int64_t now) const {
        return tick_ns && now - ns < StaleNs;
    }
};

class Clock {
public:
    void Step(float level, std::int64_t now, GripOffset grip, int glove, int insight,
              bool muffled = false);
    void Latch(std::int64_t now, bool closed);
    void Stop() {
        if (since_) Reset();
    }

private:
    friend class Mixer;
    static SeqLock<Cue> channel_;
    void Reset();
    GripOffset anchor_{};
    Cue cue_{};
    std::int64_t since_{}, next_{}, cooldown_{};
    int glove_{};
    bool rolled_{}, tock_{};
};

// 24 kHz mono S16LE, one tick/tock pair per case followed by three wordless takes.
constexpr std::size_t StrikeBytes = 2304 * 2;
constexpr std::size_t WhisperBytes = 3 * 24000 * 2;
constexpr std::size_t StrikeCount = 6;
constexpr std::size_t BankBytes = StrikeCount * StrikeBytes + 3 * WhisperBytes;

class Mixer {
public:
    explicit Mixer(std::span<const char> bank);
    void Mix(void* out, std::size_t frames, unsigned channels, unsigned rate, bool floats,
             std::int64_t now) {
        // Let an idle audio port skip the call and all buffer setup.
        const auto count = Clock::channel_.Count();
        if (count != seen_ || cue_.Active(now)) {
            MixActive(out, frames, channels, rate, floats, now, count);
        }
    }

private:
    void MixActive(void* out, std::size_t frames, unsigned channels, unsigned rate, bool floats,
                   std::int64_t now, std::uint64_t count);
    std::span<const char> bank_;
    std::array<std::uint16_t, StrikeCount> strike_bytes_{};
    std::uint64_t seen_{};
    Cue cue_{};
    struct Voice {
        std::span<const char> pcm{};
        double position{};
        float gain{};
    };
    Voice tick_{}, whisper_{};
    float whisper_gain_{};
    template <class T>
    void Play(Voice& voice, T* out, std::size_t frames, unsigned channels, unsigned rate,
              float target);
};

} // namespace VR::WatchAudio
