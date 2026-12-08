// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// The Great Cold One's own sound (core/vr/cold_one.h): the hiss of a bottle opened, and of a
// shaken beer fizzing (played again, higher and quieter). Made here, no recording: noise with
// its low end taken out, a short pop as the cap lets go, then gas escaping, dying away. 24 kHz
// mono S16, as the item clips are (core/vr/item_audio.h); FizzMs long. Its swallow is the game's
// own (ItemAudio::Gulp).
namespace VR::ColdOne {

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
