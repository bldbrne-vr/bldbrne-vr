// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <cstdint>

#include "core/vr/haptic_output.h"

namespace VR::Haptics {

// The two sprayers share a gun family. Use the equipped weapon to distinguish them,
// and the game's actual emissions as a heartbeat. Holding L2 alone cannot start a stream.
class Sprayer {
public:
    static constexpr int Rosmarinus = 180;
    static constexpr int Flamesprayer = 181;

    struct Drive {
        int weapon{};
        bool held{};
        bool can_fire{};
        float gain{};
        std::int64_t shot_ns{}; // newest confirmed emission this frame, zero if none
    };

    // Advance even under a hit so the stream resumes in phase. Leave discrete patterns,
    // other sustains and the runtime's gain, frequency and call throttling to the mixer.
    void Mix(Input& in, const Drive& d, std::int64_t now, bool playing) {
        const bool equipped = d.weapon == Flamesprayer || d.weapon == Rosmarinus;
        if (!equipped || !(d.gain > 0.0f) || (weapon && d.weapon != weapon) || now < last_shot) {
            if (weapon) *this = {};
            // Reject reports queued during a menu, weapon change or disabled frame.
            last_up = now;
            return;
        }
        weapon = d.weapon;
        const bool flame = weapon == Flamesprayer;
        if (d.held) {
            if (release || now - last_shot >= Timeout) {
                start = 0;
                release = 0;
            }
            // A late report from before a release must not ignite the next pull.
            if (d.shot_ns > std::max(last_shot, last_up) && d.shot_ns <= now &&
                now - d.shot_ns < Timeout) {
                last_shot = d.shot_ns;
                if (!start) start = now;
            }
        } else {
            last_up = now;
        }
        if (!start) return;

        // can_fire checks ammunition for the NEXT shot. Let the final confirmed burst
        // register, but don't keep buzzing on an empty tank or after a missed release.
        if (now - last_shot >= Timeout || (!d.can_fire && now - last_shot >= 65 * Ms)) {
            start = 0;
            return;
        }
        float level;
        if (d.held) {
            level = Burn(flame, (now - start) / Ms);
            last_level = level;
        } else {
            if (!release) release = now;
            const int ms = static_cast<int>((now - release) / Ms);
            if (ms >= (flame ? 90 : 140)) {
                start = 0;
                return;
            }
            // A last short sputter of fuel, or an even arcane fade.
            level = flame ? (ms < 30 ? 0.10f : ms < 60 ? 0.30f : 0.13f)
                          : last_level * (1.0f - static_cast<float>(ms) / 140.0f);
        }
        level = std::min(1.0f, level * std::min(d.gain, 1.5f));
        if (!playing && level > in.hum) {
            in.hum = level;
            in.hum_hz = flame ? 85.0f : 210.0f;
        }
    }

private:
    static constexpr std::int64_t Ms = 1'000'000;
    static constexpr std::int64_t Timeout = 230 * Ms;

    static float Burn(bool flame, std::int64_t ms) {
        if (ms < 80) {
            const float kick = flame ? 0.83f : 0.53f;
            const float base = flame ? 0.38f : 0.24f;
            const float t = std::max(0.0f, (static_cast<float>(ms) - 25.0f) / 55.0f);
            return kick + (base - kick) * t;
        }
        ms -= 80;
        if (flame) {
            // Uneven pressure. Interpolate between knots to avoid a train of sharp clicks.
            constexpr float pressure[]{0.38f, 0.51f, 0.42f, 0.47f, 0.34f, 0.48f, 0.52f, 0.39f};
            const auto i = (ms / 65) % 8;
            const float t = static_cast<float>(ms % 65) / 65.0f;
            return pressure[i] + (pressure[(i + 1) % 8] - pressure[i]) * t;
        }
        // A slow, smooth swell that reads even on amplitude-only controllers.
        const float phase = static_cast<float>(ms % 420) / 210.0f;
        const float t = std::min(phase, 2.0f - phase);
        return 0.24f + 0.17f * t * t * (3.0f - 2.0f * t);
    }

    int weapon{};
    std::int64_t start{}, last_shot{}, last_up{}, release{};
    float last_level{};
};

// One hand, one hit tick. Keep the existing wait behind recoil or a stronger impact.
// Space only spray ticks, from when they actually play. Drop intermediate hits so
// they cannot turn into a stray tick after the target has left the stream.
class GunHitTicks {
public:
    void BeginSpray() {
        spray_pending = last_spray = 0;
    }

    // Returns true when a new tick was queued (for the existing trace).
    bool Queue(std::int64_t now, bool gun, bool spray) {
        const bool first = !gun_pending && !spray_pending;
        if (gun) gun_pending = now;
        if (spray && (!last_spray || now - last_spray >= 150'000'000)) {
            spray_pending = now;
        }
        return first && (gun_pending || spray_pending);
    }

    bool Take(std::int64_t now, bool busy) {
        if (!gun_pending && !spray_pending) return false;
        if (now - gun_pending > MaxWait) gun_pending = 0;
        if (now - spray_pending > MaxWait) spray_pending = 0;
        if (busy || (!gun_pending && !spray_pending)) return false;
        if (spray_pending) last_spray = now;
        gun_pending = spray_pending = 0;
        return true;
    }

private:
    static constexpr std::int64_t MaxWait = 400'000'000;
    std::int64_t gun_pending{}, spray_pending{}, last_spray{};
};

} // namespace VR::Haptics
