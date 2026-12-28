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

inline void QueryLegacy(XrInstance xr, XrSystemId system, bool refresh, OpenXRPresenter::HeadsetInfo& info) {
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
    // Each function by hand, never a vk::detail::DispatchLoaderDynamic: its layout and its init()
    // depend on the window system macros, which vk_platform.cpp alone defines. A second one built
    // without them here was the one the linker kept: the game had no vkCreateWin32SurfaceKHR and
    // crashed as it opened its window (2026-12-28).
    const auto create_instance =
        reinterpret_cast<PFN_vkCreateInstance>(get_proc(nullptr, "vkCreateInstance"));
    if (!create_instance) return;
    const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "Bldbrne-VR headset probe",
                                0, nullptr, 0, VK_API_VERSION_1_3};
    const VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app,
        0, nullptr, static_cast<uint32_t>(instance_names.size()), instance_names.data()};
    VkInstance instance{};
    if (create_instance(&create, nullptr, &instance) != VK_SUCCESS) return;
    const auto load = [&]<typename F>(F& function, const char* name) {
        function = reinterpret_cast<F>(get_proc(instance, name));
        return function != nullptr;
    };
    struct Cleanup {
        VkInstance instance;
        PFN_vkDestroyInstance destroy_instance{};
        PFN_vkDestroyDevice destroy_device{};
        VkDevice device{};
        XrSession session{};
        ~Cleanup() {
            if (session) xrDestroySession(session);
            if (device) destroy_device(device, nullptr);
            if (destroy_instance) destroy_instance(instance, nullptr);
        }
    } cleanup{instance};
    PFN_vkGetPhysicalDeviceQueueFamilyProperties queue_families{};
    PFN_vkCreateDevice create_device{};
    if (!load(cleanup.destroy_instance, "vkDestroyInstance") ||
        !load(cleanup.destroy_device, "vkDestroyDevice") ||
        !load(queue_families, "vkGetPhysicalDeviceQueueFamilyProperties") ||
        !load(create_device, "vkCreateDevice")) return;
    VkPhysicalDevice physical{};
    if (XR_FAILED(select(xr, system, instance, &physical)) || !physical) return;
#ifdef _WIN32
    ReadGpu(get_proc, instance, physical, info);
#else
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
    PFN_vkGetPhysicalDeviceProperties2 get_properties{};
    if (!load(get_properties, "vkGetPhysicalDeviceProperties2")) return;
    get_properties(physical, &properties);
    info.gpu_uuid = VR::VulkanDeviceUuid(id.deviceUUID);
#endif

    if (!refresh) return;
    const auto get_rate = Function<PFN_xrGetDisplayRefreshRateFB>(xr, "xrGetDisplayRefreshRateFB");
    if (!get_rate || !ExtensionNames(xr, system, Function<PFN_xrGetVulkanDeviceExtensionsKHR>(xr,
            "xrGetVulkanDeviceExtensionsKHR"), device_storage, device_names)) return;
    uint32_t count{};
    queue_families(physical, &count, nullptr);
    if (!count) return;
    std::vector<VkQueueFamilyProperties> families(count);
    queue_families(physical, &count, families.data());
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
    if (create_device(physical, &device, nullptr, &logical) != VK_SUCCESS) return;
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
