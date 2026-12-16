// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#include "video_core/renderer_vulkan/vr_native_turn.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>
#include <vector>
#include <vk_mem_alloc.h>
#include "common/logging/log.h"
#include "core/vr/vr_session.h"
#include "video_core/host_shaders/vr_native_depth_comp.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

namespace Vulkan::VrNativeTurn {
namespace {

struct Image {
    vk::Image image{};
    VmaAllocation allocation{};
    vk::ImageView view{};
    vk::Extent2D extent{};
};

struct Slot {
    Image inv_z{};                  // R32F 2D array, 2 layers, eGeneral once written
    std::array<Image, 2> colour{};  // R8G8B8A8 UNORM, eShaderReadOnlyOptimal once written
    bool inv_z_general{false};
    std::array<vk::Rect2D, 2> crops{};
    vk::Extent2D render{};
    std::array<vk::Extent2D, 2> eye_size{};
    u64 record{0};
    std::array<HeldBox, MaxHeld> held{};
    u32 held_count{0};
    bool depth{false};     // 1/z written for `record` (waiting for its colour)
    bool published{false}; // colour too: Get hands it out
};

struct PushDepth {
    float k[4];
    s32 dims[4];
};

struct State {
    std::mutex mutex;
    bool tried{false};
    bool ready{false};
    vk::Device device{};
    VmaAllocator allocator{};
    vk::UniqueDescriptorSetLayout set_layout;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline pipeline;
    std::array<Slot, Slots> slots{};
    s32 pending{-1};                 // CaptureDepth's slot, waiting for CaptureColour
    std::array<s32, 2> recent{-1, -1}; // the last two published slots (not yet busy, maybe)
    std::atomic<u32> busy{0};
    std::vector<HeldBox> held; // AddHeldBox's, by record (the last few frames)
    // Images replaced (a size change), destroyed once enough captures later that no warp reads
    // them (the frame thread shows a slot for a few XR frames at most).
    struct Old {
        Image image;
        u32 captures_left;
    };
    std::vector<Old> graveyard;
    u64 captures{0};
    u64 mismatched{0};
    u64 no_slot{0};
    u64 depth_calls{0}, depth_ok{0}, colour_calls{0}, colour_no_depth{0}, colour_no_image{0},
        depth_unclaimed{0};
};

State& S() {
    static State* state = new State{}; // never destroyed: its Vulkan objects outlive no device
    return *state;
}

void Destroy(State& s, Image& image) {
    if (image.view) {
        s.device.destroyImageView(image.view);
    }
    if (image.image) {
        vmaDestroyImage(s.allocator, static_cast<VkImage>(image.image), image.allocation);
    }
    image = {};
}

void Retire(State& s, Image& image) {
    if (image.image) {
        s.graveyard.push_back({image, 8});
    }
    image = {};
}

void AgeGraveyard(State& s) {
    for (auto it = s.graveyard.begin(); it != s.graveyard.end();) {
        if (--it->captures_left == 0) {
            Destroy(s, it->image);
            it = s.graveyard.erase(it);
        } else {
            ++it;
        }
    }
}

bool Create(State& s, Image& image, vk::Extent2D extent, vk::Format format, u32 layers,
            vk::ImageUsageFlags usage, const char* name) {
    if (image.image && image.extent == extent) {
        return true;
    }
    Retire(s, image);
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
    image.view = view;
    image.extent = extent;
    return true;
}

bool Init(State& s, const Instance& instance) {
    if (s.tried) {
        return s.ready;
    }
    s.tried = true;
    s.device = instance.GetDevice();
    s.allocator = instance.GetAllocator();
    const std::array<vk::DescriptorSetLayoutBinding, 2> bindings{{
        {0, vk::DescriptorType::eSampledImage, 1, vk::ShaderStageFlagBits::eCompute},
        {1, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute},
    }};
    auto d = s.device.createDescriptorSetLayoutUnique(
        {.flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
         .bindingCount = static_cast<u32>(bindings.size()),
         .pBindings = bindings.data()});
    if (d.result != vk::Result::eSuccess) {
        return false;
    }
    s.set_layout = std::move(d.value);
    const vk::PushConstantRange push{vk::ShaderStageFlagBits::eCompute, 0, sizeof(PushDepth)};
    auto l = s.device.createPipelineLayoutUnique({.setLayoutCount = 1,
                                                  .pSetLayouts = &*s.set_layout,
                                                  .pushConstantRangeCount = 1,
                                                  .pPushConstantRanges = &push});
    if (l.result != vk::Result::eSuccess) {
        return false;
    }
    s.layout = std::move(l.value);
    const auto module =
        Compile(HostShaders::VR_NATIVE_DEPTH_COMP, vk::ShaderStageFlagBits::eCompute, s.device);
    if (!module) {
        return false;
    }
    auto p = s.device.createComputePipelineUnique(
        {}, {.stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"},
             .layout = *s.layout});
    s.device.destroyShaderModule(module);
    if (p.result != vk::Result::eSuccess) {
        return false;
    }
    s.pipeline = std::move(p.value);
    s.ready = true;
    LOG_INFO(Render_Vulkan, "VR native turn: capture ready ({} slots)", Slots);
    return true;
}

// A slot neither shown nor queued (busy), nor among the last two published, nor pending.
s32 FreeSlot(State& s) {
    const u32 busy = s.busy.load(std::memory_order_acquire);
    for (u32 i = 0; i < Slots; ++i) {
        const s32 n = static_cast<s32>(i);
        if ((busy >> i) & 1u || n == s.recent[0] || n == s.recent[1]) {
            continue;
        }
        return n;
    }
    return -1;
}

} // namespace

bool Enabled() {
    static const int env = [] {
        const char* value = std::getenv("VR_NATIVE_WARP");
        return value ? (value[0] == '0' ? 0 : 1) : -1;
    }();
    return env >= 0 ? env > 0 : VR::GetSettings().native_turn_warp;
}

bool CaptureDepth(const Instance& instance, vk::CommandBuffer cmd, vk::ImageView depth,
                  vk::ImageLayout layout, vk::Extent2D world, float inv_near, float inv_range,
                  float depth_min, float inv_span, u64 record) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    if (s.depth_calls++ % 900 == 0) {
        LOG_INFO(Render_Vulkan,
                 "VR native turn: depth {} ({} kept), colour {} (published {}, no depth {}, no "
                 "image {}, records not matching {}), depth never claimed {}, no free slot {}",
                 s.depth_calls, s.depth_ok, s.colour_calls, s.captures, s.colour_no_depth,
                 s.colour_no_image, s.mismatched, s.depth_unclaimed, s.no_slot);
    }
    if (!cmd || !depth || world.width == 0 || world.height == 0 || !Init(s, instance)) {
        return false;
    }
    AgeGraveyard(s);
    if (s.pending >= 0) {
        ++s.depth_unclaimed;
        // The last frame's depth never got its colour (a mono frame, a refused pair): free again.
        s.slots[s.pending].depth = false;
        s.pending = -1;
    }
    const s32 index = FreeSlot(s);
    if (index < 0) {
        ++s.no_slot;
        return false;
    }
    Slot& slot = s.slots[index];
    const bool fresh = !slot.inv_z.image || slot.inv_z.extent != world;
    if (!Create(s, slot.inv_z, world, vk::Format::eR32Sfloat, 2,
                vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled, "1/z")) {
        return false;
    }
    if (fresh) {
        slot.inv_z_general = false;
    }
    slot.published = false;
    // The depth's writes before the read; the last warp's reads of this slot (earlier on the
    // queue: the slot was not busy) before the write.
    const vk::MemoryBarrier2 before{
        .srcStageMask = vk::PipelineStageFlagBits2::eLateFragmentTests |
                        vk::PipelineStageFlagBits2::eEarlyFragmentTests |
                        vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eDepthStencilAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead | vk::AccessFlagBits2::eShaderWrite};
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
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *s.pipeline);
    const vk::DescriptorImageInfo in{vk::Sampler{}, depth, layout};
    const vk::DescriptorImageInfo out{vk::Sampler{}, slot.inv_z.view, vk::ImageLayout::eGeneral};
    const std::array<vk::WriteDescriptorSet, 2> writes{{
        {.dstBinding = 0, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage, .pImageInfo = &in},
        {.dstBinding = 1, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage, .pImageInfo = &out},
    }};
    cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *s.layout, 0, writes);
    const PushDepth push{{inv_near, inv_range, depth_min, inv_span},
                         {static_cast<s32>(world.width), static_cast<s32>(world.height), 2, 0}};
    cmd.pushConstants(*s.layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push), &push);
    cmd.dispatch((world.width + 7) / 8, (world.height + 7) / 8, 2);
    const vk::MemoryBarrier2 after{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .srcAccessMask = vk::AccessFlagBits2::eShaderWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead};
    cmd.pipelineBarrier2(vk::DependencyInfo{.memoryBarrierCount = 1, .pMemoryBarriers = &after});
    slot.record = record;
    slot.held_count = 0;
    for (const HeldBox& box : s.held) {
        if (box.record == record && slot.held_count < MaxHeld) {
            slot.held[slot.held_count++] = box;
        }
    }
    std::erase_if(s.held, [record](const HeldBox& box) { return box.record <= record; });
    slot.depth = true;
    s.pending = index;
    ++s.depth_ok;
    return true;
}

s32 CaptureColour(const Instance& instance, vk::CommandBuffer cmd,
                  const std::array<vk::Image, 2>& images, const std::array<vk::Extent2D, 2>& sizes,
                  const std::array<vk::Rect2D, 2>& crops, vk::Extent2D render, u64 record) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    ++s.colour_calls;
    if (!s.ready || s.pending < 0) {
        ++s.colour_no_depth;
        return -1;
    }
    if (!cmd || !images[0] || !images[1]) {
        ++s.colour_no_image;
        return -1;
    }
    const s32 index = s.pending;
    Slot& slot = s.slots[index];
    s.pending = -1;
    if (slot.record != record) {
        slot.depth = false;
        if (s.mismatched++ % 600 == 0) {
            LOG_WARNING(Render_Vulkan,
                        "VR native turn: the pair's camera record {} is not its depth's {} ({} so "
                        "far): that frame turns as a whole",
                        record, slot.record, s.mismatched);
        }
        return -1;
    }
    for (u32 e = 0; e < 2; ++e) {
        if (sizes[e].width == 0 || sizes[e].height == 0 ||
            !Create(s, slot.colour[e], sizes[e], vk::Format::eR8G8B8A8Unorm, 1,
                    vk::ImageUsageFlagBits::eTransferDst | vk::ImageUsageFlagBits::eSampled,
                    "eye")) {
            slot.depth = false;
            return -1;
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
            .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
            .dstAccessMask = vk::AccessFlagBits2::eShaderSampledRead,
            .oldLayout = vk::ImageLayout::eTransferDstOptimal,
            .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = slot.colour[e].image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
    }
    cmd.pipelineBarrier2(vk::DependencyInfo{.imageMemoryBarrierCount = 2,
                                            .pImageMemoryBarriers = to_dst.data()});
    for (u32 e = 0; e < 2; ++e) {
        const vk::ImageCopy region{
            .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .extent = {sizes[e].width, sizes[e].height, 1},
        };
        cmd.copyImage(images[e], vk::ImageLayout::eTransferSrcOptimal, slot.colour[e].image,
                      vk::ImageLayout::eTransferDstOptimal, region);
    }
    cmd.pipelineBarrier2(vk::DependencyInfo{.imageMemoryBarrierCount = 2,
                                            .pImageMemoryBarriers = to_read.data()});
    slot.crops = crops;
    slot.render = render.width && render.height ? render : slot.inv_z.extent;
    slot.eye_size = sizes;
    slot.published = true;
    s.recent = {index, s.recent[0]};
    if (s.captures % 900 == 0) {
        LOG_INFO(Render_Vulkan,
                 "VR native turn: captures {}, no free slot {}, records not matching {}", s.captures,
                 s.no_slot, s.mismatched);
    }
    if (s.captures++ == 0) {
        LOG_INFO(Render_Vulkan,
                 "VR native turn: first capture, eyes {}x{} / {}x{} of a {}x{} render",
                 sizes[0].width, sizes[0].height, sizes[1].width, sizes[1].height,
                 slot.inv_z.extent.width, slot.inv_z.extent.height);
    }
    (void)instance;
    return index;
}

SlotView Get(s32 index) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    if (index < 0 || index >= static_cast<s32>(Slots)) {
        return {};
    }
    const Slot& slot = s.slots[index];
    if (!slot.published) {
        return {};
    }
    return {.valid = true,
            .record = slot.record,
            .world = slot.inv_z.extent,
            .inv_z = slot.inv_z.view,
            .colour = {slot.colour[0].view, slot.colour[1].view},
            .eye_size = slot.eye_size,
            .crops = slot.crops,
            .render = slot.render,
            .held = slot.held,
            .held_count = slot.held_count};
}

void AddHeldBox(const HeldBox& box) {
    State& s = S();
    std::scoped_lock lock{s.mutex};
    if (s.held.size() >= 32) {
        s.held.erase(s.held.begin(), s.held.begin() + 8); // the oldest frames' (none captured)
    }
    s.held.push_back(box);
}

void SetBusy(u32 mask) {
    S().busy.store(mask, std::memory_order_release);
}

} // namespace Vulkan::VrNativeTurn
