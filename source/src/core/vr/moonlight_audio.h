// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include "core/vr/clip_audio.h"
#include "core/vr/grind_audio.h"
#include "core/vr/moonlight.h"

namespace VR::Moonlight {

// Quiet, seamless metallic resonance. Precompute at compile time. The existing
// mixer smooths pitch and gain, and releases to silence on a stale pose.
inline constexpr auto Hum = [] {
    std::array<std::int16_t, 2400> pcm{};
    // 10, 20 and 31 complete cycles in 100 ms at 24 kHz.
    auto add = [&](double cosine, double sine, double gain) {
        double x = gain, y = 0;
        for (auto& sample : pcm) {
            sample += static_cast<std::int16_t>(y);
            const double next = x * cosine - y * sine;
            y = x * sine + y * cosine;
            x = next;
        }
    };
    add(.999657324976, .026176948308, 4800);
    add(.998629534755, .052335956243, 1450);
    add(.996708512156, .081068747348, 590);
    return pcm;
}();

inline float HumPitch(const Light& light) {
    // Follow the runes' existing pulse and fades. Swing and kill flashes only get
    // the original small pitch bend. The mixer smooths the pitch between buffers.
    return .86f + .12f * light.level + .06f * (light.strength - light.level) +
           .10f * (light.rune_gain - .7f) - .038f * light.hum_dip;
}

class HumMixer {
    Grind::GrindMixer loop{{reinterpret_cast<const char*>(Hum.data()), sizeof(Hum)}};

    // Share the decoded charge clip, with independent playback so a normal charged
    // attack can still ring. Only the local sword can start this voice.
    ClipAudio::Player chime{{.23f}};
    ClipAudio::Frame cue{};
    std::uint64_t checked_hits{};
    float swell{};

    bool StartChime(Time now) {
        const auto version = hits.Count();
        if (version == checked_hits) return false;
        Hits h{};
        if (!hits.Load(h, 2)) return false;
        // Leave a little space for the impact. Never play a late cue after a stall,
        // a fifth strike, damage, a new pull or a change of equipment or session.
        const Time age = now - h.ns;
        if (age < 110'000'000) return false;
        if (age >= 260'000'000 || h.Live(now) != ReadyHits ||
            !h.Current(equipped_since.load(std::memory_order_relaxed))) {
            checked_hits = version;
            return false;
        }
        // A concurrent trigger update can miss one read. Retry only inside the cue window.
        Charge c{};
        if (!ReadCharge(now, c)) return false;
        checked_hits = version;
        if (!c.held || !c.full || c.since > h.ns) return false;
        cue = {static_cast<std::uint64_t>(h.ns), ClipAudio::PlayOut, now, 1.f, .78f};
        return true;
    }

public:
    void SetChime(std::span<const char> pcm) { chime.SetPcm(pcm); }

    void Mix(void* out, std::size_t frames, unsigned channels, unsigned rate, bool floats,
             Time now) {
        Light light{};
        Grind::GrindFrame frame{};
        const bool active = Latest(now, light);
        if (!active && loop.Level() == 0.f && !chime.Playing()) return;
        // +2% gain per early stack, then pulse between +7% and +14% on the fourth.
        // Ease once per buffer so losing charge doesn't step the output gain.
        const float runes = active ? light.rune_gain : .7f;
        const float target = .09f * (runes - .7f) + .03f * std::max(runes - 1.f, 0.f);
        swell = loop.Level() == 0.f ? target : swell + .25f * (target - swell);
        if (swell < .00001f) swell = 0.f;
        frame.volume = .45f + swell;
        if (active) {
            frame.ns = std::min(now, light.ns);
            frame.level = light.level;
            frame.pitch = HumPitch(light);
        }
        loop.Mix(out, frames, channels, rate, floats, frame, now);

        // Only the fourth stack carries the runes above 1. Fade out over 30 ms
        // when the blade goes dark or the burst takes over.
        if (active && light.level == 1.f && light.rune_gain > 1.f && chime.HasPcm()) {
            if (!StartChime(now) && !chime.Playing()) return;
        } else {
            if (!chime.Playing()) return;
            cue.state = ClipAudio::Off;
        }
        chime.Mix(out, frames, channels, rate, floats, cue, now);
    }
};

} // namespace VR::Moonlight
