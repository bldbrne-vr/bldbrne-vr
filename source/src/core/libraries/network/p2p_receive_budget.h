// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <cstddef>
#include <cstdint>

namespace Libraries::Net {

// The owning queue's mutex protects these counters. Empty datagrams also consume a slot.
struct P2PReceiveBudget {
    static constexpr std::size_t MaxBytes = 4 * 1024 * 1024;
    std::size_t limit = 256 * 1024;
    std::size_t bytes = 0;
    std::uint64_t dropped = 0;

    bool CanQueue(std::size_t count, std::size_t size) {
        if (count >= 1024 || bytes > limit || size > limit - bytes) {
            ++dropped;
            return false;
        }
        return true;
    }
};
} // namespace Libraries::Net
