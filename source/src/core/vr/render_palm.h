// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>

#include "common/types.h"

namespace VR::Bloodborne {

// Owned by one render-camera invocation, after the late root correction. Only
// share the raw world matrix. Each consumer still applies its own view and carry.
class RenderPalm {
public:
    static constexpr s32 Dummy = 3; // L_Hand
    using Matrix = std::array<float, 12>;
    // The guest expects its full, aligned output area even for one dummy.
    struct alignas(16) Scratch {
        std::array<float, 8 * 12> values{};
    };

    template <class Lookup>
    const Matrix* Sample(u8* player, Lookup lookup) {
        if (player && owner == player) {
            return &matrix;
        }
        Scratch scratch;
        return Sample(player, lookup, scratch);
    }

    template <class Lookup>
    const Matrix* Sample(u8* player, Lookup lookup, Scratch& scratch) {
        if (player && owner == player) {
            return &matrix;
        }
        const s32 id = Dummy;
        if (!player || lookup(player, scratch.values.data(), &id, 1) < 1) {
            owner = nullptr; // a later consumer can still retry
            return nullptr;
        }
        std::copy_n(scratch.values.begin(), matrix.size(), matrix.begin());
        owner = player;
        return &matrix;
    }

private:
    u8* owner{};
    Matrix matrix; // fully written before publishing a non-null owner
};

} // namespace VR::Bloodborne
