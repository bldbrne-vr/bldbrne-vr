// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <limits>
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_master_semaphore.h"
#include "video_core/renderer_vulkan/vk_gpu_crash.h"

#include "common/assert.h"
#include "common/crash_record.h"
#include "video_core/renderer_vulkan/vk_timeline_wait.h"
#include <cstdio>

namespace Vulkan {

constexpr u64 WAIT_TIMEOUT = std::numeric_limits<u64>::max();

MasterSemaphore::MasterSemaphore(const Instance& instance_) : instance{instance_} {
    const vk::StructureChain semaphore_chain = {
        vk::SemaphoreCreateInfo{},
        vk::SemaphoreTypeCreateInfo{
            .semaphoreType = vk::SemaphoreType::eTimeline,
            .initialValue = 0,
        },
    };
    auto [semaphore_result, sem] =
        instance.GetDevice().createSemaphoreUnique(semaphore_chain.get());
    ASSERT_MSG(semaphore_result == vk::Result::eSuccess, "Failed to create master semaphore: {}",
               vk::to_string(semaphore_result));
    semaphore = std::move(sem);
}

MasterSemaphore::~MasterSemaphore() = default;

void MasterSemaphore::Refresh() {
    const auto [result, counter] = instance.GetDevice().getSemaphoreCounterValue(*semaphore);
    if (result != vk::Result::eSuccess) {
        GpuCrash::Report(result, "the master semaphore's value read");
    }
    ASSERT_MSG(result == vk::Result::eSuccess,
               "Failed to get master semaphore value: {}", vk::to_string(result));

    // The timeline never goes backwards. A racing refresh can only raise
    // our lower bound. Retry publication, never the Vulkan query.
    u64 known = gpu_tick.load(std::memory_order_acquire);
    while (counter > known) {
        if (gpu_tick.compare_exchange_weak(known, counter, std::memory_order_acq_rel,
                                           std::memory_order_acquire))
            break;
    }
}

void MasterSemaphore::Wait(u64 tick) {
    // No need to wait if the GPU is ahead of the tick
    if (IsFree(tick)) {
        return;
    }
    // Update the GPU tick and try again
    Refresh();
    if (IsFree(tick)) {
        return;
    }

    // If none of the above is hit, fallback to a regular wait
    const vk::SemaphoreWaitInfo wait_info = {
        .semaphoreCount = 1,
        .pSemaphores = &semaphore.get(),
        .pValues = &tick,
    };

    const auto result = WaitForTimelineResult([&] {
        return static_cast<VkResult>(instance.GetDevice().waitSemaphores(&wait_info, WAIT_TIMEOUT));
    });
    if (result != VK_SUCCESS) {
        GpuCrash::Report(result, fmt::format("the game's timeline wait for tick {}", tick));
        // Preserve the reason in logs-off builds too. Never return as if the GPU
        // completed: callers may immediately recycle resources after this wait.
        char message[128];
        std::snprintf(message, sizeof(message), "GPU timeline wait failed: VkResult=%d, tick=%llu",
                      static_cast<int>(result), static_cast<unsigned long long>(tick));
        Common::CrashRecord::Note(message);
        UNREACHABLE_MSG("GPU timeline wait failed: {}", vk::to_string(vk::Result(result)));
    }
    Refresh();
}

} // namespace Vulkan
