// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>

#include "core/vr/melee_moves.h"
#include "core/vr/swing_detector.h"

namespace VR::Melee::Rakuyo {
constexpr int Variation = 2700;
constexpr float Reach = 0.587f; // retail part 10, grip 10120 to point 10122
constexpr float Damage = 0.8f;
constexpr int StaminaPct(int light) { return (light * 85 + 50) / 100; }

// Only the local hit entry changes. Never modify the shared attack or weapon row.
inline bool Attach(std::span<std::uint8_t> entry) {
    if (entry.size() < 0x190) return false;
    std::int32_t bid{}, ends[2]{};
    std::memcpy(&bid, entry.data() + 0x8c, sizeof(bid));
    std::memcpy(ends, entry.data() + 0x188, sizeof(ends));
    if (bid != 102700000 || ends[0] != 10100 || ends[1] != 10110) return false;
    constexpr std::int32_t rear[] = {10122, 10120};
    std::memcpy(entry.data() + 0x188, rear, sizeof(rear));
    return true;
}

// The joined blades share a behavior ID. Match the actual attack's endpoints,
// including for a delayed hit after a weapon change.
constexpr bool IsRear(int variation, bool split, const MoveRow* row) {
    return variation == Variation && !split && row && row->judge == 0 &&
           row->dmy1 == 10122 && row->dmy2 == 10120;
}

inline MoveRow RearRow(MoveRow light) {
    light.dmy1 = light.trail_base = 10122;
    light.dmy2 = light.trail_tip = 10120;
    light.span = Reach;
    light.blade = 0.05f; // 15 cm fitted radius with the default 10 cm margin
    return light;
}

struct Motion {
    V3 start{}, previous{}, axis_at_hit{};
    float elapsed{}, quiet{}, age{};
    bool tracking{}, spent{}, follow{};

    // A reverse thrust can have almost no angular motion. A continuous spin can
    // have no new classifier stroke. Require measured travel for both, and only
    // hand over a landed cut when the opposite point has actually come around.
    bool Step(V3 hand, V3 axis, V3 forward, float hand_speed, float dt, bool front_hit) {
        const V3 tip = hand - axis * Reach;
        if (!tracking || !(dt > 0 && dt <= 0.055f) ||
            !(Length(tip - previous) <= 0.025f + 16.f * dt)) {
            *this = {};
            start = previous = tip;
            tracking = true;
            return false;
        }
        if (front_hit) {
            axis_at_hit = axis;
            follow = true;
            age = 0;
            start = previous;
            elapsed = 0;
        }
        age += dt;
        if (age > 0.55f) follow = false;
        const float speed = Length(tip - previous) / dt;
        previous = tip;
        quiet = speed < 0.85f ? quiet + dt : 0.f;
        if (quiet >= 0.055f || Dot(axis, forward) > 0.15f) {
            spent = false;
            start = tip;
            elapsed = 0;
            if (quiet >= 0.055f) follow = false;
            return false;
        }
        elapsed += dt;
        const V3 delta = tip - start;
        const float travel = Length(delta);
        const bool thrust = -Dot(delta, axis) >= 0.105f && hand_speed >= 1.15f;
        const bool sweep = travel >= 0.18f && speed >= 2.5f && hand_speed >= 0.65f;
        const bool turned = !follow || (age >= 0.10f && Dot(axis_at_hit, axis) <= -0.5f);
        const bool fire = !spent && turned && elapsed >= 0.025f && speed >= 1.25f &&
                          Dot(axis, forward) < -0.25f && Dot(delta, forward) >= -0.2f * travel &&
                          (thrust || sweep);
        if (elapsed >= 0.15f || fire) {
            start = tip;
            elapsed = 0;
        }
        if (fire) spent = true;
        return fire;
    }
};
} // namespace VR::Melee::Rakuyo
