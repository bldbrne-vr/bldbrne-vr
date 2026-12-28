// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>
#include "core/vr/vulkan_device_uuid.h"

// Used only by the launcher probe process. No global Vulkan dispatcher, rendering,
// swapchains, game state, or refresh-rate request is involved.
namespace Vulkan::BenchmarkRefresh {
template<class T> T Function(XrInstance instance,const char* name) {
    T function{};
    if(XR_FAILED(xrGetInstanceProcAddr(instance,name,reinterpret_cast<PFN_xrVoidFunction*>(&function))))return nullptr;
    return function;
}
#ifdef _WIN32
// Use the runtime's actual device for scan parameters too. A DXGI name or adapter
// index cannot distinguish two identical cards, and may refer to another GPU.
inline void ReadGpu(PFN_vkGetInstanceProcAddr proc, VkInstance instance, VkPhysicalDevice physical,
                    OpenXRPresenter::HeadsetInfo& info) {
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        proc(instance, "vkGetPhysicalDeviceProperties2"));
    const auto memory = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        proc(instance, "vkGetPhysicalDeviceMemoryProperties"));
    const auto features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
        proc(instance, "vkGetPhysicalDeviceFeatures2"));
    if (!properties || !memory || !features) return;

    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    properties(physical, &props);
    const auto& p = props.properties;
    info.gpu_uuid = VR::VulkanDeviceUuid(id.deviceUUID);
    info.gpu_name = p.deviceName;
    info.gpu_vendor = p.vendorID;
    info.gpu_device = p.deviceID;
    info.gpu_driver = p.driverVersion;
    info.gpu_integrated = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    VkPhysicalDeviceMultiviewFeatures mv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES};
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &mv};
    features(physical, &f);
    info.multiview_limited = !mv.multiview || !mv.multiviewGeometryShader ||
                             !mv.multiviewTessellationShader;
    if (!info.gpu_integrated) {
        VkPhysicalDeviceMemoryProperties mem{};
        memory(physical, &mem);
        for (uint32_t i = 0; i < mem.memoryHeapCount; ++i) {
            if (mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                info.gpu_vram = std::max<u64>(info.gpu_vram, mem.memoryHeaps[i].size);
        }
        return;
    }
    // Shared RAM isn't dedicated VRAM. Only look for an alternative when warning.
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        proc(instance, "vkEnumeratePhysicalDevices"));
    uint32_t count{};
    if (!enumerate || enumerate(instance, &count, nullptr) != VK_SUCCESS || count < 2) return;
    std::vector<VkPhysicalDevice> devices(count);
    if (enumerate(instance, &count, devices.data()) != VK_SUCCESS) return;
    for (uint32_t i = 0; i < count; ++i) {
        VkPhysicalDeviceProperties2 other{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        properties(devices[i], &other);
        if (other.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
            info.discrete_available = true;
            break;
        }
    }
}

inline float Query(XrInstance instance, XrSystemId system, bool refresh,
                   OpenXRPresenter::HeadsetInfo& info) {
    struct Resources {
        HMODULE library{};
        VkInstance vk_instance{};
        VkDevice device{};
        XrSession session{};
        PFN_vkDestroyInstance destroy_instance{};
        PFN_vkDestroyDevice destroy_device{};
        ~Resources() {
            if(session)xrDestroySession(session);
            if(device && destroy_device)destroy_device(device,nullptr);
            if(vk_instance && destroy_instance)destroy_instance(vk_instance,nullptr);
            if(library)FreeLibrary(library);
        }
    } resources;
    const auto requirements=Function<PFN_xrGetVulkanGraphicsRequirements2KHR>(instance,"xrGetVulkanGraphicsRequirements2KHR");
    const auto create_instance=Function<PFN_xrCreateVulkanInstanceKHR>(instance,"xrCreateVulkanInstanceKHR");
    const auto get_device=Function<PFN_xrGetVulkanGraphicsDevice2KHR>(instance,"xrGetVulkanGraphicsDevice2KHR");
    if(!requirements || !create_instance || !get_device)return 0;
    XrGraphicsRequirementsVulkanKHR required{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
    if(XR_FAILED(requirements(instance,system,&required)))return 0;
    // As in gameplay, maxApiVersionSupported is the latest version tested by
    // the runtime. A 1.0 report can still accept the 1.1 device ID query.
    const auto version = std::max(required.minApiVersionSupported, XR_MAKE_VERSION(1, 1, 0));
    if (version > XR_MAKE_VERSION(1, 3, 0)) return 0;
    resources.library=LoadLibraryW(L"vulkan-1.dll");
    if(!resources.library)return 0;
    const auto get_proc=reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(resources.library,"vkGetInstanceProcAddr"));
    if(!get_proc)return 0;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName="Bldbrne-VR refresh probe";
    app.apiVersion=VK_MAKE_VERSION(XR_VERSION_MAJOR(version),XR_VERSION_MINOR(version),XR_VERSION_PATCH(version));
    VkInstanceCreateInfo vk_create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};vk_create.pApplicationInfo=&app;
    XrVulkanInstanceCreateInfoKHR create{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    create.systemId=system;create.pfnGetInstanceProcAddr=get_proc;create.vulkanCreateInfo=&vk_create;
    VkResult result{};
    VkInstance vk_instance{};
    if (XR_FAILED(create_instance(instance, &create, &vk_instance, &result)) ||
        result != VK_SUCCESS || !vk_instance) return 0;
    resources.vk_instance = vk_instance;
    resources.destroy_instance=reinterpret_cast<PFN_vkDestroyInstance>(get_proc(resources.vk_instance,"vkDestroyInstance"));
    if(!resources.destroy_instance)return 0;
    XrVulkanGraphicsDeviceGetInfoKHR device_info{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
    device_info.systemId=system;device_info.vulkanInstance=resources.vk_instance;
    VkPhysicalDevice physical{};
    if(XR_FAILED(get_device(instance,&device_info,&physical)) || !physical)return 0;
    ReadGpu(get_proc, resources.vk_instance, physical, info);
    if (!refresh) return 0;
    const auto create_device=Function<PFN_xrCreateVulkanDeviceKHR>(instance,"xrCreateVulkanDeviceKHR");
    const auto get_rate=Function<PFN_xrGetDisplayRefreshRateFB>(instance,"xrGetDisplayRefreshRateFB");
    if (!create_device || !get_rate) return 0;
    const auto queues=reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(get_proc(resources.vk_instance,"vkGetPhysicalDeviceQueueFamilyProperties"));
    if(!queues)return 0;
    uint32_t count{};queues(physical,&count,nullptr);
    std::vector<VkQueueFamilyProperties> families(count);queues(physical,&count,families.data());
    uint32_t family=0;while(family<count && !(families[family].queueFlags&VK_QUEUE_GRAPHICS_BIT))++family;
    if(family==count)return 0;
    const float priority=1;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex=family;queue.queueCount=1;queue.pQueuePriorities=&priority;
    VkDeviceCreateInfo device_create{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_create.queueCreateInfoCount=1;device_create.pQueueCreateInfos=&queue;
    XrVulkanDeviceCreateInfoKHR xr_device{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
    xr_device.systemId=system;xr_device.pfnGetInstanceProcAddr=get_proc;
    xr_device.vulkanPhysicalDevice=physical;xr_device.vulkanCreateInfo=&device_create;
    // Resolve cleanup before creating a device, including partial/error returns.
    resources.destroy_device=reinterpret_cast<PFN_vkDestroyDevice>(get_proc(resources.vk_instance,"vkDestroyDevice"));
    if(!resources.destroy_device)return 0;
    VkDevice logical{};
    if (XR_FAILED(create_device(instance, &xr_device, &logical, &result)) ||
        result != VK_SUCCESS || !logical) return 0;
    resources.device = logical;
    XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
    binding.instance=resources.vk_instance;binding.physicalDevice=physical;binding.device=resources.device;
    binding.queueFamilyIndex=family;binding.queueIndex=0;
    XrSessionCreateInfo session{XR_TYPE_SESSION_CREATE_INFO};session.next=&binding;session.systemId=system;
    XrSession handle{};
    if (XR_FAILED(xrCreateSession(instance, &session, &handle)) || !handle) return 0;
    resources.session = handle;
    float rate{};
    if(XR_FAILED(get_rate(resources.session,&rate)) || !std::isfinite(rate) || rate<30 || rate>240)return 0;
    return rate;
}
#endif
} // namespace Vulkan::BenchmarkRefresh
