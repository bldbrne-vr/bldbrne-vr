// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include <array>
namespace VR::Bloodborne {
// Opt-in grip lab snapshot, read on the game's render thread after GetDmyPolyMtx.
struct GripLabPose {
    std::array<float, 12> world{};
    // translation xyz, quaternion xyzw, scale xyz, in Havok's 108-bone order.
    std::array<std::array<float, 10>, 108> local{}, model{};
};
bool ReadGripLabPose(GripLabPose& out);
}
