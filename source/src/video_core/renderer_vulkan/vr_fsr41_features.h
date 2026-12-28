// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <cstdint>

namespace Vulkan {

// Only the Windows AMD SDK path needs these additional device features. Keep the
// existing extension selection on other devices, including the diagnostic fallback.
struct Fsr41Features {
    bool storage_pointers{};
    bool variable_pointers{};
    bool memory_model{};
    bool device_scope{};
    bool allow_matrix{true};
};

constexpr Fsr41Features ChooseFsr41Features(bool windows_fsr41, uint32_t vendor,
                                           const auto& vk11, const auto& vk12) {
    if (!windows_fsr41 || vendor != 0x1002)
        return {};

    // SPV_KHR_cooperative_matrix shaders require the VulkanMemoryModel capability.
    return {
        .storage_pointers = bool(vk11.variablePointersStorageBuffer),
        .variable_pointers = vk11.variablePointersStorageBuffer && vk11.variablePointers,
        .memory_model = bool(vk12.vulkanMemoryModel),
        .device_scope = vk12.vulkanMemoryModel && vk12.vulkanMemoryModelDeviceScope,
        .allow_matrix = bool(vk12.vulkanMemoryModel),
    };
}

} // namespace Vulkan
