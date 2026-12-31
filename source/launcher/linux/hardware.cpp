// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
#include "../core.h"
#include "../benchmark_fsr4.h"
#include "core/vr/native_views.h"
#include "core/vr/vulkan_device_uuid.h"
#include <vulkan/vulkan.h>
#include <sys/sysinfo.h>

namespace Launcher {
SystemInfo ReadSystem(std::string_view headset_gpu) {
    SystemInfo result{};
    struct sysinfo mem{};
    if (sysinfo(&mem) == 0) result.ram = uint64_t(mem.totalram) * mem.mem_unit;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Bldbrne-VR launcher";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.pApplicationInfo = &app;
    VkInstance instance{};
    if (vkCreateInstance(&create, nullptr, &instance) != VK_SUCCESS) return result;
    struct Close {
        VkInstance instance;
        ~Close() { vkDestroyInstance(instance, nullptr); }
    } close{instance};
    uint32_t count{};
    if (vkEnumeratePhysicalDevices(instance, &count, nullptr) != VK_SUCCESS || !count)
        return result;
    std::vector<VkPhysicalDevice> devices(count);
    if (vkEnumeratePhysicalDevices(instance, &count, devices.data()) != VK_SUCCESS) return result;
    VkPhysicalDevice best{};
    int best_rank = 0;
    unsigned gpu_count = 0;
    for (unsigned i = 0; i < count; ++i) {
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
        vkGetPhysicalDeviceProperties2(devices[i], &properties);
        const auto& p = properties.properties;
        const int type_rank = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 :
                         p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 1 : 0;
        if (type_rank) ++gpu_count;
        const auto uuid = VR::VulkanDeviceUuid(id.deviceUUID);
        const int rank = !headset_gpu.empty() && uuid == headset_gpu ? 3 : type_rank;
        if (rank > best_rank) {
            best = devices[i];
            best_rank = rank;
            result.gpu_uuid = uuid;
        }
    }
    result.multiple_gpus = gpu_count > 1;
    if (!best) return result;
    VkPhysicalDeviceProperties p{};
    vkGetPhysicalDeviceProperties(best, &p);
    result.gpu = p.deviceName;
    result.driver = std::to_string(p.driverVersion);
    result.integrated = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    result.nvidia = p.vendorID == 0x10de;
    result.amd = p.vendorID == 0x1002;
    result.auto_dibr = VR::NativeViews::DibrByDefault(p.vendorID, p.deviceID, p.deviceName);
    result.auto_layers = VR::NativeViews::LayersByDefault(p.vendorID, p.deviceID, p.deviceName);
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(best, &memory);
    if (!result.integrated)
        for (uint32_t i = 0; i < memory.memoryHeapCount; ++i)
            if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                result.vram = std::max(result.vram, uint64_t(memory.memoryHeaps[i].size));
    if (p.apiVersion >= VK_API_VERSION_1_1) {
        VkPhysicalDeviceMultiviewFeatures mv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES};
        VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &mv};
        vkGetPhysicalDeviceFeatures2(best, &features);
        result.fsr31_supported = features.features.shaderStorageImageExtendedFormats;
        result.multiview_known = true;
        result.multiview_limited = !mv.multiview || !mv.multiviewGeometryShader || !mv.multiviewTessellationShader;
    }
    result.fsr4_supported = Benchmark::Fsr4Features(best, p.apiVersion,
        vkEnumerateDeviceExtensionProperties, vkGetPhysicalDeviceFeatures2).value_or(false);
    return result;
}
} // namespace Launcher
