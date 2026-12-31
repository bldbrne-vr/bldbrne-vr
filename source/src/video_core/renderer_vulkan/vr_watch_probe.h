// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <optional>
#include <tuple>

#include "core/vr/inframe.h"

namespace Vulkan::WatchProbe {

struct Bounds {
    std::array<float, 3> lo{}, hi{};
};

struct Eye {
    float x;
    std::array<float, 4> proj; // same as vr_inframe.vert, including Vulkan Y offset
};

// Half-open rectangle in level 1 (quarter resolution). Level 0 and the scene
// are exact multiples of this grid. Never move a linear sample's centre.
struct Crop {
    int x0, y0, x1, y1;

    Crop AtLevel(unsigned level) const {
        return {(x0 * 2) >> level, (y0 * 2) >> level, (x1 * 2) >> level, (y1 * 2) >> level};
    }
};

struct StereoCrop {
    std::array<Crop, 2> eyes;
    unsigned levels; // stop at the first non-integral halving
};

inline bool EligibleFrame(bool stereo, bool dibr_upscale, unsigned camera_drop,
                          unsigned frame_drop, bool clipped) {
    return stereo && !dibr_upscale && !camera_drop && !frame_drop && !clipped;
}

struct Span {
    float lo = 1, hi = 0;

    void Include(float v) {
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }

    // SceneLight reads L5 with bilinear filtering. Guard both taps, then
    // expand back through every parent, including odd-sized intermediate mips.
    std::array<int, 2> Quarter(int size) const {
        const int n = size >> 6;
        int first = std::max(0, static_cast<int>(std::floor(std::max(lo, 0.f) * n)) - 1);
        int end = std::min(n, static_cast<int>(std::ceil(std::min(hi, 1.f) * n)) + 1);
        for (int shift = 5; shift >= 2; --shift) {
            // The parent has 2n or 2n+1 texels. For 0 <= first < end <= n
            // floor(first * parent/n) = 2*first and ceil(end * parent/n)
            // includes exactly one more texel when the parent is odd.
            first *= 2;
            end = end * 2 + ((size >> shift) & 1);
        }
        return {first, end};
    }
};

struct Footprint {
    Span u, v;
};

// All corners must be in front of the near plane. With positive z, each
// projected extremum is at a corner. Include both eyes and the lid's own pose.
inline bool Project(const VR::InFrame::Item& item, const Bounds& box,
                    const std::array<Eye, 2>& eyes, float near_z,
                    std::array<Footprint, 2>& footprints) {
    const auto& m = item.mv;
    for (float z : {box.lo[2], box.hi[2]}) {
        for (float y : {box.lo[1], box.hi[1]}) {
            for (float x : {box.lo[0], box.hi[0]}) {
                const float vz = m[8] * x + m[9] * y + m[10] * z + m[11];
                if (!(vz > near_z) || !std::isfinite(vz)) return false;
                const float vx = m[0] * x + m[1] * y + m[2] * z + m[3];
                const float vy = m[4] * x + m[5] * y + m[6] * z + m[7];
                const float inv_z = 1.f / vz;
                for (unsigned i = 0; i < eyes.size(); ++i) {
                    const auto& eye = eyes[i];
                    const auto& p = eye.proj;
                    const float sx = 0.5f * (1 + p[2] + p[0] * (vx - eye.x) * inv_z);
                    const float sy = 0.5f * (1 + p[3] - p[1] * vy * inv_z);
                    if (!std::isfinite(sx) || !std::isfinite(sy)) return false;
                    footprints[i].u.Include(sx);
                    footprints[i].v.Include(sy);
                }
            }
        }
        if (box.lo[2] == box.hi[2]) break; // flat label
    }
    return true;
}

template <class LabelAspect>
std::optional<StereoCrop> Plan(const VR::InFrame::RenderList& list, const Bounds& model,
                               const std::array<Eye, 2>& eyes, float near_z, unsigned width,
                               unsigned height, LabelAspect aspect) {
    namespace F = VR::InFrame;
    if (width < 128 || height < 128 || width > 32768 || height > 32768 ||
        (width | height) % 4 || !(near_z > 0) || list.world_gray != 0 || list.world_storm != 0 ||
        !list.count || list.count > std::tuple_size_v<decltype(F::WatchList::items)> ||
        list.items[0].mesh != F::MeshId::Model) {
        return {};
    }
    for (unsigned i = 0; i < 3; ++i) {
        if (!(model.lo[i] < model.hi[i])) return {};
    }
    std::array<Footprint, 2> footprints{};
    for (unsigned i = 0; i < list.count; ++i) {
        const auto& item = list.items[i];
        if (!item.watch_part || item.upload_only || item.group || item.candle) return {};
        if (item.mesh == F::MeshId::Model && item.shade == F::Shade::Gauge &&
            item.tex == F::Tex::None && item.tex_key == list.items[0].tex_key &&
            item.fit_label < 0 && (item.uv[2] == 3 || item.uv[2] == 4)) {
            if (!Project(item, model, eyes, near_z, footprints)) return {};
        } else if (item.mesh == F::MeshId::Quad && item.shade == F::Shade::Text &&
                   item.tex == F::Tex::Label && item.tex_key < F::MaxLabels &&
                   item.tex_key < list.label_count && item.fit_label == int(item.tex_key) &&
                   item.fit_pad == 0) {
            const float half = 0.5f * aspect(list.labels[item.tex_key]);
            const Bounds quad{{-half, -0.5f, 0}, {half, 0.5f, 0}};
            if (!(half > 0) || !Project(item, quad, eyes, near_z, footprints)) return {};
        } else {
            return {};
        }
    }
    StereoCrop result{};
    result.levels = std::min(6, std::countr_zero(width | height));
    for (unsigned i = 0; i < eyes.size(); ++i) {
        const auto& [u, v] = footprints[i];
        if (u.lo >= u.hi || v.lo >= v.hi || u.lo >= 1 || v.lo >= 1 || u.hi <= 0 || v.hi <= 0)
            return {};
        const auto [x0, x1] = u.Quarter(width);
        const auto [y0, y1] = v.Quarter(height);
        if ((x1 - x0) * (y1 - y0) > int(width * height / 32)) return {};
        result.eyes[i] = {x0, y0, x1, y1};
    }
    return result;
}

} // namespace Vulkan::WatchProbe
