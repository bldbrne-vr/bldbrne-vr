// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <cstdint>

namespace VR::Graphics {
inline constexpr int LauncherExtraDirectMiB = 4012;

// Use the measured native render envelope, including either eye's orientation.
// The caller passes the maximum boot output, before any upscaler or dynamic scale.
constexpr bool SmallGraphicsHeaps(std::uint32_t w, std::uint32_t h) {
    return w && h && std::min(w, h) <= 1464 && std::max(w, h) <= 1584;
}
} // namespace VR::Graphics
