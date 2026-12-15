// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

namespace Linux {
// vulkan.hpp's init() is an inline function, and only vk_platform.cpp names the window systems: the
// linker may keep another file's copy, which leaves their functions out (CreateSurface then called a
// null pointer). So they are loaded by name. Include after vulkan.hpp, with both window systems named.
template <class Dispatcher>
void LoadSurfaceFunctions(Dispatcher& d, VkInstance instance) {
    d.vkCreateXlibSurfaceKHR = reinterpret_cast<PFN_vkCreateXlibSurfaceKHR>(
        d.vkGetInstanceProcAddr(instance, "vkCreateXlibSurfaceKHR"));
    d.vkCreateWaylandSurfaceKHR = reinterpret_cast<PFN_vkCreateWaylandSurfaceKHR>(
        d.vkGetInstanceProcAddr(instance, "vkCreateWaylandSurfaceKHR"));
}
} // namespace Linux
