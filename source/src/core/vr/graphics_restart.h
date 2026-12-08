// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include <string>
#include <vector>
namespace VR::Graphics {
// Preserve isolated config/save paths and guest arguments. Relaunch adds the current PID.
inline std::vector<std::string> RestartArguments(const std::vector<std::string>& original) {
    std::vector<std::string> result;
    bool guest = false;
    for (size_t i = 0; i < original.size(); ++i) {
        const auto& arg = original[i];
        if (arg == "--") guest = true;
        if (!guest && arg == "--wait-for-pid") { if (i + 1 < original.size()) ++i; continue; }
        if (!guest && arg.starts_with("--wait-for-pid=")) continue;
        result.push_back(arg);
    }
    return result;
}
} // namespace VR::Graphics
