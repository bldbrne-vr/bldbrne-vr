// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <future>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>

#include "shader_recompiler/uniform_constants.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_residency.h"
#include "video_core/renderer_vulkan/vr_foveation.h"

#define TRACY_VK_USE_SYMBOL_TABLE
#include <tracy/TracyVulkan.hpp>

namespace Frontend {
class WindowSDL;
}

VK_DEFINE_HANDLE(VmaAllocator)

namespace Vulkan {

class Instance {
public:
    explicit Instance(bool validation = false, bool crash_diagnostic = false);
    explicit Instance(Frontend::WindowSDL& window, s32 physical_device_index,
                      bool enable_validation = false, bool enable_crash_diagnostic = false);
    ~Instance();

    /// Returns a formatted string for the driver version
    std::string GetDriverVersionName();

    /// Gets a compatibility format if the format is not supported.
    [[nodiscard]] vk::Format GetSupportedFormat(vk::Format format,
                                                vk::FormatFeatureFlags2 flags) const;

    /// Returns the Vulkan instance
    vk::Instance GetInstance() const {
        return *instance;
    }

    /// Returns the current physical device
    vk::PhysicalDevice GetPhysicalDevice() const {
        return physical_device;
    }

    /// Returns the Vulkan device
    vk::Device GetDevice() const {
        return *device;
    }

    /// Returns the VMA allocator handle
    VmaAllocator GetAllocator() const {
        return allocator;
    }

    /// Returns a list of the available physical devices
    std::span<const vk::PhysicalDevice> GetPhysicalDevices() const {
        return physical_devices;
    }

    /// Retrieve queue information
    u32 GetGraphicsQueueFamilyIndex() const {
        return queue_family_index;
    }

    u32 GetPresentQueueFamilyIndex() const {
        return queue_family_index;
    }

    vk::Queue GetGraphicsQueue() const {
        return graphics_queue;
    }

    /// The desktop window's present queue: only Swapchain::Present uses it. In VR (--openxr) it is
    /// a second queue of the graphics family when the family has one (HasOwnPresentQueue), else
    /// the graphics queue.
    vk::Queue GetPresentQueue() const {
        return present_queue;
    }

    /// True when GetPresentQueue is a queue of its own: vkQueuePresentKHR, which the driver may
    /// block for a vblank or more (up to 30 ms measured), then holds only GetPresentQueueMutex and
    /// never Scheduler::submit_mutex, so neither the game's submits nor the headset's frames wait
    /// behind it.
    bool HasOwnPresentQueue() const {
        return own_present_queue;
    }

#ifdef _WIN32
    bool CrossGpuDesktop() const {
        return cross_gpu_desktop;
    }
#endif

    /// Guards GetPresentQueue while it is a queue of its own (vkQueuePresentKHR). vkDeviceWaitIdle
    /// needs every queue's lock, so its callers take this one too, inside any other lock they hold
    /// (a leaf lock: its holder takes no other lock, except Scheduler::submit_mutex together with
    /// it in one std::scoped_lock).
    std::mutex& GetPresentQueueMutex() const {
        return present_queue_mutex;
    }

    /// The queue the OpenXR session is created with (XrGraphicsBindingVulkanKHR queueIndex
    /// GetXrQueueIndex): a queue of the graphics family of its own when HasOwnXrQueue
    /// (VR_XR_OWN_QUEUE, vr_xr_queue_policy.h), else the graphics queue (index 0, as before).
    vk::Queue GetXrQueue() const {
        return xr_queue;
    }
    u32 GetXrQueueIndex() const {
        return xr_queue_index;
    }

    /// True when GetXrQueue is a queue of its own: the runtime's xrBeginFrame, xrEndFrame and
    /// swapchain acquires / releases then hold GetXrQueueMutex instead of
    /// Scheduler::submit_mutex, so the game's submits never wait behind them.
    bool HasOwnXrQueue() const {
        return own_xr_queue;
    }

    /// Guards GetXrQueue while it is a queue of its own. Like GetPresentQueueMutex,
    /// vkDeviceWaitIdle callers take it too. Taken after Scheduler::submit_mutex and the
    /// presenter's xr_mutex (or with them in one std::lock), before GetPresentQueueMutex
    /// (renderer_vulkan/vr_xr_queue.h).
    std::mutex& GetXrQueueMutex() const {
        return xr_queue_mutex;
    }

    TracyVkCtx GetProfilerContext() const {
        return profiler_context;
    }

    // Packaged FSR 3.1.5 LDR shaders declare Shader, StorageImageExtendedFormats,
    // and ImageQuery; they do not require FSR4's INT8/dot/derivative features.
    bool IsVrFsr31Supported() const { return features.shaderStorageImageExtendedFormats; }
    bool IsVrFsr4Supported() const { return vr_fsr4_supported; }

    /// Returns true if anisotropic filtering is supported
    bool IsAnisotropicFilteringSupported() const {
        return features.samplerAnisotropy;
    }

    /// Returns true if depth bounds testing is supported
    bool IsDepthBoundsSupported() const {
        return features.depthBounds;
    }

    /// Returns true if 16-bit floats are supported in shaders
    bool IsShaderFloat16Supported() const {
        return vk12_features.shaderFloat16;
    }

    /// Returns true if 64-bit floats are supported in shaders
    bool IsShaderFloat64Supported() const {
        return features.shaderFloat64;
    }

    /// Returns true if 64-bit ints are supported in shaders
    bool IsShaderInt64Supported() const {
        return features.shaderInt64;
    }

    /// Returns true if 16-bit ints are supported in shaders
    bool IsShaderInt16Supported() const {
        return features.shaderInt16;
    }

    /// Returns true if 8-bit ints are supported in shaders
    bool IsShaderInt8Supported() const {
        return vk12_features.shaderInt8;
    }

    /// Returns true if VK_KHR_maintenance8 is supported
    bool IsMaintenance8Supported() const {
        return maintenance_8;
    }

    /// Returns true if VK_EXT_attachment_feedback_loop_layout is supported
    bool IsAttachmentFeedbackLoopLayoutSupported() const {
        return attachment_feedback_loop;
    }

    /// Returns true when VK_EXT_custom_border_color is supported
    bool IsCustomBorderColorSupported() const {
        return custom_border_color;
    }

    /// Returns true when VK_EXT_shader_stencil_export is supported
    bool IsShaderStencilExportSupported() const {
        return shader_stencil_export;
    }

    /// Returns true when VK_EXT_depth_clip_control is supported
    bool IsDepthClipControlSupported() const {
        return depth_clip_control;
    }

    /// Returns true when VK_EXT_depth_clip_enable is supported
    bool IsDepthClipEnableSupported() const {
        return depth_clip_enable;
    }

    /// Returns true when VK_EXT_depth_range_unrestricted is supported
    bool IsDepthRangeUnrestrictedSupported() const {
        return depth_range_unrestricted;
    }

    /// Returns true when VK_EXT_extended_dynamic_state3 is supported
    bool IsExtendedDynamicState3Supported() const {
        return dynamic_state_3;
    }

    /// Returns true when the extendedDynamicState3ColorWriteMask feature of
    /// VK_EXT_extended_dynamic_state3 is supported.
    bool IsDynamicColorWriteMaskSupported() const {
        return dynamic_state_3 && dynamic_state_3_features.extendedDynamicState3ColorWriteMask;
    }

    /// Returns true when VK_EXT_vertex_input_dynamic_state is supported.
    bool IsVertexInputDynamicState() const {
        return vertex_input_dynamic_state;
    }

    /// Returns true when VK_KHR_fragment_shader_barycentric is supported.
    bool IsFragmentShaderBarycentricSupported() const {
        return fragment_shader_barycentric;
    }

    /// Returns true when VK_AMD_shader_explicit_vertex_parameter is supported.
    bool IsAmdShaderExplicitVertexParameterSupported() const {
        return amd_shader_explicit_vertex_parameter;
    }

    /// Returns true when VK_EXT_primitive_topology_list_restart is supported for regular lists.
    bool IsListRestartSupported() const {
        return list_restart && list_restart_features.primitiveTopologyListRestart;
    }

    /// Returns true when VK_EXT_primitive_topology_list_restart is supported for patch lists.
    bool IsPatchListRestartSupported() const {
        return list_restart && list_restart_features.primitiveTopologyPatchListRestart;
    }

    /// Returns true when VK_EXT_provoking_vertex is supported.
    bool IsProvokingVertexSupported() const {
        return provoking_vertex;
    }

    /// Returns true when VK_AMD_shader_image_load_store_lod is supported.
    bool IsImageLoadStoreLodSupported() const {
        return image_load_store_lod;
    }

    /// Returns true when VK_AMD_gcn_shader is supported.
    bool IsAmdGcnShaderSupported() const {
        return amd_gcn_shader;
    }

    /// Returns true when VK_AMD_shader_trinary_minmax is supported.
    bool IsAmdShaderTrinaryMinMaxSupported() const {
        return amd_shader_trinary_minmax;
    }

    /// Returns true when the shaderBufferFloat32AtomicMinMax feature of
    /// VK_EXT_shader_atomic_float2 is supported.
    bool IsShaderAtomicFloatBuffer32MinMaxSupported() const {
        return shader_atomic_float2 &&
               shader_atomic_float2_features.shaderBufferFloat32AtomicMinMax;
    }

    /// Returns true when the shaderImageFloat32AtomicMinMax feature of
    /// VK_EXT_shader_atomic_float2 is supported.
    bool IsShaderAtomicFloatImage32MinMaxSupported() const {
        return shader_atomic_float2 && shader_atomic_float2_features.shaderImageFloat32AtomicMinMax;
    }

    /// Returns true if 64-bit integer atomic operations can be used on buffers
    bool IsBufferInt64AtomicsSupported() const {
        return vk12_features.shaderBufferInt64Atomics;
    }

    /// Returns true if 64-bit integer atomic operations can be used on shared memory
    bool IsSharedInt64AtomicsSupported() const {
        return vk12_features.shaderSharedInt64Atomics;
    }

    /// Returns true if the subgroup size can be set to match guest subgroup size
    bool IsSubgroupSize64Supported() const {
        return vk13_features.subgroupSizeControl && vk13_props.maxSubgroupSize >= 64;
    }

    /// Returns true when VK_KHR_workgroup_memory_explicit_layout is supported.
    bool IsWorkgroupMemoryExplicitLayoutSupported() const {
        return workgroup_memory_explicit_layout &&
               workgroup_memory_explicit_layout_features.workgroupMemoryExplicitLayout16BitAccess;
    }

    /// Returns true if VK_NV_framebuffer_mixed_samples or
    /// VK_AMD_mixed_attachment_samples is supported
    bool IsMixedDepthSamplesSupported() const {
        return nv_framebuffer_mixed_samples || amd_mixed_attachment_samples;
    }

    /// Returns true if VK_AMD_mixed_attachment_samples is supported
    bool IsMixedAnySamplesSupported() const {
        return amd_mixed_attachment_samples;
    }

    /// Returns true when geometry shaders are supported by the device
    bool IsGeometryStageSupported() const {
        return features.geometryShader;
    }

    /// Returns true when tessellation is supported by the device
    bool IsTessellationSupported() const {
        return features.tessellationShader;
    }

    /// Returns the vendor ID of the physical device
    u32 GetVendorID() const {
        return properties.vendorID;
    }

    /// Returns the device ID of the physical device
    u32 GetDeviceID() const {
        return properties.deviceID;
    }

    /// Returns the driver ID.
    vk::DriverId GetDriverID() const {
        return driver_id;
    }

    /// Returns the current driver version provided in Vulkan-formatted version numbers.
    u32 GetDriverVersion() const {
        return properties.driverVersion;
    }

    /// Returns the current Vulkan API version provided in Vulkan-formatted version numbers.
    u32 ApiVersion() const {
        return properties.apiVersion;
    }

    /// Returns the vendor name reported from Vulkan.
    std::string_view GetVendorName() const {
        return vendor_name;
    }

    /// Returns the list of available extensions.
    std::span<const std::string> GetAvailableExtensions() const {
        return available_extensions;
    }

    /// Returns the device name.
    std::string_view GetModelName() const {
        return properties.deviceName;
    }

    /// Sparse buffers the buffer arenas can use (FAST_BUFFER_ARENA=1 and the device can).
    bool SupportsSparseBuffers() const {
        return sparse_buffers;
    }

    /// The queue for sparse binds: one of their own when the family had one more, else the
    /// graphics queue (then only under the graphics queue's lock, as in Scheduler::SubmitLocked).
    vk::Queue GetSparseQueue() const {
        return sparse_queue;
    }

    /// Returns if the device is an integrated GPU.
    bool IsIntegrated() const {
        return properties.deviceType == vk::PhysicalDeviceType::eIntegratedGpu;
    }

    /// Returns the pipeline cache unique identifier
    const auto GetPipelineCacheUUID() const {
        return properties.pipelineCacheUUID;
    }

    /// Returns the minimum required alignment for uniforms
    vk::DeviceSize UniformMinAlignment() const {
        return properties.limits.minUniformBufferOffsetAlignment;
    }

    /// Returns the minimum required alignment for storage buffers
    vk::DeviceSize StorageMinAlignment() const {
        return properties.limits.minStorageBufferOffsetAlignment;
    }

    /// Decided once at device creation for both shader compilation and buffer alignment.
    bool UsesUniformConstants() const {
        return uniform_constants;
    }

    /// Where our copy of a constant buffer starts: a place either kind of buffer may start at.
    /// (Not for binding a storage buffer in place: its shader adds the rest of an offset only
    /// where StorageMinAlignment asks for it, Profile::needs_buffer_offsets.)
    vk::DeviceSize ConstantAlignment() const {
        return UsesUniformConstants() ? std::max(StorageMinAlignment(), UniformMinAlignment())
                                      : StorageMinAlignment();
    }

    /// Returns the minimum alignemt required for accessing host-mapped device memory
    vk::DeviceSize NonCoherentAtomSize() const {
        return properties.limits.nonCoherentAtomSize;
    }

    /// Returns the subgroup size of the selected physical device.
    u32 SubgroupSize() const {
        return vk11_props.subgroupSize;
    }

    /// Returns the maximum size of compute shared memory.
    u32 MaxComputeSharedMemorySize() const {
        return properties.limits.maxComputeSharedMemorySize;
    }

    /// Returns the maximum sampler LOD bias.
    float MaxSamplerLodBias() const {
        return properties.limits.maxSamplerLodBias;
    }

    /// Returns the maximum sampler anisotropy.
    float MaxSamplerAnisotropy() const {
        return properties.limits.maxSamplerAnisotropy;
    }

    /// Returns the maximum number of push descriptors.
    u32 MaxPushDescriptors() const {
        return push_descriptor_props.maxPushDescriptors;
    }

    /// Returns the vulkan 1.2 physical device properties.
    const vk::PhysicalDeviceVulkan12Properties& GetVk12Properties() const noexcept {
        return vk12_props;
    }

    /// Returns the memory properties of the physical device.
    const vk::PhysicalDeviceMemoryProperties& GetMemoryProperties() const noexcept {
        return memory_properties;
    }

    /// Returns true if shaders can declare the ClipDistance attribute
    bool IsShaderClipDistanceSupported() const {
        return features.shaderClipDistance;
    }

    /// Returns the maximim viewport width.
    u32 GetMaxViewportWidth() const {
        return properties.limits.maxViewportDimensions[0];
    }

    /// Returns the maximum viewport height.
    u32 GetMaxViewportHeight() const {
        return properties.limits.maxViewportDimensions[1];
    }

    /// Returns the maximum render area width.
    u32 GetMaxFramebufferWidth() const {
        return properties.limits.maxFramebufferWidth;
    }

    /// Returns the maximum render area height.
    u32 GetMaxFramebufferHeight() const {
        return properties.limits.maxFramebufferHeight;
    }

    /// Returns the maximum number of samplers that can be allocated at once.
    u32 GetMaxSamplerAllocationCount() const {
        if (driver_id == vk::DriverId::eMesaKosmickrisp) {
            // FIXME: KosmicKrisp has an internal 1024 unique sampler limit before
            // vkCreateSampler starts returning VK_ERROR_OUT_OF_HOST_MEMORY. Work
            // around this for now by reducing the value to 1024.
            return 1024;
        }
        return properties.limits.maxSamplerAllocationCount;
    }

    /// Returns the sample count flags supported by color buffers.
    vk::SampleCountFlags GetColorSampleCounts() const {
        return properties.limits.framebufferColorSampleCounts;
    }

    /// Returns the sample count flags supported by depth buffer.
    vk::SampleCountFlags GetDepthSampleCounts() const {
        return properties.limits.framebufferDepthSampleCounts &
               properties.limits.framebufferStencilSampleCounts;
    }

    /// Returns true if logic ops are supported by the device.
    bool IsLogicOpSupported() const {
        return features.logicOp;
    }

    /// Returns whether VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT is supported on compressed
    /// images.
    bool IsBlockTexelViewSupported() const {
        return supports_block_texel_view;
    }

    /// Returns whether VK_IMAGE_CREATE_2D_VIEW_COMPATIBLE_BIT_EXT is supported on 3D images
    bool Is2dViewOf3dSupported() const {
        return image_2d_view_of_3d && image_2d_view_of_3d_features.image2DViewOf3D &&
               image_2d_view_of_3d_features.sampler2DViewOf3D;
    }

    /// Returns whether VK_EXT_image_view_min_lod is supported.
    bool IsImageViewMinLodSupported() const {
        return image_view_min_lod;
    }

    /// Returns whether dynamicRenderingUnusedAttachments (VK_EXT_dynamic_rendering_unused_
    /// attachments) is enabled: a pipeline may declare fewer colour attachments than the render
    /// pass instance it draws in (FAST bit 43, vk_pass_breaks.h).
    /// Fixed foveated rendering (vr_foveation.h): the card has attachment rates (and VR_FOVEATED
    /// is not 0). The level of each pass is the live vr.ini foveation unless IsFoveationFixed.
    bool IsFoveationEnabled() const {
        return foveation;
    }
    /// The zones at the device's creation (vr.ini foveation or VR_FOVEATED).
    const Foveation::Settings& GetFoveationSettings() const {
        return foveation_settings;
    }
    /// VR_FOVEATED (tests) sets the zones for the run: GetFoveationSettings, never vr.ini's.
    bool IsFoveationFixed() const {
        return foveation_fixed;
    }
    vk::Extent2D GetFoveationTexel() const {
        return foveation_texel;
    }
    /// One attachment layer per view of a multiview pass (else one map for both eyes).
    bool IsFoveationLayered() const {
        return foveation_layered;
    }
    bool HasFoveation4x4() const {
        return foveation_4x4;
    }
    bool UseReflection2x1() const {
        return reflection_2x1;
    }
    /// Coarse shading is allowed for fragment shaders that write depth/stencil (else such
    /// pipelines ignore the rate map).
    bool FoveationWithShaderDepth() const {
        return foveation_shader_depth;
    }
    /// Coarse shading is allowed for fragment shaders that write the sample mask.
    bool FoveationWithShaderSampleMask() const {
        return foveation_shader_mask;
    }

    bool IsDynamicRenderingUnusedAttachmentsSupported() const {
        return dynamic_rendering_unused_attachments;
    }

    /// Returns whether the device can report memory usage.
    bool CanReportMemoryUsage() const {
        return supports_memory_budget;
    }

    /// Returns the amount of memory used.
    [[nodiscard]] u64 GetDeviceMemoryUsage() const;

    /// Returns the total memory budget available to the device.
    [[nodiscard]] u64 GetTotalMemoryBudget() const {
        return total_memory_budget;
    }

    /// Windows' budget for this process now (VK_EXT_memory_budget: what it may use in all, its
    /// own use included) less the system's share as at the start, and apart from it the
    /// process's own use (`usage`, for the log: never taken off the budget). For the caches'
    /// eviction marks at a load (TextureMemory::RevisedBudget). A query only, nothing changes
    /// here. budget 0: not known (no VK_EXT_memory_budget, or an integrated GPU, whose start
    /// estimate stays).
    struct MemoryBudgetNow {
        u64 budget{};
        u64 usage{};
        u64 resident{}; ///< of `usage`, what Windows keeps in VRAM (= usage where not known)
        u64 spilled{};  ///< of `usage`, what Windows moved to system memory (0 where not known)
        u64 host{};     ///< the game's own system-memory allocations (VK_EXT_memory_budget)
        u64 non_local{}; ///< the game's system-memory use as Windows counts it (0: not known)
        u64 residency_sample{}; ///< Windows' reading these came from (0: none, `spilled` unknown)
    };
    [[nodiscard]] MemoryBudgetNow QueryMemoryBudget() const;

    /// The device-local heaps' size less the system's share: the most a budget can be.
    [[nodiscard]] u64 GetDeviceLocalCap() const {
        return device_local_cap;
    }

    /// Determines if a format is supported for a set of feature flags.
    [[nodiscard]] bool IsFormatSupported(vk::Format format, vk::FormatFeatureFlags2 flags) const;

private:
    bool vr_fsr4_supported{};
    /// Creates the logical device opportunistically enabling extensions
    bool CreateDevice();

    /// Creates the VMA allocator handle
    void CreateAllocator();

    /// Collects various information from the device.
    void CollectDeviceParameters();
    void CollectPhysicalMemoryInfo();
    void CollectImageFormatInfo();
    void CollectToolingInfo() const;

    /// Gets the supported feature flags for a format.
    [[nodiscard]] vk::FormatFeatureFlags2 GetFormatFeatureFlags(vk::Format format) const;

private:
    vk::UniqueInstance instance;
    vk::PhysicalDevice physical_device;
    vk::UniqueDevice device;
    // Initialized once at VR startup. The worker must finish before the cache
    // and its owning device are destroyed, including on early shutdown.
    friend class VrInFrame;
    vk::UniquePipelineCache item_pipeline_cache;
    std::future<void> item_prewarm;
    vk::PhysicalDeviceProperties properties;
    vk::PhysicalDeviceMemoryProperties memory_properties;
    vk::PhysicalDeviceVulkan11Properties vk11_props;
    vk::PhysicalDeviceVulkan12Properties vk12_props;
    vk::PhysicalDeviceVulkan13Properties vk13_props;
    vk::PhysicalDevicePushDescriptorPropertiesKHR push_descriptor_props;
    vk::PhysicalDeviceFeatures features;
    vk::PhysicalDeviceVulkan12Features vk12_features;
    vk::PhysicalDeviceVulkan13Features vk13_features;
    vk::PhysicalDeviceExtendedDynamicState3FeaturesEXT dynamic_state_3_features;
    vk::PhysicalDeviceShaderAtomicFloat2FeaturesEXT shader_atomic_float2_features;
    vk::PhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR
        workgroup_memory_explicit_layout_features;
    vk::PhysicalDeviceImage2DViewOf3DFeaturesEXT image_2d_view_of_3d_features;
    vk::PhysicalDevicePrimitiveTopologyListRestartFeaturesEXT list_restart_features;
    vk::DriverIdKHR driver_id;
    vk::UniqueDebugUtilsMessengerEXT debug_callback{};
    vk::UniqueDebugUtilsMessengerEXT address_callback{}; // GpuCrash::AddressMessenger
    std::string vendor_name;
    VmaAllocator allocator{};
    vk::Queue present_queue;
    vk::Queue graphics_queue;
    bool own_present_queue{false};
#ifdef _WIN32
    bool cross_gpu_desktop{false};
#endif
    mutable std::mutex present_queue_mutex;
    vk::Queue xr_queue;
    u32 xr_queue_index{0};
    bool own_xr_queue{false};
    mutable std::mutex xr_queue_mutex;
    std::vector<vk::PhysicalDevice> physical_devices;
    std::vector<std::string> available_extensions;
    std::unordered_map<vk::Format, vk::FormatProperties3> format_properties;
    TracyVkCtx profiler_context{};
    u32 queue_family_index{0};
    bool sparse_buffers{};
    bool own_sparse_queue{};
    vk::Queue sparse_queue;
    bool uniform_constants{};
    bool custom_border_color{};
    bool fragment_shader_barycentric{};
    bool amd_shader_explicit_vertex_parameter{};
    bool depth_clip_control{};
    bool depth_clip_enable{};
    bool dynamic_state_3{};
    bool depth_range_unrestricted{};
    bool vertex_input_dynamic_state{};
    bool list_restart{};
    bool provoking_vertex{};
    bool shader_stencil_export{};
    bool image_load_store_lod{};
    bool amd_gcn_shader{};
    bool amd_shader_trinary_minmax{};
    bool nv_framebuffer_mixed_samples{};
    bool amd_mixed_attachment_samples{};
    bool shader_atomic_float{};
    bool shader_atomic_float2{};
    bool workgroup_memory_explicit_layout{};
    bool maintenance_8{};
    bool attachment_feedback_loop{};
    bool image_2d_view_of_3d{};
    bool image_view_min_lod{};
    bool dynamic_rendering_unused_attachments{};
    bool foveation{};
    Foveation::Settings foveation_settings{};
    bool foveation_fixed{};
    vk::Extent2D foveation_texel{};
    bool foveation_layered{};
    bool foveation_4x4{};
    bool reflection_2x1{};
    bool foveation_shader_depth{};
    bool foveation_shader_mask{};
    bool supports_memory_budget{};
    bool gpu_checkpoints{}; // VK_NV_device_diagnostic_checkpoints (vk_gpu_crash.h)
    std::unique_ptr<Residency::Reader> residency;
    bool supports_block_texel_view{};
    u64 total_memory_budget{};
    u64 device_local_cap{};
    std::vector<size_t> valid_heaps;
};

} // namespace Vulkan
