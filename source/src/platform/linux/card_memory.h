// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>
#include <dlfcn.h>
#include <vulkan/vulkan_core.h>

namespace Linux {
// The largest dedicated memory of the graphics cards, in bytes; 0 where it cannot be told.
inline std::uint64_t CardMemoryBytes() {
    // Vulkan's discrete cards. Integrated ones report the system's memory as their own.
    void* const library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) {
        return 0;
    }
    // (The library stays loaded: the renderer opens it again.)
    const auto get = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"));
    const auto create =
        get ? reinterpret_cast<PFN_vkCreateInstance>(get(nullptr, "vkCreateInstance")) : nullptr;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    VkInstance instance{};
    if (create == nullptr || create(&info, nullptr, &instance) != VK_SUCCESS) {
        return 0;
    }
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        get(instance, "vkEnumeratePhysicalDevices"));
    const auto properties_of = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        get(instance, "vkGetPhysicalDeviceProperties"));
    const auto memory_of = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        get(instance, "vkGetPhysicalDeviceMemoryProperties"));
    const auto destroy =
        reinterpret_cast<PFN_vkDestroyInstance>(get(instance, "vkDestroyInstance"));
    std::uint64_t most = 0;
    uint32_t count = 0;
    enumerate(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> cards(count);
    enumerate(instance, &count, cards.data());
    cards.resize(count);
    for (const VkPhysicalDevice card : cards) {
        VkPhysicalDeviceProperties properties{};
        properties_of(card, &properties);
        if (properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            continue;
        }
        VkPhysicalDeviceMemoryProperties memory{};
        memory_of(card, &memory);
        for (uint32_t i = 0; i < memory.memoryHeapCount; ++i) {
            if ((memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0) {
                most = std::max<std::uint64_t>(most, memory.memoryHeaps[i].size);
            }
        }
    }
    destroy(instance, nullptr);
    return most;
}
} // namespace Linux
