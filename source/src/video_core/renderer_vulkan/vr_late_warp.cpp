#include "video_core/native_stereo/push_state_memo.h"
// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#include "video_core/renderer_vulkan/vr_late_warp.h"
#include "common/render_diagnostic.h"

#ifdef ENABLE_OPENXR

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

#include <vk_mem_alloc.h>
#include <openxr/openxr_platform.h>

#include "common/logging/log.h"
#include "common/scope_exit.h"
#include "common/assert.h"
#include "video_core/host_shaders/fs_tri_vert.h"
#include "video_core/host_shaders/vr_dibr_warp_comp.h"
#include "video_core/host_shaders/vr_eye_taa_comp.h"
#include "video_core/host_shaders/vr_late_classify_comp.h"
#include "video_core/host_shaders/vr_late_reproject_comp.h"
#include "video_core/host_shaders/vr_native_body_comp.h"
#include "video_core/host_shaders/vr_native_turn_frag.h"
#include "video_core/renderer_vulkan/vk_gpu_pass_profiler.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vr_eye_taa_math.h"
#include "video_core/renderer_vulkan/vr_native_turn_math.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/renderer_vulkan/vk_submit_lock_trace.h"
#include "video_core/renderer_vulkan/vr_device_lost.h"
#include "video_core/renderer_vulkan/vr_xr_size.h"

namespace Vulkan {

namespace {

constexpr u64 WaitImageTimeoutNs = 1'000'000; // 1 ms: never stall the frame thread
constexpr u64 ShutdownTimeoutNs = 2'000'000'000;

/// Mirrors LateConstants in vr_late_reproject.comp (std140 uniform buffer).
struct ReprojectConstants {
    float rsv[3][4];
    float c[4];
    float intr[4];
    s32 region[4];
    s32 size[4];
    float disp[4];
    float misc[4];
    float rwv[3][4]; // late_warp_motion: V -> S moved with the world
    float cw[4];     // xyz: V's centre in that frame; w: bits 1 motion, 2 debug body, 4 body mask
};
static_assert(sizeof(ReprojectConstants) == 208); // 13 vec4s, std140

/// Mirrors ClassifyConstants in vr_late_classify.comp (std140 uniform buffer).
struct ClassifyConstants {
    float intr[4];
    s32 size[4];  // width, height, capsule count
    float reach[4];
    float floor_plane[4];
    float caps[2 * VrLate::kMaxBodyCapsules][4];
};
static_assert(sizeof(ClassifyConstants) == 64 + 32 * VrLate::kMaxBodyCapsules);

/// Mirrors TaaPush in vr_eye_taa.comp (push constants).
struct TaaPush {
    float m[3][4];     // rows of M (the previous eye's axes <- this eye's); m[0][3]: this refresh's
                       // weight, m[1][3]: metres per game unit, m[2][3]: eye_taa_gate_px
    float t[4];        // this eye's position in the previous eye's frame (metres); eye_taa_edge_cap
    float intr[4];     // this eye: fx, fy, cx, cy (eye-image pixels)
    float intr_p[4];   // the previous eye's
    s32 size[4];       // this eye's w, h; the previous eye's
    s32 misc[4];       // column in eye_w; place in `eyes` (x, y); flags
};
static_assert(sizeof(TaaPush) == 128);
constexpr s32 TaaHistory = 1;
constexpr s32 TaaWrite8 = 2;
constexpr s32 TaaDebug = 4;
constexpr s32 TaaMoving = 8; // eye_taa_follow: the world moved since the history

constexpr vk::ImageSubresourceRange ColorRange{
    .aspectMask = vk::ImageAspectFlagBits::eColor,
    .baseMipLevel = 0,
    .levelCount = 1,
    .baseArrayLayer = 0,
    .layerCount = 1,
};

constexpr vk::ImageSubresourceLayers ColorLayers{
    .aspectMask = vk::ImageAspectFlagBits::eColor,
    .mipLevel = 0,
    .baseArrayLayer = 0,
    .layerCount = 1,
};

u32 DivCeil(u32 a, u32 b) {
    return (a + b - 1) / b;
}

vk::ImageMemoryBarrier2 Barrier(vk::Image image, vk::ImageLayout from, vk::ImageLayout to,
                                vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access,
                                vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst_access) {
    return vk::ImageMemoryBarrier2{
        .srcStageMask = src_stage,
        .srcAccessMask = src_access,
        .dstStageMask = dst_stage,
        .dstAccessMask = dst_access,
        .oldLayout = from,
        .newLayout = to,
        .image = image,
        .subresourceRange = ColorRange,
    };
}

} // namespace

VrLateWarp::VrLateWarp() = default;

VrLateWarp::~VrLateWarp() {
    Shutdown();
}

bool VrLateWarp::Fail(std::string_view what) {
    LOG_ERROR(Render_Vulkan, "VR late warp disabled: {}", what);
    failed = true;
    return false;
}

void VrLateWarp::Disable(std::string_view reason) {
    if (!failed) {
        LOG_WARNING(Render_Vulkan, "VR late warp disabled: {}", reason);
    }
    failed = true;
}

bool VrLateWarp::Init(const DeviceContext& device, XrSession xr_session, s64 format, bool native_only,
                      std::stop_token stop) {
    Shutdown();
    dev = device;
    session = xr_session;
    xr_format = format;
    vk_format = static_cast<vk::Format>(format);
    failed = false;
    if (vk_format != vk::Format::eB8G8R8A8Srgb && vk_format != vk::Format::eR8G8B8A8Srgb) {
        return Fail(fmt::format("the eye swapchains are {}, not an 8-bit sRGB format",
                                vk::to_string(vk_format)));
    }
    bgra = vk_format == vk::Format::eB8G8R8A8Srgb;
    if (!dev.device || !dev.queue || !dev.allocator || !dev.queue_mutex ||
        session == XR_NULL_HANDLE) {
        return Fail("missing device or session handles");
    }
    native_only_mode = native_only;
    if (!(native_only ? CreateNativePipeline(stop) : CreatePipelines()) ||
        stop.stop_requested() || !CreateFrameResources()) {
        Shutdown();
        failed = true;
        return false;
    }
    // vr.ini eye_upscale / eye_sharpen: without it the eyes go at the render's pixels (logged).
    // With the vignettes' and the riposte burst's variants (vignette_in_warp, riposte_style).
    if (!native_only) {
        upscale.Init(dev.device, dev.allocator, true);
    }
    initialized = true;
    return true;
}

bool VrLateWarp::CreatePipelines() {
    const auto make_layout = [&](std::span<const vk::DescriptorType> types, u32 push_size,
                                 vk::DescriptorSetLayout& set_layout,
                                 vk::PipelineLayout& layout) {
        std::array<vk::DescriptorSetLayoutBinding, 11> bindings{};
        for (u32 i = 0; i < types.size(); ++i) {
            bindings[i] = {
                .binding = i,
                .descriptorType = types[i],
                .descriptorCount = 1,
                .stageFlags = vk::ShaderStageFlagBits::eCompute,
            };
        }
        auto [r1, sl] = dev.device.createDescriptorSetLayout({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = static_cast<u32>(types.size()),
            .pBindings = bindings.data(),
        });
        if (r1 != vk::Result::eSuccess) {
            return false;
        }
        set_layout = sl;
        const vk::PushConstantRange push{
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
            .offset = 0,
            .size = push_size,
        };
        auto [r2, pl] = dev.device.createPipelineLayout({
            .setLayoutCount = 1,
            .pSetLayouts = &set_layout,
            .pushConstantRangeCount = push_size != 0 ? 1u : 0u,
            .pPushConstantRanges = push_size != 0 ? &push : nullptr,
        });
        if (r2 != vk::Result::eSuccess) {
            return false;
        }
        layout = pl;
        return true;
    };
    const auto make_pipeline = [&](std::string_view code, std::vector<std::string> defines,
                                   vk::PipelineLayout layout, const char* name,
                                   vk::Pipeline& pipeline) {
        const vk::ShaderModule module =
            Compile(code, vk::ShaderStageFlagBits::eCompute, dev.device, std::move(defines));
        if (!module) {
            return false;
        }
        const vk::ComputePipelineCreateInfo info{
            .stage{
                .stage = vk::ShaderStageFlagBits::eCompute,
                .module = module,
                .pName = "main",
            },
            .layout = layout,
        };
        auto [result, p] = dev.device.createComputePipeline({}, info);
        dev.device.destroyShaderModule(module);
        if (result != vk::Result::eSuccess) {
            return false;
        }
        pipeline = p;
        SetObjectName(dev.device, pipeline, std::string_view{name});
        return true;
    };
    using T = vk::DescriptorType;
    // Pass 1: S's 1/z and its tiles (sampled) -> V's map, disparity, tiles (storage); constants;
    // late_warp_motion's signed 1/z and layer tiles (sampled).
    constexpr std::array<T, 8> reproject_types{T::eSampledImage, T::eSampledImage,
                                               T::eStorageImage, T::eStorageImage,
                                               T::eStorageImage, T::eUniformBuffer,
                                               T::eSampledImage, T::eSampledImage};
    if (!make_layout(reproject_types, 0, reproject_set_layout, reproject_layout) ||
        !make_pipeline(HostShaders::VR_LATE_REPROJECT_COMP, {}, reproject_layout,
                       "vr_late_reproject.comp", reproject_pipeline)) {
        return Fail("the reprojection pipeline");
    }
    // Pass 2: vr_dibr_warp.comp's bindings (V's disparity and tiles, S's scene and HUD, both eyes,
    // the depth buffer, S's item mask) and LATE_WARP's (V's map, S's 1/z, the eyes' 1/z).
    constexpr std::array<T, 11> warp_types{T::eSampledImage, T::eSampledImage, T::eSampledImage,
                                           T::eSampledImage, T::eStorageImage, T::eStorageImage,
                                           T::eStorageBuffer, T::eSampledImage, T::eSampledImage,
                                           T::eSampledImage, T::eStorageImage};
    if (!make_layout(warp_types, sizeof(VrStereo::WarpPush), warp_set_layout, warp_layout) ||
        !make_pipeline(HostShaders::VR_DIBR_WARP_COMP, {"LATE_WARP"}, warp_layout,
                       "vr_dibr_warp.comp (LATE_WARP)", warp_pipeline)) {
        return Fail("the eye warp pipeline");
    }
    // late_warp_fetch_once: the same pass with each 1/z and colour of the Catmull-Rom kernel
    // fetched once (optional: without it the plain one runs).
    if (!make_pipeline(HostShaders::VR_DIBR_WARP_COMP, {"LATE_WARP", "WARP_FETCH_ONCE"},
                       warp_layout, "vr_dibr_warp.comp (LATE_WARP, fetch once)",
                       warp_pipeline_once)) {
        warp_pipeline_once = vk::Pipeline{};
        LOG_WARNING(Render_Vulkan, "VR late warp: no fetch-once warp pipeline (the plain one runs)");
    }
    // late_warp_motion, once per capture: S's 1/z (sampled) -> signed 1/z, layer tiles (storage);
    // constants; S's item mask (sampled).
    constexpr std::array<T, 5> classify_types{T::eSampledImage, T::eStorageImage,
                                              T::eStorageImage, T::eUniformBuffer,
                                              T::eSampledImage};
    if (!make_layout(classify_types, 0, classify_set_layout, classify_layout) ||
        !make_pipeline(HostShaders::VR_LATE_CLASSIFY_COMP, {}, classify_layout,
                       "vr_late_classify.comp", classify_pipeline)) {
        return Fail("the body classification pipeline");
    }
    // eye_taa: this eye, its history, the eyes' 1/z (sampled) -> the new history, `eyes` (storage).
    // Optional: without it eye_taa stays off (logged).
    constexpr std::array<T, 5> taa_types{T::eSampledImage, T::eSampledImage, T::eSampledImage,
                                         T::eStorageImage, T::eStorageImage};
    if (!make_layout(taa_types, sizeof(TaaPush), taa_set_layout, taa_layout) ||
        !make_pipeline(HostShaders::VR_EYE_TAA_COMP, {}, taa_layout, "vr_eye_taa.comp",
                       taa_pipeline)) {
        LOG_WARNING(Render_Vulkan, "VR late warp: no eye temporal AA pipeline (eye_taa off)");
        taa_pipeline = vk::Pipeline{};
    }
    return true;
}

bool VrLateWarp::CreateFrameResources() {
    auto [pool_result, pool] = dev.device.createCommandPool({
        .flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer |
                 vk::CommandPoolCreateFlagBits::eTransient,
        .queueFamilyIndex = dev.queue_family,
    });
    if (pool_result != vk::Result::eSuccess) {
        return Fail("command pool");
    }
    command_pool = pool;
    auto [cmd_result, cmds] = dev.device.allocateCommandBuffers({
        .commandPool = command_pool,
        .level = vk::CommandBufferLevel::ePrimary,
        .commandBufferCount = 2,
    });
    if (cmd_result != vk::Result::eSuccess || cmds.size() != 2) {
        return Fail("command buffers");
    }
    for (u32 i = 0; i < 2; ++i) {
        slots[i].cmd = cmds[i];
        auto [fence_result, fence] = dev.device.createFence({});
        if (fence_result != vk::Result::eSuccess) {
            return Fail("fence");
        }
        slots[i].fence = fence;
    }
    const auto limits = dev.physical_device.getProperties().limits;
    const vk::DeviceSize align =
        std::max<vk::DeviceSize>(limits.minUniformBufferOffsetAlignment, 16);
    classify_offset = (sizeof(ReprojectConstants) + align - 1) / align * align;
    // vignette_in_warp: the frame's vignettes (VrVignetteWarp::Block) third.
    vignette_offset = (classify_offset + sizeof(ClassifyConstants) + align - 1) / align * align;
    uniform_stride =
        (vignette_offset + sizeof(VrVignetteWarp::Block) + align - 1) / align * align;
    const auto make_buffer = [&](Buffer& out, vk::DeviceSize size, vk::BufferUsageFlags usage,
                                 bool host) {
        const VkBufferCreateInfo info{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = size,
            .usage = static_cast<VkBufferUsageFlags>(usage),
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        VmaAllocationCreateInfo alloc{};
        if (host) {
            alloc.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                          VMA_ALLOCATION_CREATE_MAPPED_BIT;
            alloc.usage = VMA_MEMORY_USAGE_AUTO;
        } else {
            alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        }
        VkBuffer buffer{};
        VmaAllocationInfo alloc_info{};
        if (vmaCreateBuffer(dev.allocator, &info, &alloc, &buffer, &out.allocation,
                            &alloc_info) != VK_SUCCESS) {
            return false;
        }
        out.buffer = vk::Buffer{buffer};
        out.mapped = alloc_info.pMappedData;
        return !host || out.mapped != nullptr;
    };
    if (!native_only_mode &&
        (!make_buffer(uniforms, 2 * uniform_stride, vk::BufferUsageFlagBits::eUniformBuffer, true) ||
         !make_buffer(dummy, 256, vk::BufferUsageFlagBits::eStorageBuffer, false))) {
        return Fail("buffers");
    }
    const auto families = dev.physical_device.getQueueFamilyProperties();
    if (dev.queue_family < families.size() && families[dev.queue_family].timestampValidBits > 0 &&
        limits.timestampPeriod > 0.0f) {
        auto [qp_result, qp] = dev.device.createQueryPool({
            .queryType = vk::QueryType::eTimestamp,
            .queryCount = 2 * QueriesPerSlot, // per slot: start, classified, reprojected,
                                              // warped, accumulated (eye_taa), upscaled, end
        });
        if (qp_result == vk::Result::eSuccess) {
            query_pool = qp;
            timestamp_period_ns = limits.timestampPeriod;
            timestamp_mask = families[dev.queue_family].timestampValidBits >= 64
                                 ? ~u64{0}
                                 : (u64{1} << families[dev.queue_family].timestampValidBits) - 1;
        }
    }
    return true;
}

bool VrLateWarp::EnsureImage(Image& image, vk::Extent2D extent, vk::Format format,
                             vk::ImageUsageFlags usage, std::string_view name, vk::Format typed,
                             bool layered) {
    // (Left-handed play, `typed`: only an 8-bit sRGB format over an R8G8B8A8_UNORM view.)
    if (format != vk::Format::eR8G8B8A8Unorm ||
        (typed != vk::Format::eR8G8B8A8Srgb && typed != vk::Format::eB8G8R8A8Srgb)) {
        typed = vk::Format::eUndefined;
    }
    if (image.image && image.extent == extent && image.format == format && image.typed == typed &&
        bool(image.right_view) == layered) {
        return true;
    }
    // A native frame always has its regular stereo pair to show while old GPU
    // work drains. Do not hold the graphics and XR locks waiting for a resize.
    if (!WaitIdle(native_only_mode))
        return false;
    DestroyImage(image);
    // WaitIdle succeeded. An allocation/view failure disables this warp. Release
    // the incomplete image and the native output now, including the acquired
    // swapchain. A busy resize returns above and retains all its resources.
    const auto creation_failed = [&](std::string_view why) {
        if (native_only_mode) {
            // The failing image is the fallback output or one of the masks.
            DestroyImage(eyes);
            for (auto& mask : mask_a)
                DestroyImage(mask);
            for (auto& mask : mask_b)
                DestroyImage(mask);
            DestroySwapchain();
        } else {
            DestroyImage(image);
        }
        return Fail(fmt::format("{}: {}", name, why));
    };
    // Both formats listed so the driver can keep its compression; static: never dangling.
    static const std::array<VkFormat, 2> rgba_formats{VK_FORMAT_R8G8B8A8_SRGB,
                                                      VK_FORMAT_R8G8B8A8_UNORM};
    static const std::array<VkFormat, 2> bgra_formats{VK_FORMAT_B8G8R8A8_SRGB,
                                                      VK_FORMAT_R8G8B8A8_UNORM};
    static const VkImageFormatListCreateInfo rgba_list{
        .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
        .viewFormatCount = 2,
        .pViewFormats = rgba_formats.data()};
    static const VkImageFormatListCreateInfo bgra_list{
        .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
        .viewFormatCount = 2,
        .pViewFormats = bgra_formats.data()};
    const bool is_typed = typed != vk::Format::eUndefined;
    const VkImageCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = !is_typed                            ? nullptr
                 : typed == vk::Format::eB8G8R8A8Srgb ? static_cast<const void*>(&bgra_list)
                                                      : static_cast<const void*>(&rgba_list),
        .flags = is_typed ? static_cast<VkImageCreateFlags>(VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                                                            VK_IMAGE_CREATE_EXTENDED_USAGE_BIT)
                          : 0u,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = static_cast<VkFormat>(is_typed ? typed : format),
        .extent = {extent.width, extent.height, 1},
        .mipLevels = 1,
        .arrayLayers = layered ? 2u : 1u,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = static_cast<VkImageUsageFlags>(usage),
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    const VmaAllocationCreateInfo alloc{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VkImage handle{};
    VmaAllocation allocation{};
    if (vmaCreateImage(dev.allocator, &info, &alloc, &handle, &allocation, nullptr) != VK_SUCCESS)
        return creation_failed("allocation failed");
    image.allocation = allocation;
    image.image = vk::Image{handle};
    VmaAllocationInfo alloc_info{};
    vmaGetAllocationInfo(dev.allocator, image.allocation, &alloc_info);
    memory_bytes += alloc_info.size;
    auto [view_result, view] = dev.device.createImageView({
        .image = image.image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange = ColorRange,
    });
    if (view_result != vk::Result::eSuccess) {
        return creation_failed("view failed");
    }
    image.view = view;
    if (layered) {
        auto layer = ColorRange;
        layer.baseArrayLayer = 1;
        auto [result, right] = dev.device.createImageView({
            .image = image.image,
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange = layer,
        });
        if (result != vk::Result::eSuccess)
            return creation_failed("right eye view failed");
        image.right_view = right;
    }
    image.extent = extent;
    image.format = format;
    image.typed = typed;
    q_map_cleared = false; // the next frame clears V's images (all three) once
    SetObjectName(dev.device, image.image, "VR late warp {} {}x{}", name, extent.width,
                  extent.height);
    return true;
}

void VrLateWarp::DestroyImage(Image& image) {
    if (image.right_view)
        dev.device.destroyImageView(image.right_view);
    if (image.view) {
        dev.device.destroyImageView(image.view);
    }
    if (image.image) {
        VmaAllocationInfo alloc_info{};
        vmaGetAllocationInfo(dev.allocator, image.allocation, &alloc_info);
        memory_bytes -= std::min<u64>(memory_bytes, alloc_info.size);
        vmaDestroyImage(dev.allocator, static_cast<VkImage>(image.image), image.allocation);
    }
    image = {};
}

// Queue lock held. Round allocations up only within the reported system limits.
bool VrLateWarp::EnsureSwapchain(vk::Extent2D extent, bool layered) {
    if (swapchain != XR_NULL_HANDLE && layered_turn == layered &&
        swapchain_extent.width >= extent.width && swapchain_extent.height >= extent.height)
        return true;
    const auto size = VrXrSize::DibrAlloc({extent.width, extent.height},
                                          {swapchain_limit.width, swapchain_limit.height});
    const vk::Extent2D alloc{size.width, size.height};
    if (native_only_mode &&
        (size.width > swapchain_limit.width || size.height > swapchain_limit.height ||
         (layered && !array_retry.Allowed(size, frame)) || !WaitIdle(true)))
        return false;
    DestroySwapchain();
    if (failed) return false;
    // The old fallback cannot be used with the replacement layout/extent. It
    // can otherwise keep the new XR images outside the budget on every retry.
    // Native slot fences have retired above. DIBR owns a different use of eyes.
    if (native_only_mode && eyes.image &&
        (eyes.extent != extent || bool(eyes.right_view) != layered))
        DestroyImage(eyes);
    XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
    info.format = xr_format;
    info.sampleCount = 1;
    info.width = alloc.width;
    info.height = alloc.height;
    info.faceCount = 1;
    info.arraySize = layered ? 2u : 1u;
    info.mipCount = 1;
    // Keep the runtime's sRGB image format. A UNORM view lets the fragment
    // shader write the same bytes as the compute pass, with no sRGB encoding.
    bool direct = native_only_mode;
    if (direct)
        info.usageFlags |= XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
    XrResult result = xrCreateSwapchain(session, &info, &swapchain);
    if (direct && XR_FAILED(result) && result != XR_ERROR_SESSION_LOST &&
        result != XR_ERROR_INSTANCE_LOST) {
        LOG_WARNING(Render_Vulkan,
                    "VR native turn: mutable swapchain refused ({}), retrying with copy",
                    static_cast<s32>(result));
        direct = false;
        swapchain = XR_NULL_HANDLE;
        info.usageFlags &= ~XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
        result = xrCreateSwapchain(session, &info, &swapchain);
    }
    if (XR_FAILED(result)) {
        swapchain = XR_NULL_HANDLE;
        if (layered && result != XR_ERROR_SESSION_LOST && result != XR_ERROR_INSTANCE_LOST) {
            const u32 delay = array_retry.Rejected(size, frame);
            LOG_WARNING(Render_Vulkan,
                        "Native turn: XR refused array {}x{} ({}), keeping original eyes for "
                        "this size, retry in {} XR frames",
                        alloc.width, alloc.height, static_cast<s32>(result), delay);
            return false;
        }
        return Fail(fmt::format("xrCreateSwapchain {}x{} failed ({})", alloc.width, alloc.height,
                                static_cast<s32>(result)));
    }
    if (layered)
        array_retry.Accepted(size);
    u32 count = 0;
    if (XR_FAILED(xrEnumerateSwapchainImages(swapchain, 0, &count, nullptr)) || count == 0) {
        DestroySwapchain();
        return Fail("xrEnumerateSwapchainImages failed");
    }
    std::vector<XrSwapchainImageVulkanKHR> images(count,
                                                  {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR, nullptr, {}});
    if (XR_FAILED(xrEnumerateSwapchainImages(
            swapchain, count, &count, reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data())))) {
        DestroySwapchain();
        return Fail("xrEnumerateSwapchainImages failed");
    }
    for (const auto& image : images) {
        swapchain_images.push_back(vk::Image{image.image});
    }
    layered_turn = layered;
    if (direct) {
        // Index by XR image, then by array layer. Never mix partially-created
        // direct views with the fallback across the two eyes.
        for (u32 i = 0; i < count * info.arraySize; ++i) {
            auto layer = ColorRange;
            layer.baseArrayLayer = i % info.arraySize;
            auto [status, view] = dev.device.createImageViewUnique({
                .image = swapchain_images[i / info.arraySize],
                .viewType = vk::ImageViewType::e2D,
                .format = vk::Format::eR8G8B8A8Unorm,
                .subresourceRange = layer,
            });
            if (status != vk::Result::eSuccess) {
                direct_turn_views.clear();
                LOG_WARNING(Render_Vulkan, "VR native turn: XR colour view failed ({}), using copy",
                            vk::to_string(status));
                break;
            }
            direct_turn_views.push_back(std::move(view));
        }
    }
    if (native_only_mode) {
        if (!direct_turn_views.empty())
            DestroyImage(eyes); // A previous swapchain could have needed the fallback.
        LOG_INFO(Render_Vulkan, "VR native turn: output via {}",
                 direct_turn_views.empty() ? "intermediate and copy" : "direct XR render");
    }
    swapchain_extent = alloc;
    LOG_INFO(Render_Vulkan, "VR late warp: swapchain {}x{} ({} images, {} layer(s), {:.1f} MiB nominal)",
             alloc.width, alloc.height, count, info.arraySize,
             double(alloc.width) * alloc.height * count * info.arraySize * 4 / 1048576.0);
    if (!AcquireImage()) {
        DestroySwapchain();
        return false;
    }
    return true;
}

void VrLateWarp::DestroySwapchain() {
    if (swapchain == XR_NULL_HANDLE) {
        return;
    }
    WaitIdle();
    direct_turn_views.clear();
    xrDestroySwapchain(swapchain);
    swapchain = XR_NULL_HANDLE;
    swapchain_images.clear();
    swapchain_extent = {};
    acquired = waited = false;
    shown = {};
}

// Queue lock held.
bool VrLateWarp::AcquireImage() {
    const XrSwapchainImageAcquireInfo info{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    u32 index = 0;
    if (const XrResult r = xrAcquireSwapchainImage(swapchain, &info, &index); XR_FAILED(r)) {
        Disable(fmt::format("xrAcquireSwapchainImage failed ({})", static_cast<s32>(r)));
        return false;
    }
    if (index >= swapchain_images.size()) {
        Disable("swapchain image index out of range");
        return false;
    }
    image_index = index;
    acquired = true;
    waited = false;
    if (queue_hooks.after_acquire) {
        queue_hooks.after_acquire(); // the runtime's own queue: its timeline after the acquire
    }
    return true;
}

bool VrLateWarp::WaitIdle(bool poll) {
    std::vector<vk::Fence> busy;
    for (const Slot& s : slots) {
        if (s.fence && s.pending) busy.push_back(s.fence);
    }
    if (busy.empty()) return !failed;

    // A timeout is not completion. Keep every resource and fence intact until the GPU
    // finishes, or the driver confirms device loss. This runs only for resize/teardown;
    // the normal frame loop polls fences and reuses the previous frame without waiting.
    bool warned = false;
    vk::Result result;
    do {
        result = dev.device.waitForFences(busy, VK_TRUE, poll ? 0 : ShutdownTimeoutNs);
        if (poll && result == vk::Result::eTimeout) {
            ++stats.gpu_late;
            return false;
        }
        if (result == vk::Result::eTimeout && !warned) {
            LOG_WARNING(Render_Vulkan, "VR late warp: still waiting for GPU work; retaining resources");
            warned = true;
        }
    } while (result == vk::Result::eTimeout);
    if (VrDeviceLost::Note(result, "late warp resource retirement")) {
        failed = true;
        for (Slot& s : slots) s.pending = false;
        return false; // teardown is allowed; no timestamps, fence resets or new rendering
    }
    if (result != vk::Result::eSuccess) {
        // An unexpected wait error proves neither completion nor device loss. Do not
        // continue into resource destruction (including member destructors).
        UNREACHABLE_MSG("VR late warp fence wait failed: {}", vk::to_string(result));
    }
    for (u32 i = 0; i < slots.size(); ++i) {
        if (!slots[i].pending) continue;
        ReadTimestamps(i);
        slots[i].pending = false;
        result = dev.device.resetFences(slots[i].fence);
        if (VrDeviceLost::Note(result, "late warp fence reset")) {
            failed = true;
            for (Slot& s : slots) s.pending = false;
            return false;
        }
        if (result != vk::Result::eSuccess) {
            UNREACHABLE_MSG("VR late warp fence reset failed: {}", vk::to_string(result));
        }
    }
    return !failed;
}

bool VrLateWarp::PollNativeIdle() {
    // WaitIdle also returns false after device loss or a failed release. Only
    // outstanding submissions prevent destruction in those cases.
    return WaitIdle(true) || std::ranges::none_of(slots, [](const Slot& s) { return s.pending; });
}

void VrLateWarp::Shutdown() {
    if (dev.device) {
        WaitIdle();
        decltype(direct_turn_views){}.swap(direct_turn_views);
        DestroyImage(q_map);
        DestroyImage(v_disp);
        DestroyImage(v_tiles);
        DestroyImage(eyes);
        DestroyImage(eyes_cant);
        for (auto& image : mask_a) DestroyImage(image);
        for (auto& image : mask_b) DestroyImage(image);
        DestroyImage(eye_src[0]);
        DestroyImage(eye_src[1]);
        for (auto& pair : taa_hist) {
            for (Image& image : pair) {
                DestroyImage(image);
            }
        }
        DestroyImage(eye_w);
        upscale.Shutdown();
        DestroyImage(signed_w);
        DestroyImage(layer_tiles);
        for (Buffer* b : {&uniforms, &dummy, &native_uniforms}) {
            if (b->buffer) {
                vmaDestroyBuffer(dev.allocator, static_cast<VkBuffer>(b->buffer), b->allocation);
            }
            *b = {};
        }
        cant.Shutdown();
        for (vk::Pipeline p : {reproject_pipeline, warp_pipeline, warp_pipeline_once,
                               classify_pipeline, taa_pipeline, native_pipeline, native_canted_pipeline,
                               body_pipelines[0], body_pipelines[1]}) {
            if (p) {
                dev.device.destroyPipeline(p);
            }
        }
        for (vk::PipelineLayout l :
             {reproject_layout, warp_layout, classify_layout, taa_layout, native_layout,
              body_layout}) {
            if (l) {
                dev.device.destroyPipelineLayout(l);
            }
        }
        for (vk::DescriptorSetLayout l : {reproject_set_layout, warp_set_layout,
                                          classify_set_layout, taa_set_layout,
                                          native_set_layout, body_set_layout}) {
            if (l) {
                dev.device.destroyDescriptorSetLayout(l);
            }
        }
        if (native_sampler) dev.device.destroySampler(native_sampler);
        if (query_pool) {
            dev.device.destroyQueryPool(query_pool);
        }
        for (Slot& s : slots) {
            if (s.fence) {
                dev.device.destroyFence(s.fence);
            }
        }
        if (command_pool) {
            dev.device.destroyCommandPool(command_pool);
        }
    }
    if (swapchain != XR_NULL_HANDLE) {
        xrDestroySwapchain(swapchain);
    }
    swapchain = XR_NULL_HANDLE;
    decltype(swapchain_images){}.swap(swapchain_images);
    swapchain_extent = {};
    reproject_pipeline = warp_pipeline = classify_pipeline = taa_pipeline = vk::Pipeline{};
    warp_pipeline_once = vk::Pipeline{};
    reproject_layout = warp_layout = classify_layout = taa_layout = vk::PipelineLayout{};
    reproject_set_layout = warp_set_layout = classify_set_layout = taa_set_layout =
        vk::DescriptorSetLayout{};
    taa_valid = taa_hist_ready = false;
    taa_parity = 0;
    layers_ready = false;
    classified_id = 0;
    query_pool = vk::QueryPool{};
    command_pool = vk::CommandPool{};
    native_pipeline = native_canted_pipeline = vk::Pipeline{};
    body_pipelines = {};
    native_layout = body_layout = vk::PipelineLayout{};
    native_set_layout = body_set_layout = vk::DescriptorSetLayout{};
    native_sampler = vk::Sampler{};
    masks_general = masks_valid = native_only_mode = layered_turn = false;
    array_retry = {};
    mask_source = {};
    mask_built = {};
    turn_timings = {};
    stats = {};
    stamp_writer = {};
    queue_hooks = {};
    slots = {};
    slot_index = 0;
    acquired = waited = false;
    shown = {};
    initialized = false;
    memory_bytes = 0;
}

void VrLateWarp::ReadTimestamps(u32 slot) {
    if (!query_pool) {
        return;
    }
    std::array<u64, QueriesPerSlot> t{};
    const u32 count = native_only_mode ? NativeQueries : QueriesPerSlot;
    if (dev.device.getQueryPoolResults(query_pool, slot * QueriesPerSlot, count,
                                       sizeof(t), t.data(), sizeof(u64),
                                       vk::QueryResultFlagBits::e64) == vk::Result::eSuccess) {
        const auto ms = [&](u32 a, u32 b) {
            return static_cast<double>((t[b] - t[a]) & timestamp_mask) * timestamp_period_ns *
                   1e-6;
        };
        const double total = ms(0, count - 1);
        stats.gpu_ms += total;
        stats.gpu_max_ms = std::max(stats.gpu_max_ms, total);
        ++stats.gpu_samples;
        if (native_only_mode) {
            auto& t = turn_timings;
            if (mask_built[slot]) {
                ++t.fresh;
                t.fresh_ms += total;
                t.worst_fresh = std::max(t.worst_fresh, total);
                t.classify_ms += ms(0, 1);
                t.grow_ms += ms(1, 2);
            } else {
                ++t.cached;
                t.cached_ms += total;
                t.worst_cached = std::max(t.worst_cached, total);
            }
            t.rotate_ms += ms(2, 3);
            t.finish_ms += ms(3, 4);
            using External = GpuPassProfiler::External;
            GpuPassProfiler::NoteExternal(External::Classify, ms(0, 2));
            if (direct_turn_views.empty()) {
                GpuPassProfiler::NoteExternal(External::Warp, ms(2, 3));
                GpuPassProfiler::NoteExternal(External::Copy, ms(3, 4));
            } else {
                GpuPassProfiler::NoteExternal(External::Warp, ms(2, 4));
            }
            return;
        }
        stats.reproject_ms += ms(1, 2);
        stats.warp_ms += ms(2, 3);
        stats.copy_ms += ms(5, 6);
        if (slot_classified[slot]) {
            stats.classify_ms += ms(0, 1);
            ++stats.classify_samples;
        }
        if (slot_taa[slot]) {
            stats.taa_ms += ms(3, 4);
            ++stats.taa_samples;
        }
        if (slot_upscaled[slot]) {
            stats.upscale_ms += ms(4, 5);
            ++stats.upscale_samples;
        }
        // FAST_GPU_PASS_PROFILE (bit 38): the late warp's share in the `FAST gpu passes:` line
        // (its own submissions: not in the draw stream's timestamps).
        using External = GpuPassProfiler::External;
        GpuPassProfiler::NoteExternal(External::Classify, ms(0, 1));
        GpuPassProfiler::NoteExternal(External::Reproject, ms(1, 2));
        GpuPassProfiler::NoteExternal(External::Warp, ms(2, 3));
        GpuPassProfiler::NoteExternal(External::EyeTaa, ms(3, 4));
        GpuPassProfiler::NoteExternal(External::Upscale, ms(4, 5));
        GpuPassProfiler::NoteExternal(External::Copy, ms(5, 6));
    }
}

void VrLateWarp::BeginFrame() {
    ++frame;
    if (!IsActive() || swapchain == XR_NULL_HANDLE || !acquired || waited) {
        return;
    }
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wait.timeout = WaitImageTimeoutNs;
    const XrResult r = xrWaitSwapchainImage(swapchain, &wait);
    if (r == XR_TIMEOUT_EXPIRED) {
        ++stats.wait_timeouts;
        return; // still acquired: waited again next frame, never released unwaited
    }
    if (XR_FAILED(r)) {
        Disable(fmt::format("xrWaitSwapchainImage failed ({})", static_cast<s32>(r)));
        return;
    }
    waited = true;
}

void VrLateWarp::FillViews(std::array<XrCompositionLayerProjectionView, 2>& views) const {
    for (u32 i = 0; i < 2; ++i) {
        XrCompositionLayerProjectionView& view = views[i];
        view = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
        view.pose = shown_poses[i];
        view.fov = shown_fovs[i];
        view.subImage.swapchain = swapchain;
        view.subImage.imageRect = shown_rects[i];
        view.subImage.imageArrayIndex = layered_turn ? i : 0;
    }
}

bool VrLateWarp::Reuse(std::array<XrCompositionLayerProjectionView, 2>& views, u32 current_space) {
    if (!IsActive() || swapchain == XR_NULL_HANDLE ||
        !shown.CanReuse(frame, current_space, ReuseFrames)) {
        return false;
    }
    ++stats.reused;
    FillViews(views);
    return true;
}

bool VrLateWarp::RepeatNative(std::array<XrCompositionLayerProjectionView, 2>& views,
                              u32 current_space, u64 generation) {
    if (!IsActive() || swapchain == XR_NULL_HANDLE || !shown.SameNative(generation, current_space))
        return false;
    ++stats.reused;
    FillViews(views);
    return true;
}

bool VrLateWarp::Render(const Source& source,
                        std::array<XrCompositionLayerProjectionView, 2>& views) {
    taa_used_history = false;
    if (!IsActive()) {
        return false;
    }
    const auto& cap = source.capture;
    if (!cap.valid || cap.size.width == 0 || cap.size.height == 0) {
        return Reuse(views, source.taa_frame.space);
    }
    for (const vk::Rect2D& r : source.crops) {
        if (r.extent.width == 0 || r.extent.height == 0 || r.offset.x < 0 || r.offset.y < 0 ||
            r.offset.x + r.extent.width > cap.size.width ||
            r.offset.y + r.extent.height > cap.size.height) {
            return Reuse(views, source.taa_frame.space);
        }
    }
    // eye_upscale / eye_sharpen: each eye at its output size, enlarged and sharpened from the
    // warp's (VrEyeUpscale); else as warped, at the render's pixels.
    const std::array<vk::Extent2D, 2> in{source.crops[0].extent, source.crops[1].extent};
    std::array<vk::Extent2D, 2> out = in;
    bool scaling = false;
    const float output_gamma = cap.settings.gamma > 0.0f ? cap.settings.gamma : 1.0f;
    if (upscale.Ready()) {
        bool sized = true;
        for (u32 e = 0; e < 2; ++e) {
            sized = sized && source.out[e].width >= in[e].width &&
                    source.out[e].height >= in[e].height;
        }
        if (sized && (source.out != in || source.sharpen > 0.0f || source.color.Active() ||
                      output_gamma != 1.0f || source.vignettes.health > .0001f ||
                      source.vignettes.desaturation > .0001f || source.vignettes.riposte > .0001f ||
                      source.vignettes.ritual[0] > .0001f || source.vignettes.ritual[1] > .0001f)) {
            scaling = upscale.Prepare(in, source.out, source.sharpen);
            if (scaling) {
                out = source.out;
            }
        }
    }
    if (!scaling && (source.color.Active() || output_gamma != 1.0f)) {
        return false;
    }
    const vk::Extent2D both{out[0].width + out[1].width, std::max(out[0].height, out[1].height)};
    // Canted displays (core/vr/eye_cant.h): each eye turned into its own view, at the density of
    // its parallel image; the swapchain holds the turned eyes.
    if (source.canted && !cant.Ready() && !cant_tried) {
        cant_tried = true; // once: a failure leaves the parallel eyes (logged)
        cant.Init(dev.device, dev.allocator);
    }
    const bool turn = source.canted && cant.Ready();
    std::array<vk::Extent2D, 2> shown_out = out;
    if (turn) {
        for (u32 e = 0; e < 2; ++e) {
            shown_out[e] = VrEyeCant::Extent(source.cant_fovs[e], source.fovs[e], out[e]);
        }
    }
    const vk::Extent2D shown_both{shown_out[0].width + shown_out[1].width,
                                  std::max(shown_out[0].height, shown_out[1].height)};
    if (!EnsureSwapchain(shown_both) ||
        (turn && !EnsureImage(eyes_cant, shown_both, vk::Format::eR8G8B8A8Unorm,
                              vk::ImageUsageFlagBits::eStorage |
                                  vk::ImageUsageFlagBits::eTransferSrc,
                              "turned eyes", mirror ? vk_format : vk::Format::eUndefined)) ||
        !EnsureImage(eyes, both, vk::Format::eR8G8B8A8Unorm,
                     vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc,
                     "eyes", mirror ? vk_format : vk::Format::eUndefined) ||
        !EnsureImage(q_map, cap.size, vk::Format::eR32G32Sfloat,
                     vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                         vk::ImageUsageFlagBits::eTransferDst,
                     "map") ||
        !EnsureImage(v_disp, cap.size, vk::Format::eR32G32Sfloat,
                     vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                         vk::ImageUsageFlagBits::eTransferDst,
                     "disparity") ||
        !EnsureImage(v_tiles,
                     {DivCeil(cap.size.width, VrStereo::kTileSize),
                      DivCeil(cap.size.height, VrStereo::kTileSize)},
                     vk::Format::eR32G32B32A32Sfloat,
                     vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                         vk::ImageUsageFlagBits::eTransferDst,
                     "tiles")) {
        return false;
    }
    // eye_taa: each eye as warped (eye_src), blended with its history (taa_hist) into the next
    // history, which goes to the upscale or into `eyes`.
    const bool taa_on = source.taa > 0.0f && static_cast<bool>(taa_pipeline);
    const bool per_eye = scaling || taa_on;
    for (u32 e = 0; e < 2 && per_eye; ++e) {
        if (!EnsureImage(eye_src[e], in[e], vk::Format::eR8G8B8A8Unorm,
                         vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
                         e == 0 ? "left eye" : "right eye")) {
            return false;
        }
    }
    if (taa_on) {
        for (u32 e = 0; e < 2; ++e) {
            for (Image& h : taa_hist[e]) {
                const vk::Image before = h.image;
                if (!EnsureImage(h, in[e], vk::Format::eR16G16B16A16Sfloat,
                                 vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
                                 "eye history")) {
                    return false;
                }
                if (h.image != before) {
                    taa_hist_ready = false;
                    taa_valid = false;
                }
            }
        }
    } else {
        taa_valid = false;
    }
    // eye_taa: the history this warp blends, against the last rendered warp's (VrEyeTaa::Choose),
    // and whether the hunter's body is classified: late_warp_motion, or the TAA while the world
    // moves (its body, held items: no history then).
    taa_choice = taa_on ? VrEyeTaa::Choose(source.taa_follow, taa_valid, taa_prev_frame,
                                           source.taa_frame)
                        : VrEyeTaa::Choice{};
    mask_body = source.motion || (taa_on && taa_choice.moving);
    if (!EnsureImage(eye_w,
                     taa_on ? vk::Extent2D{in[0].width + in[1].width,
                                           std::max(in[0].height, in[1].height)}
                            : (eye_w.image ? eye_w.extent : vk::Extent2D{1, 1}),
                     vk::Format::eR32Sfloat,
                     vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
                     "eye 1/z")) {
        return false;
    }
    if (mask_body) {
        const vk::Extent2D grid{DivCeil(cap.size.width, VrStereo::kTileSize),
                                DivCeil(cap.size.height, VrStereo::kTileSize)};
        if (signed_w.extent != cap.size || layer_tiles.extent != grid) {
            layers_ready = false;
            classified_id = 0;
        }
        if (!EnsureImage(signed_w, cap.size, vk::Format::eR32Sfloat,
                         vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
                         "signed 1/z") ||
            !EnsureImage(layer_tiles, grid, vk::Format::eR32G32B32A32Sfloat,
                         vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
                         "layer tiles")) {
            return false;
        }
    }
    Slot& slot = slots[slot_index];
    if (slot.pending) {
        const vk::Result status = dev.device.getFenceStatus(slot.fence);
        if (status == vk::Result::eNotReady) {
            ++stats.gpu_late; // the warp of two XR frames ago is still running
            return Reuse(views, source.taa_frame.space);
        }
        if (status != vk::Result::eSuccess) {
            VrDeviceLost::Note(status, "the late warp's fence");
            Disable(fmt::format("fence status {}", vk::to_string(status)));
            return false;
        }
        ReadTimestamps(slot_index);
        slot.pending = false;
        if (dev.device.resetFences(slot.fence) != vk::Result::eSuccess) {
            Disable("fence reset");
            return false;
        }
    }
    if (!acquired && !AcquireImage()) {
        return false;
    }
    if (!waited) {
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wait.timeout = WaitImageTimeoutNs;
        XrResult r = XR_SUCCESS;
        {
            LockTrace::Phase phase{"late warp: xrWaitSwapchainImage"}; // VR_LOCK_TRACE only
            r = xrWaitSwapchainImage(swapchain, &wait);
        }
        if (r == XR_TIMEOUT_EXPIRED) {
            ++stats.wait_timeouts;
            return Reuse(views, source.taa_frame.space);
        }
        if (XR_FAILED(r)) {
            Disable(fmt::format("xrWaitSwapchainImage failed ({})", static_cast<s32>(r)));
            return false;
        }
        waited = true;
    }
    bool recorded = false;
    {
        LockTrace::Phase phase{"late warp: record"}; // VR_LOCK_TRACE only
        recorded = Record(slot, slot_index, source, scaling, out, shown_out);
    }
    if (!recorded) {
        return false;
    }
    // The runtime's own queue (SetQueueHooks): this batch also waits for the runtime's work on the
    // acquired image and signals the timeline the XR queue waits for before the release.
    const QueueSync queue_sync =
        queue_hooks.before_submit ? queue_hooks.before_submit() : QueueSync{};
    if (queue_hooks.before_submit && !queue_sync.signal)
        return Fail("cannot order the warp on the separate XR queue");
    std::array<vk::Semaphore, 2> wait_semaphores{};
    std::array<u64, 2> wait_values{};
    std::array<vk::PipelineStageFlags, 2> wait_stages{};
    u32 waits = 0;
    if (source.gpu) {
        // Waits for the capture's draw-stream work (done in practice) before reading it.
        wait_semaphores[waits] = source.gpu;
        wait_values[waits] = source.gpu_tick;
        wait_stages[waits] = vk::PipelineStageFlagBits::eComputeShader;
        ++waits;
    }
    if (queue_sync.wait) {
        wait_semaphores[waits] = queue_sync.wait;
        wait_values[waits] = queue_sync.wait_value;
        wait_stages[waits] = vk::PipelineStageFlagBits::eAllCommands;
        ++waits;
    }
    // VR_LATENCY_GPU: also signals the presenter's warp-done timeline (SetDoneSemaphore).
    const bool signal_done = static_cast<bool>(done_semaphore);
    const u64 done_next = done_value + 1;
    std::array<vk::Semaphore, 2> signal_semaphores{};
    std::array<u64, 2> signal_values{};
    u32 signals = 0;
    if (signal_done) {
        signal_semaphores[signals] = done_semaphore;
        signal_values[signals] = done_next;
        ++signals;
    }
    if (queue_sync.signal) {
        signal_semaphores[signals] = queue_sync.signal;
        signal_values[signals] = queue_sync.signal_value;
        ++signals;
    }
    const vk::TimelineSemaphoreSubmitInfo timeline{
        .waitSemaphoreValueCount = waits,
        .pWaitSemaphoreValues = wait_values.data(),
        .signalSemaphoreValueCount = signals,
        .pSignalSemaphoreValues = signal_values.data(),
    };
    const vk::SubmitInfo submit{
        .pNext = waits != 0 || signals != 0 ? &timeline : nullptr,
        .waitSemaphoreCount = waits,
        .pWaitSemaphores = wait_semaphores.data(),
        .pWaitDstStageMask = wait_stages.data(),
        .commandBufferCount = 1,
        .pCommandBuffers = &slot.cmd,
        .signalSemaphoreCount = signals,
        .pSignalSemaphores = signal_semaphores.data(),
    };
    vk::Result submitted = vk::Result::eSuccess;
    {
        LockTrace::Phase phase{"late warp: vkQueueSubmit"}; // VR_LOCK_TRACE only
        submitted = dev.queue.submit(submit, slot.fence);
    }
    if (submitted != vk::Result::eSuccess) {
        VrDeviceLost::Note(submitted, "the late warp's submit");
        Disable(fmt::format("queue submit: {}", vk::to_string(submitted)));
        return false;
    }
    if (signal_done) {
        done_value = done_next;
    }
    slot.pending = true;
    if (queue_hooks.after_submit && !queue_hooks.after_submit(queue_sync))
        return Fail("cannot order XR image release after the warp");
    // After the submit on the session's queue: the runtime sees the warp complete.
    const XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    XrResult released = XR_SUCCESS;
    {
        LockTrace::Phase phase{"late warp: xrReleaseSwapchainImage"}; // VR_LOCK_TRACE only
        released = xrReleaseSwapchainImage(swapchain, &release);
    }
    if (XR_FAILED(released)) {
        Disable(fmt::format("xrReleaseSwapchainImage failed ({})", static_cast<s32>(released)));
        return false;
    }
    acquired = waited = false;
    // Only after a successful GPU submission and swapchain release. At most three
    // outcome records per process; no timing queries, waits or per-frame formatting.
    if (turn) {
        RENDER_DIAGNOSTIC_ONCE("angled-screen correction: path=late-warp submitted_L=true submitted_R=true");
    } else if (source.canted) {
        RENDER_DIAGNOSTIC_ONCE("angled-screen correction: path=late-warp requested=true "
                               "submitted_L=false submitted_R=false ready={}", cant.Ready());
    } else {
        RENDER_DIAGNOSTIC_ONCE("angled-screen correction: path=late-warp requested=false "
                               "submitted_L=false submitted_R=false");
    }
    shown = {frame, source.taa_frame.space, true};
    shown_poses = source.eye_poses;
    shown_fovs = source.fovs;
    if (turn) {
        // Each eye as it was turned: its own orientation (the parallel eye's turned by the cant)
        // and its located FOV.
        for (u32 e = 0; e < 2; ++e) {
            const XrQuaternionf& a = source.eye_poses[e].orientation;
            const XrQuaternionf& b = source.cant[e];
            shown_poses[e].orientation = {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                                          a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                                          a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
                                          a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
        }
        shown_fovs = source.cant_fovs;
        ++stats.canted;
    }
    shown_rects[0] = {{0, 0},
                      {static_cast<s32>(shown_out[0].width), static_cast<s32>(shown_out[0].height)}};
    shown_rects[1] = {{static_cast<s32>(shown_out[0].width), 0},
                      {static_cast<s32>(shown_out[1].width), static_cast<s32>(shown_out[1].height)}};
    slot_upscaled[slot_index] = scaling;
    slot_taa[slot_index] = taa_on;
    if (taa_on) {
        stats.taa += 1;
        stats.taa_history += taa_used_history ? 1u : 0u;
        stats.taa_moving += taa_used_history && taa_choice.moving ? 1u : 0u;
        stats.taa_head +=
            taa_used_history && taa_choice.history == VrEyeTaa::History::Head ? 1u : 0u;
        taa_parity ^= 1;
        taa_valid = true;
        taa_prev_poses = source.eye_poses;
        taa_prev_views = source.taa_views;
        taa_prev_frame = source.taa_frame;
        taa_prev_size = in;
    }
    slot_index ^= 1;
    ++stats.rendered;
    stats.upscaled += scaling ? 1u : 0u;
    stats.out = out;
    stats.motion += source.motion ? 1u : 0u;
    // The next image now, while the queue lock is held anyway; BeginFrame waits for it.
    AcquireImage();
    FillViews(views);
    return true;
}

bool VrLateWarp::Record(Slot& slot, u32 index, const Source& source, bool scaling,
                        const std::array<vk::Extent2D, 2>& out,
                        const std::array<vk::Extent2D, 2>& shown) {
    const bool taa_on = source.taa > 0.0f && static_cast<bool>(taa_pipeline);
    const bool per_eye = scaling || taa_on;
    const auto& cap = source.capture;
    const auto& s = cap.settings;
    const auto& d = cap.disparity;
    const VrLate::Intrinsics in = VrLate::MakeIntrinsics(
        cap.camera.vfov, cap.camera.aspect, static_cast<float>(cap.size.width),
        static_cast<float>(cap.size.height));
    const s32 width = static_cast<s32>(cap.size.width);
    const s32 height = static_cast<s32>(cap.size.height);

    // ---- pass 1 constants: the V pixels both eyes' scans can read (the crops, a workgroup and
    // the reach beyond them sideways), in whole tiles ----
    const s32 reach = static_cast<s32>(std::ceil(cap.reach_px)) + 72;
    s32 x0 = width, x1 = 0, y0 = height, y1 = 0;
    for (const vk::Rect2D& r : source.crops) {
        x0 = std::min(x0, r.offset.x - reach);
        x1 = std::max(x1, r.offset.x + static_cast<s32>(r.extent.width) + reach);
        y0 = std::min(y0, r.offset.y - 8);
        y1 = std::max(y1, r.offset.y + static_cast<s32>(r.extent.height) + 8);
    }
    x0 = std::max(x0, 0) & ~15;
    y0 = std::max(y0, 0) & ~15;
    x1 = std::min((x1 + 15) & ~15, (width + 15) & ~15);
    y1 = std::min((y1 + 15) & ~15, (height + 15) & ~15);
    ReprojectConstants rc{};
    const auto& rsv = source.reprojection.rsv;
    for (int i = 0; i < 3; ++i) {
        rc.rsv[i][0] = rsv.m[i][0];
        rc.rsv[i][1] = rsv.m[i][1];
        rc.rsv[i][2] = rsv.m[i][2];
    }
    const auto& c = source.reprojection.c;
    rc.c[0] = c.x;
    rc.c[1] = c.y;
    rc.c[2] = c.z;
    // The 1/z edge: the game-rate warp's tau, in disparity px, at the capture's K.
    rc.c[3] = d.k_px > 0.0f ? s.tau_px / d.k_px : s.tau_px / 12.0f;
    rc.intr[0] = in.fx;
    rc.intr[1] = in.fy;
    rc.intr[2] = in.cx;
    rc.intr[3] = in.cy;
    rc.region[0] = x0;
    rc.region[1] = y0;
    rc.region[2] = x1;
    rc.region[3] = y1;
    rc.size[0] = width;
    rc.size[1] = height;
    rc.size[2] = static_cast<s32>(DivCeil(cap.size.width, VrStereo::kTileSize));
    rc.size[3] = static_cast<s32>(DivCeil(cap.size.height, VrStereo::kTileSize));
    rc.disp[0] = d.k_px;
    rc.disp[1] = d.knee_px;
    rc.disp[2] = d.floor_px;
    rc.disp[3] = d.max_px;
    rc.misc[0] = d.snap_px;
    rc.misc[1] = cap.camera.near_z > 0.0f ? 1.0f / cap.camera.near_z : 10.0f;
    rc.misc[2] = VrLate::kStepPx;
    rc.misc[3] = static_cast<float>(VrLate::kMaxSteps);
    const auto& rw = source.world.rsv;
    for (int i = 0; i < 3; ++i) {
        rc.rwv[i][0] = rw.m[i][0];
        rc.rwv[i][1] = rw.m[i][1];
        rc.rwv[i][2] = rw.m[i][2];
    }
    rc.cw[0] = source.world.c.x;
    rc.cw[1] = source.world.c.y;
    rc.cw[2] = source.world.c.z;
    // VR_LATE_DEBUG_BODY=1 (with dibr_debug_holes=1): the hunter's body pixels in the holes' green.
    static const bool debug_body = std::getenv("VR_LATE_DEBUG_BODY") != nullptr;
    rc.cw[3] = static_cast<float>((source.motion ? 1 : 0) |
                                  (source.motion && debug_body ? 2 : 0) | (mask_body ? 4 : 0));
    u8* const slot_uniforms = static_cast<u8*>(uniforms.mapped) + index * uniform_stride;
    std::memcpy(slot_uniforms, &rc, sizeof(rc));
    // late_warp_motion: the capture's texels classified into the hunter's body and the world,
    // once per capture (and body).
    const bool classify = mask_body && classified_id != source.capture_id;
    if (classify) {
        ClassifyConstants cc{};
        cc.intr[0] = in.fx;
        cc.intr[1] = in.fy;
        cc.intr[2] = in.cx;
        cc.intr[3] = in.cy;
        cc.size[0] = width;
        cc.size[1] = height;
        cc.size[2] = static_cast<s32>(std::min(source.body.count, VrLate::kMaxBodyCapsules));
        cc.reach[0] = source.body.reach > 0.0f ? 1.0f / source.body.reach : 3.0e38f;
        cc.reach[1] = cap.item_mask ? 1.0f : 0.0f; // our in-frame items are body
        cc.floor_plane[0] = source.body.floor_n.x;
        cc.floor_plane[1] = source.body.floor_n.y;
        cc.floor_plane[2] = source.body.floor_n.z;
        cc.floor_plane[3] = source.body.floor_d;
        for (u32 i = 0; i < static_cast<u32>(cc.size[2]); ++i) {
            const VrLate::Capsule& k = source.body.capsules[i];
            cc.caps[2 * i][0] = k.a.x;
            cc.caps[2 * i][1] = k.a.y;
            cc.caps[2 * i][2] = k.a.z;
            cc.caps[2 * i][3] = k.radius;
            cc.caps[2 * i + 1][0] = k.b.x;
            cc.caps[2 * i + 1][1] = k.b.y;
            cc.caps[2 * i + 1][2] = k.b.z;
            cc.caps[2 * i + 1][3] = k.behind;
        }
        std::memcpy(slot_uniforms + classify_offset, &cc, sizeof(cc));
    }
    // vignette_in_warp (VrVignetteWarp): the frame's vignettes, blended into each eye by the
    // upscale's last pass, for exactly the eye poses and FOVs this pair is submitted with.
    static bool riposte_shown = false;
    if ((source.vignettes.riposte > .0001f) != riposte_shown) {
        riposte_shown = !riposte_shown;
        LOG_INFO(Render_Vulkan, "VR riposte: the look {} (late warp{})",
                 riposte_shown ? "shows" : "is gone",
                 !scaling                  ? "; NOT drawn: no upscale pass"
                 : !upscale.RiposteReady() ? "; NOT drawn: no riposte variants"
                                           : "");
    }
    // The Kos ritual's vision (kos_visions): drawn by the vignette variants, over the vignettes.
    const bool ritual = source.vignettes.ritual[0] > .0001f || source.vignettes.ritual[1] > .0001f;
    static bool ritual_shown = false;
    if (ritual != ritual_shown) {
        ritual_shown = ritual;
        LOG_INFO(Render_Vulkan, "VR Kos: the ritual's vision {} (late warp{})",
                 ritual ? "shows" : "is gone",
                 !scaling                    ? "; NOT drawn: no upscale pass"
                 : !upscale.VignettesReady() ? "; NOT drawn: no vignette variants"
                                             : "");
    }
    const bool vignettes =
        scaling && upscale.VignettesReady() &&
        (source.vignettes.count > 0 || source.vignettes.health > .0001f ||
         source.vignettes.desaturation > .0001f || source.vignettes.riposte > .0001f || ritual);
    if (vignettes) {
        VrVignetteWarp::Block vb{};
        vb.head = {std::min(source.vignettes.count, VrVignetteWarp::MaxItems), bgra ? 1u : 0u,
                   std::bit_cast<u32>(source.vignettes.health),
                   std::bit_cast<u32>(source.vignettes.desaturation)};
        vb.field = source.vignettes.field;
        vb.riposte = {source.vignettes.riposte, source.vignettes.roar_palette ? 1.0f : 0.0f, 0.0f, 0.0f};
        vb.ritual = source.vignettes.ritual;
        for (u32 e = 0; e < 2; ++e) {
            const XrPosef& pose = source.eye_poses[e];
            const VrLate::Mat3 r = VrLate::FromQuat(
                {pose.orientation.x, pose.orientation.y, pose.orientation.z, pose.orientation.w});
            for (u32 col = 0; col < 3; ++col) {
                vb.eye_rot[3 * e + col] = {r.m[0][col], r.m[1][col], r.m[2][col], 0.0f};
            }
            vb.eye_pos[e] = {pose.position.x, pose.position.y, pose.position.z, 0.0f};
            const XrFovf& f = source.fovs[e];
            vb.tan[e] = {std::tan(f.angleLeft), std::tan(f.angleRight), std::tan(f.angleUp),
                         std::tan(f.angleDown)};
        }
        for (u32 i = 0; i < vb.head[0]; ++i) {
            vb.items[i] = source.vignettes.items[i];
        }
        std::memcpy(slot_uniforms + vignette_offset, &vb, sizeof(vb));
    }
    vmaFlushAllocation(dev.allocator, uniforms.allocation, index * uniform_stride,
                       uniform_stride);

    // ---- pass 2 constants: vr_dibr_warp.comp's, both eyes side by side in `eyes` ----
    VrStereo::WarpPush push{};
    u32 flags = 0;
    if (s.catmull_rom) {
        flags |= VrStereo::FlagCatmullRom;
    }
    if (s.debug_holes) {
        flags |= VrStereo::FlagDebugHoles;
    }
    if (s.debug_hud) {
        flags |= VrStereo::FlagDebugHud;
    }
    if (cap.scene_decode) {
        flags |= VrStereo::FlagDecodeScene;
    }
    if (cap.hud) {
        flags |= VrStereo::FlagHudDiff | (cap.hud_decode ? VrStereo::FlagDecodeHud : 0u);
        if (cap.item_mask) {
            flags |= VrStereo::FlagItemMask;
        }
    }
    if (bgra) {
        flags |= VrStereo::FlagBgra0 | VrStereo::FlagBgra1;
    }
    if (taa_on) {
        flags |= VrStereo::FlagEyeW | (source.taa_follow ? VrStereo::FlagEyeWView : 0u) |
                 (taa_choice.moving ? VrStereo::FlagEyeWMoving : 0u);
    }
    const float hud_depth_units = s.hud_depth_m * cap.camera.units_per_metre;
    u32 max_w = 0, max_h = 0;
    for (u32 e = 0; e < 2; ++e) {
        const vk::Rect2D& r = source.crops[e];
        push.crop[e][0] = r.offset.x;
        push.crop[e][1] = r.offset.y;
        push.crop[e][2] = static_cast<s32>(r.extent.width);
        push.crop[e][3] = static_cast<s32>(r.extent.height);
        // Upscaling or eye_taa: each eye into its own image (the upscaler's per-eye clamp), else
        // side by side into `eyes`.
        push.dst[e][0] = e == 0 || per_eye ? 0 : static_cast<s32>(source.crops[0].extent.width);
        push.dst[e][1] = 0;
        push.dst[e][2] = VrStereo::HudShiftPx(d.k_px, hud_depth_units, static_cast<int>(e));
        max_w = std::max(max_w, r.extent.width);
        max_h = std::max(max_h, r.extent.height);
    }
    push.src_size[0] = width;
    push.src_size[1] = height;
    push.tau = s.tau_px;
    push.reach = cap.reach_px;
    push.hud_thresh = s.hud_threshold;
    push.gamma = 1.0f;
    push.flags = flags;
    push.first_eye = 0;
    push.knee_px = d.knee_px;
    push.knee_r = d.floor_px > d.knee_px ? d.floor_px - d.knee_px : 0.0f;
    push.k_px = d.k_px;
    // FlagEyeW (LATE_WARP has no depth buffer): eye 1's first column in eye_w.
    push.depth_base1 = taa_on ? source.crops[0].extent.width : 0u;
    // late_warp_edge_blend: depth edges whose sides move apart by less than the threshold between
    // the capture and V blended rather than the nearest texel (off while the world moves).
    push.edge_k = VrLate::EdgeBlendScale(source.edge_blend_px, source.motion, source.reprojection,
                                         in, static_cast<float>(width),
                                         static_cast<float>(height));
    if (source.edge_blend_px != edge_blend_logged) {
        edge_blend_logged = source.edge_blend_px;
        LOG_INFO(Render_Vulkan,
                 "VR late warp: depth-edge colour {} (late_warp_edge_blend={}){}",
                 source.edge_blend_px > 0.0f ? "blended below the parallax threshold"
                                             : "the nearest texel",
                 source.edge_blend_px,
                 source.edge_blend_px > 0.0f
                     ? fmt::format("; this warp: {:.2f} px per unit of 1/z (motion {})",
                                   VrLate::ParallaxPerInverseDepth(source.reprojection, in,
                                                                   static_cast<float>(width),
                                                                   static_cast<float>(height)),
                                   source.motion ? "on: off for it" : "off")
                     : std::string{});
    }

    // ---- commands ----
    const vk::CommandBuffer cmd = slot.cmd;
    if (cmd.reset() != vk::Result::eSuccess ||
        cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}) !=
            vk::Result::eSuccess) {
        Disable("command buffer begin");
        return false;
    }
    const u32 q0 = index * QueriesPerSlot;
    if (query_pool) {
        cmd.resetQueryPool(query_pool, q0, QueriesPerSlot);
        cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eTopOfPipe, query_pool, q0);
    }
    using S = vk::PipelineStageFlagBits2;
    using A = vk::AccessFlagBits2;
    using L = vk::ImageLayout;
    // V's images: overwritten (after our previous frame's warp read them). New ones are cleared
    // once, so columns no workgroup writes read as sky; afterwards they keep their contents (from
    // the layout the previous frame left them in: every recorded frame is submitted, a failure
    // turns the late warp off), so a column this frame's pass 1 skips still reads as before.
    const bool fresh = !q_map_cleared;
    const L kept = fresh ? L::eUndefined : L::eShaderReadOnlyOptimal;
    std::array<vk::ImageMemoryBarrier2, 7> pre{
        Barrier(q_map.image, kept, fresh ? L::eTransferDstOptimal : L::eGeneral,
                S::eComputeShader, A::eNone, fresh ? S::eClear : S::eComputeShader,
                fresh ? A::eTransferWrite : A::eShaderStorageWrite),
        Barrier(v_disp.image, kept, fresh ? L::eTransferDstOptimal : L::eGeneral,
                S::eComputeShader, A::eNone, fresh ? S::eClear : S::eComputeShader,
                fresh ? A::eTransferWrite : A::eShaderStorageWrite),
        Barrier(v_tiles.image, kept, fresh ? L::eTransferDstOptimal : L::eGeneral,
                S::eComputeShader, A::eNone, fresh ? S::eClear : S::eComputeShader,
                fresh ? A::eTransferWrite : A::eShaderStorageWrite),
        // Both eyes: the previous frame's copy out of it is done.
        Barrier(eyes.image, L::eUndefined, L::eGeneral, S::eCopy, A::eNone, S::eComputeShader,
                A::eShaderStorageWrite),
        // Upscaling: each eye as warped (the previous frame's upscale read them).
        Barrier(eye_src[0].image, L::eUndefined, L::eGeneral, S::eComputeShader, A::eNone,
                S::eComputeShader, A::eShaderStorageWrite),
        Barrier(eye_src[1].image, L::eUndefined, L::eGeneral, S::eComputeShader, A::eNone,
                S::eComputeShader, A::eShaderStorageWrite),
        // The eyes' 1/z (eye_taa): the previous frame's TAA read it.
        Barrier(eye_w.image, L::eUndefined, L::eGeneral, S::eComputeShader, A::eNone,
                S::eComputeShader, A::eShaderStorageWrite),
    };
    if (!per_eye) {
        pre[4] = pre[6];
    }
    cmd.pipelineBarrier2(
        {.imageMemoryBarrierCount = per_eye ? 7u : 5u, .pImageMemoryBarriers = pre.data()});
    if (taa_on) {
        // The histories: the one this warp writes (read two warps ago) and the one it reads
        // (written by the last warp); new ones from UNDEFINED once.
        const u32 w = taa_parity;
        const L from = taa_hist_ready ? L::eGeneral : L::eUndefined;
        std::array<vk::ImageMemoryBarrier2, 4> hist{};
        for (u32 e = 0; e < 2; ++e) {
            hist[2 * e] = Barrier(taa_hist[e][w].image, from, L::eGeneral, S::eComputeShader,
                                  A::eNone, S::eComputeShader, A::eShaderStorageWrite);
            hist[2 * e + 1] = Barrier(taa_hist[e][w ^ 1].image, from, L::eGeneral,
                                      S::eComputeShader, A::eShaderStorageWrite,
                                      S::eComputeShader, A::eShaderSampledRead);
        }
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 4, .pImageMemoryBarriers = hist.data()});
        if (!taa_hist_ready) {
            taa_valid = false; // just created: nothing to blend
            taa_hist_ready = true;
        }
    }
    if (fresh) {
        const vk::ClearColorValue zero{.float32 = std::array{0.0f, 0.0f, 0.0f, 0.0f}};
        for (const Image* image : {&q_map, &v_disp, &v_tiles}) {
            cmd.clearColorImage(image->image, L::eTransferDstOptimal, zero, ColorRange);
        }
        std::array<vk::ImageMemoryBarrier2, 3> cleared{};
        const std::array<vk::Image, 3> images{q_map.image, v_disp.image, v_tiles.image};
        for (u32 i = 0; i < 3; ++i) {
            cleared[i] = Barrier(images[i], L::eTransferDstOptimal, L::eGeneral, S::eClear,
                                 A::eTransferWrite, S::eComputeShader,
                                 A::eShaderStorageWrite | A::eShaderStorageRead);
        }
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 3, .pImageMemoryBarriers = cleared.data()});
        q_map_cleared = true;
    }

    // late_warp_motion: classify the capture's texels (body / world) once per capture. Its two
    // images stay in GENERAL; the barrier orders this after every earlier submission's reads.
    const bool layers = mask_body && signed_w.image && layer_tiles.image;
    if (mask_body && !layers_ready) {
        const std::array<vk::ImageMemoryBarrier2, 2> init{
            Barrier(signed_w.image, L::eUndefined, L::eGeneral, S::eComputeShader, A::eNone,
                    S::eComputeShader, A::eShaderStorageWrite),
            Barrier(layer_tiles.image, L::eUndefined, L::eGeneral, S::eComputeShader, A::eNone,
                    S::eComputeShader, A::eShaderStorageWrite),
        };
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 2, .pImageMemoryBarriers = init.data()});
        layers_ready = true;
    }
    if (classify) {
        const vk::MemoryBarrier2 before{
            .srcStageMask = S::eComputeShader,
            .srcAccessMask = A::eNone,
            .dstStageMask = S::eComputeShader,
            .dstAccessMask = A::eShaderStorageWrite,
        };
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &before});
        const std::array<vk::DescriptorImageInfo, 4> images{{
            {.imageView = cap.inverse_depth, .imageLayout = L::eShaderReadOnlyOptimal},
            {.imageView = signed_w.view, .imageLayout = L::eGeneral},
            {.imageView = layer_tiles.view, .imageLayout = L::eGeneral},
            // No item mask: S's 1/z stands in (not read).
            {.imageView = cap.item_mask ? cap.item_mask : cap.inverse_depth,
             .imageLayout = L::eShaderReadOnlyOptimal},
        }};
        const vk::DescriptorBufferInfo ubo{
            .buffer = uniforms.buffer,
            .offset = index * uniform_stride + classify_offset,
            .range = sizeof(ClassifyConstants),
        };
        std::array<vk::WriteDescriptorSet, 5> writes{};
        for (u32 i = 0; i < 3; ++i) {
            writes[i] = {
                .dstBinding = i,
                .descriptorCount = 1,
                .descriptorType =
                    i == 0 ? vk::DescriptorType::eSampledImage : vk::DescriptorType::eStorageImage,
                .pImageInfo = &images[i],
            };
        }
        writes[3] = {
            .dstBinding = 3,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eUniformBuffer,
            .pBufferInfo = &ubo,
        };
        writes[4] = {
            .dstBinding = 4,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eSampledImage,
            .pImageInfo = &images[3],
        };
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, classify_pipeline);
        cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, classify_layout, 0, writes);
        cmd.dispatch(DivCeil(cap.size.width, 16), DivCeil(cap.size.height, 16), 1);
        const vk::MemoryBarrier2 after{
            .srcStageMask = S::eComputeShader,
            .srcAccessMask = A::eShaderStorageWrite,
            .dstStageMask = S::eComputeShader,
            .dstAccessMask = A::eShaderSampledRead,
        };
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &after});
        classified_id = source.capture_id;
        ++stats.classified;
    }
    slot_classified[index] = classify;
    if (query_pool) {
        cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eComputeShader, query_pool, q0 + 1);
    }

    // Pass 1.
    {
        // Without motion or TAA body masking the capture's images stand in (not read as layers).
        const std::array<vk::DescriptorImageInfo, 7> images{{
            {.imageView = cap.inverse_depth, .imageLayout = L::eShaderReadOnlyOptimal},
            {.imageView = cap.tiles, .imageLayout = L::eShaderReadOnlyOptimal},
            {.imageView = q_map.view, .imageLayout = L::eGeneral},
            {.imageView = v_disp.view, .imageLayout = L::eGeneral},
            {.imageView = v_tiles.view, .imageLayout = L::eGeneral},
            layers ? vk::DescriptorImageInfo{.imageView = signed_w.view,
                                             .imageLayout = L::eGeneral}
                   : vk::DescriptorImageInfo{.imageView = cap.inverse_depth,
                                             .imageLayout = L::eShaderReadOnlyOptimal},
            layers ? vk::DescriptorImageInfo{.imageView = layer_tiles.view,
                                             .imageLayout = L::eGeneral}
                   : vk::DescriptorImageInfo{.imageView = cap.tiles,
                                             .imageLayout = L::eShaderReadOnlyOptimal},
        }};
        const vk::DescriptorBufferInfo ubo{
            .buffer = uniforms.buffer,
            .offset = index * uniform_stride,
            .range = sizeof(ReprojectConstants),
        };
        std::array<vk::WriteDescriptorSet, 8> writes{};
        const std::array<u32, 7> image_bindings{0, 1, 2, 3, 4, 6, 7};
        for (u32 i = 0; i < 7; ++i) {
            const u32 b = image_bindings[i];
            writes[i] = {
                .dstBinding = b,
                .descriptorCount = 1,
                .descriptorType = b >= 2 && b <= 4 ? vk::DescriptorType::eStorageImage
                                                   : vk::DescriptorType::eSampledImage,
                .pImageInfo = &images[i],
            };
        }
        writes[7] = {
            .dstBinding = 5,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eUniformBuffer,
            .pBufferInfo = &ubo,
        };
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, reproject_pipeline);
        cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, reproject_layout, 0, writes);
        cmd.dispatch(static_cast<u32>(x1 - x0) / 16, static_cast<u32>(y1 - y0) / 16, 1);
    }
    if (query_pool) {
        cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eComputeShader, query_pool, q0 + 2);
    }
    std::array<vk::ImageMemoryBarrier2, 3> mid{};
    const std::array<vk::Image, 3> v_images{q_map.image, v_disp.image, v_tiles.image};
    for (u32 i = 0; i < 3; ++i) {
        mid[i] = Barrier(v_images[i], L::eGeneral, L::eShaderReadOnlyOptimal, S::eComputeShader,
                         A::eShaderStorageWrite, S::eComputeShader, A::eShaderSampledRead);
    }
    cmd.pipelineBarrier2({.imageMemoryBarrierCount = 3, .pImageMemoryBarriers = mid.data()});

    // Pass 2.
    {
        const vk::ImageView hud_view = cap.hud ? cap.hud : cap.scene;
        const vk::ImageView mask_view = cap.item_mask ? cap.item_mask : cap.scene;
        const std::array<vk::DescriptorImageInfo, 10> images{{
            {.imageView = v_disp.view, .imageLayout = L::eShaderReadOnlyOptimal},
            {.imageView = v_tiles.view, .imageLayout = L::eShaderReadOnlyOptimal},
            {.imageView = cap.scene, .imageLayout = L::eShaderReadOnlyOptimal},
            {.imageView = hud_view, .imageLayout = L::eShaderReadOnlyOptimal},
            {.imageView = per_eye ? eye_src[0].view : eyes.view, .imageLayout = L::eGeneral},
            {.imageView = per_eye ? eye_src[1].view : eyes.view, .imageLayout = L::eGeneral},
            {.imageView = mask_view, .imageLayout = L::eShaderReadOnlyOptimal},
            {.imageView = q_map.view, .imageLayout = L::eShaderReadOnlyOptimal},
            {.imageView = cap.inverse_depth, .imageLayout = L::eShaderReadOnlyOptimal},
            {.imageView = eye_w.view, .imageLayout = L::eGeneral},
        }};
        const vk::DescriptorBufferInfo depth{
            .buffer = dummy.buffer,
            .offset = 0,
            .range = VK_WHOLE_SIZE,
        };
        std::array<vk::WriteDescriptorSet, 11> writes{};
        const std::array<u32, 10> image_bindings{0, 1, 2, 3, 4, 5, 7, 8, 9, 10};
        for (u32 i = 0; i < 10; ++i) {
            const u32 b = image_bindings[i];
            writes[i] = {
                .dstBinding = b,
                .descriptorCount = 1,
                .descriptorType = b == 4 || b == 5 || b == 10 ? vk::DescriptorType::eStorageImage
                                                              : vk::DescriptorType::eSampledImage,
                .pImageInfo = &images[i],
            };
        }
        writes[10] = {
            .dstBinding = 6,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .pBufferInfo = &depth,
        };
        const bool once = source.fetch_once && static_cast<bool>(warp_pipeline_once);
        stats.fetch_once += once ? 1u : 0u;
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, once ? warp_pipeline_once : warp_pipeline);
        cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, warp_layout, 0, writes);
        ScratchPush::Invalidate();
        cmd.pushConstants(warp_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push), &push);
        cmd.dispatch(DivCeil(max_w, static_cast<u32>(VrStereo::kWarpGroupWidth)),
                     DivCeil(max_h, static_cast<u32>(VrStereo::kWarpGroupRows)), 2);
    }
    if (query_pool) {
        cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eComputeShader, query_pool, q0 + 3);
    }
    if (per_eye) {
        const std::array<vk::ImageMemoryBarrier2, 3> warped{
            Barrier(eye_src[0].image, L::eGeneral, L::eGeneral, S::eComputeShader,
                    A::eShaderStorageWrite, S::eComputeShader, A::eShaderSampledRead),
            Barrier(eye_src[1].image, L::eGeneral, L::eGeneral, S::eComputeShader,
                    A::eShaderStorageWrite, S::eComputeShader, A::eShaderSampledRead),
            Barrier(eye_w.image, L::eGeneral, L::eGeneral, S::eComputeShader,
                    A::eShaderStorageWrite, S::eComputeShader, A::eShaderSampledRead),
        };
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = taa_on ? 3u : 2u,
                              .pImageMemoryBarriers = warped.data()});
    }
    // eye_taa: each eye blended with history moved by head AND game-camera motion.
    taa_used_history = false;
    if (taa_on) {
        static const bool taa_debug = std::getenv("VR_TAA_DEBUG") != nullptr;
        const u32 w = taa_parity;
        const float mpu = cap.camera.units_per_metre > 0.0f ? 1.0f / cap.camera.units_per_metre
                                                            : 1.0f;
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, taa_pipeline);
        for (u32 e = 0; e < 2; ++e) {
            const vk::Rect2D& r = source.crops[e];
            const std::array<float, 4> intr{in.fx, in.fy, in.cx - static_cast<float>(r.offset.x),
                                            in.cy - static_cast<float>(r.offset.y)};
            const bool history = taa_valid && taa_choice.history != VrEyeTaa::History::None &&
                                 taa_prev_size[e] == r.extent &&
                                 std::abs(taa_prev_intr[e][0] - intr[0]) <= 1e-3f * intr[0] &&
                                 std::abs(taa_prev_intr[e][1] - intr[1]) <= 1e-3f * intr[1];
            taa_used_history = taa_used_history || history;
            TaaPush tp{};
            VrEyeTaa::Rigid rigid{};
            if (taa_choice.history == VrEyeTaa::History::World) {
                rigid = VrEyeTaa::Between(taa_prev_views[e], source.taa_views[e]);
            } else {
                // The tracked eye poses (the original eye TAA): the world stood still.
                const auto rot = [](const XrQuaternionf& q) {
                    return VrEyeTaa::Rotation(q.x, q.y, q.z, q.w);
                };
                const XrVector3f& pc = source.eye_poses[e].position;
                const XrVector3f& pp = taa_prev_poses[e].position;
                rigid = VrEyeTaa::Between(rot(taa_prev_poses[e].orientation), {pp.x, pp.y, pp.z},
                                          rot(source.eye_poses[e].orientation), {pc.x, pc.y, pc.z});
            }
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) {
                    tp.m[i][j] = rigid.m[i][j];
                }
                tp.t[i] = rigid.t[i];
            }
            tp.m[0][3] = std::clamp(1.0f - source.taa, 0.05f, 1.0f);
            tp.m[1][3] = mpu;
            tp.m[2][3] = source.taa_gate_px;
            tp.t[3] = source.taa_edge_cap;
            for (int i = 0; i < 4; ++i) {
                tp.intr[i] = intr[i];
                tp.intr_p[i] = taa_prev_intr[e][i];
            }
            tp.size[0] = static_cast<s32>(r.extent.width);
            tp.size[1] = static_cast<s32>(r.extent.height);
            tp.size[2] = static_cast<s32>(std::max(taa_prev_size[e].width, 1u));
            tp.size[3] = static_cast<s32>(std::max(taa_prev_size[e].height, 1u));
            tp.misc[0] = e == 0 ? 0 : static_cast<s32>(source.crops[0].extent.width);
            tp.misc[1] = e == 0 ? 0 : static_cast<s32>(out[0].width);
            tp.misc[2] = 0;
            tp.misc[3] = (history ? TaaHistory : 0) | (scaling ? 0 : TaaWrite8) |
                         (taa_debug ? TaaDebug : 0) | (taa_choice.moving ? TaaMoving : 0);
            const std::array<vk::DescriptorImageInfo, 5> images{{
                {.imageView = eye_src[e].view, .imageLayout = L::eGeneral},
                {.imageView = taa_hist[e][w ^ 1].view, .imageLayout = L::eGeneral},
                {.imageView = eye_w.view, .imageLayout = L::eGeneral},
                {.imageView = taa_hist[e][w].view, .imageLayout = L::eGeneral},
                {.imageView = eyes.view, .imageLayout = L::eGeneral},
            }};
            std::array<vk::WriteDescriptorSet, 5> writes{};
            for (u32 i = 0; i < 5; ++i) {
                writes[i] = {
                    .dstBinding = i,
                    .descriptorCount = 1,
                    .descriptorType =
                        i >= 3 ? vk::DescriptorType::eStorageImage : vk::DescriptorType::eSampledImage,
                    .pImageInfo = &images[i],
                };
            }
            cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, taa_layout, 0, writes);
            ScratchPush::Invalidate();
            cmd.pushConstants(taa_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(tp), &tp);
            cmd.dispatch(DivCeil(r.extent.width, 8), DivCeil(r.extent.height, 8), 1);
            taa_prev_intr[e] = intr;
        }
        if (scaling) {
            const std::array<vk::ImageMemoryBarrier2, 2> blended{
                Barrier(taa_hist[0][w].image, L::eGeneral, L::eGeneral, S::eComputeShader,
                        A::eShaderStorageWrite, S::eComputeShader, A::eShaderSampledRead),
                Barrier(taa_hist[1][w].image, L::eGeneral, L::eGeneral, S::eComputeShader,
                        A::eShaderStorageWrite, S::eComputeShader, A::eShaderSampledRead),
            };
            cmd.pipelineBarrier2(
                {.imageMemoryBarrierCount = 2, .pImageMemoryBarriers = blended.data()});
        }
    }
    if (query_pool) {
        cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eComputeShader, query_pool, q0 + 4);
    }
    // eye_upscale / eye_sharpen: both eyes enlarged and sharpened into `eyes`.
    if (scaling) {
        const std::array<VrEyeUpscale::Source, 2> sources{{
            {taa_on ? taa_hist[0][taa_parity].view : eye_src[0].view, source.crops[0].extent},
            {taa_on ? taa_hist[1][taa_parity].view : eye_src[1].view, source.crops[1].extent},
        }};
        const std::array<VrEyeUpscale::Target, 2> targets{{
            {eyes.image, eyes.view, {0, 0}, out[0]},
            {eyes.image, eyes.view, {static_cast<s32>(out[0].width), 0}, out[1]},
        }};
        const VrEyeUpscale::Vignettes vig{
            .buffer = uniforms.buffer,
            .offset = index * uniform_stride + vignette_offset,
            .range = sizeof(VrVignetteWarp::Block),
            .riposte = source.vignettes.riposte,
        };
        const bool recorded =
            upscale.Record(cmd, sources, L::eGeneral, targets, source.sharpen,
                           vignettes ? &vig : nullptr, source.color, bgra, s.gamma);
        stats.vignettes += recorded && vignettes ? 1u : 0u;
    }
    // The next frame's vignettes can come here (DrawOverlay routes them by this).
    vignettes_possible = scaling && upscale.VignettesReady();
    if (query_pool) {
        cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eComputeShader, query_pool, q0 + 5);
    }

    // Canted displays: each parallel eye turned into its own view (VrEyeCant), into eyes_cant,
    // which then goes to the swapchain in its place.
    const bool turn = source.canted && cant.Ready() && eyes_cant.image;
    const Image& final_eyes = turn ? eyes_cant : eyes;
    if (turn) {
        const std::array<vk::ImageMemoryBarrier2, 2> to_turn{
            Barrier(eyes.image, L::eGeneral, L::eGeneral, S::eComputeShader,
                    A::eShaderStorageWrite, S::eComputeShader, A::eShaderStorageRead),
            Barrier(eyes_cant.image, L::eUndefined, L::eGeneral, S::eCopy, A::eNone,
                    S::eComputeShader, A::eShaderStorageWrite),
        };
        cmd.pipelineBarrier2(
            {.imageMemoryBarrierCount = 2, .pImageMemoryBarriers = to_turn.data()});
        for (u32 e = 0; e < 2; ++e) {
            cant.Record(cmd, {eyes.view,
                              {{e == 0 ? 0 : static_cast<s32>(out[0].width), 0}, out[e]},
                              source.fovs[e],
                              eyes_cant.view,
                              {{e == 0 ? 0 : static_cast<s32>(shown[0].width), 0}, shown[e]},
                              source.cant_fovs[e],
                              source.cant[e]});
        }
    }

    // Into the swapchain image (the compositor is done with it: xrWaitSwapchainImage).
    const vk::Image target = swapchain_images[image_index];
    const std::array<vk::ImageMemoryBarrier2, 2> to_copy{
        Barrier(final_eyes.image, L::eGeneral, L::eTransferSrcOptimal, S::eComputeShader,
                A::eShaderStorageWrite, S::eCopy, A::eTransferRead),
        Barrier(target, L::eUndefined, L::eTransferDstOptimal, S::eNone, A::eNone, S::eCopy,
                A::eTransferWrite),
    };
    cmd.pipelineBarrier2({.imageMemoryBarrierCount = 2, .pImageMemoryBarriers = to_copy.data()});
    if (mirror && final_eyes.typed == vk_format) {
        // Left-handed play: each eye flipped within its own rect by one blit of the same format
        // (exact: sRGB decoded and encoded again), at the cost of the copy it replaces.
        for (u32 e = 0; e < 2; ++e) {
            const s32 x0 = e == 0 ? 0 : static_cast<s32>(shown[0].width);
            const s32 w = static_cast<s32>(shown[e].width);
            const s32 h = static_cast<s32>(shown[e].height);
            const vk::ImageBlit blit{
                .srcSubresource = ColorLayers,
                .srcOffsets = std::array{vk::Offset3D{x0, 0, 0}, vk::Offset3D{x0 + w, h, 1}},
                .dstSubresource = ColorLayers,
                .dstOffsets = std::array{vk::Offset3D{x0 + w, 0, 0}, vk::Offset3D{x0, h, 1}},
            };
            cmd.blitImage(final_eyes.image, L::eTransferSrcOptimal, target, L::eTransferDstOptimal,
                          blit, vk::Filter::eNearest);
        }
    } else {
        const vk::ImageCopy region{
            .srcSubresource = ColorLayers,
            .srcOffset = {0, 0, 0},
            .dstSubresource = ColorLayers,
            .dstOffset = {0, 0, 0},
            .extent = {final_eyes.extent.width, final_eyes.extent.height, 1},
        };
        cmd.copyImage(final_eyes.image, L::eTransferSrcOptimal, target, L::eTransferDstOptimal,
                      region);
    }
    if (stamp_writer) {
        for (u32 e = 0; e < 2; ++e) {
            const XrRect2Di rect{
                {e == 0 ? 0 : static_cast<s32>(shown[0].width), 0},
                {static_cast<s32>(shown[e].width), static_cast<s32>(shown[e].height)}};
            stamp_writer(cmd, target, rect, source.stamp);
        }
    }
    // XR_KHR_vulkan_enable: released in COLOR_ATTACHMENT_OPTIMAL.
    const vk::ImageMemoryBarrier2 to_release =
        Barrier(target, L::eTransferDstOptimal, L::eColorAttachmentOptimal, S::eAllTransfer,
                A::eTransferWrite, S::eColorAttachmentOutput, A::eColorAttachmentRead);
    cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_release});
    if (query_pool) {
        cmd.writeTimestamp2(vk::PipelineStageFlagBits2::eBottomOfPipe, query_pool, q0 + 6);
    }
    if (cmd.end() != vk::Result::eSuccess) {
        Disable("command buffer end");
        return false;
    }
    return true;
}

// ---- The native turn warp (vr_native_turn.h) ----
namespace {
constexpr auto TurnStage = vk::ShaderStageFlagBits::eFragment;
// Match vr_native_body.comp. One tile in each direction must cover the growth radius.
constexpr u32 NativeMaskTile = 16;
constexpr float NativeMaskGrowth = 12.0f;
static_assert(NativeMaskGrowth == 12 && NativeMaskTile == 16);
struct NativePush {
    float m[3][4];
    float tan[4];
    float crop[4];
    s32 dims[4];
    float body[4];
    std::array<s32, 4> rect;
};
static_assert(sizeof(NativePush) == 128);
struct NativeBodyPush {
    float tan[4];
    float crop[4];
    s32 dims[4];
    float body[4];
    std::array<s32, 4> rect;
};
static_assert(sizeof(NativeBodyPush) == 80);
struct NativeBody {
    float floor_plane[4];
    s32 count[4]; // capsules, boxes
    float caps[16][4];
    float boxes[16][4]; // 4 boxes: centre, then M^-1's rows
};
static_assert(sizeof(NativeBody) == 544);
constexpr vk::DeviceSize NativeBodyStride = 1024; // >= minUniformBufferOffsetAlignment (256 max)
} // namespace

// Both output paths use a raw UNORM colour attachment. Only its owner differs.
bool VrLateWarp::CreateTurnGraphicsPipelines(std::stop_token stop) {
    if (stop.stop_requested())
        return false;
    const auto vertex_shader =
        TryCompile(HostShaders::FS_TRI_VERT, vk::ShaderStageFlagBits::eVertex, dev.device);
    if (!vertex_shader)
        return false;
    SCOPE_EXIT { dev.device.destroyShaderModule(vertex_shader); };
    if (stop.stop_requested())
        return false;
    const auto fragment_shader =
        TryCompile(HostShaders::VR_NATIVE_TURN_FRAG, TurnStage, dev.device);
    if (!fragment_shader)
        return false;
    SCOPE_EXIT { dev.device.destroyShaderModule(fragment_shader); };
    if (stop.stop_requested())
        return false;
    constexpr vk::Format format = vk::Format::eR8G8B8A8Unorm;
    // Specialize away the second projection on parallel headsets.
    VkBool32 enable = VK_FALSE;
    const vk::SpecializationMapEntry entry{0, 0, sizeof(enable)};
    const vk::SpecializationInfo spec{1, &entry, sizeof(enable), &enable};
    const std::array stages{
        vk::PipelineShaderStageCreateInfo{
            .stage = vk::ShaderStageFlagBits::eVertex, .module = vertex_shader, .pName = "main"},
        vk::PipelineShaderStageCreateInfo{.stage = vk::ShaderStageFlagBits::eFragment,
                                          .module = fragment_shader,
                                          .pName = "main",
                                          .pSpecializationInfo = &spec}};
    const vk::PipelineVertexInputStateCreateInfo vertex{};
    const vk::PipelineInputAssemblyStateCreateInfo assembly{
        .topology = vk::PrimitiveTopology::eTriangleList};
    const vk::PipelineViewportStateCreateInfo viewport{.viewportCount = 1, .scissorCount = 1};
    const vk::PipelineRasterizationStateCreateInfo raster{.polygonMode = vk::PolygonMode::eFill,
                                                          .cullMode = vk::CullModeFlagBits::eNone,
                                                          .frontFace =
                                                              vk::FrontFace::eCounterClockwise,
                                                          .lineWidth = 1};
    const vk::PipelineMultisampleStateCreateInfo msaa{.rasterizationSamples =
                                                          vk::SampleCountFlagBits::e1};
    const vk::PipelineColorBlendAttachmentState attachment{
        .colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                          vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA};
    const vk::PipelineColorBlendStateCreateInfo blend{.attachmentCount = 1,
                                                      .pAttachments = &attachment};
    const std::array states{vk::DynamicState::eViewport, vk::DynamicState::eScissor};
    const vk::PipelineDynamicStateCreateInfo dynamic{.dynamicStateCount = 2,
                                                     .pDynamicStates = states.data()};
    const vk::PipelineRenderingCreateInfo rendering{.colorAttachmentCount = 1,
                                                    .pColorAttachmentFormats = &format};
    const vk::GraphicsPipelineCreateInfo info{
        .pNext = &rendering,
        .stageCount = 2,
        .pStages = stages.data(),
        .pVertexInputState = &vertex,
        .pInputAssemblyState = &assembly,
        .pViewportState = &viewport,
        .pRasterizationState = &raster,
        .pMultisampleState = &msaa,
        .pColorBlendState = &blend,
        .pDynamicState = &dynamic,
        .layout = native_layout};
    auto [result, parallel] = dev.device.createGraphicsPipeline({}, info);
    if (result == vk::Result::eSuccess) {
        native_pipeline = parallel;
        if (stop.stop_requested())
            return false;
        enable = VK_TRUE;
        auto [status, canted] = dev.device.createGraphicsPipeline({}, info);
        if (status == vk::Result::eSuccess) {
            native_canted_pipeline = canted;
        } else {
            LOG_WARNING(Render_Vulkan, "VR native turn: canted pipeline unavailable, using corrected pairs");
        }
    }
    return bool(native_pipeline);
}

bool VrLateWarp::CreateNativePipeline(std::stop_token stop) {
    auto [sampler_result, sampler] = dev.device.createSampler({
        .magFilter = vk::Filter::eLinear,
        .minFilter = vk::Filter::eLinear,
        .mipmapMode = vk::SamplerMipmapMode::eNearest,
        .addressModeU = vk::SamplerAddressMode::eClampToEdge,
        .addressModeV = vk::SamplerAddressMode::eClampToEdge,
        .addressModeW = vk::SamplerAddressMode::eClampToEdge,
        .maxLod = 0.0f,
    });
    if (sampler_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "VR native turn: sampler failed");
        return false;
    }
    native_sampler = sampler;
    const std::array<vk::DescriptorSetLayoutBinding, 3> bindings{{
        {0, vk::DescriptorType::eCombinedImageSampler, 1, TurnStage, &native_sampler},
        {1, vk::DescriptorType::eSampledImage, 1, TurnStage},
        {3, vk::DescriptorType::eCombinedImageSampler, 1, TurnStage, &native_sampler},
    }};
    {
        // Host-visible and mapped: written before each record (the slot's fence passed).
        const VkBufferCreateInfo info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                      .size = 4 * NativeBodyStride,
                                      .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT};
        const VmaAllocationCreateInfo alloc{
            .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                     VMA_ALLOCATION_CREATE_MAPPED_BIT,
            .usage = VMA_MEMORY_USAGE_AUTO};
        VkBuffer handle{};
        VmaAllocationInfo alloc_info{};
        if (vmaCreateBuffer(dev.allocator, &info, &alloc, &handle, &native_uniforms.allocation,
                            &alloc_info) != VK_SUCCESS) {
            LOG_ERROR(Render_Vulkan, "VR native turn: uniform buffer failed");
            return false;
        }
        native_uniforms.buffer = vk::Buffer{handle};
        native_uniforms.mapped = alloc_info.pMappedData;
        if (!native_uniforms.mapped)
            return false;
    }
    auto [set_result, set_layout] = dev.device.createDescriptorSetLayout(
        {.flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
         .bindingCount = static_cast<u32>(bindings.size()),
         .pBindings = bindings.data()});
    if (set_result != vk::Result::eSuccess) {
        return false;
    }
    native_set_layout = set_layout;
    const vk::PushConstantRange push{TurnStage, 0, sizeof(NativePush)};
    auto [layout_result, layout] = dev.device.createPipelineLayout({
        .setLayoutCount = 1,
        .pSetLayouts = &native_set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    });
    if (layout_result != vk::Result::eSuccess) {
        return false;
    }
    native_layout = layout;
    if (!CreateTurnGraphicsPipelines(stop)) {
        if (!stop.stop_requested())
            LOG_WARNING(Render_Vulkan, "VR native turn: graphics pipeline unavailable");
        return false;
    }
    if (stop.stop_requested())
        return false;
    {
        const std::array<vk::DescriptorSetLayoutBinding, 4> body_bindings{{
            {0, vk::DescriptorType::eSampledImage, 1, vk::ShaderStageFlagBits::eCompute},
            {1, vk::DescriptorType::eSampledImage, 1, vk::ShaderStageFlagBits::eCompute},
            {2, vk::DescriptorType::eStorageImage, 1, vk::ShaderStageFlagBits::eCompute},
            {3, vk::DescriptorType::eUniformBuffer, 1, vk::ShaderStageFlagBits::eCompute},
        }};
        auto [bs_result, bs_layout] = dev.device.createDescriptorSetLayout(
            {.flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
             .bindingCount = static_cast<u32>(body_bindings.size()),
             .pBindings = body_bindings.data()});
        if (bs_result != vk::Result::eSuccess) {
            return false;
        }
        body_set_layout = bs_layout;
        const vk::PushConstantRange body_push{vk::ShaderStageFlagBits::eCompute, 0,
                                              sizeof(NativeBodyPush)};
        auto [bl_result, bl_layout] = dev.device.createPipelineLayout({
            .setLayoutCount = 1,
            .pSetLayouts = &body_set_layout,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &body_push,
        });
        if (bl_result != vk::Result::eSuccess) {
            return false;
        }
        body_layout = bl_layout;
        if (stop.stop_requested())
            return false;
        const auto body_module = TryCompile(HostShaders::VR_NATIVE_BODY_COMP,
                                            vk::ShaderStageFlagBits::eCompute, dev.device);
        if (!body_module) {
            LOG_ERROR(Render_Vulkan, "VR native turn: vr_native_body.comp failed to compile");
            return false;
        }
        SCOPE_EXIT { dev.device.destroyShaderModule(body_module); };
        // The two passes share a layout but have very different register and
        // workgroup memory needs. Specialize once, outside the frame loop.
        constexpr vk::SpecializationMapEntry entry{0, 0, sizeof(u32)};
        for (u32 pass = 0; pass < body_pipelines.size(); ++pass) {
            if (stop.stop_requested())
                return false;
            const vk::SpecializationInfo spec{1, &entry, sizeof(pass), &pass};
            auto [result, pipeline] = dev.device.createComputePipeline(
                {}, {.stage = {.stage = vk::ShaderStageFlagBits::eCompute,
                               .module = body_module,
                               .pName = "main",
                               .pSpecializationInfo = &spec},
                     .layout = body_layout});
            if (result != vk::Result::eSuccess) {
                return false;
            }
            body_pipelines[pass] = pipeline;
        }
    }
    return true;
}

bool VrLateWarp::RenderNative(const NativeSource& source,
                              std::array<XrCompositionLayerProjectionView, 2>& views) {
    if (!IsActive() || mirror || !native_pipeline || !body_pipelines[0] || !body_pipelines[1] ||
        !source.inv_z || !source.colour[0] || !source.colour[1]) {
        return false;
    }
    // This pipeline is built once. Retrying every turn would keep capturing depth
    // forever. Only fail if these eyes need it. The corrected stereo pair remains valid.
    if (source.canted && !native_canted_pipeline)
        return Fail("canted native turn pipeline unavailable, keeping corrected stereo");
    const auto& out = source.output_size;
    for (const vk::Extent2D& e : out) {
        if (e.width == 0 || e.height == 0) {
            return false;
        }
    }
    const auto layout = VrXrSize::NativeTurnLayout(
        {out[0].width, out[0].height}, {out[1].width, out[1].height},
        {swapchain_limit.width, swapchain_limit.height});
    const vk::Extent2D both{layout.extent.width, layout.extent.height};
    if (!both.width || !EnsureSwapchain(both, layout.layered))
        return false;
    if (direct_turn_views.empty() &&
        !EnsureImage(eyes, both, vk::Format::eR8G8B8A8Unorm,
                     vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc,
                     "native turn fallback", vk::Format::eUndefined, layout.layered))
        return false;
    for (u32 e = 0; e < 2; ++e) {
        // Include the complete final block for partial tiles, even at 1x1.
        const vk::Extent2D packed{4 * DivCeil(source.eye_size[e].width, NativeMaskTile),
                                  9 * DivCeil(source.eye_size[e].height, NativeMaskTile)};
        // A Vulkan handle can be recycled immediately after destruction.
        // Invalidate before resize, even if only one allocation succeeds.
        if (mask_a[e].extent != packed || mask_b[e].extent != source.eye_size[e])
            masks_valid = masks_general = false;
        if (!EnsureImage(mask_a[e], packed, vk::Format::eR8Unorm,
                         vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
                         "body mask") ||
            !EnsureImage(mask_b[e], source.eye_size[e], vk::Format::eR8Unorm,
                         vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
                         "body mask grown")) {
            return false;
        }
    }
    Slot& slot = slots[slot_index];
    if (slot.pending) {
        const vk::Result status = dev.device.getFenceStatus(slot.fence);
        if (status == vk::Result::eNotReady) {
            ++stats.gpu_late;
            return false; // retain the current unmodified native pair
        }
        if (status != vk::Result::eSuccess) {
            VrDeviceLost::Note(status, "the native turn warp's fence");
            Disable(fmt::format("fence status {}", vk::to_string(status)));
            return false;
        }
        ReadTimestamps(slot_index);
        slot.pending = false;
        if (dev.device.resetFences(slot.fence) != vk::Result::eSuccess) {
            Disable("fence reset");
            return false;
        }
    }
    if (!acquired && !AcquireImage()) {
        return false;
    }
    if (!waited) {
        XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        // BeginFrame already had a chance to wait outside the queue locks.
        // Poll only, including on first acquisition and after a resize.
        wait.timeout = 0;
        const XrResult r = xrWaitSwapchainImage(swapchain, &wait);
        if (r == XR_TIMEOUT_EXPIRED) {
            ++stats.wait_timeouts;
            return false; // retain the current unmodified native pair
        }
        if (XR_FAILED(r)) {
            Disable(fmt::format("xrWaitSwapchainImage failed ({})", static_cast<s32>(r)));
            return false;
        }
        waited = true;
    }
    if (!RecordNative(slot, slot_index, source)) {
        return false;
    }
    // As Render: the runtime's own queue orders this batch around its swapchain image.
    const QueueSync queue_sync =
        queue_hooks.before_submit ? queue_hooks.before_submit() : QueueSync{};
    if (queue_hooks.before_submit && !queue_sync.signal)
        return Fail("cannot order the warp on the separate XR queue");
    std::array<vk::Semaphore, 2> wait_semaphores{};
    std::array<u64, 2> wait_values{};
    std::array<vk::PipelineStageFlags, 2> wait_stages{};
    u32 waits = 0;
    if (source.gpu) {
        wait_semaphores[waits] = source.gpu;
        wait_values[waits] = source.gpu_tick;
        wait_stages[waits] = vk::PipelineStageFlagBits::eComputeShader |
                             vk::PipelineStageFlagBits::eFragmentShader;
        ++waits;
    }
    if (queue_sync.wait) {
        wait_semaphores[waits] = queue_sync.wait;
        wait_values[waits] = queue_sync.wait_value;
        wait_stages[waits] = vk::PipelineStageFlagBits::eAllCommands;
        ++waits;
    }
    std::array<vk::Semaphore, 1> signal_semaphores{};
    std::array<u64, 1> signal_values{};
    u32 signals = 0;
    if (queue_sync.signal) {
        signal_semaphores[0] = queue_sync.signal;
        signal_values[0] = queue_sync.signal_value;
        signals = 1;
    }
    const vk::TimelineSemaphoreSubmitInfo timeline{
        .waitSemaphoreValueCount = waits,
        .pWaitSemaphoreValues = wait_values.data(),
        .signalSemaphoreValueCount = signals,
        .pSignalSemaphoreValues = signal_values.data(),
    };
    const vk::SubmitInfo submit{
        .pNext = waits != 0 || signals != 0 ? &timeline : nullptr,
        .waitSemaphoreCount = waits,
        .pWaitSemaphores = wait_semaphores.data(),
        .pWaitDstStageMask = wait_stages.data(),
        .commandBufferCount = 1,
        .pCommandBuffers = &slot.cmd,
        .signalSemaphoreCount = signals,
        .pSignalSemaphores = signal_semaphores.data(),
    };
    const vk::Result submitted = dev.queue.submit(submit, slot.fence);
    if (submitted != vk::Result::eSuccess) {
        VrDeviceLost::Note(submitted, "the native turn warp's submit");
        Disable(fmt::format("queue submit: {}", vk::to_string(submitted)));
        return false;
    }
    slot.pending = true;
    if (mask_built[slot_index]) {
        mask_source = source;
        masks_valid = true;
    }
    slot_classified[slot_index] = false;
    slot_taa[slot_index] = false;
    slot_upscaled[slot_index] = false;
    if (queue_hooks.after_submit && !queue_hooks.after_submit(queue_sync))
        return Fail("cannot order XR image release after the warp");
    const XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    if (const XrResult released = xrReleaseSwapchainImage(swapchain, &release);
        XR_FAILED(released)) {
        Disable(fmt::format("xrReleaseSwapchainImage failed ({})", static_cast<s32>(released)));
        return false;
    }
    acquired = waited = false;
    shown = {frame, source.space, true, source.generation};
    shown_poses = source.eye_poses;
    shown_fovs = source.fovs;
    shown_rects[0] = {{0, 0}, {static_cast<s32>(out[0].width), static_cast<s32>(out[0].height)}};
    shown_rects[1] = {{layered_turn ? 0 : static_cast<s32>(out[0].width), 0},
                      {static_cast<s32>(out[1].width), static_cast<s32>(out[1].height)}};
    slot_index ^= 1;
    ++stats.rendered;
    ++stats.native;
    stats.canted += source.canted;
    stats.out = out;
    AcquireImage();
    FillViews(views);
    return true;
}

bool VrLateWarp::RecordNative(Slot& slot, u32 index, const NativeSource& source) {
    using S = vk::PipelineStageFlagBits2;
    using A = vk::AccessFlagBits2;
    using L = vk::ImageLayout;
    const vk::CommandBuffer cmd = slot.cmd;
    if (cmd.reset() != vk::Result::eSuccess ||
        cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}) !=
            vk::Result::eSuccess) {
        Disable("command buffer begin");
        return false;
    }
    const u32 q0 = index * QueriesPerSlot;
    if (query_pool) {
        cmd.resetQueryPool(query_pool, q0, NativeQueries);
        cmd.writeTimestamp2(S::eTopOfPipe, query_pool, q0);
    }
    const bool direct = !direct_turn_views.empty();
    const auto output = swapchain_images[image_index];
    // The XR acquire orders writes to a direct target. The fallback reuses
    // one image across slots, so wait for the preceding copy to read it.
    auto to_write = Barrier(direct ? output : eyes.image, L::eUndefined,
                                  L::eColorAttachmentOptimal, direct ? S::eNone : S::eCopy,
                                  A::eNone, S::eColorAttachmentOutput, A::eColorAttachmentWrite);
    const u32 layers = layered_turn ? 2u : 1u;
    to_write.subresourceRange.layerCount = layers;
    cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_write});
    // Classify, grow and sample exactly the same rectangle for each eye.
    std::array<std::array<s32, 4>, 2> rects;
    for (u32 e = 0; e < 2; ++e) {
        const auto size = source.eye_size[e];
        rects[e] = source.bounds[e].Pixels(source.tan[e], size.width, size.height);
    }
    // One cache for the last submitted pair, shared across both command slots.
    // Turn angle changes every refresh. Tracking, visibility and grip settings
    // can change even for a held pair, so compare the actual mask inputs too.
    const bool cached =
        masks_valid && source.generation == mask_source.generation &&
        source.space == mask_source.space && source.inv_z == mask_source.inv_z &&
        source.eye_size == mask_source.eye_size && source.crops == mask_source.crops &&
        source.tan == mask_source.tan && source.bounds == mask_source.bounds &&
        source.box_count == mask_source.box_count &&
        source.boxes == mask_source.boxes &&
        std::memcmp(source.body.data(), mask_source.body.data(), sizeof(source.body)) == 0;
    mask_built[index] = !cached;
    if (!cached) {
        // Order the mask rebuild after the previous compute and fragment accesses.
        std::array<vk::ImageMemoryBarrier2, 4> masks_to_write{};
        for (u32 e = 0; e < 2; ++e) {
            for (u32 m = 0; m < 2; ++m) {
                masks_to_write[e * 2 + m] =
                    Barrier(m == 0 ? mask_a[e].image : mask_b[e].image,
                            masks_general ? L::eGeneral : L::eUndefined, L::eGeneral,
                            S::eComputeShader | S::eFragmentShader, A::eShaderStorageWrite,
                            S::eComputeShader, A::eShaderStorageWrite | A::eShaderSampledRead);
            }
        }
        cmd.pipelineBarrier2(
            {.imageMemoryBarrierCount = 4, .pImageMemoryBarriers = masks_to_write.data()});
        masks_general = true;
        for (u32 pass = 0; pass < body_pipelines.size(); ++pass) {
            cmd.bindPipeline(vk::PipelineBindPoint::eCompute, body_pipelines[pass]);
            for (u32 e = 0; e < 2; ++e) {
                const auto& rect = rects[e];
                if (rect[2] <= rect[0] || rect[3] <= rect[1])
                    continue;
                const vk::DeviceSize body_offset = (index * 2 + e) * NativeBodyStride;
                if (pass == 0) {
                    // This eye's body capsules, in its slot's part of the buffer.
                    NativeBody nb{};
                    const VrLate::BodyShapes& shapes = source.body[e];
                    nb.floor_plane[0] = shapes.floor_n.x;
                    nb.floor_plane[1] = shapes.floor_n.y;
                    nb.floor_plane[2] = shapes.floor_n.z;
                    nb.floor_plane[3] = shapes.floor_d;
                    nb.count[0] = static_cast<s32>(std::min<u32>(shapes.count, 8));
                    for (u32 i = 0; i < static_cast<u32>(nb.count[0]); ++i) {
                        const VrLate::Capsule& c = shapes.capsules[i];
                        nb.caps[2 * i][0] = c.a.x;
                        nb.caps[2 * i][1] = c.a.y;
                        nb.caps[2 * i][2] = c.a.z;
                        nb.caps[2 * i][3] = c.radius;
                        nb.caps[2 * i + 1][0] = c.b.x;
                        nb.caps[2 * i + 1][1] = c.b.y;
                        nb.caps[2 * i + 1][2] = c.b.z;
                        nb.caps[2 * i + 1][3] = c.behind;
                    }
                    nb.count[1] = static_cast<s32>(std::min<u32>(source.box_count[e], 4));
                    for (u32 k = 0; k < static_cast<u32>(nb.count[1]); ++k) {
                        for (u32 j = 0; j < 16; ++j) {
                            nb.boxes[k * 4 + j / 4][j % 4] = source.boxes[e][k][j];
                        }
                    }
                    std::memcpy(static_cast<char*>(native_uniforms.mapped) + body_offset, &nb,
                                sizeof(nb));
                    if (vmaFlushAllocation(dev.allocator, native_uniforms.allocation, body_offset,
                                           sizeof(nb)) != VK_SUCCESS) {
                        Disable("native turn uniform flush");
                        return false;
                    }
                }
                const vk::DescriptorImageInfo inv_z{vk::Sampler{}, source.inv_z, L::eGeneral};
                // Classify: mask_b only as the (unread) input binding; grow: a in, b out.
                const vk::DescriptorImageInfo mask_in{
                    vk::Sampler{}, pass == 0 ? mask_b[e].view : mask_a[e].view, L::eGeneral};
                const vk::DescriptorImageInfo mask_out{
                    vk::Sampler{}, pass == 0 ? mask_a[e].view : mask_b[e].view, L::eGeneral};
                const vk::DescriptorBufferInfo body_info{native_uniforms.buffer, body_offset,
                                                         sizeof(NativeBody)};
                const std::array<vk::WriteDescriptorSet, 4> body_writes{{
                    {.dstBinding = 0,
                     .descriptorCount = 1,
                     .descriptorType = vk::DescriptorType::eSampledImage,
                     .pImageInfo = &inv_z},
                    {.dstBinding = 1,
                     .descriptorCount = 1,
                     .descriptorType = vk::DescriptorType::eSampledImage,
                     .pImageInfo = &mask_in},
                    {.dstBinding = 2,
                     .descriptorCount = 1,
                     .descriptorType = vk::DescriptorType::eStorageImage,
                     .pImageInfo = &mask_out},
                    {.dstBinding = 3,
                     .descriptorCount = 1,
                     .descriptorType = vk::DescriptorType::eUniformBuffer,
                     .pBufferInfo = &body_info},
                }};
                cmd.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, body_layout, 0,
                                         body_writes);
                const vk::Rect2D& crop = source.crops[e];
                const NativeBodyPush bp{
                    .tan = {source.tan[e][0], source.tan[e][1], source.tan[e][2], source.tan[e][3]},
                    .crop = {static_cast<float>(crop.offset.x), static_cast<float>(crop.offset.y),
                             static_cast<float>(crop.extent.width),
                             static_cast<float>(crop.extent.height)},
                    .dims = {static_cast<s32>(source.eye_size[e].width),
                             static_cast<s32>(source.eye_size[e].height), static_cast<s32>(e), 0},
                    .body = {source.body[e].reach > 0.0f ? 1.0f / source.body[e].reach : 1e30f,
                             NativeMaskGrowth, 0.12f, 0.0f},
                    .rect = rect,
                };
                cmd.pushConstants(body_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(bp),
                                  &bp);
                cmd.dispatch(DivCeil(rect[2] - rect[0], NativeMaskTile),
                             DivCeil(rect[3] - rect[1], NativeMaskTile), 1);
            }
            const vk::MemoryBarrier2 mask_written{.srcStageMask = S::eComputeShader,
                                                  .srcAccessMask = A::eShaderStorageWrite,
                                                  .dstStageMask = pass == 0 ? S::eComputeShader
                                                                            : S::eFragmentShader,
                                                  .dstAccessMask = A::eShaderSampledRead};
            cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &mask_written});
            if (query_pool)
                cmd.writeTimestamp2(S::eComputeShader, query_pool, q0 + 1 + pass);
        }
    } else if (query_pool) {
        cmd.writeTimestamp2(S::eTopOfPipe, query_pool, q0 + 1);
        cmd.writeTimestamp2(S::eTopOfPipe, query_pool, q0 + 2);
    }
    // Mirror, draw and warp submissions share the graphics queue. Borrow only
    // across the rotation draws and restore the layout for every reader.
    const bool borrowed = bool(source.borrowed[0]);
    if (borrowed) {
        std::array<vk::ImageMemoryBarrier2, 2> to_sample{};
        for (u32 e = 0; e < 2; ++e) {
            to_sample[e] = Barrier(source.borrowed[e], L::eTransferSrcOptimal,
                                   L::eShaderReadOnlyOptimal, S::eAllCommands, A::eMemoryWrite,
                                   S::eFragmentShader, A::eShaderSampledRead);
        }
        cmd.pipelineBarrier2(
            {.imageMemoryBarrierCount = 2, .pImageMemoryBarriers = to_sample.data()});
    }
    const auto& out = source.output_size;
    const vk::Extent2D extent{
        layered_turn ? std::max(out[0].width, out[1].width) : out[0].width + out[1].width,
        std::max(out[0].height, out[1].height)};
    constexpr auto bind = vk::PipelineBindPoint::eGraphics;
    s32 x = 0;
    for (u32 e = 0; e < 2; ++e) {
        if (e == 0 || layered_turn) {
            if (e != 0)
                cmd.endRendering();
            const vk::RenderingAttachmentInfo attachment{
                .imageView = direct ? *direct_turn_views[image_index * layers + e]
                                    : (e == 0 ? eyes.view : eyes.right_view),
                .imageLayout = L::eColorAttachmentOptimal,
                .loadOp = vk::AttachmentLoadOp::eDontCare,
                .storeOp = vk::AttachmentStoreOp::eStore,
            };
            cmd.beginRendering({.renderArea = {{0, 0}, extent},
                                .layerCount = 1,
                                .colorAttachmentCount = 1,
                                .pColorAttachments = &attachment});
            cmd.bindPipeline(bind, source.canted ? native_canted_pipeline : native_pipeline);
            x = 0;
        }
        const vk::DescriptorImageInfo colour{vk::Sampler{}, source.colour[e],
                                             L::eShaderReadOnlyOptimal};
        const vk::DescriptorImageInfo inv_z{vk::Sampler{}, source.inv_z, L::eGeneral};
        const vk::DescriptorImageInfo body_mask{vk::Sampler{}, mask_b[e].view, L::eGeneral};
        const std::array<vk::WriteDescriptorSet, 3> writes{{
            {.dstBinding = 0,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler,
             .pImageInfo = &colour},
            {.dstBinding = 1,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eSampledImage,
             .pImageInfo = &inv_z},
            {.dstBinding = 3,
             .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler,
             .pImageInfo = &body_mask},
        }};
        cmd.pushDescriptorSetKHR(bind, native_layout, 0, writes);
        NativePush push{};
        for (u32 r = 0; r < 3; ++r) {
            for (u32 c = 0; c < 4; ++c) {
                push.m[r][c] = source.m[e][r * 4 + c];
            }
        }
        for (u32 c = 0; c < 4; ++c) {
            push.tan[c] = source.tan[e][c];
        }
        const vk::Rect2D& crop = source.crops[e];
        push.crop[0] = static_cast<float>(crop.offset.x);
        push.crop[1] = static_cast<float>(crop.offset.y);
        push.crop[2] = static_cast<float>(crop.extent.width);
        push.crop[3] = static_cast<float>(crop.extent.height);
        push.dims[0] = static_cast<s32>(source.eye_size[e].width);
        push.dims[1] = static_cast<s32>(source.eye_size[e].height);
        push.dims[2] = x;
        push.dims[3] = static_cast<s32>(e);
        // The capsules' reach: a texel farther than every capsule point is never the body.
        push.body[0] = source.body[e].reach > 0.0f ? 1.0f / source.body[e].reach : 1e30f;
        if (source.canted) {
            // A second homogeneous UV transform fits in the unused fourth
            // column, the now redundant FOV and two spare floats. Keep the
            // same 128-byte range and descriptor layout on every device.
            const auto& uv = source.body_uv[e];
            std::copy_n(uv.data(), 4, push.tan);
            for (u32 i = 0; i < 3; ++i)
                push.m[i][3] = uv[4 + i];
            push.body[1] = uv[7];
            push.body[3] = uv[8];
        }
        // VR_NATIVE_TURN_DEBUG=1 (tests): the texels taken as the body tinted magenta.
        push.body[2] = VrNativeTurn::DebugTint();
        push.rect = rects[e];
        cmd.pushConstants(native_layout, TurnStage, 0, sizeof(push), &push);
        const auto size = out[e];
        cmd.setViewport(0, vk::Viewport{float(x), 0, float(size.width), float(size.height), 0, 1});
        cmd.setScissor(0, vk::Rect2D{{x, 0}, size});
        cmd.draw(3, 1, 0, 0);
        x += static_cast<s32>(size.width);
    }
    cmd.endRendering();
    if (query_pool)
        cmd.writeTimestamp2(S::eColorAttachmentOutput, query_pool, q0 + 3);

    std::array<vk::ImageMemoryBarrier2, 4> finish{};
    u32 count = 0;
    if (borrowed) {
        for (const auto image : source.borrowed) {
            finish[count++] = Barrier(image, L::eShaderReadOnlyOptimal, L::eTransferSrcOptimal,
                                      S::eFragmentShader, A::eShaderSampledRead, S::eAllCommands,
                                      A::eMemoryRead | A::eMemoryWrite);
        }
    }
    if (!direct) {
        finish[count++] = Barrier(eyes.image, L::eColorAttachmentOptimal, L::eTransferSrcOptimal,
                                  S::eColorAttachmentOutput, A::eColorAttachmentWrite, S::eCopy,
                                  A::eTransferRead);
        finish[count++] = Barrier(output, L::eUndefined, L::eTransferDstOptimal, S::eNone, A::eNone,
                                  S::eCopy, A::eTransferWrite);
        finish[count - 2].subresourceRange.layerCount = layers;
        finish[count - 1].subresourceRange.layerCount = layers;
    }
    if (count)
        cmd.pipelineBarrier2(
            {.imageMemoryBarrierCount = count, .pImageMemoryBarriers = finish.data()});
    if (!direct) {
        auto subresource = ColorLayers;
        subresource.layerCount = layers;
        const vk::ImageCopy region{.srcSubresource = subresource,
                                   .dstSubresource = subresource,
                                   .extent = {extent.width, extent.height, 1}};
        cmd.copyImage(eyes.image, L::eTransferSrcOptimal, output, L::eTransferDstOptimal, region);
        // Both paths release the runtime image in COLOR_ATTACHMENT_OPTIMAL.
        auto release =
            Barrier(output, L::eTransferDstOptimal, L::eColorAttachmentOptimal, S::eAllTransfer,
                    A::eTransferWrite, S::eColorAttachmentOutput, A::eColorAttachmentRead);
        release.subresourceRange.layerCount = layers;
        cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &release});
    }
    if (query_pool)
        cmd.writeTimestamp2(S::eBottomOfPipe, query_pool, q0 + 4);
    if (cmd.end() != vk::Result::eSuccess) {
        Disable("command buffer end");
        return false;
    }
    return true;
}

VrLateWarp::Stats VrLateWarp::TakeStats() {
    // VR_GPU_TIMING=1: every span of the warp (the `VR late warp:` line has the total).
    static const bool spans = [] {
        const char* v = std::getenv("VR_GPU_TIMING");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    if (native_only_mode && stats.gpu_samples > 0) {
        const auto t = std::exchange(turn_timings, TurnTimings{});
        const double n = stats.gpu_samples, f = std::max(t.fresh, 1u);
        LOG_INFO(Render_Vulkan,
                 "VR native turn GPU {}x{} / {}x{}: fresh {} avg/max {:.3f}/{:.3f} ms, "
                 "cached {} avg/max {:.3f}/{:.3f} ms, classify {:.3f} grow {:.3f} per fresh, "
                 "rotate {:.3f} finish {:.3f} per warp, scratch {:.1f} MiB (excludes captures and XR)",
                 stats.out[0].width, stats.out[0].height, stats.out[1].width, stats.out[1].height,
                 t.fresh, t.fresh_ms / f, t.worst_fresh, t.cached,
                 t.cached_ms / std::max(t.cached, 1u), t.worst_cached,
                 t.classify_ms / f, t.grow_ms / f, t.rotate_ms / n, t.finish_ms / n,
                 memory_bytes / 1048576.0);
    } else if (spans && stats.gpu_samples > 0) {
        const double n = stats.gpu_samples;
        LOG_INFO(Render_Vulkan,
                 "VR late warp gpu: {} warps, per warp avg {:.3f} ms = classify {:.3f} (per "
                 "classified capture {:.3f}, {}) + reproject {:.3f} + warp {:.3f} + eye TAA {:.3f} "
                 "+ upscale/sharpen {:.3f} + copy to the swapchain {:.3f}",
                 stats.gpu_samples, stats.gpu_ms / n,
                 stats.classify_samples ? stats.classify_ms / n : 0.0,
                 stats.classify_samples ? stats.classify_ms / stats.classify_samples : 0.0,
                 stats.classify_samples, stats.reproject_ms / n, stats.warp_ms / n,
                 stats.taa_samples ? stats.taa_ms / n : 0.0,
                 stats.upscale_samples ? stats.upscale_ms / n : 0.0, stats.copy_ms / n);
    }
    return std::exchange(stats, Stats{});
}

std::string VrLateWarp::Describe() const {
    return fmt::format("swapchain {}x{} {}, {} MB of images", swapchain_extent.width,
                       swapchain_extent.height, vk::to_string(vk_format),
                       memory_bytes / (1024 * 1024));
}

} // namespace Vulkan

#endif // ENABLE_OPENXR
