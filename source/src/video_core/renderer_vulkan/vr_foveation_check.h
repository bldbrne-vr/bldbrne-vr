// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <array>
#include <cstdint>
#include "video_core/renderer_vulkan/vr_foveation.h"

namespace Vulkan::Foveation {

enum class LayerCheck : std::uint8_t { Pending, Unknown, Correct, LeftOnly, RightOnly, Swapped };

constexpr bool NeedsUnion(LayerCheck result) {
    return result == LayerCheck::LeftOnly || result == LayerCheck::RightOnly ||
           result == LayerCheck::Swapped;
}

constexpr const char* CheckName(LayerCheck result) {
    switch (result) {
    case LayerCheck::Pending:
        return "pending";
    case LayerCheck::Correct:
        return "ok";
    case LayerCheck::LeftOnly:
        return "left-only";
    case LayerCheck::RightOnly:
        return "right-only";
    case LayerCheck::Swapped:
        return "swapped";
    default:
        return "inconclusive";
    }
}

// Both patterns contain both rates. Full-rate-only hardware, a missing draw,
// an incorrect view id or an incomplete transfer cannot select a fallback.
constexpr std::array<std::uint8_t, 8> ProbeRates{
    Rate(1, 1), Rate(2, 2), Rate(2, 2), Rate(1, 1), Rate(2, 2), Rate(1, 1), Rate(1, 1), Rate(2, 2),
};

constexpr LayerCheck CheckLayers(const std::array<std::uint32_t, 8>& samples) {
    std::array<unsigned, 2> source{};
    for (unsigned eye = 0; eye < 2; ++eye) {
        const unsigned tag = 0xbb00u | (eye << 4); // vr_foveation_probe.frag
        source[eye] = samples[eye * 4] == tag ? 0 : 1;
        for (unsigned i = 0; i < 4; ++i)
            if (samples[eye * 4 + i] != (tag | ProbeRates[source[eye] * 4 + i]))
                return LayerCheck::Unknown;
    }
    if (source[0] == source[1])
        return source[0] == 0 ? LayerCheck::LeftOnly : LayerCheck::RightOnly;
    return source[0] == 0 ? LayerCheck::Correct : LayerCheck::Swapped;
}

} // namespace Vulkan::Foveation
