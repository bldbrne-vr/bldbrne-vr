// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>

// The transformed Beast Claw's sound. The game loops s000000854 for as long as the beasthood is
// on: a rumble under a thin ringing at 6, 8, 10 and 12 kHz, which players took for a fault. In its
// place a beast breathes slowly in a dark hall, softly (the user's 2026-12-30 pick): our own
// sound, made from noise.
//  - the game's: its sound table (sprj_main.fev) is served from memory with that one sound
//    pointing at the game's own silent sample; the file on disk is untouched, every other sound
//    is as it was (bloodborne_kos_lights.cpp SilenceBeasthood);
//  - ours: while one of the game's effects that carry it is on the hunter (bloodborne_held.cpp).
// Pure (tests/test_beast_breath.cpp).
namespace VR::BeastBreath {

// SpEffects whose SpEffectVfxParam row (294) shows effect 854, whose sound this is: the beast
// blood's (3240) and the transformed Beast Claw's two.
constexpr bool Carries(std::int32_t effect) {
    return effect == 3240 || effect == 6660 || effect == 6661;
}

// The sound table's record of a wave: a u32 length, "bank/....wav" with its zero, then the bank's
// number, the wave's number in it and its length in ms.
constexpr std::string_view RingingWave = "bank/sprj_main/s000000854.wav";
constexpr std::string_view SilentWave = "bank/sprj_main/blank.wav";

// Where the first record of `wave` has its three numbers; nullopt: none, or cut off.
inline std::optional<std::size_t> WaveNumbers(std::span<const std::uint8_t> table,
                                              std::string_view wave) {
    const auto length = static_cast<std::uint32_t>(wave.size() + 1);
    const std::string_view text{reinterpret_cast<const char*>(table.data()), table.size()};
    for (std::size_t at = text.find(wave); at != text.npos; at = text.find(wave, at + 1)) {
        const std::size_t end = at + length;
        std::uint32_t stored = 0;
        if (at < 4 || end + 12 > table.size()) {
            continue;
        }
        std::memcpy(&stored, table.data() + at - 4, 4);
        if (stored == length && table[end - 1] == 0) {
            return end;
        }
    }
    return std::nullopt;
}

// The ringing's record given the silent wave's numbers. False (nothing changed) when either is
// not there: another version's table keeps its sound.
inline bool Silence(std::span<std::uint8_t> table) {
    const auto ringing = WaveNumbers(table, RingingWave);
    const auto silent = WaveNumbers(table, SilentWave);
    if (!ringing || !silent) {
        return false;
    }
    std::memmove(table.data() + *ringing, table.data() + *silent, 12);
    return true;
}

// When the beasthood was last seen on the hunter (steady clock; the game's update writes, the
// audio thread reads).
inline std::atomic<std::int64_t> on_ns{0};

constexpr const char* PcmFile = "src/resources/vr/beast_breath.pcm"; // 12 kHz stereo S16LE

// The loop, front left and right. Allocation-free; silent, a Mix is two compares.
class Mixer {
public:
    static constexpr double Rate = 12000.0;
    // By the user's ear in the game (2026-12-30: a third of this was too quiet): 5 dB below the
    // game's own sound.
    static constexpr float Gain = 0.0583f;
    static constexpr float InS = 1.2f;  // comes in over this ...
    static constexpr float OutS = 0.8f; // ... and dies away over this
    // Heard as the claw transforms, then it settles: after SettleAfterS down to Settled over
    // SettleS, so that a long fight never wears the player out with it.
    static constexpr float SettleAfterS = 10.0f;
    static constexpr float SettleS = 8.0f;
    static constexpr float Settled = 0.7f;
    static constexpr std::int64_t StaleNs = 200'000'000; // not seen for this long: it is over

    explicit Mixer(std::span<const char> pcm = {}) : pcm_(pcm) {}

    [[nodiscard]] float Level() const {
        return level_;
    }

    void Mix(void* buffer, std::size_t frames, unsigned channels, unsigned rate, bool is_float,
             std::int64_t seen, std::int64_t now) {
        const bool on = seen > 0 && now - seen < StaleNs;
        if ((!on && level_ == 0.0f) || !buffer || !rate || pcm_.size() < 4 * 4 ||
            (channels != 1 && channels != 2 && channels != 8)) {
            return;
        }
        if (level_ == 0.0f) {
            pos_ = 0.0; // each time from the breath in
            played_ = 0.0f;
        }
        if (is_float) {
            Run(static_cast<float*>(buffer), frames, channels, rate, on);
        } else {
            Run(static_cast<std::int16_t*>(buffer), frames, channels, rate, on);
        }
    }

private:
    [[nodiscard]] float At(std::size_t frame, unsigned ear) const {
        std::int16_t v = 0;
        std::memcpy(&v, pcm_.data() + frame * 4 + ear * 2, 2);
        return static_cast<float>(v) / 32768.0f;
    }
    template <class T>
    static void Add(T& d, float v) {
        if constexpr (std::is_same_v<T, float>) {
            d = std::clamp(d + v, -1.0f, 1.0f);
        } else {
            d = static_cast<T>(std::clamp(std::lround(d + v * 32768.0f), -32768L, 32767L));
        }
    }
    template <class T>
    void Run(T* out, std::size_t frames, unsigned channels, unsigned rate, bool on) {
        const std::size_t count = pcm_.size() / 4;
        const double step = Rate / rate;
        const float slope = on ? 1.0f / (InS * static_cast<float>(rate))
                               : -1.0f / (OutS * static_cast<float>(rate));
        const float settled = std::clamp((played_ - SettleAfterS) / SettleS, 0.0f, 1.0f);
        const float loud = Gain * (1.0f - (1.0f - Settled) * settled);
        played_ = std::min(played_ + static_cast<float>(frames) / static_cast<float>(rate),
                           SettleAfterS + SettleS);
        for (std::size_t i = 0; i < frames; ++i) {
            level_ = std::clamp(level_ + slope, 0.0f, 1.0f);
            if (level_ == 0.0f) {
                return;
            }
            const auto a = static_cast<std::size_t>(pos_);
            const std::size_t b = a + 1 < count ? a + 1 : 0;
            const float t = static_cast<float>(pos_ - static_cast<double>(a));
            const float gain = level_ * level_ * loud; // (even to the ear)
            const float left = (At(a, 0) + (At(b, 0) - At(a, 0)) * t) * gain;
            const float right = (At(a, 1) + (At(b, 1) - At(a, 1)) * t) * gain;
            if (channels == 1) {
                Add(out[i], 0.5f * (left + right));
            } else {
                Add(out[i * channels], left);
                Add(out[i * channels + 1], right);
            }
            pos_ += step;
            if (pos_ >= static_cast<double>(count)) {
                pos_ -= static_cast<double>(count);
            }
        }
    }

    std::span<const char> pcm_;
    double pos_{0.0};
    float level_{0.0f};
    float played_{0.0f}; // s since it came in
};

} // namespace VR::BeastBreath
