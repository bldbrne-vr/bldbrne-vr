// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR
// (https://github.com/bldbrne-vr/bldbrne-vr). Licensed, at your option, under the GNU Affero
// General Public License v3.0 or later (LICENSES/AGPL-3.0-or-later.txt) or under the General
// Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep
// every copyright notice, credit Bldbrne-VR, and meet the conditions of the licence you choose.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <numeric>

namespace Vulkan::VrNativeTurn {

inline float DebugTint() {
    static const float tint = [] {
        const char* value = std::getenv("VR_NATIVE_TURN_DEBUG");
        return value ? static_cast<float>(std::atoi(value)) : 0.0f;
    }();
    return tint;
}

// Keep the upper median for every cadence. In particular, a single capture
// arriving a refresh late can change the lower median by half a refresh.
inline int64_t TimingMedian(std::array<int64_t, 16> samples, uint64_t written) {
    const auto n = std::min<uint64_t>(written, samples.size());
    if (!n)
        return 0;
    const auto middle = samples.begin() + n / 2;
    std::nth_element(samples.begin(), middle, samples.begin() + n);
    return *middle;
}

struct HoldTiming {
    int64_t offset{};
    bool centered{};
};

// Normally center a held frame by half the excess of the camera period over
// one refresh. At 3:2 the upper latency median already lands on the single-
// display frame. Remove up to a quarter refresh of extra delay. When camera
// ticks drift by half a refresh across the window, the phases overlap and we
// restore the usual timing. Never infer cadence across a missing record.
inline HoldTiming Hold(const std::array<int64_t, 16>& steps, uint64_t count, int64_t period,
                       uint64_t consecutive_steps) {
    const auto step = TimingMedian(steps, count);
    if (period <= 0 || step <= period)
        return {};
    const auto offset = (step - period) / 2;
    const auto n = std::min<uint64_t>(steps.size(), count);
    if (consecutive_steps < n)
        return {offset, false};
    const auto span = std::accumulate(steps.begin(), steps.begin() + n, 0.0);
    const auto drift = std::abs(span / period - 1.5 * n);
    const auto shift = int64_t(period * std::clamp(0.5 - drift, 0.0, 0.25));
    return {std::max<int64_t>(0, offset - shift), shift > 0};
}

// The first display may lag toward the previous camera. Subsequent displays
// may advance toward the next one. Adjacent pairs can meet at their midpoint
// but cannot pass one another, even when a refresh misses its GPU deadline.
inline float BetweenCaptures(float fitted, float neighbour) {
    return std::clamp(fitted, std::min(0.0f, neighbour * 0.5f),
                      std::max(0.0f, neighbour * 0.5f));
}

// The native yaw floor also applies when walking. Keep it for a stationary
// slow turn if the correction is a significant part of the step.
inline constexpr float MinYaw = 1e-5f;

inline float StillYaw(bool centered, bool small_correction) {
    return centered && !small_correction ? MinYaw : 2e-5f;
}

// Even subpixel corrections can account for most of a slow turn. Keep them
// unless they are within 1/32 of the local turn over one headset refresh.
inline bool SmallCorrection(float yaw, float step_yaw, int64_t step_ns, int64_t period_ns) {
    return step_ns > 0 && period_ns > 0 && std::abs(yaw) < 0.001f &&
           std::abs(double(yaw)) * 32 * step_ns <= std::abs(double(step_yaw)) * period_ns;
}

// Bound the geometric displacement of every world ray in a parallel eye,
// including asymmetric FOVs and head roll. A rotation of angle a moves
// a ray of length r by at most a*r. Perspective division magnifies that by at
// most r / (1 - a*r), then the larger focal length converts to pixels.
inline bool SubpixelTurn(float yaw, const std::array<float, 4>& tan, int32_t width,
                         int32_t height) {
    constexpr double budget = 0.125;
    const auto [left, right, up, down] = tan;
    if (width <= 0 || height <= 0 || !(right > left && up > down) || !std::isfinite(yaw) ||
        !std::isfinite(left) || !std::isfinite(right) || !std::isfinite(up) || !std::isfinite(down))
        return false;
    const double x = std::max(std::abs(left), std::abs(right));
    const double y = std::max(std::abs(up), std::abs(down));
    const double r2 = 1.0 + x * x + y * y;
    const double focal = std::max(width / (double(right) - left), height / (double(up) - down));
    const double angle = std::abs(yaw);
    return angle * r2 * focal <= budget * (1.0 - angle * std::sqrt(r2));
}

} // namespace Vulkan::VrNativeTurn
