// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "video_core/native_stereo/native_stereo.h"
#include <boost/container/small_vector.hpp>

#include "shader_recompiler/info.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vr_merged_eyes.h"

namespace Vulkan {

ComputePipeline::ComputePipeline(const Instance& instance, Scheduler& scheduler,
                                 DescriptorHeap& desc_heap, const Shader::Profile& profile,
                                 vk::PipelineCache pipeline_cache, ComputePipelineKey compute_key_,
                                 const Shader::Info& info_, vk::ShaderModule module,
                                 SerializationSupport& sdata, bool preloading /*=false*/)
    : Pipeline{instance, scheduler, desc_heap, profile, pipeline_cache, true},
      compute_key{compute_key_} {
    auto& info = stages[int(Shader::SwStage::Compute)];
    info = &info_;
    const auto debug_str = GetDebugString();

    const vk::PipelineShaderStageRequiredSubgroupSizeCreateInfo subgroup_size_ci = {
        .requiredSubgroupSize = 64,
    };
    const vk::PipelineShaderStageCreateInfo shader_ci = {
        .pNext = instance.IsSubgroupSize64Supported() ? &subgroup_size_ci : nullptr,
        .stage = vk::ShaderStageFlagBits::eCompute,
        .module = module,
        .pName = "main",
    };

    const auto bindings = LayoutBindings(*info);
    // The binding numbers used (an image takes one per binding it needs, its pairs in one array).
    u32 binding{};
    if (!bindings.empty()) {
        const auto& last = bindings.back();
        const bool image = last.descriptorType == vk::DescriptorType::eStorageImage ||
                           last.descriptorType == vk::DescriptorType::eSampledImage;
        binding = last.binding +
                  (image ? last.descriptorCount / (NativeStereo::Enabled() ? 2u : 1u) : 1u);
    }

    const vk::PushConstantRange push_constants = {
        .stageFlags = vk::ShaderStageFlagBits::eCompute,
        .offset = 0,
        .size = sizeof(Shader::PushData),
    };

    uses_push_descriptors = !NativeStereo::Enabled() && binding < instance.MaxPushDescriptors();
    static const bool native_push = [] {
        const char* setting = std::getenv("VR_NATIVE_PUSH_DESCRIPTORS");
        return !setting || setting[0] != '0';
    }();
    if (NativeStereo::Enabled() && native_push) {
        u64 descriptor_count = 0;
        for (const auto& entry : bindings) descriptor_count += entry.descriptorCount;
        // The limit counts array elements, not binding numbers. A zero limit means
        // push descriptors are unavailable; retain the ordinary descriptor-set path.
        uses_push_descriptors = instance.MaxPushDescriptors() != 0 &&
                               descriptor_count <= instance.MaxPushDescriptors();
        LOG_INFO(Render_Vulkan, "VR native descriptor layout: {} elements, limit {}, push {}",
                 descriptor_count, instance.MaxPushDescriptors(), uses_push_descriptors);
    }
    const auto flags = uses_push_descriptors
                           ? vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR
                           : vk::DescriptorSetLayoutCreateFlagBits{};
    const vk::DescriptorSetLayoutCreateInfo desc_layout_ci = {
        .flags = flags,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    };
    const auto device = instance.GetDevice();
    auto [descriptor_set_result, descriptor_set] =
        device.createDescriptorSetLayoutUnique(desc_layout_ci);
    ASSERT_MSG(descriptor_set_result == vk::Result::eSuccess,
               "Failed to create compute descriptor set layout: {}",
               vk::to_string(descriptor_set_result));
    desc_layout = std::move(descriptor_set);

    const vk::DescriptorSetLayout set_layout = *desc_layout;
    const vk::PipelineLayoutCreateInfo layout_info = {
        .setLayoutCount = 1U,
        .pSetLayouts = &set_layout,
        .pushConstantRangeCount = 1U,
        .pPushConstantRanges = &push_constants,
    };
    auto [layout_result, layout] = instance.GetDevice().createPipelineLayoutUnique(layout_info);
    ASSERT_MSG(layout_result == vk::Result::eSuccess,
               "Failed to create compute pipeline layout: {}", vk::to_string(layout_result));
    pipeline_layout = std::move(layout);
    SetObjectName(device, *pipeline_layout, "Compute PipelineLayout {}", debug_str);

    const vk::ComputePipelineCreateInfo compute_pipeline_ci = {
        .stage = shader_ci,
        .layout = *pipeline_layout,
    };
    auto [pipeline_result, pipe] =
        instance.GetDevice().createComputePipelineUnique(pipeline_cache, compute_pipeline_ci);
    if (pipeline_result != vk::Result::eSuccess && g_tolerate_pipeline_rejection) {
        // Fast bit 40 warm-up: the cache entry is pruned instead.
        LOG_ERROR(Render_Vulkan, "Driver rejected compute pipeline {}: {}", debug_str,
                  vk::to_string(pipeline_result));
        return;
    }
    ASSERT_MSG(pipeline_result == vk::Result::eSuccess, "Failed to create compute pipeline: {}",
               vk::to_string(pipeline_result));
    pipeline = std::move(pipe);
    SetObjectName(device, *pipeline, "Compute Pipeline {}", debug_str);

    // DS_ORDERED_COUNT (upstream #5713) serialises the workgroups: never one eye per Z half.
    if (NativeStereo::Enabled() && MergedEyes::Mode() != '0' && !info->uses_ordered_count) {
        merged = std::make_shared<MergedEyes::Variant>();
        merged->bindings.assign(bindings.begin(), bindings.end());
        merged->flags = flags;
        merged->subgroup64 = instance.IsSubgroupSize64Supported();
        merged->hash = info->pgm_hash;
    }
}

ComputePipeline::~ComputePipeline() = default;

std::vector<vk::DescriptorSetLayoutBinding> ComputePipeline::LayoutBindings(
    const Shader::Info& info) {
    std::vector<vk::DescriptorSetLayoutBinding> bindings;
    u32 binding{};
    for (size_t i = 0; i < info.buffers.size(); ++i) {
        bindings.push_back({
            .binding = binding++,
            .descriptorType = vk::DescriptorType::eStorageBuffer,
            .descriptorCount = NativeStereo::Enabled() ? 2u : 1u,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        });
    }
    for (const auto& image : info.images) {
        const u32 num_bindings = image.NumBindings(info);
        bindings.push_back({
            .binding = binding,
            .descriptorType = image.is_written ? vk::DescriptorType::eStorageImage
                                               : vk::DescriptorType::eSampledImage,
            .descriptorCount = num_bindings * (NativeStereo::Enabled() ? 2 : 1),
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        });
        binding += num_bindings;
    }
    for (size_t i = 0; i < info.samplers.size(); ++i) {
        bindings.push_back({
            .binding = binding++,
            .descriptorType = vk::DescriptorType::eSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
        });
    }
    return bindings;
}

} // namespace Vulkan
