// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include <array>
#include <cmath>

namespace VR::EyeFov {
constexpr bool ValidGameAspect(float aspect) {
    return aspect > 0.25f && aspect < 5.0f;
}

// Native draw remapping and presentation must agree with the aspect used to
// compute the driven camera's FOV, even when the game supplied no aspect.
constexpr float RecordAspect(float game_aspect, float render_aspect, bool native_remap) {
    if (ValidGameAspect(game_aspect)) {
        return game_aspect;
    }
    return native_remap && render_aspect > 0.1f && render_aspect < 10.0f ? render_aspect : 0.0f;
}

// Deliberately generic: the same validity contract is used at publication and
// by the game-thread cache, and can be tested without an OpenXR/Vulkan device.
template <class Fov>
bool Valid(const Fov& f) {
    return std::isfinite(f.angle_left) && std::isfinite(f.angle_right) &&
           std::isfinite(f.angle_up) && std::isfinite(f.angle_down) && f.angle_left != 0 &&
           f.angle_right != 0 && f.angle_up != 0 && f.angle_down != 0 &&
           f.angle_left < f.angle_right && f.angle_down < f.angle_up;
}

// Camera recovery is per eye. Foveation needs to know whether both eyes were refreshed.
template <class Fov>
bool Update(std::array<Fov, 2>& cached, const std::array<Fov, 2>& sample) {
    bool complete = true;
    for (unsigned eye = 0; eye < 2; ++eye) {
        if (Valid(sample[eye]))
            cached[eye] = sample[eye];
        else
            complete = false;
    }
    return complete;
}
} // namespace VR::EyeFov
