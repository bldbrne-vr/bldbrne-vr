// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <thread>
#include <utility>
#include <vector>
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vr_mirror_handoff.h"

namespace Frontend {
class WindowSDL;
}

namespace Vulkan {

class Instance;
class Scheduler;

class Swapchain {
public:
    explicit Swapchain(const Instance& instance, const Frontend::WindowSDL& window);
    ~Swapchain();

    // Only started for an active headset with a dedicated desktop queue.
    void StartMirrorWorker();
    // The window's screen is on another GPU: its images can come back late. The worker then
    // fetches the next one right after each present, a whole mirror interval before it is
    // drawn: the flip thread never waits in the acquire, and the graphics queue's wait for
    // the image is normally over by then. The picture is still drawn on that queue: the
    // desktop queue's own work, and an acquire's fence, wait for seconds under a full GPU.
    bool FetchesAhead() const {
        return fetch_ahead;
    }
    void StopMirrorWorker();
    bool MirrorBusy() const {
        return mirror_handoff.Busy();
    }
    [[nodiscard]] bool MirrorReady(SharedPresentBackoff::Clock::time_point now) const {
        return shared_backoff.Ready(now);
    }

    // Poll only for optional desktop mirrors. A busy window keeps its last image.
    enum class AcquireMode { Wait, Poll };
    [[nodiscard]] bool AcquireNextImage(AcquireMode mode);

    /// Submit the acquired image after its ready semaphore has been queued.
    void Present(AcquireMode mode);

    vk::SurfaceKHR GetSurface() const {
        return surface;
    }

    vk::Image Image() const {
        return images[image_index];
    }

    vk::ImageView ImageView() const {
        return images_view[image_index];
    }

    vk::SurfaceFormatKHR GetSurfaceFormat() const {
        return surface_format;
    }

    vk::SwapchainKHR GetHandle() const {
        return swapchain;
    }

    u32 GetWidth() const {
        return width;
    }

    u32 GetHeight() const {
        return height;
    }

    u32 GetImageCount() const {
        return image_count;
    }

    vk::Extent2D GetExtent() const {
        return extent;
    }

    // Once per successful acquisition, before handing presentation to the worker.
    // Present returning does not retire the graphics submission's binary wait.
    [[nodiscard]] vk::Semaphore TakeImageAcquiredSemaphore(vk::Semaphore& retired) {
        std::swap(image_acquired, retired);
        return retired;
    }

    [[nodiscard]] vk::Semaphore GetPresentReadySemaphore() const {
        return present_ready[image_index];
    }

    bool HasHDR() const {
        return supports_hdr;
    }

    void SetHDR(bool hdr);

    bool GetHDR() const {
        return needs_hdr;
    }

private:
    void FetchAhead();
    bool WindowMinimized() const;
    void QueuePresent();
    void PresentOnOwnQueue();
    void Recreate();

    /// Selects the best available swapchain image format
    void FindPresentFormat();

    /// Selects the best available present mode
    void FindPresentMode();

    /// Sets the surface properties according to device capabilities
    void SetSurfaceProperties();

    /// Destroys current swapchain resources
    void Destroy();

    /// Performs creation of image views and framebuffers from the swapchain images
    void SetupImages();

    /// Creates the image acquired and present ready semaphores
    void RefreshSemaphores();

private:
    const Instance& instance;
    const Frontend::WindowSDL& window;
    vk::SwapchainKHR swapchain{};
    vk::SurfaceKHR surface{};
    vk::SurfaceFormatKHR surface_format;
    vk::Format view_format;
    vk::PresentModeKHR present_mode;
    vk::Extent2D extent;
    vk::SurfaceTransformFlagBitsKHR transform;
    vk::CompositeAlphaFlagBitsKHR composite_alpha;
    std::vector<vk::Image> images;
    std::vector<vk::ImageView> images_view;
    // A single spare for both direct acquisition and prefetch. In-flight acquire
    // semaphores belong to output frames, independent of swapchain image count.
    vk::Semaphore image_acquired{};
    std::vector<vk::Semaphore> present_ready;
    u32 width = 0;
    u32 height = 0;
    u32 image_count = 0;
    u32 image_index = 0;
    bool needs_recreation = true;
    bool needs_hdr = false;    // The game requested HDR swapchain
    bool supports_hdr = false; // SC supports HDR output

    bool fetch_ahead{};
    // Written by the worker while it is busy, else by the flip thread (MirrorHandoff's order).
    bool ahead_ready{};    // image_index holds an image fetched ahead, not used yet
    bool present_wanted{}; // the worker's request: present first, then fetch the next
    SharedPresentBackoff shared_backoff;
    MirrorHandoff mirror_handoff;
    std::thread mirror_thread;
};

} // namespace Vulkan
