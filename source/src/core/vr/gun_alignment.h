// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include "core/vr/gun_aim.h"
#include "core/vr/gun_settings.h"

namespace VR::Gun {

// XR thread only. Measure aim directly in grip space, before any hand filtering.
// A controller profile change starts a fresh measurement. Never follow tracking
// noise while playing, or poll an unavailable aim space at frame rate.
struct AimCalibration {
    bool Due(std::int64_t now) const { return !ray.Valid() && now >= retry_ns; }
    Body::ControllerAim Ray() const { return ray; }

    void Sample(std::int64_t now, Quat relative) {
        const float norm = Body::Dot(relative, relative);
        if (!(norm > 0.98f && norm < 1.02f)) {
            Retry(now);
            return;
        }
        const Vec3 v = Body::Rotate(Body::Normalize(relative), {0, 0, -1});
        // Reject sideways, near vertical or backward pointing action bindings.
        if (!(v.z < -0.25f && std::abs(v.x) < -0.5f * v.z)) {
            Retry(now);
            return;
        }
        if (count && Body::Dot(first, v) < 0.99996f) { // about half a degree
            Retry(now);
            return;
        }
        if (count++ == 0) first = v;
        if (count == 3) {
            const auto centidegrees = [](float radians) {
                return static_cast<std::int16_t>(std::lround(radians * (100.0f / Body::Deg)));
            };
            ray = {centidegrees(std::asin(v.y)), centidegrees(std::atan2(v.x, -v.z))};
        }
    }

    void Retry(std::int64_t now) {
        count = 0;
        retry_ns = now + 1'000'000'000;
    }

private:
    std::int64_t retry_ns{};
    Body::ControllerAim ray{};
    Vec3 first{};
    int count{};
};

// DefaultGrip pitches around X, then turns about Y (positive left-hand trim
// turns left). Pitch preserves X, so match elevation first, then azimuth.
// Existing global trims, blade pitch and the live slider remain additive.
inline GunAngles AlignBore(Vec3 bore, Body::ControllerAim aim) {
    if (!aim.Valid() || !(bore.z < 0.0f)) return {};
    const float yz = std::sqrt(bore.y * bore.y + bore.z * bore.z);
    const float y = std::sin(aim.pitch * (Body::Deg / 100.0f));
    if (!(std::abs(y) < yz)) return {};
    const float pitch = (std::asin(y / yz) - std::atan2(bore.y, -bore.z)) / Body::Deg;
    const float yaw = std::atan2(bore.x, std::sqrt(yz * yz - y * y)) / Body::Deg -
                      aim.yaw * 0.01f;
    if (!(std::abs(pitch) <= MaxAlignmentDeg && std::abs(yaw) <= 35.0f)) return {};
    return {pitch, yaw};
}

// Pose thread only. A changed mount or controller ray needs one new solve.
// ShotInGrip includes the Church Cannon's posed bore correction.
struct AlignmentCache {
    GunAngles Resolve(int mount, Body::ControllerAim aim) {
        if (!aim.Valid() || mount <= 0) return {};
        if (mount != attach || aim != ray) {
            // The rig is immutable after installation. Don't cache a startup miss.
            if (!Body::C0000::Active()) return {};
            attach = mount;
            ray = aim;
            offset = AlignBore(ShotInGrip(mount, 0.0f), aim);
        }
        return offset;
    }

private:
    int attach{};
    Body::ControllerAim ray{};
    GunAngles offset{};
};

struct GunPose {
    GunAngles Degrees() const { return {pitch.Degrees(), yaw.Degrees()}; }
    bool Active() const { return pitch.Active() || yaw.Active(); }
    void Update(bool visible, GunAngles requested, float dt) {
        pitch.Update(visible, requested.pitch, dt);
        yaw.Update(visible, requested.yaw, dt);
    }

private:
    GunAngle pitch{}, yaw{};
};

// Only the rotation from the controller to the weapon is constant between
// adjustments. Always apply the current tracked hand, position offset and kick.
struct LeftGripCache {
    Quat Resolve(float blade, float yaw, float pitch, float roll) {
        const Angles next{blade, yaw, pitch, roll};
        if (!valid || next != angles) {
            rotation = Body::DefaultGrip(Body::C0000::Left, blade, yaw, pitch, roll);
            angles = next;
            valid = true;
        }
        return rotation;
    }

private:
    struct Angles {
        float blade, yaw, pitch, roll;
        bool operator==(const Angles&) const = default;
    };
    Angles angles{};
    Quat rotation{};
    bool valid{};
};

} // namespace VR::Gun
