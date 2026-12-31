// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <string_view>
#include <system_error>
#include <utility>
#include "common/assert.h"
#include "common/logging/log.h"
#include "common/thread.h"
#include "core/emulator_settings.h"
#include "imgui/renderer/imgui_core.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_gpu_crash.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_submit_lock_trace.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"

namespace Vulkan {

static constexpr vk::SurfaceFormatKHR SURFACE_FORMAT_HDR = {
    .format = vk::Format::eA2B10G10R10UnormPack32,
    .colorSpace = vk::ColorSpaceKHR::eHdr10St2084EXT,
};

Swapchain::Swapchain(const Instance& instance_, const Frontend::WindowSDL& window_)
    : instance{instance_}, window{window_}, surface{CreateSurface(instance.GetInstance(), window)} {
    FindPresentFormat();
    FindPresentMode();

    Recreate();
    ImGui::Core::Initialize(instance, window, image_count, surface_format.format);
}

Swapchain::~Swapchain() {
    StopMirrorWorker();
    Destroy();
    instance.GetInstance().destroySurfaceKHR(surface);
}

void Swapchain::StartMirrorWorker() {
    const char* setting = std::getenv("VR_MIRROR_ASYNC");
    if (!instance.HasOwnPresentQueue() || mirror_thread.joinable() ||
        (setting && std::string_view{setting} == "0")) {
        return;
    }
#ifdef _WIN32
    fetch_ahead = instance.CrossGpuDesktop();
#endif
    try {
        mirror_thread = std::thread([this] {
            Common::SetCurrentThreadName("VR:Mirror");
            mirror_handoff.Run([this] {
                if (std::exchange(present_wanted, false)) {
                    PresentOnOwnQueue();
                }
                if (fetch_ahead) {
                    FetchAhead();
                }
            });
        });
    } catch (const std::system_error& error) {
        LOG_WARNING(Render_Vulkan, "Desktop mirror worker unavailable: {}", error.what());
        fetch_ahead = false;
    }
}

void Swapchain::StopMirrorWorker() {
    if (mirror_thread.joinable()) {
        mirror_handoff.Stop();
        mirror_thread.join();
        fetch_ahead = false;
    }
}

void Swapchain::Recreate() {
    // Includes HDR changes. No outstanding present may refer to the old images or semaphores.
    mirror_handoff.Drain();
    Destroy();
    // A drag may have moved on while the GPU finished using the old images.
    const auto size = window.GetPixelSize();
    width = size.width;
    height = size.height;
    needs_recreation = false;
    LOG_DEBUG(Render_Vulkan, "Recreate the swapchain: width={} height={} HDR={}", width, height, needs_hdr);

    SetSurfaceProperties();

    const std::array queue_family_indices = {
        instance.GetGraphicsQueueFamilyIndex(),
        instance.GetPresentQueueFamilyIndex(),
    };

    const bool exclusive = queue_family_indices[0] == queue_family_indices[1];
    const u32 queue_family_indices_count = exclusive ? 1u : 2u;
    const vk::SharingMode sharing_mode =
        exclusive ? vk::SharingMode::eExclusive : vk::SharingMode::eConcurrent;
    const auto format = needs_hdr ? SURFACE_FORMAT_HDR : surface_format;
    const vk::SwapchainCreateInfoKHR swapchain_info = {
        .surface = surface,
        .minImageCount = image_count,
        .imageFormat = format.format,
        .imageColorSpace = format.colorSpace,
        .imageExtent = extent,
        .imageArrayLayers = 1,
        .imageUsage = vk::ImageUsageFlagBits::eColorAttachment |
                      vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
        .imageSharingMode = sharing_mode,
        .queueFamilyIndexCount = queue_family_indices_count,
        .pQueueFamilyIndices = queue_family_indices.data(),
        .preTransform = transform,
        .compositeAlpha = composite_alpha,
        .presentMode = present_mode,
        .clipped = true,
        .oldSwapchain = nullptr,
    };

    auto [swapchain_result, chain] = instance.GetDevice().createSwapchainKHR(swapchain_info);
    ASSERT_MSG(swapchain_result == vk::Result::eSuccess, "Failed to create swapchain: {}",
               vk::to_string(swapchain_result));
    swapchain = chain;

    SetupImages();
    RefreshSemaphores();
}

void Swapchain::SetHDR(bool hdr) {
    if (needs_hdr == hdr) {
        return;
    }

    needs_hdr = hdr;
    Recreate();
    ImGui::Core::OnSurfaceFormatChange(needs_hdr ? SURFACE_FORMAT_HDR.format
                                                 : surface_format.format);
}

bool Swapchain::AcquireNextImage(AcquireMode mode) {
    // The worker owns the swapchain indices until vkQueuePresentKHR returns. A late
    // desktop keeps its previous image. The next free slot takes the current frame.
    if (mirror_handoff.Busy()) {
        if (mode == AcquireMode::Poll) {
            return false;
        }
        mirror_handoff.Drain();
    }
    const auto size = window.GetPixelSize();
    if (mode == AcquireMode::Poll && (size.width == 0 || size.height == 0)) {
        return false;
    }
    const bool resized = size.width != width || size.height != height;
    if (!resized && std::exchange(ahead_ready, false)) {
        return true; // (a suboptimal one is shown before the rebuild too)
    }
    if (resized || needs_recreation) {
        if (mode == AcquireMode::Poll && WindowMinimized()) {
            return false;
        }
        Recreate();
    }
    if (mode == AcquireMode::Poll && fetch_ahead) {
        mirror_handoff.Request(); // for one of the next frames
        return false;
    }

    const u64 timeout = mode == AcquireMode::Poll ? 0 : std::numeric_limits<u64>::max();
    for (int attempt = 0; attempt < 2; ++attempt) {
        u32 next_index{};
        const auto result = instance.GetDevice().acquireNextImageKHR(
            swapchain, timeout, image_acquired, VK_NULL_HANDLE, &next_index);
        switch (result) {
        case vk::Result::eSuccess:
        case vk::Result::eSuboptimalKHR:
            // Both acquired an image. Consume its semaphore before any rebuild.
            needs_recreation = result == vk::Result::eSuboptimalKHR;
            image_index = next_index;
            return true;
        case vk::Result::eNotReady:
        case vk::Result::eTimeout:
            // No semaphore was signalled. Leave both indices and the swapchain alone.
            return false;
        case vk::Result::eErrorSurfaceLostKHR:
        case vk::Result::eErrorOutOfDateKHR:
        case vk::Result::eErrorUnknown:
            needs_recreation = true;
            if (mode == AcquireMode::Poll && WindowMinimized()) {
                return false;
            }
            if (attempt == 0) {
                Recreate();
            }
            break;
        default:
            GpuCrash::Report(result, "the desktop window's next image");
            LOG_CRITICAL(Render_Vulkan, "Swapchain acquire returned unknown result {}",
                         vk::to_string(result));
            UNREACHABLE();
        }
    }
    return false;
}

// A minimized window has no size: rebuilding for it waits for the whole GPU and cannot work.
// Its next picture comes once it is back.
bool Swapchain::WindowMinimized() const {
    const auto [result, caps] = instance.GetPhysicalDevice().getSurfaceCapabilitiesKHR(surface);
    return result == vk::Result::eSuccess &&
           (caps.currentExtent.width == 0 || caps.currentExtent.height == 0);
}

// On the worker.
void Swapchain::FetchAhead() {
    if (needs_recreation) {
        return; // the flip thread rebuilds
    }
    constexpr u64 Timeout = 10'000'000; // 10 ms; the next due frame asks again
    u32 next_index{};
    const auto result = instance.GetDevice().acquireNextImageKHR(
        swapchain, Timeout, image_acquired, VK_NULL_HANDLE, &next_index);
    switch (result) {
    case vk::Result::eSuccess:
    case vk::Result::eSuboptimalKHR:
        break;
    case vk::Result::eNotReady:
    case vk::Result::eTimeout:
        return;
    case vk::Result::eErrorSurfaceLostKHR:
    case vk::Result::eErrorOutOfDateKHR:
    case vk::Result::eErrorUnknown:
        needs_recreation = true;
        return;
    default:
        GpuCrash::Report(result, "the desktop window's next image, ahead");
        UNREACHABLE_MSG("Swapchain acquire ahead failed: {}", vk::to_string(result));
    }
    needs_recreation = result == vk::Result::eSuboptimalKHR;
    image_index = next_index;
    ahead_ready = true;
}

void Swapchain::Present(AcquireMode mode) {
    if (mode == AcquireMode::Poll && mirror_thread.joinable()) {
        // AcquireNextImage excluded any previous request. A suboptimal/outdated
        // result is handled by the next acquire on this thread, never by the worker.
        present_wanted = true;
        mirror_handoff.Request();
        return;
    }

    if (instance.HasOwnPresentQueue()) {
        PresentOnOwnQueue();
    } else {
        const Common::Log::DeferScope log_defer;
        const LockTrace::Start lock_start;
        std::scoped_lock submit_lock{Scheduler::submit_mutex};
        LockTrace::Hold trace{"desktop present", lock_start};
        LockTrace::Phase phase{"vkQueuePresentKHR"};
        if (mode == AcquireMode::Poll) {
            // Exclude time waiting for the game or OpenXR to release submit_mutex.
            const auto start = SharedPresentBackoff::Clock::now();
            QueuePresent();
            shared_backoff.Observe(start, SharedPresentBackoff::Clock::now());
        } else {
            QueuePresent();
        }
    }
    if (needs_recreation) {
        Recreate();
    }
}

void Swapchain::PresentOnOwnQueue() {
    // Never hold the game or OpenXR queue mutex during a desktop present.
    const auto start = LockTrace::Now();
    {
        std::scoped_lock present_lock{instance.GetPresentQueueMutex()};
        QueuePresent();
    }
    if (LockTrace::Enabled()) {
        const double ms = std::chrono::duration<double, std::milli>(LockTrace::Now() - start).count();
        if (ms >= 2.0) {
            LOG_INFO(Render_Vulkan, "VR lock: desktop present on its own queue {:.2f} ms "
                                    "(submit_mutex not held)", ms);
        }
    }
}

void Swapchain::QueuePresent() {
    const vk::PresentInfoKHR present_info = {
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &present_ready[image_index],
        .swapchainCount = 1,
        .pSwapchains = &swapchain,
        .pImageIndices = &image_index,
    };

    auto result = instance.GetPresentQueue().presentKHR(present_info);
    if (result == vk::Result::eErrorOutOfDateKHR || result == vk::Result::eSuboptimalKHR) {
        needs_recreation = true;
    } else {
        // A lost GPU often shows here first: gpu-crash.txt before the check ends the process.
        GpuCrash::Report(result, "the desktop window's present");
        ASSERT_MSG(result == vk::Result::eSuccess, "Swapchain presentation failed: {}",
                   vk::to_string(result));
    }
}

void Swapchain::FindPresentFormat() {
    const auto [formats_result, formats] =
        instance.GetPhysicalDevice().getSurfaceFormatsKHR(surface);
    ASSERT_MSG(formats_result == vk::Result::eSuccess, "Failed to query surface formats: {}",
               vk::to_string(formats_result));

    // Check if the device supports HDR formats. Here we care of Rec.2020 PQ only as it is expected
    // game output. Other variants as e.g. linear Rec.2020 will require additional color space
    // rotation
    supports_hdr =
        std::find_if(formats.begin(), formats.end(), [](const vk::SurfaceFormatKHR& format) {
            return format == SURFACE_FORMAT_HDR;
        }) != formats.end();
    // Also make sure that user allowed us to use HDR
    supports_hdr &= EmulatorSettings.IsHdrAllowed();

    // If there is a single undefined surface format, the device doesn't care, so we'll just use
    // RGBA sRGB.
    if (formats[0].format == vk::Format::eUndefined) {
        surface_format.format = vk::Format::eR8G8B8A8Unorm;
        surface_format.colorSpace = vk::ColorSpaceKHR::eSrgbNonlinear;
        return;
    }

    // Try to find a suitable format.
    for (const vk::SurfaceFormatKHR& sformat : formats) {
        vk::Format format = sformat.format;
        if (format != vk::Format::eR8G8B8A8Unorm && format != vk::Format::eB8G8R8A8Unorm) {
            continue;
        }

        surface_format.format = format;
        surface_format.colorSpace = sformat.colorSpace;
        return;
    }

    UNREACHABLE_MSG("Unable to find required swapchain format!");
}

void Swapchain::FindPresentMode() {
    const auto [modes_result, modes] =
        instance.GetPhysicalDevice().getSurfacePresentModesKHR(surface);
    if (modes_result != vk::Result::eSuccess) {
        LOG_ERROR(Render, "Failed to query available present modes, falling back to Fifo as "
                          "guaranteed supported option.");
        present_mode = vk::PresentModeKHR::eFifo;
        return;
    }

    const auto requested_mode = EmulatorSettings.GetPresentMode();
    if (requested_mode == "Mailbox") {
        present_mode = vk::PresentModeKHR::eMailbox;
    } else if (requested_mode == "Fifo") {
        present_mode = vk::PresentModeKHR::eFifo;
    } else if (requested_mode == "Immediate") {
        present_mode = vk::PresentModeKHR::eImmediate;
    } else {
        LOG_ERROR(Render_Vulkan, "Unknown present mode {}, defaulting to Mailbox.",
                  EmulatorSettings.GetPresentMode());
        present_mode = vk::PresentModeKHR::eMailbox;
    }

    if (std::ranges::find(modes, present_mode) == modes.cend()) {
        // FIFO is guaranteed to be supported by the Vulkan spec.
        constexpr auto fallback = vk::PresentModeKHR::eFifo;
        LOG_WARNING(Render, "Requested present mode {} is not supported, falling back to {}.",
                    vk::to_string(present_mode), vk::to_string(fallback));
        present_mode = fallback;
    }
}

void Swapchain::SetSurfaceProperties() {
    const auto [capabilities_result, capabilities] =
        instance.GetPhysicalDevice().getSurfaceCapabilitiesKHR(surface);
    ASSERT_MSG(capabilities_result == vk::Result::eSuccess,
               "Failed to query surface capabilities: {}", vk::to_string(capabilities_result));

    extent = capabilities.currentExtent;
    if (capabilities.currentExtent.width == std::numeric_limits<u32>::max()) {
        extent.width = std::max(capabilities.minImageExtent.width,
                                std::min(capabilities.maxImageExtent.width, width));
        extent.height = std::max(capabilities.minImageExtent.height,
                                 std::min(capabilities.maxImageExtent.height, height));
    }

    // Select number of images in swap chain, we prefer one buffer in the background to work on
    image_count = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0) {
        image_count = std::min(image_count, capabilities.maxImageCount);
    }

    // Prefer identity transform if possible
    transform = vk::SurfaceTransformFlagBitsKHR::eIdentity;
    if (!(capabilities.supportedTransforms & transform)) {
        transform = capabilities.currentTransform;
    }

    // Opaque is not supported everywhere.
    composite_alpha = vk::CompositeAlphaFlagBitsKHR::eOpaque;
    if (!(capabilities.supportedCompositeAlpha & vk::CompositeAlphaFlagBitsKHR::eOpaque)) {
        composite_alpha = vk::CompositeAlphaFlagBitsKHR::eInherit;
    }
}

void Swapchain::Destroy() {
    if (!swapchain) {
        return;
    }
    const vk::Device device = instance.GetDevice();
    vk::Result wait_result;
    {
        const Common::Log::DeferScope log_defer;
        const LockTrace::Start lock_start;
        // vkDeviceWaitIdle requires exclusive host access to every queue on the device.
        std::scoped_lock locks{Scheduler::submit_mutex, instance.GetXrQueueMutex(),
                               instance.GetPresentQueueMutex()};
        LockTrace::Hold trace{"desktop swapchain", lock_start};
        LockTrace::Phase phase{"vkDeviceWaitIdle"};
        wait_result = device.waitIdle();
    }
    if (wait_result != vk::Result::eSuccess) {
        LOG_WARNING(Render_Vulkan, "Failed to wait for device to become idle: {}",
                    vk::to_string(wait_result));
    }

    for (auto& image_view : images_view) {
        device.destroyImageView(image_view);
    }
    images_view.clear();

    device.destroySwapchainKHR(swapchain);
    swapchain = nullptr;
    ahead_ready = false;

    device.destroySemaphore(image_acquired);
    image_acquired = nullptr;
    for (const auto& sem : present_ready) {
        device.destroySemaphore(sem);
    }

    present_ready.clear();
}

void Swapchain::RefreshSemaphores() {
    const vk::Device device = instance.GetDevice();
    present_ready.resize(image_count);

    image_acquired = Check<"create swapchain acquire semaphore">(device.createSemaphore({}));
    SetObjectName(device, image_acquired, "Desktop acquire spare");
    for (vk::Semaphore& semaphore : present_ready) {
        auto [semaphore_result, sem] = device.createSemaphore({});
        ASSERT_MSG(semaphore_result == vk::Result::eSuccess,
                   "Failed to create present ready semaphore: {}", vk::to_string(semaphore_result));
        semaphore = sem;
    }

    for (u32 i = 0; i < image_count; ++i) {
        SetObjectName(device, present_ready[i], "Swapchain Semaphore: present_ready {}", i);
    }
}

void Swapchain::SetupImages() {
    vk::Device device = instance.GetDevice();
    auto [images_result, imgs] = device.getSwapchainImagesKHR(swapchain);
    ASSERT_MSG(images_result == vk::Result::eSuccess, "Failed to create swapchain images: {}",
               vk::to_string(images_result));
    images = std::move(imgs);
    image_count = static_cast<u32>(images.size());
    images_view.resize(image_count);
    for (u32 i = 0; i < image_count; ++i) {
        if (images_view[i]) {
            device.destroyImageView(images_view[i]);
        }
        auto [im_view_result, im_view] = device.createImageView(vk::ImageViewCreateInfo{
            .image = images[i],
            .viewType = vk::ImageViewType::e2D,
            .format = needs_hdr ? SURFACE_FORMAT_HDR.format : surface_format.format,
            .subresourceRange =
                {
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .levelCount = 1,
                    .layerCount = 1,
                },
        });
        ASSERT_MSG(im_view_result == vk::Result::eSuccess, "Failed to create image view: {}",
                   vk::to_string(im_view_result));
        images_view[i] = im_view;
    }

    for (u32 i = 0; i < image_count; ++i) {
        SetObjectName(device, images[i], "Swapchain Image {}", i);
        SetObjectName(device, images_view[i], "Swapchain ImageView {}", i);
    }
}

} // namespace Vulkan
