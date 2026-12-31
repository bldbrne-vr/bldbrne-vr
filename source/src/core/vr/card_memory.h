// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <string>
#include "common/types.h"

namespace VR {

// Dedicated graphics memory in bytes, queried once. Windows uses the largest hardware
// adapter reported by DXGI. The Linux launcher supplies the selected Vulkan adapter's
// local heap via VR_CARD_GB (GiB). Unknown adapters keep the base tier.
u64 CardMemoryBytes();

#ifdef _WIN32
// Startup only. render_luid is the Vulkan device's eight LUID bytes, or null if unavailable.
struct DesktopOutput {
    std::string description;
    bool different_adapter = false; // Unknown must leave the mirror alone.
};
DesktopOutput DesktopOutputInfo(void* window, const u8* render_luid);
#endif

} // namespace VR
