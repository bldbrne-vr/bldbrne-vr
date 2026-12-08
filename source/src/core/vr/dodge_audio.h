// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include "core/vr/clip_audio.h"
#include "core/vr/dodge_pcm.h"

namespace VR::DodgeAudio {

constexpr std::int64_t StartFreshNs = 120'000'000;
constexpr float LeanGain = 1.03f;
constexpr float DuckGain = 0.82f;

// Fixed PCM for the process lifetime. Each cue can finish its tail across a change of gesture.
class Mixer : public ClipAudio::Player {
public:
    Mixer(std::span<const std::int16_t> pcm, float gain)
        : ClipAudio::Player({.gain = gain, .start_fresh_ns = StartFreshNs}) {
        SetPcm({reinterpret_cast<const char*>(pcm.data()), pcm.size_bytes()});
    }

    static ClipAudio::Frame Cue(std::int64_t ns) {
        return {.id = static_cast<std::uint64_t>(ns), .state = ClipAudio::PlayOut, .ns = ns};
    }
};

class LeanMixer {
public:
    void Mix(void* buffer, std::size_t frames, unsigned channels, unsigned rate, bool is_float,
             std::int64_t ns, std::int64_t now) {
        // A reset or an old cue seen when a port opens must not use up a pick.
        const bool start = ns != last_ns_ && ns > 0 && now >= 0 &&
                           now - ns > -StartFreshNs && now - ns < StartFreshNs;
        last_ns_ = ns;
        if (start) {
            // Shuffle each pair. Use the cue's time for the first pick and its partner for the next.
            if (second_in_pair_) {
                selected_ ^= 1u;
            } else {
                selected_ = static_cast<unsigned>((static_cast<std::uint64_t>(ns) *
                                                   11400714819323198485ull) >> 63);
                // At the boundary of two pairs, prefer the idle voice over restarting a live tail.
                if (voices_[selected_].Playing() && !voices_[selected_ ^ 1u].Playing()) {
                    selected_ ^= 1u;
                }
            }
            second_in_pair_ = !second_in_pair_;
        }
        for (unsigned i = 0; i < voices_.size(); ++i) {
            const bool trigger = start && i == selected_;
            if (trigger || voices_[i].Playing()) {
                voices_[i].Mix(buffer, frames, channels, rate, is_float, Mixer::Cue(trigger ? ns : 0),
                               now);
            }
        }
    }

private:
    std::array<Mixer, 2> voices_{Mixer(LongAirWash, LeanGain), Mixer(OpenAirSlip, LeanGain)};
    std::int64_t last_ns_{};
    unsigned selected_{};
    bool second_in_pair_{};
};

} // namespace VR::DodgeAudio
