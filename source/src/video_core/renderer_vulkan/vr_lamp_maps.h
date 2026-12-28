// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <span>

#include "common/types.h"

namespace Vulkan {

// Stage B discovers lamp maps. Stage A reads the published prefix on every draw.
// Entries never change or move until the rasterizer is destroyed. Do not reset or
// recycle slots on a map change while a reader may still hold a snapshot.
class LampMaps {
public:
    std::span<const VAddr> Snapshot() const {
        return {addresses.data(), count.load(std::memory_order_acquire)};
    }

    // Return the new count only for a newly published address.
    u32 Note(VAddr address) {
        std::scoped_lock lock{writers};
        const auto known = Snapshot();
        if (known.size() == addresses.size() ||
            std::ranges::find(known, address) != known.end()) {
            return 0;
        }
        addresses[known.size()] = address;
        const auto next = static_cast<u32>(known.size() + 1);
        count.store(next, std::memory_order_release);
        return next;
    }

private:
    std::array<VAddr, 64> addresses{};
    std::atomic<u32> count{};
    std::mutex writers;
};

} // namespace Vulkan
