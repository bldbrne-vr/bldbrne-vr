// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <cstdint>

namespace Vulkan::VrWarpReuse {

// Metadata belongs to the last released warp, including the tracking space of its eye poses.
// A reused image keeps that metadata even when a newer capture or head sample is available.
struct Frame {
    std::uint64_t frame{};
    std::uint32_t space{};
    bool valid{};
    std::uint64_t native_generation{};

    // A native repeat is the very same game image the caller would submit
    // uncorrected. Age cannot make that original any newer. Never carry the
    // correction into another capture or tracking space.
    bool SameNative(std::uint64_t generation, std::uint32_t current_space) const {
        return valid && generation != 0 && generation == native_generation && space == current_space;
    }

    bool CanReuse(std::uint64_t now, std::uint32_t current_space,
                  std::uint64_t max_age) const {
        return valid && space == current_space && now >= frame && now - frame <= max_age;
    }
};

} // namespace Vulkan::VrWarpReuse
