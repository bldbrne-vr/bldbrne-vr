// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

// VR body: the hunter's facing (vr.ini body_facing), pure (no emulator state) so the unit tests
// (tests/test_body_facing.cpp) can drive it. The VR rule: the hunter's heading changes only with
// the turn stick (snap or smooth turns) and with your own real heading, never with locomotion.
// Walking, sprinting, rolling or stepping in any direction moves him relative to that heading
// (core/vr/bloodborne_facing.cpp makes the game strafe instead of turning him round).
//
// The heading follows the view's yaw lazily: glancing sideways leaves him as he is until the view
// is more than `deadzone` from him (`moving_deadzone` while the left stick moves him, so he walks
// where you look), then he turns toward the view (time constant `tau`) until he is within `settle`
// of it. Snap and smooth turns use the camera's actual applied turn, independently of head
// movement or tracking-space changes. Angles are game yaw (radians, + = turned right),
// times seconds. At rest a downward glance gives the head more room to turn independently.
namespace VR::Body {

struct FacingParams {
    float deadzone{0.6108652f};        // 35 deg
    float moving_deadzone{0.2617994f}; // 15 deg
    float tau{0.25f};
    float settle{0.0349066f}; // 2 deg
};

inline float FacingWrap(float a) {
    constexpr float Pi = 3.14159265358979f;
    a = std::fmod(a + Pi, 2.0f * Pi);
    if (a < 0.0f) {
        a += 2.0f * Pi;
    }
    return a - Pi;
}

// A large difference between the copied world pose and physics is normally
// suspect. Accept it only for the exact idle turn we just wrote in flat mode.
struct FlatIdleTurn {
    const void* hunter{};
    std::int64_t when_ns{};
    float from{}, to{};

    [[nodiscard]] bool Matches(const void* chr, std::int64_t now, float world, float physics) const {
        return hunter && hunter == chr && now >= when_ns && now - when_ns <= 50'000'000 &&
               std::abs(FacingWrap(world - from)) < 1e-3f &&
               std::abs(FacingWrap(physics - to)) < 1e-3f;
    }
};

// A running total lets us read the same camera tick twice or skip one without
// duplicating or losing a turn. A recenter changes tracking space but not this total.
struct FacingView {
    float turn_yaw{0.0f}; // accumulated artificial turns, wrapped to +/- pi
    float view{0.0f};
    float pitch{0.0f}; // radians, positive down
};

// Looking into the hip pouch should not turn it away from the reaching hand.
inline float IdleYawFollow(float pitch) {
    constexpr float Deg = 3.14159265358979f / 180.0f;
    constexpr float Start = 35.0f * Deg, Hold = 54.0f * Deg;
    if (!(pitch > Start)) {
        return 1.0f;
    }
    if (pitch >= Hold) {
        return 0.0f;
    }
    const float t = (Hold - pitch) / (Hold - Start);
    return t * t * (3.0f - 2.0f * t);
}

class FacingTracker {
public:
    // Starts over at the hunter's current heading.
    void Reset(float chr_yaw) {
        have_ = true;
        have_view_ = false;
        facing_ = FacingWrap(chr_yaw);
        held_gap_ = 0.0f;
        hip_captured_ = false;
        stick_pending_ = false;
        catching_ = false;
    }

    [[nodiscard]] bool Valid() const {
        return have_;
    }
    [[nodiscard]] float Facing() const {
        return facing_;
    }
    [[nodiscard]] bool Catching() const {
        return catching_;
    }
    // The artificial turns taken so far (logs, tests).
    [[nodiscard]] float Turned() const {
        return turned_;
    }

    // One update with this tick's view; returns the heading he should have now.
    float Step(const FacingView& v, bool moving, float dt, const FacingParams& p,
               std::optional<float> idle_yaw = std::nullopt) {
        if (!have_) {
            Reset(v.view);
        }
        const float follow = moving ? 1.0f : IdleYawFollow(v.pitch);
        // IdleTurn eases the actual hips toward our target. On entering a deep glance,
        // discard any remaining automatic turn at the hips, before adding this tick's
        // stick input. An unfinished deliberate turn must still reach its target.
        if (stick_pending_ &&
            (moving || (idle_yaw && std::abs(FacingWrap(facing_ - *idle_yaw)) <= p.settle))) {
            stick_pending_ = false;
        }
        if (follow == 0.0f && !hip_captured_ && !stick_pending_ && idle_yaw) {
            facing_ = *idle_yaw;
        }
        hip_captured_ = follow == 0.0f && idle_yaw.has_value();
        if (have_view_ && v.turn_yaw != last_turn_yaw_) {
            // Both headings are wrapped. Avoid adding and subtracting pi on every
            // small smooth turn, which otherwise rounds away part of the change.
            const auto wrap = [](float yaw) {
                constexpr float Pi = 3.14159265358979f;
                return yaw >= -Pi && yaw < Pi ? yaw : FacingWrap(yaw);
            };
            const float turn = wrap(v.turn_yaw - last_turn_yaw_);
            facing_ = wrap(facing_ + turn);
            turned_ += turn;
            stick_pending_ = !moving;
        }
        last_turn_yaw_ = v.turn_yaw;
        have_view_ = true;
        const float error = FacingWrap(v.view - facing_);
        const float dead = moving ? std::min(p.moving_deadzone, p.deadzone) : p.deadzone;
        float gap = std::abs(error);
        const bool releasing = !moving && held_gap_ > dead;
        const auto turn = [&](float allowed, float settle, float limit) {
            if (gap > allowed) {
                catching_ = true;
            } else if (gap <= settle || (releasing && gap <= dead)) {
                catching_ = false;
            }
            if (catching_) {
                // Scale elapsed time so a held glance behaves alike at different refresh rates.
                const float k = p.tau > 0.0f ? 1.0f - std::exp(-std::max(dt, 0.0f) * follow / p.tau)
                                             : follow;
                float step = error * k;
                if (std::abs(error - step) > limit) {
                    step = error - std::copysign(limit, error);
                }
                facing_ = FacingWrap(facing_ + step);
                gap = std::abs(FacingWrap(v.view - facing_));
                if (gap <= settle) {
                    catching_ = false;
                }
            }
        };
        if (follow == 1.0f && !releasing) {
            // Normal turning and walking need no extra gap or pitch-dependent limits.
            held_gap_ = 0.0f;
            turn(dead, p.settle, dead);
            return facing_;
        }
        // A belt glance widens the idle deadzone up to 60 degrees. Larger physical
        // turns still carry the hunter along, even looking straight down. Never
        // narrow a wider user-configured deadzone.
        constexpr float BeltLimit = 60.0f * (3.14159265358979f / 180.0f);
        const float wide = std::max(dead, BeltLimit);
        if (follow == 0.0f) {
            catching_ = false;
            if (gap > wide) {
                facing_ = FacingWrap(v.view - std::copysign(wide, error));
            }
            held_gap_ = std::min(gap, wide);
            return facing_;
        }
        const float allowed = dead + (wide - dead) * (1.0f - follow);
        const float settle = p.settle + (wide - p.settle) * (1.0f - follow);
        // Release the extra gap through normal easing as the head lifts. If the
        // head itself returns inside the normal deadzone, cancel that catch-up.
        const float limit = std::max(allowed, held_gap_);
        turn(allowed, settle, limit);
        held_gap_ = limit > dead ? gap : 0.0f;
        return facing_;
    }

private:
    bool have_{false};
    bool have_view_{false};
    bool catching_{false};
    bool hip_captured_{false};
    bool stick_pending_{false};
    float facing_{0.0f};
    float turned_{0.0f};
    float held_gap_{0.0f};
    float last_turn_yaw_{};
};

// The game's lock point stand-in that turns him to `yaw`: `distance` ahead of his position along
// the heading, at `height` above it (game units). Game axes: forward = (sin yaw, 0, cos yaw).
struct FacingPoint {
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};
inline FacingPoint FacingAim(float x, float y, float z, float yaw, float distance, float height) {
    return {x + std::sin(yaw) * distance, y + height, z + std::cos(yaw) * distance};
}

} // namespace VR::Body
