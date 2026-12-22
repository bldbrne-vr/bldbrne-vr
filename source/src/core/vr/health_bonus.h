// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace VR::Assists {

struct HealthChange {
    int current;
    int tracked_max;
};

// `keep_share` (an Arcade mode switch, core/vr/assist_settings.h): the health keeps its share of
// the max, rounded down both ways (a full bar stays full; a round trip never gains, it may lose 1).
// Otherwise (the HP bonus changed in the menu) a higher max does not heal and a lower one caps.
inline std::optional<HealthChange> PlanHealthChange(int base, float product, float previous,
                                                  float next, int current, int tracked_max,
                                                  bool keep_share = false) {
    const float before = static_cast<float>(base) * (product * previous);
    const float after = static_cast<float>(base) * (product * next);
    const float limit = static_cast<float>(std::numeric_limits<int>::max());
    if (base <= 0 || current < 0 || tracked_max <= 0 || product <= 0.0f || previous <= 0.0f ||
        next <= 0.0f || !std::isfinite(before) ||
        !std::isfinite(after) || before <= 0.0f || after <= 0.0f || before >= limit ||
        after >= limit) {
        return std::nullopt;
    }
    const int old_max = std::max(1, static_cast<int>(before));
    const int new_max = std::max(1, static_cast<int>(after));
    const auto tracked = static_cast<std::int64_t>(tracked_max) + new_max - old_max;
    int share = std::min(current, new_max);
    if (keep_share && current > 0) {
        share = current >= old_max
                    ? new_max
                    : static_cast<int>(std::clamp<std::int64_t>(
                          static_cast<std::int64_t>(current) * new_max / old_max, 1, new_max));
    }
    return HealthChange{
        share,
        static_cast<int>(std::clamp<std::int64_t>(tracked, 0, std::numeric_limits<int>::max()))};
}

}
