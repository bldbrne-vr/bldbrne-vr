// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once

#include "core/vr/vulkan_device_uuid.h"
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <vulkan/vulkan_core.h>

namespace Launcher::Benchmark {
// Mirror the renderer's IsVrFsr4Supported check. No vendor, model or hardware
// acceleration requirement. The separate FSR 4.1 provider has different rules.
inline std::optional<bool> Fsr4Features(VkPhysicalDevice device, uint32_t api,
                                       PFN_vkEnumerateDeviceExtensionProperties extensions,
                                       PFN_vkGetPhysicalDeviceFeatures2 features) {
    if (!api || !extensions || !features) return std::nullopt;
    if (api < VK_API_VERSION_1_3) return false;
    uint32_t count{};
    if (extensions(device, nullptr, &count, nullptr) != VK_SUCCESS) return std::nullopt;
    if (!count) return false;
    std::vector<VkExtensionProperties> list(count);
    if (extensions(device, nullptr, &count, list.data()) != VK_SUCCESS) return std::nullopt;
    list.resize(count);
    if (std::none_of(list.begin(), list.end(), [](const auto& ext) {
            const std::string_view name(ext.extensionName);
            return name == "VK_KHR_compute_shader_derivatives" ||
                   name == "VK_NV_compute_shader_derivatives";
        })) return false;

    VkPhysicalDeviceComputeShaderDerivativesFeaturesNV derivatives{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_NV};
    VkPhysicalDeviceVulkan13Features f13{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &derivatives};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    features(device, &f);
    return derivatives.computeDerivativeGroupLinear && f.features.shaderInt16 &&
           f.features.shaderStorageImageExtendedFormats && f11.storageBuffer16BitAccess &&
           f12.storageBuffer8BitAccess && f12.shaderInt8 && f12.shaderFloat16 &&
           f13.shaderIntegerDotProduct;
}

// Only trust the exact OpenXR device and driver. Old probes, missing adapters
// and incomplete enumeration leave the scan's previous choices intact.
inline std::optional<bool> ScanFsr4Support(PFN_vkGetInstanceProcAddr proc, VkInstance instance,
                                          std::string_view uuid, std::string_view driver) {
    if (!instance || !proc || uuid.empty()) return std::nullopt;
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        proc(instance, "vkEnumeratePhysicalDevices"));
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        proc(instance, "vkGetPhysicalDeviceProperties2"));
    uint32_t count{};
    if (!enumerate || !properties || enumerate(instance, &count, nullptr) != VK_SUCCESS || !count)
        return std::nullopt;
    std::vector<VkPhysicalDevice> devices(count);
    if (enumerate(instance, &count, devices.data()) != VK_SUCCESS) return std::nullopt;
    for (uint32_t i = 0; i < count; ++i) {
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
        properties(devices[i], &p);
        if (VR::VulkanDeviceUuid(id.deviceUUID) != uuid ||
            std::to_string(p.properties.driverVersion) != driver) continue;
        return Fsr4Features(devices[i], p.properties.apiVersion,
            reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
                proc(instance, "vkEnumerateDeviceExtensionProperties")),
            reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
                proc(instance, "vkGetPhysicalDeviceFeatures2")));
    }
    return std::nullopt;
}
} // namespace Launcher::Benchmark
