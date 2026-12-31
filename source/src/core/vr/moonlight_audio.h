// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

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
    // A gentle dip just before a charge expires. The loop already smooths pitch.
    return .86f + .12f * light.level + .06f * (light.strength - light.level) - .03f * light.hum_dip;
}

class HumMixer {
    Grind::GrindMixer loop{{reinterpret_cast<const char*>(Hum.data()), sizeof(Hum)}};

public:
    void Mix(void* out, std::size_t frames, unsigned channels, unsigned rate, bool floats,
             Time now) {
        Light light{};
        Grind::GrindFrame frame{};
        frame.volume = .45f;
        if (Latest(now, light)) {
            frame.ns = std::min(now, light.ns);
            frame.level = light.level;
            frame.pitch = HumPitch(light);
        } else if (loop.Level() == 0.f) {
            return;
        }
        loop.Mix(out, frames, channels, rate, floats, frame, now);
    }
};

} // namespace VR::Moonlight
