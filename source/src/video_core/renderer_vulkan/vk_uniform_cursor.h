// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <cstdint>

namespace Vulkan {

// Absolute positions distinguish generations of the same physical bytes. A draw can
// reuse any table ending in the last half of the ring, including one crossing the
// halfway mark. Protect all of them without touching the cache-hit path.
struct UniformCursor {
    using Size = std::uint64_t;
    static constexpr Size Capacity = 2 * 1024 * 1024;
    static constexpr Size History = Capacity / 2;
    static constexpr Size MaxTable = 64 * 1024;
    static constexpr Size Allowance = Capacity - History - MaxTable;

    Size used{}, start{}, draw{}, spills{};

    void Begin(Size serial) {
        if (draw != serial) {
            draw = serial;
            start = used;
            spills = 0;
        }
    }

    // Includes alignment holes and unused bytes at the wrap. Failure changes nothing.
    bool Reserve(Size bytes, Size alignment) {
        Size at = (used + alignment - 1) & ~(alignment - 1);
        if (at % Capacity + bytes > Capacity) {
            at = (at + Capacity - 1) & ~(Capacity - 1);
        }
        if (at + bytes - start > Allowance) {
            return false;
        }
        used = at + bytes;
        return true;
    }

    // Leave most of the draw budget available for actual requests. In particular
    // a large dirty set must not trigger a new backing for every requested table.
    bool Prefetch(Size bytes, Size alignment) {
        return used - start < Allowance / 4 && Reserve(bytes, alignment);
    }

    // Another backing for this draw. Age out every entry referring to the old one.
    void ChangeBacking() {
        start = used = (used + Capacity * 2 - 1) & ~(Capacity - 1);
        ++spills;
    }
};

} // namespace Vulkan
