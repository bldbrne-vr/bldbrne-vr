// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the GNU Affero General Public License v3.0 or later (LICENSES/AGPL-3.0-or-later.txt).
// You may copy, modify and redistribute this file, in source or compiled form, ONLY under that licence:
// keep every copyright notice, credit Bldbrne-VR, and publish your complete source under the same
// licence. Any other use is copyright infringement and terminates your rights under it (AGPL-3.0 s. 8).
// B4: A-owned constant allocations, B-published GPU retirement.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include "common/alignment.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include <vk_mem_alloc.h>
namespace Vulkan {
class ConstantRing : public VideoCore::Buffer {
public:
    static constexpr u64 PageBytes = 4 * 1024 * 1024;
    static constexpr u32 Pages = 8;
    static constexpr u32 NoPage = ~u32{0};
    /// In video memory where that fits (WantsVideoMemory), else in system memory.
    static std::unique_ptr<ConstantRing> Create(const Instance& instance, Scheduler& scheduler) {
        if (WantsVideoMemory(instance)) {
            std::unique_ptr<ConstantRing> ring{new ConstantRing(instance, scheduler, true)};
            if (ring->InVideoMemory()) {
                return ring;
            }
        }
        return std::unique_ptr<ConstantRing>{new ConstantRing(instance, scheduler, false)};
    }
    /// The GPU reads the ring from its own memory (2026-12-23, found by bbhost): every draw reads
    /// its constants from here, and from system memory each of those reads crosses the bus. The CPU
    /// writes and reads a cached copy (`mapped_data`); SendToGpu copies what a submit needs.
    [[nodiscard]] bool InVideoMemory() const {
        return !video.empty();
    }
    /// Stage B, before it records a packet whose bytes end at `end` in `page`. A wrote them, and
    /// everything before them in the page, before it published the packet; it writes only behind
    /// `end` meanwhile.
    void Consume(u32 consumed, u64 end) {
        if (consumed != send_page) {
            SendToGpu();
            send_page = consumed;
            sent = ready = u64(consumed) * PageBytes;
        }
        ready = std::max(ready, end);
    }
    /// Stage B, before every submit.
    void SendToGpu() {
        if (ready <= sent) {
            return;
        }
        std::memcpy(video.data() + sent, mapped_data.data() + sent, ready - sent);
        if (!is_coherent) {
            vmaFlushAllocation(buffer.allocator, buffer.allocation, sent, ready - sent);
        }
        sent = ready;
    }
    // Reserve one page for a complete packet. A never wraps storage belonging to
    // an unpublished packet. A's ticket is published after queue insertion; B's
    // tick is published after recording all uses (including mid-draw submissions).
    template <class Pending, class Drain>
    bool BeginPacket(u64 maximum, Pending pending, Drain drain) {
        if (maximum > PageBytes)
            return false;
        if (offset + maximum > (page + 1) * PageBytes) {
            page = (page + 1) % Pages;
            if (pending(tickets[page]))
                drain();
            const auto tick = ticks[page].load(std::memory_order_acquire);
            if (tick && !scheduler->IsFree(tick)) {
                drain(); // Scheduler producer ownership belongs to A only after this.
                scheduler->Wait(tick);
            }
            offset = page * PageBytes;
            ++generation;
        }
        limit = offset + maximum;
        return true;
    }
    std::pair<u8*, u64> Map(u64 bytes, u64 alignment = 0) {
        const auto atom = is_coherent ? 1 : instance->NonCoherentAtomSize();
        alignment = std::max<u64>(alignment, atom);
        const auto start = Common::AlignUp(offset, alignment);
        ASSERT(start + bytes <= limit);
        offset = start + Common::AlignUp(bytes, atom);
        commit_begin = start;
        return {mapped_data.data() + start, start};
    }
    void Commit() {
        if (!is_coherent && video.empty())
            vmaFlushAllocation(buffer.allocator, buffer.allocation, commit_begin,
                               offset - commit_begin);
    }
    u64 Copy(const void* source, size_t bytes, size_t alignment = 0) {
        const auto [target, at] = Map(bytes, alignment);
        std::memcpy(target, source, bytes);
        Commit();
        return at;
    }
    u64 AllocationGeneration() const {
        return generation;
    }
    u32 Page() const {
        return page;
    }
    void Published(u64 ticket) {
        tickets[page] = ticket;
    }
    void Used(u32 used_page, u64 tick) {
        if (used_page != NoPage)
            ticks[used_page].store(tick, std::memory_order_release);
    }

private:
    ConstantRing(const Instance& instance, Scheduler& scheduler, bool video_memory)
        : Buffer(instance, scheduler,
                 video_memory ? VideoCore::MemoryUsage::Stream : VideoCore::MemoryUsage::Upload, 0,
                 vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eUniformBuffer,
                 Pages * PageBytes, !video_memory) {
        ASSERT(mapped_data.size() == Pages * PageBytes);
        VkMemoryPropertyFlags flags{};
        vmaGetAllocationMemoryProperties(buffer.allocator, buffer.allocation, &flags);
        // The allocator may still have had to take system memory.
        if (video_memory && (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            video = mapped_data;
            cached = std::make_unique_for_overwrite<u8[]>(video.size());
            mapped_data = {cached.get(), video.size()};
        }
        LOG_INFO(Render_Vulkan, "FAST constants: ring in {} memory (flags {:#x})",
                 video.empty() ? "system" : "video", flags);
    }
    // Only in a headset session (as the stream buffer, VR_STREAM_MEM), and only with room to spare
    // in the video memory the CPU can reach: all of it with Resizable BAR, else a window of 256 MiB
    // that every program shares. FAST_CONSTANT_VRAM (tests): 0 never, 1 whatever the room.
    static bool WantsVideoMemory(const Instance& instance) {
        const char* const value = std::getenv("FAST_CONSTANT_VRAM");
        if (value && value[0] == '0') {
            return false;
        }
        if (VideoCore::GetStreamMemoryMode() != VideoCore::StreamMemoryMode::Shadow) {
            return false;
        }
        constexpr auto needed = vk::MemoryPropertyFlagBits::eDeviceLocal |
                                vk::MemoryPropertyFlagBits::eHostVisible |
                                vk::MemoryPropertyFlagBits::eHostCoherent;
        const bool budgets = instance.CanReportMemoryUsage();
        vk::PhysicalDeviceMemoryBudgetPropertiesEXT now{};
        vk::PhysicalDeviceMemoryProperties2 properties{.pNext = budgets ? &now : nullptr};
        instance.GetPhysicalDevice().getMemoryProperties2(&properties);
        const auto& memory = properties.memoryProperties;
        u64 room = 0;
        for (u32 i = 0; i < memory.memoryTypeCount; ++i) {
            const auto& type = memory.memoryTypes[i];
            if ((type.propertyFlags & needed) != needed) {
                continue;
            }
            const u32 heap = type.heapIndex;
            const u64 size = memory.memoryHeaps[heap].size;
            u64 left = size >= 1ull << 30 ? size : 0; // no budgets: the small window's is unknown
            if (budgets) {
                const u64 budget = now.heapBudget[heap], usage = now.heapUsage[heap];
                // A shrinking process budget can fall below current usage. Physical heap
                // space past that budget is not headroom for an optional allocation.
                left = budget > usage ? budget - usage : 0;
            }
            room = std::max(room, left);
        }
        constexpr u64 Spare = 64ull << 20;
        LOG_INFO(Render_Vulkan, "FAST constants: {} MiB of video memory in the CPU's reach left",
                 room >> 20);
        return value ? value[0] == '1' : room >= Pages * PageBytes + Spare;
    }

    // Cache lines by writer (bbport vk_constant_ring.h:113-114): B stores a tick for every packet
    // (Used); A writes the tickets and the cursor for every packet and reads the Buffer fields
    // above (mapped_data, perf_serial).
    alignas(64) std::array<std::atomic<u64>, Pages> ticks{};
    alignas(64) std::array<u64, Pages> tickets{};
    u64 offset{}, limit{}, commit_begin{}, generation{1};
    u32 page{};
    // InVideoMemory: the mapped buffer itself and the CPU's cached copy (set once); then stage B's
    // place in it: [sent, ready) of `send_page` goes with the next submit.
    std::span<u8> video;
    std::unique_ptr<u8[]> cached;
    alignas(64) u64 sent{};
    u64 ready{};
    u32 send_page{NoPage};
};
} // namespace Vulkan
