// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <array>
#include <span>
#include <cstdint>
#include "core/vr/clip_audio.h"
#include "core/vr/coop_touch.h"
#include "core/vr/coop_touch_pcm.h"

namespace VR::Coop::Touch {
// The samples live in the executable. No synthesis, file access or decoding
// on the audio thread. A delayed revive confirmation is haptic only.
class Mixer {
    std::array<Listener, 2> ears{};
    std::array<ClipAudio::Player, 4> voices{
        ClipAudio::Player{{.58f}}, ClipAudio::Player{{.61f}},
        ClipAudio::Player{{.28f}}, ClipAudio::Player{{.35f}}};
    std::array<ClipAudio::Frame, 4> state{};

public:
    Mixer() {
        const auto pcm = [](const auto& clip) {
            return std::span<const char>{reinterpret_cast<const char*>(clip), sizeof(clip)};
        };
        voices[0].SetPcm(pcm(SlapPcm));
        voices[1].SetPcm(pcm(BumpPcm));
        voices[2].SetPcm(pcm(ClaspPcm));
        voices[3].SetPcm(pcm(GlassPcm));
    }
    void Mix(void* out, size_t frames, unsigned channels, unsigned rate, bool floats, Time now) {
        unsigned starts = 0;
        for (unsigned i = 0; i < 2; ++i) {
            const Cue cue = ears[i].Poll(i, now);
            if (cue < Cue::Slap || cue > Cue::Glass)
                continue;
            const auto voice = static_cast<unsigned>(cue) - static_cast<unsigned>(Cue::Slap);
            starts |= 1u << voice;
            auto& s = state[voice];
            ++s.id;
            s.state = ClipAudio::PlayOut;
            s.ns = now;
            s.pitch = 1.f + .012f * (static_cast<int>(s.id % 5) - 2);
        }
        for (size_t i = 0; i < voices.size(); ++i) {
            if ((starts & (1u << i)) || voices[i].Playing())
                voices[i].Mix(out, frames, channels, rate, floats, state[i], now);
        }
    }
};
} // namespace VR::Coop::Touch
