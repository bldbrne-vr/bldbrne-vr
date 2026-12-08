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

namespace VR::Assists {

inline constexpr int DefaultHpBonus = 10;
// Off for a new vr.ini since 0.9.4 (2026-11-08); a written one keeps its own.
inline constexpr int DefaultDodgeFrames = 0;

class LiveSettings {
public:
    void SetHpBonus(int percent) {
        hp_bonus.store(std::clamp(percent, 0, 100), std::memory_order_relaxed);
    }
    int HpBonus() const {
        return hp_bonus.load(std::memory_order_relaxed);
    }
    float HpMultiplier() const {
        return 1.0f + static_cast<float>(HpBonus()) / 100.0f;
    }
    void SetDodgeFrames(int frames) {
        dodge_frames.store(std::clamp(frames, 0, 10), std::memory_order_relaxed);
    }
    int DodgeFrames() const {
        return dodge_frames.load(std::memory_order_relaxed);
    }

private:
    std::atomic<int> hp_bonus{DefaultHpBonus};
    std::atomic<int> dodge_frames{DefaultDodgeFrames};
};

inline LiveSettings live;

}
