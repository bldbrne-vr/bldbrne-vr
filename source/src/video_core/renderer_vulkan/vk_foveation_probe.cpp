// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include "video_core/renderer_vulkan/vk_foveation_probe.h"

#include <cstring>
#include <vk_mem_alloc.h>
#include "common/scope_exit.h"
#include "video_core/host_shaders/vr_foveation_probe_frag.h"
#include "video_core/host_shaders/vr_foveation_probe_vert.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

namespace Vulkan::Foveation {
namespace {
constexpr vk::Format OutputFormat = vk::Format::eR32Uint;
constexpr vk::ImageSubresourceRange Both{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 2};
constexpr vk::ImageSubresourceLayers Layers{vk::ImageAspectFlagBits::eColor, 0, 0, 2};
constexpr vk::DeviceSize ReadOffset = ProbeRates.size();
using Stage = vk::PipelineStageFlagBits2;
using Access = vk::AccessFlagBits2;
using Layout = vk::ImageLayout;

struct Target {
    VkImage image{};
    VmaAllocation allocation{};
    vk::UniqueImageView view;
};

struct Probe final : LayerProbe {
    const vk::PhysicalDevice physical;
    const vk::Device device;
    const VmaAllocator allocator;
    const vk::Extent2D tile;
    const vk::Extent2D size;
    const u32 mask;
    Target rates, output;
    VkBuffer buffer{};
    VmaAllocation host{};
    std::byte* mapped{};
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline pipeline;

    Probe(const Instance& instance, bool layers)
        : physical(instance.GetPhysicalDevice()), device(instance.GetDevice()),
          allocator(instance.GetAllocator()), tile(instance.GetFoveationTexel()),
          size{4 * tile.width, tile.height}, mask(layers ? 0u : 3u) {}

    ~Probe() override {
        for (auto* target : {&output, &rates}) {
            target->view.reset();
            if (target->image)
                vmaDestroyImage(allocator, target->image, target->allocation);
        }
        if (buffer)
            vmaDestroyBuffer(allocator, buffer, host);
    }

    bool MakeTarget(Target& target, vk::Format format, vk::Extent2D extent,
                    vk::ImageUsageFlags usage) {
        const vk::ImageCreateInfo ci{.imageType = vk::ImageType::e2D,
                                     .format = format,
                                     .extent = {extent.width, extent.height, 1},
                                     .mipLevels = 1,
                                     .arrayLayers = 2,
                                     .samples = vk::SampleCountFlagBits::e1,
                                     .tiling = vk::ImageTiling::eOptimal,
                                     .usage = usage};
        const auto [result, props] =
            physical.getImageFormatProperties(format, ci.imageType, ci.tiling, usage, ci.flags);
        if (result != vk::Result::eSuccess || props.maxArrayLayers < 2 ||
            props.maxExtent.width < extent.width || props.maxExtent.height < extent.height ||
            !(props.sampleCounts & vk::SampleCountFlagBits::e1))
            return false;
        const VmaAllocationCreateInfo alloc{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateImage(allocator, reinterpret_cast<const VkImageCreateInfo*>(&ci), &alloc,
                           &target.image, &target.allocation, nullptr) != VK_SUCCESS)
            return false;
        auto view = device.createImageViewUnique({.image = target.image,
                                                  .viewType = vk::ImageViewType::e2DArray,
                                                  .format = format,
                                                  .subresourceRange = Both});
        if (view.result != vk::Result::eSuccess)
            return false;
        target.view = std::move(view.value);
        return true;
    }

    bool Prepare() {
        // Keep even unusual implementations bounded. Each tile must contain a 2x2 fragment.
        if (tile.width < 2 || tile.height < 2 || tile.width > 32 || tile.height > 32)
            return false;
        using Usage = vk::ImageUsageFlagBits;
        if (!MakeTarget(rates, vk::Format::eR8Uint, {4, 1},
                        Usage::eFragmentShadingRateAttachmentKHR | Usage::eTransferDst) ||
            !MakeTarget(output, OutputFormat, size, Usage::eColorAttachment | Usage::eTransferSrc))
            return false;

        // Upload and readback use disjoint ranges. Only the first eight bytes are host-written.
        const VkBufferCreateInfo ci{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                    .size = ReadOffset + 2 * size.width * size.height * sizeof(u32),
                                    .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                             VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        const VmaAllocationCreateInfo alloc{.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT |
                                                     VMA_ALLOCATION_CREATE_MAPPED_BIT,
                                            .usage = VMA_MEMORY_USAGE_AUTO};
        VmaAllocationInfo info{};
        if (vmaCreateBuffer(allocator, &ci, &alloc, &buffer, &host, &info) != VK_SUCCESS ||
            !info.pMappedData)
            return false;
        mapped = static_cast<std::byte*>(info.pMappedData);
        std::memcpy(mapped, ProbeRates.data(), ProbeRates.size());
        if (vmaFlushAllocation(allocator, host, 0, ReadOffset) != VK_SUCCESS)
            return false;

        auto pl = device.createPipelineLayoutUnique(vk::PipelineLayoutCreateInfo{});
        if (pl.result != vk::Result::eSuccess)
            return false;
        layout = std::move(pl.value);
        using Shader = vk::ShaderStageFlagBits;
        std::vector<std::string> defines;
        if (!mask)
            defines.emplace_back("LAYER_DRAWS");
        const auto vs = TryCompile(HostShaders::VR_FOVEATION_PROBE_VERT, Shader::eVertex, device,
                                   std::move(defines), mask ? HostSpirv::V1_3 : HostSpirv::V1_5);
        if (!vs)
            return false;
        const auto release_vs = SCOPE_GUARD {
            device.destroyShaderModule(vs);
        };
        const auto fs = TryCompile(HostShaders::VR_FOVEATION_PROBE_FRAG, Shader::eFragment, device);
        if (!fs)
            return false;
        const auto release_fs = SCOPE_GUARD {
            device.destroyShaderModule(fs);
        };

        const vk::PipelineShaderStageCreateInfo stages[]{
            {.stage = Shader::eVertex, .module = vs, .pName = "main"},
            {.stage = Shader::eFragment, .module = fs, .pName = "main"}};
        const vk::PipelineVertexInputStateCreateInfo input{};
        const vk::PipelineInputAssemblyStateCreateInfo assembly{
            .topology = vk::PrimitiveTopology::eTriangleList};
        const vk::Viewport viewport{0, 0, float(size.width), float(size.height), 0, 1};
        const vk::Rect2D rect{{0, 0}, size};
        const vk::PipelineViewportStateCreateInfo vp{
            .viewportCount = 1, .pViewports = &viewport, .scissorCount = 1, .pScissors = &rect};
        const vk::PipelineRasterizationStateCreateInfo raster{.lineWidth = 1.f};
        const vk::PipelineMultisampleStateCreateInfo ms{.rasterizationSamples =
                                                            vk::SampleCountFlagBits::e1};
        const vk::PipelineColorBlendAttachmentState color{.colorWriteMask =
                                                              vk::ColorComponentFlagBits::eR};
        const vk::PipelineColorBlendStateCreateInfo blend{.attachmentCount = 1,
                                                          .pAttachments = &color};
        using Op = vk::FragmentShadingRateCombinerOpKHR;
        const vk::PipelineFragmentShadingRateStateCreateInfoKHR rate{
            .fragmentSize = {1, 1}, .combinerOps = std::array{Op::eKeep, Op::eReplace}};
        const vk::PipelineRenderingCreateInfo rendering{.pNext = &rate,
                                                        .viewMask = mask,
                                                        .colorAttachmentCount = 1,
                                                        .pColorAttachmentFormats = &OutputFormat};
        const vk::GraphicsPipelineCreateInfo graphics{
            .pNext = &rendering,
            .flags = vk::PipelineCreateFlagBits::eRenderingFragmentShadingRateAttachmentKHR,
            .stageCount = 2,
            .pStages = stages,
            .pVertexInputState = &input,
            .pInputAssemblyState = &assembly,
            .pViewportState = &vp,
            .pRasterizationState = &raster,
            .pMultisampleState = &ms,
            .pColorBlendState = &blend,
            .layout = *layout};
        auto result = device.createGraphicsPipelineUnique({}, graphics);
        if (result.result != vk::Result::eSuccess)
            return false;
        pipeline = std::move(result.value);
        return true;
    }

    void Record(vk::CommandBuffer cmd) const override {
        const auto transition = [&](const Target& target, Stage src, Access wrote, Layout from,
                                    Stage dst, Access access, Layout to) {
            const vk::ImageMemoryBarrier2 b{.srcStageMask = src,
                                            .srcAccessMask = wrote,
                                            .dstStageMask = dst,
                                            .dstAccessMask = access,
                                            .oldLayout = from,
                                            .newLayout = to,
                                            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                            .image = target.image,
                                            .subresourceRange = Both};
            cmd.pipelineBarrier2(
                vk::DependencyInfo{.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
        };
        transition(rates, Stage::eNone, Access::eNone, Layout::eUndefined, Stage::eTransfer,
                   Access::eTransferWrite, Layout::eTransferDstOptimal);
        UploadRateMap(cmd, buffer, rates.image, 4, 1, true);
        transition(rates, Stage::eTransfer, Access::eTransferWrite, Layout::eTransferDstOptimal,
                   Stage::eFragmentShadingRateAttachmentKHR,
                   Access::eFragmentShadingRateAttachmentReadKHR,
                   Layout::eFragmentShadingRateAttachmentOptimalKHR);
        transition(output, Stage::eNone, Access::eNone, Layout::eUndefined,
                   Stage::eColorAttachmentOutput, Access::eColorAttachmentWrite,
                   Layout::eColorAttachmentOptimal);

        const vk::RenderingFragmentShadingRateAttachmentInfoKHR attachment{
            .imageView = *rates.view,
            .imageLayout = Layout::eFragmentShadingRateAttachmentOptimalKHR,
            .shadingRateAttachmentTexelSize = tile};
        const vk::RenderingAttachmentInfo color{.imageView = *output.view,
                                                .imageLayout = Layout::eColorAttachmentOptimal,
                                                .loadOp = vk::AttachmentLoadOp::eClear,
                                                .storeOp = vk::AttachmentStoreOp::eStore};
        cmd.beginRendering(vk::RenderingInfo{.pNext = &attachment,
                                             .renderArea = {{0, 0}, size},
                                             .layerCount = mask ? 1u : 2u,
                                             .viewMask = mask,
                                             .colorAttachmentCount = 1,
                                             .pColorAttachments = &color});
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *pipeline);
        cmd.draw(3, 1, 0, 0);
        if (!mask)
            cmd.draw(3, 1, 0, 1);
        cmd.endRendering();

        transition(output, Stage::eColorAttachmentOutput, Access::eColorAttachmentWrite,
                   Layout::eColorAttachmentOptimal, Stage::eTransfer, Access::eTransferRead,
                   Layout::eTransferSrcOptimal);
        const vk::BufferImageCopy download{.bufferOffset = ReadOffset,
                                           .imageSubresource = Layers,
                                           .imageExtent = {size.width, size.height, 1}};
        cmd.copyImageToBuffer(output.image, Layout::eTransferSrcOptimal, buffer, download);
        const vk::BufferMemoryBarrier2 host_read{.srcStageMask = Stage::eTransfer,
                                                 .srcAccessMask = Access::eTransferWrite,
                                                 .dstStageMask = Stage::eHost,
                                                 .dstAccessMask = Access::eHostRead,
                                                 .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                                 .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                                 .buffer = buffer,
                                                 .offset = ReadOffset,
                                                 .size = VK_WHOLE_SIZE};
        cmd.pipelineBarrier2(
            vk::DependencyInfo{.bufferMemoryBarrierCount = 1, .pBufferMemoryBarriers = &host_read});
    }

    LayerCheck Read() const override {
        if (vmaInvalidateAllocation(allocator, host, ReadOffset, VK_WHOLE_SIZE) != VK_SUCCESS)
            return LayerCheck::Unknown;
        std::array<u32, 8> samples{};
        for (unsigned i = 0; i < samples.size(); ++i) {
            const auto x = (i % 4) * tile.width + tile.width / 2;
            const auto y = (i / 4) * size.height + tile.height / 2;
            const auto offset = ReadOffset + (y * size.width + x) * sizeof(u32);
            std::memcpy(&samples[i], mapped + offset, sizeof(u32));
        }
        return CheckLayers(samples);
    }
};
} // namespace

std::unique_ptr<LayerProbe> LayerProbe::Create(const Instance& instance, bool layer_draws) {
    // A forced multiview configuration may be unavailable on this device.
    if (!layer_draws &&
        !instance.GetPhysicalDevice()
             .getFeatures2<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceMultiviewFeatures>()
             .get<vk::PhysicalDeviceMultiviewFeatures>()
             .multiview)
        return {};
    auto probe = std::make_unique<Probe>(instance, layer_draws);
    if (!probe->Prepare())
        return {};
    return probe;
}

} // namespace Vulkan::Foveation
