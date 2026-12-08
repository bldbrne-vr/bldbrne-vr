// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>

namespace VR::OutgoingDamage {
// The VR page's Damage dealt range, in percent (2026-11-04: down to -60%).
inline constexpr int MinPercent = -60;
inline constexpr int MaxPercent = 30;
inline std::atomic<int> live_percent{0};
inline int Clamp(float percent) {
    return std::isfinite(percent)
               ? static_cast<int>(std::lround(std::clamp(percent, float(MinPercent), float(MaxPercent))))
               : 0;
}
inline float Scale(float damage, int percent, bool player_attacker, bool other_target) {
    if (!player_attacker || !other_target || percent == 0 ||
        !std::isfinite(damage) || damage <= 0.f) return damage;
    return std::min(damage * (1.f + std::clamp(percent, MinPercent, MaxPercent) * .01f), 2.0e9f);
}
}
