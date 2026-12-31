// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <cstdint>

#include "core/vr/gun_aim.h"
#include "core/vr/haptic_output.h"

namespace VR::Haptics {

// The envelope carries the character of each shot even on amplitude-only controllers.
// Frequency selection and fallback are handled by Output, just as for melee impacts.
struct ShotFeel {
    float peak, attack_ms, attack_hz;
    float tail, decay_ms, decay_hz;
};

constexpr ShotFeel Gunshot(Gun::Family family, int weapon) {
    using F = Gun::Family;
    switch (family) {
    case F::Pistol:
        if (weapon == 141) { // Evelyn shares the Hunter Pistol's firing behaviour.
            return {0.96f, 19, 260, 0.42f, 68, 165};
        }
        return {1.0f, 25, 220, 0.55f, 90, 130};
    case F::Repeating:
        return {1.0f, 32, 195, 0.65f, 112, 105};
    case F::Blunderbuss:
        return {1.0f, 46, 145, 0.66f, 145, 80};
    case F::Rifle:
        return {1.0f, 40, 180, 0.60f, 140, 100};
    case F::Piercing:
        return {1.0f, 23, 245, 0.56f, 170, 90};
    case F::Cannon:
        return {1.0f, 30, 160, 0.45f, 150, 80};
    case F::ChurchCannon:
        return {0.9f, 30, 180, 0.40f, 120, 100};
    case F::Gatling:
        return {0.70f, 18, 220, 0, 0, 0}; // separate rotor between rounds
    default:
        return {};
    }
}

// One stream for the equipped gun. Only confirmed emissions can start or sustain it.
class ContinuousGun {
public:
    static constexpr int Rosmarinus = 180;
    static constexpr int Flamesprayer = 181;
    static constexpr int Gatling = 330;

    struct Drive {
        int weapon{};
        bool held{};
        bool can_fire{};
        float gain{};
        std::int64_t shot_ns{}; // newest confirmed emission this frame, zero if none

        // A quiet motor update replaces the pulse at the runtime, even while the
        // mixer's minimum-on timer would otherwise keep it alive. Only defer the motor.
        bool ProtectPulse(const Output& out, const Config& config, std::int64_t now) const {
            return weapon == Gatling && out.vibrating && now - out.onset_ns < config.min_on_ns;
        }
    };

    // GameShot can wait in the queue through a menu or a weapon swap. Guard both
    // the individual Gatling pulse and the stream. The final round may land after
    // trigger release. The game thread can also emit during this frame's input poll.
    bool Confirm(Drive& d, std::int64_t shot, std::int64_t player_since, std::int64_t now) const {
        if (!d.weapon || shot < player_since || shot <= last_up || shot <= last_shot ||
            shot <= d.shot_ns || now - shot >= Timeout) {
            return false;
        }
        d.shot_ns = shot;
        return true;
    }

    // Advance even under a hit so the stream resumes in phase. Leave discrete patterns,
    // other sustains and the runtime's gain, frequency and call throttling to the mixer.
    void Mix(Input& in, const Drive& d, std::int64_t now, bool playing) {
        const bool rotor = d.weapon == Gatling;
        const bool equipped = d.weapon == Flamesprayer || d.weapon == Rosmarinus || rotor;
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
                if (!start) start = rotor ? now : d.shot_ns;
            }
        } else {
            last_up = now;
        }
        if (!start) return;

        if (rotor) {
            // Keep the motor below each round. Coast down on release or when emissions
            // stop, even if the trigger stays held. Never fade over a new trigger pull.
            if (!d.held && !release) release = now;
            const auto coast = std::max(now - last_shot - 110 * Ms, release ? now - release : 0);
            if (coast >= 120 * Ms) {
                start = 0;
                return;
            }
            if (!playing) {
                const float spin = std::clamp(static_cast<float>(now - start - coast) / (150 * Ms),
                                              0.0f, 1.0f);
                const float fade = 1.0f - static_cast<float>(coast) / (120 * Ms);
                const float level = (0.09f + 0.11f * spin) * fade * std::min(d.gain, 1.5f);
                if (level > in.hum) {
                    in.hum = level;
                    in.hum_hz = 75.0f + 40.0f * spin * fade;
                }
            }
            return;
        }

        // can_fire checks ammunition for the NEXT shot. Let the final confirmed burst
        // register, but don't keep buzzing on an empty tank or after a missed release.
        if (now - last_shot >= Timeout || (!d.can_fire && now - last_shot >= 65 * Ms)) {
            start = 0;
            return;
        }
        float level;
        if (d.held) {
            level = Burn(flame, now - start);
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

    static float Burn(bool flame, std::int64_t elapsed_ns) {
        if (elapsed_ns < 80 * Ms) {
            const float kick = flame ? 0.83f : 0.53f;
            const float base = flame ? 0.38f : 0.24f;
            const float t = std::max(0.0f, (static_cast<float>(elapsed_ns) - 25e6f) / 55e6f);
            return kick + (base - kick) * t;
        }
        return Gun::SprayPressure(flame, elapsed_ns);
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
