// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include "video_core/native_stereo/push_state_memo.h"
#include <chrono>
#include <cstring>

#include "common/alignment.h"
#include "common/logging/log.h"
#include "video_core/host_shaders/vr_gore_frag.h"
#include "video_core/host_shaders/vr_gore_vert.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/renderer_vulkan/vr_gore_scene.h"

namespace Vulkan {

namespace {
struct Push {
    u32 index;
    u32 eye;
    u32 bend;
};
constexpr vk::ShaderStageFlags Stages =
    vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment;
constexpr u32 VertexBytes = 32; // VR::Assets::ModelVertex
constexpr u32 SkinBytes = 8;    // VR::Assets::Model::skin
} // Anonymous namespace

VrGoreScene::VrGoreScene(const Instance& instance_, Scheduler& scheduler_)
    : instance{instance_}, scheduler{scheduler_}, device{instance_.GetDevice()} {
    // 0 the frame and its pieces, 1-4 a piece's maps, 5 the bones' turns.
    std::array<vk::DescriptorSetLayoutBinding, 6> bindings{};
    bindings[0] = {.binding = 0,
                   .descriptorType = vk::DescriptorType::eStorageBuffer,
                   .descriptorCount = 1,
                   .stageFlags = Stages};
    bindings[5] = {.binding = 5,
                   .descriptorType = vk::DescriptorType::eStorageBuffer,
                   .descriptorCount = 1,
                   .stageFlags = vk::ShaderStageFlagBits::eVertex};
    for (u32 i = 1; i < 5; ++i) {
        bindings[i] = {.binding = i,
                       .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                       .descriptorCount = 1,
                       .stageFlags = vk::ShaderStageFlagBits::eFragment};
    }
    auto layout = device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    });
    if (layout.result != vk::Result::eSuccess) {
        Fail("descriptor set layout");
        return;
    }
    set_layout = std::move(layout.value);
    const vk::PushConstantRange push{Stages, 0, sizeof(Push)};
    auto pl = device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &set_layout.get(),
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    });
    if (pl.result != vk::Result::eSuccess) {
        Fail("pipeline layout");
        return;
    }
    pipeline_layout = std::move(pl.value);

    const auto& limits = instance.GetPhysicalDevice().getProperties().limits;
    const u64 align = std::max<u64>(limits.minStorageBufferOffsetAlignment, 64);
    bends_at = static_cast<u32>(Common::AlignUp<u64>(PiecesBytes, align));
    stride = static_cast<u32>(Common::AlignUp<u64>(bends_at + BendsBytes, align));
    const VkBufferCreateInfo info = static_cast<VkBufferCreateInfo>(vk::BufferCreateInfo{
        .size = vk::DeviceSize{stride} * Slots,
        .usage = vk::BufferUsageFlagBits::eStorageBuffer,
        .sharingMode = vk::SharingMode::eExclusive,
    });
    const VmaAllocationCreateInfo alloc{
        .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                 VMA_ALLOCATION_CREATE_MAPPED_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO,
    };
    VkBuffer raw{};
    VmaAllocationInfo out{};
    if (vmaCreateBuffer(instance.GetAllocator(), &info, &alloc, &raw, &allocation, &out) !=
            VK_SUCCESS ||
        out.pMappedData == nullptr) {
        if (raw) {
            vmaDestroyBuffer(instance.GetAllocator(), raw, allocation);
        }
        Fail("buffer");
        return;
    }
    buffer = vk::Buffer{raw};
    mapped = static_cast<std::byte*>(out.pMappedData);
}

VrGoreScene::~VrGoreScene() {
    if (pending.valid()) {
        pending.wait();
    }
    if (buffer) {
        vmaDestroyBuffer(instance.GetAllocator(), static_cast<VkBuffer>(buffer), allocation);
    }
}

bool VrGoreScene::Fail(const char* what) {
    failed = true;
    LOG_WARNING(Render_Vulkan, "VR gore: {} failed: severed pieces keep the in-frame pass", what);
    return false;
}

bool VrGoreScene::Ready(const Target& target) {
    if (failed) {
        return false;
    }
    for (const Entry& e : pipelines) {
        if (e.target == target) {
            return e.built.Good();
        }
    }
    if (pending.valid()) {
        if (pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return false;
        }
        // (An empty one is kept too: a pass the driver refuses is not asked for every frame.)
        pipelines.push_back({pending_target, pending.get()});
        LOG_INFO(Render_Vulkan, "VR gore: scene pipeline {} ({} targets, views {:#x}{})",
                 pipelines.back().built.Good() ? "ready" : "refused", pending_target.count,
                 pending_target.view_mask, pending_target.layers ? ", layers" : "");
        return pending_target == target && pipelines.back().built.Good();
    }
    if (pipelines.size() >= 8) {
        return false; // a pass whose formats change every frame: not one of the game's
    }
    pending_target = target;
    try {
        pending = std::async(std::launch::async, [this, target] { return Create(target); });
    } catch (const std::exception&) { // no thread for it
        return Fail("worker");
    }
    return false;
}

VrGoreScene::Built VrGoreScene::Create(const Target& target) const {
    Built built;
    built.rigid = CreateOne(target, false);
    if (built.rigid) {
        built.skinned = CreateOne(target, true);
    }
    return built;
}

vk::UniquePipeline VrGoreScene::CreateOne(const Target& target, bool skinned) const {
    std::vector<std::string> defines;
    if (skinned) {
        defines.emplace_back("GORE_SKIN=1");
    }
    if (target.view_mask != 0) {
        defines.emplace_back("GORE_MULTIVIEW=1");
    } else if (target.layers) {
        defines.emplace_back("GORE_LAYER=1");
    }
    const vk::ShaderModule vert =
        TryCompile(HostShaders::VR_GORE_VERT, vk::ShaderStageFlagBits::eVertex, device, defines);
    const vk::ShaderModule frag =
        TryCompile(HostShaders::VR_GORE_FRAG, vk::ShaderStageFlagBits::eFragment, device);
    const auto drop = [&] {
        device.destroyShaderModule(vert);
        device.destroyShaderModule(frag);
    };
    if (!vert || !frag) {
        drop();
        return {};
    }
    const std::array<vk::PipelineShaderStageCreateInfo, 2> stages{{
        {.stage = vk::ShaderStageFlagBits::eVertex, .module = vert, .pName = "main"},
        {.stage = vk::ShaderStageFlagBits::eFragment, .module = frag, .pName = "main"},
    }};
    const std::array<vk::VertexInputBindingDescription, 2> bindings{{
        {.binding = 0, .stride = VertexBytes, .inputRate = vk::VertexInputRate::eVertex},
        {.binding = 1, .stride = SkinBytes, .inputRate = vk::VertexInputRate::eVertex},
    }};
    const std::array<vk::VertexInputAttributeDescription, 5> attributes{{
        {.location = 0, .binding = 0, .format = vk::Format::eR32G32B32Sfloat, .offset = 0},
        {.location = 1, .binding = 0, .format = vk::Format::eR32G32B32Sfloat, .offset = 12},
        {.location = 2, .binding = 0, .format = vk::Format::eR32G32Sfloat, .offset = 24},
        {.location = 3, .binding = 1, .format = vk::Format::eR8G8B8A8Uint, .offset = 0},
        {.location = 4, .binding = 1, .format = vk::Format::eR8G8B8A8Unorm, .offset = 4},
    }};
    const vk::PipelineVertexInputStateCreateInfo vertex_input{
        .vertexBindingDescriptionCount = skinned ? 2u : 1u,
        .pVertexBindingDescriptions = bindings.data(),
        .vertexAttributeDescriptionCount = skinned ? 5u : 3u,
        .pVertexAttributeDescriptions = attributes.data(),
    };
    const vk::PipelineInputAssemblyStateCreateInfo assembly{
        .topology = vk::PrimitiveTopology::eTriangleList};
    const vk::PipelineViewportStateCreateInfo viewport{};
    const vk::PipelineRasterizationStateCreateInfo raster{
        .polygonMode = vk::PolygonMode::eFill,
        .cullMode = vk::CullModeFlagBits::eNone, // (cloth and hair are single sheets)
        .frontFace = vk::FrontFace::eCounterClockwise,
        .lineWidth = 1.0f,
    };
    const vk::PipelineMultisampleStateCreateInfo multisample{
        .rasterizationSamples = vk::SampleCountFlagBits::e1};
    const vk::PipelineDepthStencilStateCreateInfo depth{};
    std::array<vk::PipelineColorBlendAttachmentState, MaxTargets> attachments{};
    for (u32 i = 0; i < 6 && i < target.count; ++i) {
        attachments[i].colorWriteMask =
            vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
            vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
    }
    // (The upscalers' motion target, when the pass has it, keeps what is there: where its depth
    // does not match the scene's they take the camera's motion, a lying piece's own.)
    const vk::PipelineColorBlendStateCreateInfo blend{
        .attachmentCount = target.count, .pAttachments = attachments.data()};
    // The character's draw before set these; the rest is static.
    const std::array dynamic_states{
        vk::DynamicState::eViewportWithCount,  vk::DynamicState::eScissorWithCount,
        vk::DynamicState::eDepthTestEnable,    vk::DynamicState::eDepthWriteEnable,
        vk::DynamicState::eDepthCompareOp,     vk::DynamicState::eStencilTestEnable,
        vk::DynamicState::eStencilReference,   vk::DynamicState::eStencilCompareMask,
        vk::DynamicState::eStencilWriteMask,   vk::DynamicState::eStencilOp,
    };
    const vk::PipelineDynamicStateCreateInfo dynamic{
        .dynamicStateCount = static_cast<u32>(dynamic_states.size()),
        .pDynamicStates = dynamic_states.data(),
    };
    const vk::PipelineRenderingCreateInfo rendering{
        .viewMask = target.view_mask,
        .colorAttachmentCount = target.count,
        .pColorAttachmentFormats = target.color.data(),
        .depthAttachmentFormat = target.depth,
        .stencilAttachmentFormat = target.stencil,
    };
    // The headset's foveation, as the game's own pipelines take it.
    const bool foveated = instance.IsFoveationEnabled();
    const vk::PipelineFragmentShadingRateStateCreateInfoKHR rate{
        .pNext = &rendering,
        .fragmentSize = vk::Extent2D{1, 1},
        .combinerOps = std::array{vk::FragmentShadingRateCombinerOpKHR::eKeep,
                                  vk::FragmentShadingRateCombinerOpKHR::eReplace},
    };
    const vk::GraphicsPipelineCreateInfo ci{
        .pNext = foveated ? static_cast<const void*>(&rate) : static_cast<const void*>(&rendering),
        .flags = foveated ? vk::PipelineCreateFlagBits::eRenderingFragmentShadingRateAttachmentKHR
                          : vk::PipelineCreateFlags{},
        .stageCount = static_cast<u32>(stages.size()),
        .pStages = stages.data(),
        .pVertexInputState = &vertex_input,
        .pInputAssemblyState = &assembly,
        .pViewportState = &viewport,
        .pRasterizationState = &raster,
        .pMultisampleState = &multisample,
        .pDepthStencilState = &depth,
        .pColorBlendState = &blend,
        .pDynamicState = &dynamic,
        .layout = *pipeline_layout,
    };
    auto result = device.createGraphicsPipelineUnique({}, ci);
    drop();
    return result.result == vk::Result::eSuccess ? std::move(result.value) : vk::UniquePipeline{};
}

bool VrGoreScene::Record(const RecorderProxy& cmdbuf, const Target& target, const View& view,
                         std::span<const Draw> draws, std::span<const Bend> bends) {
    const Built* built = nullptr;
    for (const Entry& e : pipelines) {
        if (e.target == target && e.built.Good()) {
            built = &e.built;
        }
    }
    if (failed || built == nullptr || draws.empty() || draws.size() > MaxDraws ||
        bends.size() > MaxBends) {
        return false;
    }
    Slot& slot = slots[next_slot];
    if (slot.used && !scheduler.IsFree(slot.tick)) {
        return false; // the GPU is eight frames behind
    }
    const vk::DeviceSize at = vk::DeviceSize{stride} * next_slot;
    slot = {scheduler.CurrentTick(), true};
    next_slot = (next_slot + 1) % Slots;
    std::memcpy(mapped + at, &view, sizeof(view));
    for (std::size_t i = 0; i < draws.size(); ++i) {
        std::memcpy(mapped + at + sizeof(View) + i * sizeof(Piece), &draws[i].piece, sizeof(Piece));
    }
    if (!bends.empty()) {
        std::memcpy(mapped + at + bends_at, bends.data(), bends.size_bytes());
    }
    vmaFlushAllocation(instance.GetAllocator(), allocation, at, stride);

    const vk::DescriptorBufferInfo pieces{buffer, at, PiecesBytes};
    const vk::DescriptorBufferInfo turns{buffer, at + bends_at, BendsBytes};
    vk::Pipeline bound{};
    const vk::DeviceSize zero = 0;
    for (u32 i = 0; i < draws.size(); ++i) {
        const Draw& d = draws[i];
        const bool skinned = d.skin && !bends.empty();
        if (const vk::Pipeline wanted = skinned ? *built->skinned : *built->rigid;
            wanted != bound) {
            cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, wanted);
            bound = wanted;
        }
        std::array<vk::DescriptorImageInfo, 4> images{};
        std::array<vk::WriteDescriptorSet, 6> writes{};
        writes[5] = {.dstBinding = 5,
                     .descriptorCount = 1,
                     .descriptorType = vk::DescriptorType::eStorageBuffer,
                     .pBufferInfo = &turns};
        writes[0] = {.dstBinding = 0,
                     .descriptorCount = 1,
                     .descriptorType = vk::DescriptorType::eStorageBuffer,
                     .pBufferInfo = &pieces};
        for (u32 m = 0; m < images.size(); ++m) {
            images[m] = {d.sampler, d.maps[m], vk::ImageLayout::eShaderReadOnlyOptimal};
            writes[m + 1] = {.dstBinding = m + 1,
                             .descriptorCount = 1,
                             .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                             .pImageInfo = &images[m]};
        }
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, *pipeline_layout, 0, writes);
        cmdbuf.bindVertexBuffers(0, d.vertices, zero);
        if (skinned) {
            cmdbuf.bindVertexBuffers(1, d.skin, zero);
        }
        cmdbuf.bindIndexBuffer(d.indices, 0, d.index_type);
        for (u32 eye = 0; eye < (target.layers ? 2u : 1u); ++eye) {
            const Push push{i, eye, d.bend};
            ScratchPush::Invalidate();
            cmdbuf.pushConstants(*pipeline_layout, Stages, 0, sizeof(push), &push);
            cmdbuf.drawIndexed(d.index_count, 1, 0, 0, 0);
        }
    }
    return true;
}

} // namespace Vulkan
