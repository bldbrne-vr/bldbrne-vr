// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the GNU Affero General Public License v3.0 or later (LICENSES/AGPL-3.0-or-later.txt).
// You may copy, modify and redistribute this file, in source or compiled form, ONLY under that licence:
// keep every copyright notice, credit Bldbrne-VR, and publish your complete source under the same
// licence. Any other use is copyright infringement and terminates your rights under it (AGPL-3.0 s. 8).
// bbport camera reprojection, adapted for exact native per-eye/asymmetric cameras.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

namespace Vulkan::VrMotionCamera {
using Affine = std::array<float, 12>;
struct Camera {
    Affine view{}, inverse{};
    std::array<float, 4> projection{};
    std::array<float, 2> offset{};
};
struct alignas(16) Constants {
    Affine reproject{};
    std::array<float, 4> projection{}, previous_projection{}, offsets{};
    std::array<float, 2> size{}, jitter{}, previous_jitter{};
    uint32_t mode{}; // 1: objects' own vectors too; 2: and a step (Step) between the frames, its scale
                     // in previous_jitter's place, its shift in object_shift
    uint32_t object_shift{};
};
static_assert(offsetof(Constants, offsets) == 80);
static_assert(offsetof(Constants, size) == 96);
static_assert(offsetof(Constants, mode) == 120);
static_assert(sizeof(Constants) == 128);

inline Affine Multiply(const Affine& a, const Affine& b) {
    Affine out{};
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned c = 0; c < 4; ++c) {
            float v = c == 3 ? a[4 * r + 3] : 0.f;
            for (unsigned k = 0; k < 3; ++k)
                v += a[4 * r + k] * b[4 * k + c];
            out[4 * r + c] = v;
        }
    return out;
}
inline std::optional<Affine> Inverse(const Affine& m) {
    for (float x : m)
        if (!std::isfinite(x))
            return {};
    const double a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9],
                 i = m[10];
    const double det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (!std::isfinite(det) || std::abs(det) < 1e-12)
        return {};
    const double s = 1.0 / det;
    const std::array<double, 9> v{(e * i - f * h) * s, (c * h - b * i) * s, (b * f - c * e) * s,
                                  (f * g - d * i) * s, (a * i - c * g) * s, (c * d - a * f) * s,
                                  (d * h - e * g) * s, (b * g - a * h) * s, (a * e - b * d) * s};
    Affine out{};
    for (unsigned r = 0; r < 3; ++r) {
        for (unsigned k = 0; k < 3; ++k)
            out[4 * r + k] = float(v[3 * r + k]);
        out[4 * r + 3] = float(-v[3 * r] * m[3] - v[3 * r + 1] * m[7] - v[3 * r + 2] * m[11]);
    }
    for (float x : out)
        if (!std::isfinite(x))
            return {};
    return out;
}
// Only these two 64-byte ranges of the final per-eye upload feed Read. Keep the
// cache key identical to the parser input, including dimensions and validation slots.
// Ring data can be unaligned and must never be retained after the draw.
using Upload = std::span<const std::byte, 216 * sizeof(float)>;
struct Input {
    using Block = std::array<float, 16>;
    static constexpr std::size_t ViewOffset = 4 * sizeof(float);
    static constexpr std::size_t ProjectionOffset = 52 * sizeof(float);
    static_assert(sizeof(Block) == 16 * sizeof(float));
    Block viewport_view, projection;

    Input() = default;
    explicit Input(Upload bytes) {
        std::memcpy(viewport_view.data(), bytes.data() + ViewOffset, sizeof(Block));
        std::memcpy(projection.data(), bytes.data() + ProjectionOffset, sizeof(Block));
    }
    bool Matches(Upload bytes) const {
        return std::memcmp(viewport_view.data(), bytes.data() + ViewOffset, sizeof(Block)) == 0 &&
               std::memcmp(projection.data(), bytes.data() + ProjectionOffset, sizeof(Block)) == 0;
    }
};

// Read the exact post-IPD, asymmetric camera. The viewport signs affect both scale and offset.
inline bool ReadViewProjection(const Input& input, float x_sign, float y_sign, Camera& camera) {
    const auto& v = input.viewport_view;
    const auto& p = input.projection;
    if ((x_sign != -1.f && x_sign != 1.f) || (y_sign != -1.f && y_sign != 1.f) ||
        !(v[0] >= 64 && v[1] >= 64) || !std::isfinite(v[0] + v[1]) ||
        !(p[0] > 0 && p[5] > 0 && p[10] > 0 && p[11] < 0) || p[12] != 0 || p[13] != 0 ||
        p[14] != 1 || p[15] != 0 || p[1] != 0 || p[3] != 0 || p[4] != 0 || p[7] != 0 ||
        p[8] != 0 || p[9] != 0)
        return false;
    std::copy_n(v.begin() + 4, 12, camera.view.begin());
    camera.projection = {p[0] * x_sign, p[5] * y_sign, p[10], p[11]};
    camera.offset = {p[2] * x_sign, p[6] * y_sign};
    for (float x : camera.projection)
        if (!std::isfinite(x))
            return false;
    for (float x : camera.offset)
        if (!std::isfinite(x))
            return false;
    return true;
}
inline bool PrepareInverse(Camera& camera) {
    const auto inverse = Inverse(camera.view);
    if (!inverse)
        return false;
    camera.inverse = *inverse;
    return true;
}
inline std::optional<Camera> Read(std::span<const float, 216> f, float x_sign, float y_sign) {
    Camera camera;
    if (!ReadViewProjection(Input(std::as_bytes(f)), x_sign, y_sign, camera) ||
        !PrepareInverse(camera))
        return {};
    return camera;
}

// A new tracking sample partway through a frame can round the measured IPD
// differently. Only view X translation can change, in opposite directions
// (one eye can round to zero). The first view has a validated inverse.
inline bool IpdRoundingOnly(const std::array<Camera, 2>& first,
                            const std::array<Camera, 2>& next,
                            std::array<uint32_t, 2> output_width) {
    // The final crop/scale is only known at Resolve. Allow for up to 1 / 0.70
    // magnification (S1Drs) plus focus rectangle rounding, even on fixed frames.
    constexpr double MaxProjectedPixels = 0.05 / 1.5;
    constexpr double MaxTranslation = 2e-6;
    std::array<double, 2> dx;
    for (unsigned eye = 0; eye < 2; ++eye) {
        const auto& a = first[eye];
        const auto& b = next[eye];
        dx[eye] = double(b.view[3]) - a.view[3];
        // The largest projected shift is at the near plane z = -p[3]/p[2]:
        // |dx * p[0]| * width / (2 * z). Cross-multiply to avoid a divide.
        // Far from the map's origin one float step of the position is itself larger than that
        // (7.6 um from 64 m on): the camera's own resolution there, in every frame anyway.
        const auto& p = a.projection;
        const bool one_step = std::nextafter(a.view[3], b.view[3]) == b.view[3];
        if (!output_width[eye] || p[2] < 1.f)
            return false;
        if (!one_step &&
            (!(std::abs(dx[eye]) <= MaxTranslation) ||
             std::abs(dx[eye] * p[0]) * output_width[eye] * p[2] > -2 * MaxProjectedPixels * p[3]))
            return false;
        auto view = b.view;
        view[3] = a.view[3];
        if (view != a.view || b.projection != a.projection || b.offset != a.offset)
            return false;
    }
    return dx[0] * dx[1] <= 0;
}

// A step of dynamic resolution between two frames, in render pixels: what was at `then` is drawn at
// scale * then + shift now (vr_dlss_focus.h Between). Motion vectors to a camera brought through it are
// in this frame's render pixels, as the upscaler and the TAA around it read them, and end where the last
// output has that surface.
struct Step {
    std::array<float, 2> scale{1.f, 1.f}, shift{};
};
inline Camera Rescaled(Camera camera, const Step& step, uint32_t width, uint32_t height) {
    const std::array<float, 2> size{float(width), float(height)};
    for (unsigned axis = 0; axis < 2; ++axis) {
        const float k = step.scale[axis];
        camera.projection[axis] *= k;
        camera.offset[axis] = k * camera.offset[axis] + (k - 1.f + 2.f * step.shift[axis] / size[axis]);
    }
    return camera;
}
// Two signed fractions of ObjectShiftRange, for the shader's unpackSnorm2x16.
inline constexpr float ObjectShiftRange = 2048.f; // vr_temporal_motion.comp's
inline uint32_t PackShift(std::array<float, 2> shift) {
    const auto half = [](float v) {
        return uint32_t(uint16_t(int16_t(std::lround(std::clamp(v / ObjectShiftRange, -1.f, 1.f) * 32767.f))));
    };
    return half(shift[0]) | half(shift[1]) << 16;
}
inline Constants Build(const Camera& current, const Camera& previous, uint32_t width,
                       uint32_t height, std::array<float, 2> jitter,
                       std::array<float, 2> previous_jitter, bool object_vectors,
                       const Step* step = nullptr) {
    const bool stepped = object_vectors && step;
    return {Multiply(previous.view, current.inverse),
            current.projection,
            previous.projection,
            {current.offset[0], current.offset[1], previous.offset[0], previous.offset[1]},
            {float(width), float(height)},
            jitter,
            stepped ? step->scale : previous_jitter,
            stepped ? 2u : object_vectors ? 1u : 0u,
            stepped ? PackShift(step->shift) : 0u};
}
} // namespace Vulkan::VrMotionCamera
