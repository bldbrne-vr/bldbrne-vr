// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

#include "core/vr/item_audio.h"

namespace VR::ColdOne {

// Eight distinct recordings, edited offline (CREDITS.md). One embedded bank, one
// voice. The beer's event ID survives refills and is independent of other items.
inline constexpr std::size_t SipTakes = 8;
inline constexpr std::size_t SipBytes = 320 * 24 * sizeof(std::int16_t);
std::span<const char> SipBank();

inline std::span<const char> SipTake(std::span<const char> bank, std::uint64_t id) {
    if (!id || bank.size() != SipBytes * SipTakes)
        return {};
    // Shift the starting take after each full round, so consecutive bottles
    // sound different while every round still plays all eight takes once.
    const auto index = id - 1;
    const auto take = (index % SipTakes + 3 * (index / SipTakes)) % SipTakes;
    return bank.subspan(take * SipBytes, SipBytes);
}

class SipMixer {
public:
    using Fallback = std::span<const char> (*)();
    explicit SipMixer(std::span<const char> bank, Fallback fallback = nullptr)
        : bank_(bank), fallback_(fallback) {}

    void Mix(void* buffer, std::size_t frames, unsigned channels, unsigned rate, bool is_float,
             ClipAudio::Frame cue, std::int64_t now) {
        if (cue.id != last_) {
            last_ = cue.id;
            // A stalled audio thread can miss the end of the previous take. Start
            // cleanly on the latest one even when the old player is still active.
            const auto pcm = SipTake(bank_, cue.id);
            voice_ = ItemAudio::Mixer(ItemAudio::BeerSip);
            voice_.SetPcm(pcm.empty() && fallback_ ? fallback_() : pcm);
        } else if (!voice_.Playing()) {
            return;
        }
        voice_.Mix(buffer, frames, channels, rate, is_float, cue, now);
    }

private:
    std::span<const char> bank_;
    Fallback fallback_;
    std::uint64_t last_{};
    ItemAudio::Mixer voice_{ItemAudio::BeerSip};
};

// The hiss of a bottle opened, and of a shaken beer fizzing (higher and quieter).
// A short pop as the cap lets go, then gas escaping, dying away. 24 kHz mono S16.
inline constexpr int FizzRate = 24000, FizzMs = 700;
// The shaken beer fizzes aloud each time its fizz has risen this much, FizzSayNs apart at least.
inline constexpr float FizzSayStep = 0.07f;
inline constexpr std::int64_t FizzSayNs = 220'000'000;

inline std::vector<std::int16_t> FizzPcm() {
    const int n = FizzRate * FizzMs / 1000;
    std::vector<std::int16_t> pcm(static_cast<std::size_t>(n));
    std::uint32_t seed = 0x00C01D01u;
    float last = 0.0f, low = 0.0f;
    for (int i = 0; i < n; ++i) {
        seed = seed * 1664525u + 1013904223u;
        const float white = static_cast<float>(seed >> 8) / 8388608.0f - 1.0f; // -1 .. 1
        // The hiss: the noise's quick changes (its low rumble out), a little of its body kept.
        const float bright = white - 0.86f * last;
        last = white;
        low += (white - low) * 0.18f;
        const float t = static_cast<float>(i) / FizzRate;
        // In within 2 ms; the pop's burst over 12 ms; the gas: most of it gone in 0.2 s, the
        // last of it by the end.
        const float attack = std::min(t / 0.002f, 1.0f);
        const float pop = std::exp(-t / 0.012f);
        const float gas = 0.62f * std::exp(-t / 0.085f) + 0.38f * std::exp(-t / 0.26f);
        const float tail = std::min((static_cast<float>(FizzMs) / 1000.0f - t) / 0.06f, 1.0f);
        const float thump = std::sin(6.2831853f * 760.0f * t) * std::exp(-t / 0.016f);
        const float v = attack * tail *
                        ((0.50f * bright + 0.10f * low) * (0.55f * gas + 0.45f * pop) + 0.22f * thump);
        pcm[static_cast<std::size_t>(i)] =
            static_cast<std::int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 24000.0f));
    }
    return pcm;
}

} // namespace VR::ColdOne
