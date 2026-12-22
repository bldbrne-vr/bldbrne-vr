// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// A gentle steer of the hunter's quickstep and backstep (vr.ini dodge_steer_deg, the user,
// 2026-12-20: "a tiny adjustment, nice QoL, not a major change"; after DS3VR's side-step steer,
// there 30 degrees at 120 a second). The game picks one of 8 quickstep directions, 45 degrees
// apart, when Circle is pressed; from then on the left stick bends the step's travel toward
// where it points, at most `max_deg` either side of the clip's own direction, turning at
// `rate_deg_s`. Nothing snaps: the bend starts at zero and eases, so a quickstep (most of its
// travel in its first ~0.3 s) ends up at most about rate x 0.3 s off. The stick let go keeps
// the bend it has. Only the travel turns: his facing, the distance, the clip and its i-frames
// stay the game's. A roll (the A+B chord's, the game's own toward the stick) is never steered.
//
// Angles are degrees in the game's yaw convention (+ = right), relative to the hunter's facing.
// Pure (no emulator dependencies): tests/test_dodge_steer.cpp.
namespace VR::DodgeSteer {

constexpr float DefaultMaxDeg = 24.0f;
constexpr float DefaultRateDegS = 90.0f;
constexpr float MaxMaxDeg = 45.0f;     // vr.ini clamp
constexpr float MaxRateDegS = 360.0f;  // vr.ini clamp

inline float Wrap180(float d) {
    if (!std::isfinite(d)) {
        return 0.0f;
    }
    d = std::fmod(d + 180.0f, 360.0f);
    return (d < 0.0f ? d + 360.0f : d) - 180.0f;
}

// The clip's own travel against his facing (degrees, + = right), for the steered clips:
// quicksteps 7100-7107 and the Old Hunter Bone's 7150-7157 (0 F, 1 B, 2 L, 3 R, 4 FL, 5 FR,
// 6 BL, 7 BR, as core/vr/motion_camera.h), the backsteps 7000 and 7050. False for the rest
// (rolls, the backsteps up from lying, everything else). The angles are what the clips travel
// [MOCK 2026-12-20, the root motion summed over each step: F 3, B -174, R 82, FL -27, FR 27,
// BL -142]: the forward diagonals are nowhere near 45. Only a first guess: the step's own travel
// so far (TravelDeg) takes over once it has gone MeasuredM.
inline bool ClipAngle(std::int32_t anim, float& deg) {
    if (anim < 0) {
        return false;
    }
    const std::int32_t base = anim % 1'000'000;
    if (base == 7000 || base == 7050) {
        deg = 180.0f;
        return true;
    }
    std::int32_t dir = -1;
    if (base >= 7100 && base <= 7107) {
        dir = base - 7100;
    } else if (base >= 7150 && base <= 7157) {
        dir = base - 7150;
    }
    constexpr float Angles[8] = {0.0f, 180.0f, -82.0f, 82.0f, -27.0f, 27.0f, -142.0f, 142.0f};
    if (dir < 0) {
        return false;
    }
    deg = Angles[dir];
    return true;
}

// The step's travel so far against his facing (deg, + = right): (x, z) summed from ChrCtrl's own
// frame of the frames' steps, which faces -z [MOCK 2026-12-20: a back quickstep's steps run along
// +z, the forward-left's at 155 deg]. `guess` until it has gone MeasuredM.
constexpr float MeasuredM = 0.05f;
inline float TravelDeg(float x, float z, float guess) {
    if (!(std::hypot(x, z) >= MeasuredM)) {
        return guess;
    }
    return Wrap180(std::atan2(x, z) * 57.2957795f + 180.0f);
}

struct Steer {
    static constexpr float Across = 90.0f;
    float off{0.0f}; // the bend so far (deg, + = right of the clip's travel)

    void Reset() { off = 0.0f; }

    // One update. `stick_deg`: where the stick points against his facing (valid when `pushed`);
    // `clip_deg`: the clip's travel against his facing (ClipAngle). Returns the bend (deg).
    float Step(bool pushed, float stick_deg, float clip_deg, float max_deg, float rate_deg_s,
               float dt) {
        if (!(max_deg > 0.0f) || !(rate_deg_s > 0.0f)) {
            off = 0.0f;
            return off;
        }
        max_deg = std::min(max_deg, MaxMaxDeg);
        const float to = Wrap180(stick_deg - clip_deg);
        // A stick against the travel (more than Across off it) says nothing about a bend: kept.
        if (pushed && std::abs(to) <= Across && dt > 0.0f && std::isfinite(dt)) {
            const float want = std::clamp(to, -max_deg, max_deg);
            const float step = std::min(rate_deg_s, MaxRateDegS) * std::min(dt, 0.1f);
            off += std::clamp(want - off, -step, step);
        }
        off = std::clamp(off, -max_deg, max_deg);
        return off;
    }
};

// Turns a horizontal step (x, z) by `deg` (+ = right). `right_sign` is how the step's own frame
// turns right: +1 when a right turn is (x, z) -> (x cos + z sin, -x sin + z cos) (ChrCtrl's frame
// [MOCK 2026-12-20: the hunter's world positions moved right of the clip's line]), -1 the other way.
inline void Turn(float& x, float& z, float deg, float right_sign) {
    const float a = deg * 0.0174532925f * right_sign;
    const float c = std::cos(a), s = std::sin(a);
    const float nx = x * c + z * s, nz = -x * s + z * c;
    x = nx;
    z = nz;
}

} // namespace VR::DodgeSteer
