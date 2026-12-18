// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR
// (https://github.com/bldbrne-vr/bldbrne-vr). Licensed, at your option, under the GNU Affero
// General Public License v3.0 or later (LICENSES/AGPL-3.0-or-later.txt) or under the General
// Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep
// every copyright notice, credit Bldbrne-VR, and meet the conditions of the licence you choose.

#include "video_core/renderer_vulkan/vr_native_turn.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <new>
#include <vk_mem_alloc.h>
#include "common/logging/log.h"
#include "common/scope_exit.h"
#include "core/vr/native_turn.h"
#include "video_core/host_shaders/vr_native_depth_comp.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

namespace Vulkan::VrNativeTurn {
namespace {

struct Image {
    vk::Image image{};
    VmaAllocation allocation{};
    vk::ImageView view{};
    vk::Extent2D extent{};
    u64 bytes{};
};

struct Slot {
    Image inv_z{};                 // R32F 2D array, 2 layers, eGeneral once written
    std::array<Image, 2> colour{}; // R8G8B8A8 UNORM, eShaderReadOnlyOptimal once written
    bool inv_z_general{false};
    std::array<vk::Rect2D, 2> crops{};
    u32 drop{}; // latched with depth, never taken from a later flip
    std::array<vk::Extent2D, 2> eye_size{};
    u64 record{0};
    std::array<HeldBox, MaxHeld> held{};
    u32 held_count{0};
    bool depth{false}; // 1/z written for `record` (waiting for its colour)
    std::weak_ptr<const SlotView> lease;
    u64 generation{};
};

struct PushDepth {
    float k[4];
    s32 dims[4];
};

struct State {
    vk::Device device{};
    VmaAllocator allocator{};
    DepthPipeline depth;
    std::array<Slot, Slots> slots{};
    u64 sequence{};
    u64 captures{0}, borrowed{0};
    u64 mismatched{0};
    u64 no_slot{0};
    u64 depth_calls{0}, depth_ok{0}, colour_calls{0}, colour_no_depth{0}, colour_no_image{0},
        depth_unclaimed{0};
};

// The recording owner runs capture and retirement in order, including on B.
// The independent mesh producer never accesses State. Reopening waits for the GPU callback.
enum class Phase { Idle, Active, Stopping, Retire, Draining };
std::atomic<Phase> phase{Phase::Idle};
std::unique_ptr<State> state;
u64 epoch{}; // written before publishing Active, stable until the draw owner retires
HeldModels models;
std::atomic<u64> bytes{}, spare_bytes{};
std::atomic<u32> retiring{};

void Destroy(State& s, Image& image) {
    if (image.view) {
        s.device.destroyImageView(image.view);
    }
    if (image.image) {
        vmaDestroyImage(s.allocator, static_cast<VkImage>(image.image), image.allocation);
    }
    image = {};
}

// The slot has no CPU readers left. Its last warp was submitted before the
// current draw tick. Keep old allocations alive until that tick completes.
void Retire(State& s, Scheduler& scheduler, Image& image) {
    if (!image.image)
        return;
    ++retiring;
    scheduler.DeferOperation([device = s.device, allocator = s.allocator, old = image] {
        device.destroyImageView(old.view);
        vmaDestroyImage(allocator, static_cast<VkImage>(old.image), old.allocation);
        bytes.fetch_sub(old.bytes);
        --retiring;
    });
    image = {};
}

bool Create(State& s, Scheduler& scheduler, Image& image, vk::Extent2D extent, vk::Format format,
            u32 layers, vk::ImageUsageFlags usage, const char* name) {
    if (image.image && image.extent == extent) {
        return true;
    }
    Retire(s, scheduler, image);
    const VkImageCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = static_cast<VkFormat>(format),
        .extent = {extent.width, extent.height, 1},
        .mipLevels = 1,
        .arrayLayers = layers,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = static_cast<VkImageUsageFlags>(usage),
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    const VmaAllocationCreateInfo alloc{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VkImage handle{};
    if (vmaCreateImage(s.allocator, &info, &alloc, &handle, &image.allocation, nullptr) !=
        VK_SUCCESS) {
        LOG_ERROR(Render_Vulkan, "VR native turn: {} {}x{}: allocation failed", name, extent.width,
                  extent.height);
        image = {};
        return false;
    }
    image.image = vk::Image{handle};
    auto [result, view] = s.device.createImageView({
        .image = image.image,
        .viewType = layers > 1 ? vk::ImageViewType::e2DArray : vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, layers},
    });
    if (result != vk::Result::eSuccess) {
        Destroy(s, image);
        return false;
    }
    VmaAllocationInfo allocation{};
    vmaGetAllocationInfo(s.allocator, image.allocation, &allocation);
    image.bytes = allocation.size;
    bytes.fetch_add(image.bytes);
    image.view = view;
    image.extent = extent;
    return true;
}

// Only the current flip can claim a depth capture and its next capture
// supersedes the previous generation. Recycle unclaimed depths immediately,
// even when there are unused slots. Published pairs always retain their lease.
Slot* FreeSlot(State& s, vk::Extent2D world) {
    Slot* available = nullptr;
    for (auto& slot : s.slots) {
        if (!slot.lease.expired())
            continue;
        // Prefer an exact fit when dynamic resolution changes. A slot
        // that already owns this size needs no deferred free or allocation.
        if (slot.inv_z.extent == world)
            return &slot;
        if (!available)
            available = &slot;
    }
    return available;
}

} // namespace

DepthPipeline PrepareDepth(vk::Device device, std::stop_token stop) {
    DepthPipeline depth;
    const std::array<vk::DescriptorSetLayoutBinding, 2> bindings{{
        {0, vk::DescriptorType::eSampledImage, 1, vk::ShaderStageFlagBits::eCompute},
        {1, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute},
    }};
    auto d = device.createDescriptorSetLayoutUnique(
        {.flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
         .bindingCount = static_cast<u32>(bindings.size()),
         .pBindings = bindings.data()});
    if (d.result != vk::Result::eSuccess) {
        return {};
    }
    depth.set_layout = std::move(d.value);
    const vk::PushConstantRange push{vk::ShaderStageFlagBits::eCompute, 0, sizeof(PushDepth)};
    auto l = device.createPipelineLayoutUnique({.setLayoutCount = 1,
                                                  .pSetLayouts = &*depth.set_layout,
                                                  .pushConstantRangeCount = 1,
                                                  .pPushConstantRanges = &push});
    if (l.result != vk::Result::eSuccess) {
        return {};
    }
    depth.layout = std::move(l.value);
    if (stop.stop_requested())
        return {};
    const auto module =
        TryCompile(HostShaders::VR_NATIVE_DEPTH_COMP, vk::ShaderStageFlagBits::eCompute, device);
    if (!module) {
        return {};
    }
    SCOPE_EXIT { device.destroyShaderModule(module); };
    if (stop.stop_requested())
        return {};
    auto p = device.createComputePipelineUnique(
        {},
        {.stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"},
         .layout = *depth.layout});
    if (p.result != vk::Result::eSuccess) {
        return {};
    }
    depth.pipeline = std::move(p.value);
    return depth;
}

bool CanStart() {
    return phase.load(std::memory_order_acquire) == Phase::Idle;
}

bool Start(const Instance& instance, DepthPipeline depth) {
    if (!CanStart() || !depth.pipeline)
        return false;
    std::unique_ptr<State> next{new (std::nothrow) State{}};
    if (!next)
        return false;
    next->device = instance.GetDevice();
    next->allocator = instance.GetAllocator();
    next->depth = std::move(depth);
    ++epoch;
    state = std::move(next);
    models.Open();
    phase.store(Phase::Active, std::memory_order_release);
    return true;
}

bool Ready() {
    return phase.load(std::memory_order_acquire) == Phase::Active &&
           VR::GetSettings().snap_turn_deg.Load() == 0.0f;
}

bool Enabled() {
    return phase.load(std::memory_order_acquire) == Phase::Active &&
           VR::NativeTurn::SessionOptions().Enabled(VR::GetSettings());
}

bool Current(const SlotView& slot) {
    return slot.epoch == epoch;
}

HeldModels& Models() {
    return models;
}

void Suspend() {
    phase.store(Phase::Stopping, std::memory_order_release);
}

void RequestRetirement() {
    phase.store(Phase::Retire, std::memory_order_release);
}

bool RetirementPending() {
    return phase.load(std::memory_order_acquire) == Phase::Retire;
}

static void DestroyCaptures(std::unique_ptr<State> old) {
    if (!old)
        return;
    for (auto& slot : old->slots) {
        Destroy(*old, slot.inv_z);
        for (auto& image : slot.colour)
            Destroy(*old, image);
    }
}

void RetireCaptures(Scheduler& scheduler) {
    phase.store(Phase::Draining, std::memory_order_release);
    models.Close();
    ++retiring;
    scheduler.DeferOperation([old = std::move(state)]() mutable {
        DestroyCaptures(std::move(old));
        bytes.store(0);
        spare_bytes.store(0);
        phase.store(Phase::Idle, std::memory_order_release);
        --retiring;
    });
}

void Stop() {
    // Final shutdown or a runtime failure must never reopen a draining producer.
    auto expected = Phase::Active;
    phase.compare_exchange_strong(expected, Phase::Stopping);
    VR::NativeTurn::live_available.store(false);
}

void Shutdown(Scheduler& scheduler) {
    Stop();
    models.Close();
    if (retiring.load() != 0)
        scheduler.DrainDeferredOperations();
    DestroyCaptures(std::move(state));
    phase.store(Phase::Idle);
    bytes.store(0);
    spare_bytes.store(0);
}

void SetSpareBytes(u64 size) {
    spare_bytes.store(size);
}

u64 CaptureBytes() {
    return bytes.load() + spare_bytes.load();
}

bool Turning(u64 record) {
    return record && Enabled() && VR::RecentNativeTurn(record);
}

u64 CaptureDepth(Scheduler& scheduler, const RecorderProxy& cmd, vk::ImageView depth,
                 vk::ImageLayout layout, vk::Extent2D world, float inv_near, float inv_range,
                 float depth_min, float inv_span, u64 record, u32 drop) {
    State& s = *state;
    if (s.depth_calls++ % 900 == 0) {
        LOG_INFO(Render_Vulkan,
                 "VR native turn: depth {} ({} kept), colour {} (published {}, borrowed {}, no "
                 "depth {}, no "
                 "image {}, records not matching {}), depth never claimed {}, no free slot {}",
                 s.depth_calls, s.depth_ok, s.colour_calls, s.captures, s.borrowed,
                 s.colour_no_depth, s.colour_no_image, s.mismatched, s.depth_unclaimed, s.no_slot);
    }
    if (!depth || !world.width || !world.height || !s.depth.pipeline)
        return 0;
    const auto x = VR::NativeTurn::DepthDispatch(world.width, drop);
    const auto y = VR::NativeTurn::DepthDispatch(world.height, drop);
    if (!x.size || !y.size)
        return 0;
    Slot* free = FreeSlot(s, world);
    if (!free) {
        ++s.no_slot;
        return 0;
    }
    Slot& slot = *free;
    if (slot.depth)
        ++s.depth_unclaimed;
    slot.depth = false;
    slot.generation = ++s.sequence;
    const bool fresh = !slot.inv_z.image || slot.inv_z.extent != world;
    if (!Create(s, scheduler, slot.inv_z, world, vk::Format::eR32Sfloat, 2,
                vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled, "1/z")) {
        return 0;
    }
    if (fresh) {
        slot.inv_z_general = false;
    }
    // The depth's writes before the read; the last warp's reads of this slot (earlier on the
    // queue: the slot was not busy) before the write.
    const vk::MemoryBarrier2 before{
        .srcStageMask = vk::PipelineStageFlagBits2::eLateFragmentTests |
                        vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                        vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask =
            vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eShaderWrite};
    const vk::ImageMemoryBarrier2 to_general{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eNone,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderWrite,
        .oldLayout = slot.inv_z_general ? vk::ImageLayout::eGeneral : vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eGeneral,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = slot.inv_z.image,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 2},
    };
    cmd.pipelineBarrier2(vk::DependencyInfo{.memoryBarrierCount = 1,
                                            .pMemoryBarriers = &before,
                                            .imageMemoryBarrierCount = 1,
                                            .pImageMemoryBarriers = &to_general});
    slot.inv_z_general = true;
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *s.depth.pipeline);
    const vk::DescriptorImageInfo in{vk::Sampler{}, depth, layout};
    const vk::DescriptorImageInfo out{vk::Sampler{}, slot.inv_z.view, vk::ImageLayout::eGeneral};
    const std::array<vk::WriteDescriptorSet, 2> writes{{
        {.dstBinding = 0,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &in},
        {.dstBinding = 1,
         .descriptorCount = 1,
         .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &out},
    }};
    cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *s.depth.layout, 0, writes);
    const PushDepth push{{inv_near, inv_range, depth_min, inv_span},
                         {s32(x.offset + x.size), s32(y.offset + y.size),
                          s32(x.offset), s32(y.offset)}};
    cmd.pushConstants(*s.depth.layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push), &push);
    cmd.dispatch((x.size + 7) / 8, (y.size + 7) / 8, 2);
    const vk::MemoryBarrier2 after{.srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
                                   .srcAccessMask = vk::AccessFlagBits2::eShaderWrite,
                                   .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader |
                                                   vk::PipelineStageFlagBits2::eFragmentShader,
                                   .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead};
    cmd.pipelineBarrier2(vk::DependencyInfo{.memoryBarrierCount = 1, .pMemoryBarriers = &after});
    slot.record = record;
    slot.drop = drop;
    slot.held_count = models.Take(record, slot.held);
    slot.depth = true;
    ++s.depth_ok;
    return slot.generation;
}

static bool CopyEyes(State& s, Scheduler& scheduler, vk::CommandBuffer cmd, Slot& slot,
                     const std::array<vk::Image, 2>& images,
                     const std::array<vk::Extent2D, 2>& sizes) {
    for (u32 e = 0; e < 2; ++e) {
        if (!Create(s, scheduler, slot.colour[e], sizes[e], vk::Format::eR8G8B8A8Unorm, 1,
                    vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled,
                    "eye")) {
            return false;
        }
    }
    std::array<vk::ImageMemoryBarrier2, 2> to_dst{};
    std::array<vk::ImageMemoryBarrier2, 2> to_read{};
    for (u32 e = 0; e < 2; ++e) {
        to_dst[e] = {
            .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
            .srcAccessMask = vk::AccessFlagBits2::eNone,
            .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .dstAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .oldLayout = vk::ImageLayout::eUndefined,
            .newLayout = vk::ImageLayout::eTransferDstOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = slot.colour[e].image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        to_read[e] = {
            .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
            .srcAccessMask = vk::AccessFlagBits2::eTransferWrite,
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader |
                            vk::PipelineStageFlagBits2::eFragmentShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = slot.colour[e].image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
    }
    cmd.pipelineBarrier2(
        vk::DependencyInfo{.imageMemoryBarrierCount = 2, .pImageMemoryBarriers = to_dst.data()});
    for (u32 e = 0; e < 2; ++e) {
        const vk::ImageCopy region{
            .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .extent = {sizes[e].width, sizes[e].height, 1},
        };
        cmd.copyImage(images[e], vk::ImageLayout::eTransferSrcOptimal, slot.colour[e].image,
                      vk::ImageLayout::eTransferDstOptimal, region);
    }
    cmd.pipelineBarrier2(
        vk::DependencyInfo{.imageMemoryBarrierCount = 2, .pImageMemoryBarriers = to_read.data()});
    return true;
}

std::shared_ptr<const SlotView> CaptureColour(Scheduler& scheduler, vk::CommandBuffer cmd,
                                              const std::array<vk::Image, 2>& images,
                                              const std::array<vk::ImageView, 2>& views,
                                              const std::array<vk::Extent2D, 2>& sizes,
                                              const std::array<vk::Rect2D, 2>& crops,
                                              vk::Extent2D render, u64 record, u64 generation) {
    State& s = *state;
    ++s.colour_calls;
    if (!cmd || !images[0] || !images[1]) {
        ++s.colour_no_image;
        return {};
    }
    const auto best = std::find_if(s.slots.begin(), s.slots.end(), [generation](const Slot& item) {
        return item.depth && item.generation == generation;
    });
    if (best == s.slots.end()) {
        ++s.colour_no_depth;
        return {};
    }
    if (best->record != record) {
        best->depth = false;
        ++s.mismatched;
        return {};
    }
    Slot& slot = *best;
    slot.depth = false;
    if (!sizes[0].width || !sizes[0].height || !sizes[1].width || !sizes[1].height)
        return {};
    for (u32 e = 0; e < 2; ++e) {
        const auto& c = crops[e];
        const auto x = VR::NativeTurn::DepthCrop(slot.inv_z.extent.width, render.width,
                                                 c.offset.x, c.extent.width, slot.drop);
        const auto y = VR::NativeTurn::DepthCrop(slot.inv_z.extent.height, render.height,
                                                 c.offset.y, c.extent.height, slot.drop);
        if (!x.size || !y.size)
            return {};
        slot.crops[e] = {{s32(x.offset), s32(y.offset)}, {x.size, y.size}};
    }
    const bool borrow = views[0] && views[1];
    if (borrow) {
        ++s.borrowed;
        for (auto& image : slot.colour)
            Retire(s, scheduler, image);
    } else if (!CopyEyes(s, scheduler, cmd, slot, images, sizes)) {
        return {};
    }
    slot.eye_size = sizes;
    if (s.captures++ == 0) {
        LOG_INFO(Render_Vulkan,
                 "VR native turn: first capture, eyes {}x{} / {}x{} of a {}x{} render ({})",
                 sizes[0].width, sizes[0].height, sizes[1].width, sizes[1].height,
                 slot.inv_z.extent.width, slot.inv_z.extent.height, borrow ? "borrowed" : "copied");
    }
    auto result = std::make_shared<SlotView>(
        SlotView{.epoch = epoch,
                 .generation = slot.generation,
                 .record = slot.record,
                 .inv_z = slot.inv_z.view,
                 .colour = borrow ? views : std::array{slot.colour[0].view, slot.colour[1].view},
                 .borrowed = borrow ? images : std::array<vk::Image, 2>{},
                 .eye_size = slot.eye_size,
                 .crops = slot.crops,
                 .held = slot.held,
                 .held_count = slot.held_count});
    slot.lease = result;
    return result;
}

} // namespace Vulkan::VrNativeTurn
