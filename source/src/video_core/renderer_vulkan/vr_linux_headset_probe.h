// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <sstream>
#include "core/vr/vulkan_device_uuid.h"

// The standalone launcher probe. Use the same Vulkan binding as gameplay, including on
// runtimes which expose only XR_KHR_vulkan_enable. No surfaces or swapchains are needed.
namespace Vulkan::BenchmarkRefresh {
inline bool ExtensionNames(XrInstance xr, XrSystemId system, PFN_xrGetVulkanInstanceExtensionsKHR query,
                           std::vector<std::string>& storage, std::vector<const char*>& names) {
    uint32_t size{};
    if (!query || XR_FAILED(query(xr, system, 0, &size, nullptr))) return false;
    if (size == 0) return true;
    std::vector<char> buffer(size);
    uint32_t written{};
    if (XR_FAILED(query(xr, system, size, &written, buffer.data())) || !written ||
        written > size || buffer[written - 1] != '\0') return false;
    std::istringstream list(buffer.data());
    for (std::string name; list >> name;) storage.push_back(std::move(name));
    for (const auto& name : storage) names.push_back(name.c_str());
    return true;
}

inline void QueryLinux(XrInstance xr, XrSystemId system, bool refresh, OpenXRPresenter::HeadsetInfo& info) {
    const auto requirements = Function<PFN_xrGetVulkanGraphicsRequirementsKHR>(xr, "xrGetVulkanGraphicsRequirementsKHR");
    const auto select = Function<PFN_xrGetVulkanGraphicsDeviceKHR>(xr, "xrGetVulkanGraphicsDeviceKHR");
    XrGraphicsRequirementsVulkanKHR limits{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
    if (!requirements || !select || XR_FAILED(requirements(xr, system, &limits)) ||
        limits.minApiVersionSupported > XR_MAKE_VERSION(1, 3, 0)) return;
    std::vector<std::string> instance_storage, device_storage;
    std::vector<const char*> instance_names, device_names;
    if (!ExtensionNames(xr, system, Function<PFN_xrGetVulkanInstanceExtensionsKHR>(xr,
            "xrGetVulkanInstanceExtensionsKHR"), instance_storage, instance_names)) return;
    vk::detail::DynamicLoader loader;
    if (!loader.success()) return;
    const auto get_proc = loader.getProcAddress<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr");
    if (!get_proc) return;
    vk::detail::DispatchLoaderDynamic dispatch(get_proc);
    if (!dispatch.vkCreateInstance) return;
    const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "Bldbrne-VR headset probe",
                                0, nullptr, 0, VK_API_VERSION_1_3};
    const VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app,
        0, nullptr, static_cast<uint32_t>(instance_names.size()), instance_names.data()};
    VkInstance instance{};
    if (dispatch.vkCreateInstance(&create, nullptr, &instance) != VK_SUCCESS) return;
    dispatch.init(instance, get_proc);
    struct Cleanup {
        vk::detail::DispatchLoaderDynamic& dispatch;
        VkInstance instance;
        VkDevice device{};
        XrSession session{};
        ~Cleanup() {
            if (session) xrDestroySession(session);
            if (device) dispatch.vkDestroyDevice(device, nullptr);
            dispatch.vkDestroyInstance(instance, nullptr);
        }
    } cleanup{dispatch, instance};
    VkPhysicalDevice physical{};
    if (XR_FAILED(select(xr, system, instance, &physical)) || !physical) return;
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    dispatch.vkGetPhysicalDeviceProperties2(physical, &properties);
    info.gpu_uuid = VR::VulkanDeviceUuid(id.deviceUUID);

    if (!refresh) return;
    const auto get_rate = Function<PFN_xrGetDisplayRefreshRateFB>(xr, "xrGetDisplayRefreshRateFB");
    if (!get_rate || !ExtensionNames(xr, system, Function<PFN_xrGetVulkanDeviceExtensionsKHR>(xr,
            "xrGetVulkanDeviceExtensionsKHR"), device_storage, device_names)) return;
    uint32_t count{};
    dispatch.vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    if (!count) return;
    std::vector<VkQueueFamilyProperties> families(count);
    dispatch.vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
    uint32_t family = 0;
    while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
    if (family == count) return;
    const float priority = 1;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device.queueCreateInfoCount = 1;
    device.pQueueCreateInfos = &queue;
    device.enabledExtensionCount = static_cast<uint32_t>(device_names.size());
    device.ppEnabledExtensionNames = device_names.data();
    VkDevice logical{};
    if (dispatch.vkCreateDevice(physical, &device, nullptr, &logical) != VK_SUCCESS) return;
    cleanup.device = logical;
    XrGraphicsBindingVulkanKHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
    binding.instance = instance;
    binding.physicalDevice = physical;
    binding.device = logical;
    binding.queueFamilyIndex = family;
    XrSessionCreateInfo session{XR_TYPE_SESSION_CREATE_INFO, &binding};
    session.systemId = system;
    XrSession handle{};
    if (XR_FAILED(xrCreateSession(xr, &session, &handle))) return;
    cleanup.session = handle;
    float rate{};
    if (XR_SUCCEEDED(get_rate(handle, &rate)) && std::isfinite(rate) && rate >= 30 && rate <= 240)
        info.refresh_hz = rate;
}
} // namespace Vulkan::BenchmarkRefresh
