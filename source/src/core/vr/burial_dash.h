// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

#include "core/vr/anim_classes.h"

namespace VR::BurialDash {

constexpr int Family = 51;
using Time = std::int64_t;
constexpr Time Duration = 420'000'000;
constexpr Time Cooldown = 2'100'000'000;
constexpr Time Fresh = 75'000'000;
constexpr float Metres = 3.5f;

constexpr bool Grounded(int anim) {
    const auto clip = Body::ClassifyAnim(anim);
    return clip == Body::AnimClass::Idle || clip == Body::AnimClass::Locomotion;
}

// Integrate the speed curve between game ticks. A half-linear, half-smoothstep
// profile starts promptly and eases off without losing a frame at either end.
constexpr float Distance(Time age) {
    const float t = static_cast<float>(age) / static_cast<float>(Duration);
    return Metres * 0.5f * (t + t * t * (3.0f - 2.0f * t));
}

class Dash {
public:
    Time Start() const { return start_.load(std::memory_order_acquire); }

    void Cancel(Time start) {
        if (start) start_.compare_exchange_strong(start, 0, std::memory_order_relaxed);
    }

    void Cancel() { Cancel(Start()); }

    // Presenter only. Centre on press retreats. Returning to centre mid-dash
    // keeps the last world direction, even if the player turns their head.
    void Input(Time now, bool press, float right, float forward, float stick_yaw) {
        Time start = Start();
        if (start && (now - start > Duration + Fresh ||
                      now - sample_.load(std::memory_order_relaxed) > Fresh)) {
            // Both loops can stall together. Drop the expired motion, but
            // allow a fresh edge on this same frame to request a new dash.
            Cancel(start);
            start = 0;
        }
        if (!start && !press) return;
        if (!std::isfinite(stick_yaw) || !std::isfinite(right) || !std::isfinite(forward)) {
            Cancel(start);
            return;
        }
        if (right * right + forward * forward >= 0.25f * 0.25f) {
            yaw_.store(stick_yaw + std::atan2(right, forward), std::memory_order_relaxed);
        } else if (!start) {
            yaw_.store(stick_yaw + 3.14159265f, std::memory_order_relaxed);
        }
        sample_.store(now, std::memory_order_release);
        if (!start) start_.store(now, std::memory_order_release);
    }

    // Only the hunter's movement hook advances travel and owns the cooldown.
    // Rotate world heading into the controller's raw physics frame. Replace
    // planar locomotion so sprinting cannot add a second stride to the dash.
    bool Step(Time start, Time now, float physics_yaw, float& x, float& z) {
        if (!start || now <= start || Start() != start) return false;
        const Time previous = accepted_ == start ? last_step_ : start;
        if (now <= previous) return false;
        if ((accepted_ && accepted_ != start && start - accepted_ < Cooldown) ||
            now - previous > Fresh || now - sample_.load(std::memory_order_acquire) > Fresh ||
            !std::isfinite(physics_yaw) || !(x * x + z * z <= 1.0f)) {
            Cancel(start);
            return false;
        }
        const Time end = std::min(now - start, Duration);
        const float step = std::min(0.36f, Distance(end) - Distance(previous - start));
        const float angle = yaw_.load(std::memory_order_relaxed) - physics_yaw;
        if (Start() != start || !std::isfinite(angle)) return false;
        // Preserve the ordinary stride for the portion past the end of the dash.
        const float tail = static_cast<float>(now - start - end) / static_cast<float>(now - previous);
        x = x * tail + step * std::sin(angle);
        z = z * tail + step * std::cos(angle);
        accepted_ = start;
        last_step_ = now;
        if (end == Duration) Cancel(start);
        return true;
    }

private:
    std::atomic<Time> start_{0}, sample_{0};
    std::atomic<float> yaw_{0.0f};
    Time accepted_{}, last_step_{};
};

inline Dash dash;

} // namespace VR::BurialDash
