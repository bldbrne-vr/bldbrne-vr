// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include "core/vr/eye_cant.h"
#include "core/vr/eye_fov_cache.h"

namespace Vulkan {

// Fractions from the left/top of the unscaled eye image. Keep the two eyes together:
// a missing view must never replace half of a known-good pair.
struct EyeAxes {
    std::array<float, 2> x{0.5f, 0.5f}, y{0.5f, 0.5f};
    bool tracked{};
    bool operator==(const EyeAxes&) const = default;

    bool Near(const EyeAxes& other, float tolerance) const {
        for (unsigned i = 0; i < 2; ++i) {
            if (std::abs(x[i] - other.x[i]) > tolerance ||
                std::abs(y[i] - other.y[i]) > tolerance)
                return false;
        }
        return true;
    }
};

// Owned by the draw scheduler. A stable change of projection can happen without a change
// of image size. Ignore tracking noise and short glitches: changing a focus rectangle can
// discard temporal history. The first usable pair is ready immediately.
class EyeAxisCache {
public:
    const EyeAxes& Current() const { return current; }
    std::uint32_t Revision() const { return revision; }

    void ClearCandidate() {
        matching = 0;
        if (settling)
            settling = SettleSamples;
    }

    template <class Fov, class Quat>
    void Observe(const std::array<Fov, 2>& located, const Quat& left, const Quat& right,
                 bool reused_geometry = false) {
        if (reused_geometry)
            return ClearCandidate();
        // Most headsets have fixed FOVs and parallel views. Their tiny relative pose
        // noise is ignored by Cover too. Skip all trigonometry on these frames.
        const bool parallel = !VR::Cant::Canted(left) && !VR::Cant::Canted(right);
        const std::array<float, 8> angles{
            located[0].angle_left, located[0].angle_right, located[0].angle_up, located[0].angle_down,
            located[1].angle_left, located[1].angle_right, located[1].angle_up, located[1].angle_down};
        const auto valid_rotation = [](const Quat& q) {
            const float norm = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
            return norm > 0.5f && norm < 1.5f;
        };
        if (parallel && current_parallel && angles == current_angles) {
            // A missing rotation can look parallel. Don't count it as evidence of stability.
            if (settling && (!valid_rotation(left) || !valid_rotation(right)))
                return ClearCandidate();
            return KeepCurrent();
        }

        EyeAxes sample;
        for (unsigned i = 0; i < 2; ++i) {
            const auto& q = i == 0 ? left : right;
            const auto& eye = located[i];
            constexpr float limit = std::numbers::pi_v<float> / 2.0f;
            if (!valid_rotation(q) || !VR::EyeFov::Valid(eye) ||
                !(eye.angle_left > -limit && eye.angle_right < limit &&
                  eye.angle_down > -limit && eye.angle_up < limit))
                return ClearCandidate();
            const auto f = VR::Cant::Cover(eye, q);
            const auto axis = VR::Cant::AxisTangent(q);
            const float l = std::tan(f.angle_left), r = std::tan(f.angle_right);
            const float u = std::tan(f.angle_up), d = std::tan(f.angle_down);
            if (!(l < axis[0] && axis[0] < r && d < axis[1] && axis[1] < u))
                return ClearCandidate();
            sample.x[i] = (axis[0] - l) / (r - l);
            sample.y[i] = (u - axis[1]) / (u - d);
        }
        if (revision && sample.Near(current, 0.002f))
            return KeepCurrent();
        // A 9:1 tangent imbalance puts the centre just 10% from an edge. Apply this
        // sanity limit to foveation only, in the runtime's original view. Cant can
        // legitimately push the centre further out in the larger parallel texture.
        const auto plausible = [](float x) { return x >= .1f && x <= .9f; };
        const auto fraction = [](float first, float last) {
            const float a = std::tan(first);
            return -a / (std::tan(last) - a);
        };
        for (unsigned i = 0; i < 2; ++i) {
            const auto& eye = located[i];
            const float x = parallel ? sample.x[i] : fraction(eye.angle_left, eye.angle_right);
            const float y = parallel ? sample.y[i] : fraction(eye.angle_up, eye.angle_down);
            if (!plausible(x) || !plausible(y))
                return ClearCandidate();
        }
        if (revision) {
            // A correction must move more than 0.2% of a side and agree within 0.1%.
            if (!matching || !sample.Near(candidate, 0.001f)) {
                ClearCandidate();
                // A runtime can briefly return the same old eye twice. A real switch to
                // identical views must still converge, including off-centre projections.
                confirm_copy = !settling && parallel && current_parallel &&
                               CopiesOneEye(angles);
                candidate = sample;
                matching = 1;
                return;
            }
            if (++matching < (settling || confirm_copy ? SettleSamples : 4))
                return;
            settling = SettleSamples;
        }
        sample.tracked = true;
        current = sample;
        current_parallel = parallel;
        current_angles = angles;
        ++revision;
        matching = 0;
    }

private:
    // Keep the first correction fast. Until the corrected pair holds for 24 samples,
    // require 24 consecutive matches to replace it. Alternating short bursts must
    // not repeatedly rebuild the maps or reset temporal history.
    static constexpr std::uint8_t SettleSamples = 24;

    bool CopiesOneEye(const std::array<float, 8>& angles) const {
        // Only a previously opposed horizontal pair gives us evidence of a copy.
        // Match all four original angles, not just the centre. Parallel here and
        // previously: a change in cant can itself produce matching projections.
        const float a = current.x[0] - .5f, b = current.x[1] - .5f;
        // Require a meaningful offset on BOTH sides. A transition to a centred
        // view shouldn't be delayed when one previous eye was already centred.
        if (a * b >= 0 || std::abs(a) < .025f || std::abs(b) < .025f)
            return false;
        const auto same = [](const float* l, const float* r) {
            for (unsigned i = 0; i < 4; ++i)
                if (std::abs(l[i] - r[i]) > .0001f)
                    return false;
            return true;
        };
        return same(angles.data(), angles.data() + 4) &&
               (same(angles.data(), current_angles.data()) ||
                same(angles.data(), current_angles.data() + 4));
    }

    void KeepCurrent() {
        matching = 0;
        if (settling)
            --settling;
    }

    EyeAxes current{}, candidate{};
    std::array<float, 8> current_angles{};
    bool current_parallel{}, confirm_copy{};
    std::uint8_t matching{}, settling{};
    std::uint32_t revision{};
};

} // namespace Vulkan
