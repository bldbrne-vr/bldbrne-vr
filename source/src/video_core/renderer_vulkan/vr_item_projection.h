// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>

#include "video_core/native_stereo/asymmetric_projection.h"
#include "video_core/native_stereo/native_stereo.h"
#include "core/vr/vr_session.h"

// Our own things drawn with the scene's camera (the in-frame items, the severed pieces in the
// scene pass): each eye's share of the world's full projection, even where the game's camera is
// narrower, and how far the pair reaches past it (for culling).
namespace Vulkan::ItemProjection {

inline std::array<NativeProjection::Transform, 2> Eyes(const VR::CameraRecord& rec, float aspect,
                                                       bool stereo) {
    std::array<NativeProjection::Transform, 2> projections{};
    if (!stereo || !NativeStereo::AsymmetricProjection()) {
        return projections;
    }
    const float tan_y = std::tan(rec.proj_vfov * 0.5f);
    for (u32 eye = 0; eye < 2; ++eye) {
        const auto fov = NativeStereo::SceneEyeFov(rec, eye);
        projections[eye] = NativeProjection::Make(
            {fov.angle_left, fov.angle_right, fov.angle_up, fov.angle_down}, tan_y * aspect, tan_y,
            /*require_coverage=*/false);
    }
    if (!projections[0].valid || !projections[1].valid) {
        projections = {}; // the scene camera's own all-or-neither fallback
    }
    return projections;
}

// {across, up}: the two eyes' frusta together, in the camera's own half extents.
inline std::array<float, 2> Reach(const std::array<NativeProjection::Transform, 2>& projections) {
    std::array<float, 2> reach{1.0f, 1.0f};
    for (const auto& p : projections) {
        if (p.valid) {
            reach[0] = std::max(reach[0], (1.0f + std::abs(p.x_offset)) / p.x_scale);
            reach[1] = std::max(reach[1], (1.0f + std::abs(p.y_offset)) / p.y_scale);
        }
    }
    return reach;
}

inline float EyeHalfWidth(const VR::CameraRecord& rec, bool stereo) {
    return stereo ? 0.5f * NativeStereo::Ipd(rec) * rec.world_scale : 0.0f;
}

} // namespace Vulkan::ItemProjection
