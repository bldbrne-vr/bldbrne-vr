// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <cmath>

#include "core/vr/whip_chain.h"

// The Threaded Cane's whip spun overhead (the user, 2026-12-21: "swinging [it] above my head doesn't
// feel as good as it did a long time ago"; "only if we spin it overhead I want it to be different
// (like before, more light more extended forward)"). The weighted chain of 2026-10-13 made the
// lashes, but a spin's tip fell 42 - 79 degrees behind the hand and sank to its height (20 - 27
// degrees and 0.9 m over it before). Recognized here, a spin is flown lighter: less air drag and
// weight, no bend at the hilt, and a soft pull toward the cane's own line. Lashes keep theirs.
//
// Pure (tests/test_whip_chain.cpp).
namespace VR::Whip {

struct CaneSpinInput {
    float dt{};          // s, this game frame
    B::Vec3 hand{};      // world, m
    B::Vec3 weapon{};    // the cane's line (unit), hand to tip
    B::Vec3 feet{};      // the hunter's, and his facing: his walk and turns are no spin
    B::Vec3 facing{};
    bool body_ok{};
    float eye_y{};       // the player's eyes (world)
    bool eye_ok{};
    bool driven{};       // the whip form, swings allowed
};

class CaneSpin {
public:
    static constexpr float FarM = 0.4f;       // read this far out along the cane (a spin is mostly
                                              // the wrist's)
    static constexpr float MinSpeed = 1.2f;   // m/s, level, of that point
    static constexpr float MinRate = 3.0f;    // rad/s round the vertical (about half a turn a second)
    static constexpr float MaxStep = 1.0f;    // rad in one frame: a stroke turning back, no spin
    static constexpr float MaxSteep = 0.6f;   // its climb and fall against its level speed
    static constexpr float FromTurn = 4.8f;   // rad turned one way round: it starts to count ...
    static constexpr float FullTurn = 6.2f;   // ... and is a spin (a lash turns under 3.8, half a figure eight 4.6)
    static constexpr float UpM = -0.10f;      // the hand against the eyes: to begin ...
    static constexpr float KeepUpM = -0.28f;  // ... and to go on
    static constexpr float LostS = 0.12f;     // not turning on this long: over
    static constexpr float InS = 0.12f;       // the light chain blends in ...
    static constexpr float OutS = 0.22f;      // ... and out (a lash thrown from the spin flies off it)

    // How much of a spin it is, 0 .. 1.
    float Step(const CaneSpinInput& in) {
        const float dt = std::isfinite(in.dt) ? std::clamp(in.dt, 0.0f, 0.25f) : 0.0f;
        if (!(dt > 0.0f)) {
            return weight_;
        }
        const bool ok = in.driven && in.body_ok && in.eye_ok && B::IsFinite(in.hand) &&
                        B::IsFinite(in.weapon) && B::LengthSq(in.weapon) > 0.5f &&
                        B::IsFinite(in.feet) && B::IsFinite(in.facing) && std::isfinite(in.eye_y);
        const B::Vec3 point = in.hand + B::Normalize(in.weapon) * FarM;
        bool turning = false, moving = false;
        if (ok && have_ && dt < 0.1f) {
            float turn = std::atan2(facing_.z * in.facing.x - facing_.x * in.facing.z,
                                    facing_.x * in.facing.x + facing_.z * in.facing.z);
            turn = std::isfinite(turn) ? turn : 0.0f;
            const B::Vec3 was =
                in.feet + B::Rotate(B::AxisAngle({0.0f, 1.0f, 0.0f}, turn), point_ - feet_);
            const B::Vec3 v = (point - was) * (1.0f / dt);
            const float level = std::hypot(v.x, v.z);
            // A rising strike out of a spin must not fight the leveling spring during
            // the normal fade. Keep small vertical bobbing and shallow wrist tilts.
            if (weight_ > 0.0f && v.y > MinSpeed && v.y > MaxSteep * level) {
                Reset();
                return 0.0f;
            }
            if (level >= MinSpeed && level < 40.0f && std::abs(v.y) <= MaxSteep * level) {
                // The heading, his own turn taken out, against the last one.
                const float heading = std::atan2(v.x, v.z) - turn_sum_ - turn;
                if (have_heading_) {
                    float d = heading - heading_;
                    d -= 2.0f * B::Pi * std::round(d / (2.0f * B::Pi));
                    if (std::abs(d) > MaxStep) {
                        d = rate_ = turned_ = 0.0f;
                    }
                    rate_ += (d / dt - rate_) * (1.0f - std::exp(-dt / 0.05f));
                    if (std::abs(rate_) >= MinRate && (turned_ == 0.0f || rate_ * turned_ > 0.0f)) {
                        turned_ += d;
                        turning = true;
                    }
                }
                heading_ = heading;
                have_heading_ = moving = true;
            }
            turn_sum_ += turn;
        }
        point_ = point;
        feet_ = in.feet;
        facing_ = in.facing;
        have_ = ok;
        lost_ = turning ? 0.0f : lost_ + dt;
        still_ = moving ? 0.0f : still_ + dt;
        have_heading_ = have_heading_ && moving; // (only from one frame to the next)
        if (still_ >= LostS) {
            rate_ = 0.0f;
        }
        const float up = ok ? in.hand.y - in.eye_y : -10.0f;
        if (!ok || lost_ >= LostS || up < (weight_ > 0.0f ? KeepUpM : UpM)) {
            turned_ = 0.0f;
        }
        const float t =
            std::clamp((std::abs(turned_) - FromTurn) / (FullTurn - FromTurn), 0.0f, 1.0f);
        const float want = t * t * (3.0f - 2.0f * t);
        weight_ += (want - weight_) * (1.0f - std::exp(-dt / (want > weight_ ? InS : OutS)));
        if (want <= 0.0f && weight_ < 0.005f) {
            weight_ = 0.0f;
        }
        return weight_;
    }
    void Reset() {
        *this = {};
    }
    float Weight() const {
        return weight_;
    }

private:
    bool have_{false}, have_heading_{false};
    B::Vec3 point_{}, feet_{}, facing_{};
    float heading_{}, rate_{}, turned_{}, turn_sum_{};
    float lost_{10.0f}, still_{10.0f};
    float weight_{0.0f};
};

// The Cane's chain while spun overhead (`w` CaneSpin's weight).
inline void ApplyCaneSpin(float w, ChainConfig& c) {
    w = std::isfinite(w) ? std::clamp(w, 0.0f, 1.0f) : 0.0f;
    const auto to = [w](float& v, float spun) { v += (spun - v) * w; };
    to(c.damp, 0.7f);
    to(c.gravity, 4.5f);
    to(c.hilt_flex, 0.0f);
    c.spin_drive = 22.0f * w;
}

} // namespace VR::Whip
