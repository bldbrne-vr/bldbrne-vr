// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include "core/vr/pick_hook.h"
#include "core/vr/visceral_clearance.h"

namespace VR::PickHook {

// Keep the initial 0.6 m ledge check and sample the actual destination. Long
// frames also need support along the way, even if the far lip is solid.
inline constexpr float GroundSpacingM = 0.6f;
inline constexpr float GroundBelowM = 0.7f;

// Positive evidence at the point we intend to warp to. An initial overlap or a wall
// cannot support the hunter. Retry from above with a narrower probe on ambiguous floors.
template<class Sweep>
bool SlideFloorRise(Sweep sweep, float& rise) {
    const auto probe = [&](float above, float radius) {
        float fraction{}, normal_y{};
        if (!sweep(above, radius, fraction, normal_y) || !(fraction > 0.001f && fraction <= 1.0f) ||
            !(normal_y >= 0.5f)) return false;
        rise = above - (above + GroundBelowM) * fraction - radius;
        return rise >= -GroundBelowM;
    };
    return probe(1.0f, 0.12f) || probe(2.0f, 0.04f);
}

template<class HasGround>
bool SlideGroundSupported(float travel, bool starting, HasGround has_ground) {
    if (!(travel >= 0.f && travel <= MaxSlideM)) return false;
    if (starting && travel < GroundSpacingM && !has_ground(GroundSpacingM)) return false;
    for (float d = GroundSpacingM; d < travel; d += GroundSpacingM) {
        if (!has_ground(d)) return false;
    }
    return travel == 0.f || has_ground(travel);
}

// The hunter's upright centre line travels horizontally. Keep the earliest enemy
// contact over this step, in metres. Only validated native capsules reach Clip().
class SlideSweep {
public:
    SlideSweep(Body::Vec3 feet, Body::Vec3 direction, float metres, float clearance)
        : feet{feet}, dir{direction}, clearance{clearance}, travel{metres} {
        const auto end = direction * metres;
        root_centre = feet + Body::Vec3{end.x * .5f, Height * .5f, end.z * .5f};
        const float radius = 6.f + MaxRadius + clearance + .5f * std::sqrt(metres * metres + Height * Height);
        root_reach2 = radius * radius;
        // Check the narrower horizontal slab first, before transforming a whole bone.
        short_axis = std::abs(end.x) <= std::abs(end.z) ? 0 : 2;
        const float short_end = short_axis == 0 ? end.x : end.z;
        short_origin = short_axis == 0 ? feet.x : feet.z;
        short_low = std::min(0.f, short_end) - clearance;
        short_high = std::max(0.f, short_end) + clearance;
        low = {std::min(0.f, end.x), 0.f, std::min(0.f, end.z)};
        high = {std::max(0.f, end.x), Height, std::max(0.f, end.z)};
    }

    float Travel() const { return travel; }

    // Native shape endpoints lie within 6 m of their owner. A sphere against
    // the sweep bounds can reject the entire rig before any bone is read.
    bool MayReach(Body::Vec3 root) const {
        return Body::LengthSq(root - root_centre) <= root_reach2;
    }

    int ShortAxis() const { return short_axis; }
    bool OutsideSlab(float a, float b, float radius) const {
        a -= short_origin;
        b -= short_origin;
        return std::max(a, b) < short_low - radius || std::min(a, b) > short_high + radius;
    }

    void Clip(Body::Vec3 a, Body::Vec3 b, float radius) {
        if (radius > MaxRadius) return;
        a = a - feet;
        b = b - feet;
        const float r = radius + clearance;
        const float body = radius + BodyM;
        if (std::max(a.y, b.y) < -r || std::min(a.y, b.y) > Height + r ||
            std::max(a.x, b.x) < low.x - r || std::min(a.x, b.x) > high.x + r ||
            std::max(a.z, b.z) < low.z - r || std::min(a.z, b.z) > high.z + r) return;

        // At a given point on the enemy bone, the vertical gap to the hunter
        // is zero between feet and head. Split there so sloped bones keep
        // their true 3D clearance. Each piece becomes an ordinary ray/capsule.
        if (a.y > b.y) std::swap(a, b);
        if (a.y < 0.f && b.y > 0.f) {
            const auto cut = Body::Lerp(a, b, -a.y / (b.y - a.y));
            ClipPiece(a, {cut.x, 0.f, cut.z}, r, body);
            a = {cut.x, 0.f, cut.z};
        }
        if (a.y < Height && b.y > Height) {
            const auto cut = Body::Lerp(a, b, (Height - a.y) / (b.y - a.y));
            ClipPiece({cut.x, 0.f, cut.z}, {b.x, b.y - Height, b.z}, r, body);
            b = {cut.x, Height, cut.z};
        }
        a.y -= std::clamp(a.y, 0.f, Height);
        b.y -= std::clamp(b.y, 0.f, Height);
        ClipPiece(a, b, r, body);
    }

private:
    void ClipPiece(Body::Vec3 a, Body::Vec3 b, float r, float body) {
        const float forward_a = Body::Dot(a, dir);
        const float forward_b = Body::Dot(b, dir);
        if (std::max(forward_a, forward_b) <= 0.f ||
            std::min(forward_a, forward_b) >= travel + r) return;
        const auto entry = GrabCamera::RayCapsule({}, dir, {a, b, r});
        if (!entry || *entry >= travel) return;
        if (*entry <= 0.f) {
            // Already inside the stop distance (the slide starts in a crowd). An enemy at the
            // shoulder is not in the way: only one the hunter's own body (BodyM) would run into
            // within this stretch blocks it (review, 2026-12-02: any enemy within the stop
            // distance and a little ahead refused the escape, though its way was clear).
            const auto hit = GrabCamera::RayCapsule({}, dir, {a, b, body});
            if (!hit || *hit >= travel) return;
            if (*hit <= 0.f) {
                // Bodies already touching: the player must be able to slide away.
                const auto ab = b - a;
                const float len2 = Body::LengthSq(ab);
                const float t =
                    len2 > 0.f ? std::clamp(-Body::Dot(a, ab) / len2, 0.f, 1.f) : 0.f;
                if (forward_a + (forward_b - forward_a) * t <= 0.f) return;
            }
        }
        travel = std::max(*entry, 0.f);
    }

    // MaxRadius: the widest body shape the reader passes (bloodborne_evasion.cpp ReadCapsuleBody:
    // under 3 m for a target; 2 m here until the review of 2026-12-02 let a wider one through).
    // BodyM: the hunter's own half width (the map sweeps' chest sphere).
    static constexpr float Height = 1.8f, MaxRadius = 3.f, BodyM = 0.3f;
    Body::Vec3 feet, dir, low, high, root_centre;
    float clearance, travel, root_reach2;
    int short_axis;
    float short_origin, short_low, short_high;
};
} // namespace VR::PickHook
