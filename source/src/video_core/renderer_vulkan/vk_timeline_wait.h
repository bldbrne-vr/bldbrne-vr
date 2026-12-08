// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include <vulkan/vulkan_core.h>

namespace Vulkan {
// A timeout is retryable. Device loss and other errors are terminal; the caller
// must handle them without publishing completion or reusing GPU resources.
template <typename Wait>
VkResult WaitForTimelineResult(Wait&& wait) {
    VkResult result;
    do {
        result = wait();
    } while (result == VK_TIMEOUT);
    return result;
}
} // namespace Vulkan
