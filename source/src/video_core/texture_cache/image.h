// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/enum.h"
#include "common/incremental_id.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vr_perf_logic.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/image_view.h"

#include <source_location>
#include <atomic>
#include <deque>
#include <memory>
#include <optional>
#include <boost/container/small_vector.hpp>
#include <boost/container/static_vector.hpp>

namespace Vulkan {
class Instance;
class Scheduler;
class VrSceneProxy;
} // namespace Vulkan

VK_DEFINE_HANDLE(VmaAllocation)
VK_DEFINE_HANDLE(VmaAllocator)

namespace VideoCore {

namespace SkyDetail {
struct Twin;
}

enum ImageFlagBits : u32 {
    Empty = 0,
    MaybeCpuDirty = 1 << 0, ///< The page this image is in was touched before the image address
    CpuDirty = 1 << 1,      ///< Contents have been modified from the CPU
    GpuDirty = 1 << 2, ///< Contents have been modified from the GPU (valid data in buffer cache)
    Dirty = MaybeCpuDirty | CpuDirty | GpuDirty,
    GpuModified = 1 << 3, ///< Contents have been modified from the GPU
    Registered = 1 << 6,  ///< True when the image is registered
    Picked = 1 << 7,      ///< Temporary flag to mark the image as picked
};
DECLARE_ENUM_FLAG_OPERATORS(ImageFlagBits)

struct UniqueImage {
    explicit UniqueImage() = default;
    explicit UniqueImage(vk::Device device, VmaAllocator allocator)
        : device{device}, allocator{allocator} {}
    ~UniqueImage();

    UniqueImage(const UniqueImage&) = delete;
    UniqueImage& operator=(const UniqueImage&) = delete;

    // The device moves too: the texture cache assigns a fresh UniqueImage{device, allocator}
    // before TryCreate, which needs it (the dedicated-memory size query).
    UniqueImage(UniqueImage&& other)
        : device{other.device}, allocator{std::exchange(other.allocator, VK_NULL_HANDLE)},
          allocation{std::exchange(other.allocation, VK_NULL_HANDLE)},
          image{std::exchange(other.image, VK_NULL_HANDLE)}, image_ci{std::move(other.image_ci)},
          dedicated{std::exchange(other.dedicated, false)} {}
    UniqueImage& operator=(UniqueImage&& other) {
        device = other.device;
        image = std::exchange(other.image, VK_NULL_HANDLE);
        allocator = std::exchange(other.allocator, VK_NULL_HANDLE);
        allocation = std::exchange(other.allocation, VK_NULL_HANDLE);
        image_ci = std::move(other.image_ci);
        dedicated = std::exchange(other.dedicated, false);
        return *this;
    }

    // `where`: the caller, for VR_VRAM_REPORT's allocation names.
    void Create(const vk::ImageCreateInfo& image_ci,
                std::source_location where = std::source_location::current());
    bool TryCreate(const vk::ImageCreateInfo& image_ci,
                   std::source_location where = std::source_location::current());
    u64 SizeBytes() const;

    void Destroy();

    // The image and its memory taken out without destroying them, for DestroyReleased on another
    // thread (FAST_BACKGROUND_FREE): this object is empty afterwards. VMA locks internally.
    struct Released {
        VmaAllocator allocator{};
        vk::Image image{};
        VmaAllocation allocation{};
        bool dedicated{};
    };
    Released Release() {
        Released out{allocator, image, allocation, dedicated};
        image = vk::Image{};
        allocation = {};
        dedicated = false;
        return out;
    }
    static void DestroyReleased(const Released& released);

    operator vk::Image() const {
        return image;
    }

    operator bool() const {
        return image;
    }

public:
    vk::Device device{};
    VmaAllocator allocator{};
    VmaAllocation allocation{};
    vk::Image image{};
    vk::ImageCreateInfo image_ci{};
    bool dedicated{}; // TryCreate gave it memory of its own (counted in DedicatedImages)
};

// The images living in memory of their own (UniqueImage::TryCreate, VR_VMA_DEDICATED_MB).
u32 DedicatedImages();

class BlitHelper;

struct Image {
    bool native_stereo = false;
    bool allocation_failed = false;
    bool RetryAllocation();
    std::shared_ptr<Vulkan::VrSceneProxy> scene_proxy;
    Image(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler, BlitHelper& blit_helper,
          Common::SlotVector<ImageView>& slot_image_views, const ImageInfo& info);
    Image(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler, BlitHelper& blit_helper,
          Common::SlotVector<ImageView>& slot_image_views, const ImageInfo& info, u32 capacity);
    ~Image();

    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;

    Image(Image&&) = default;
    Image& operator=(Image&&) = default;

    bool Overlaps(VAddr overlap_cpu_addr, size_t overlap_size) const noexcept {
        const VAddr overlap_end = overlap_cpu_addr + overlap_size;
        const auto image_addr = info.guest_address;
        const auto image_end = info.guest_address + info.guest_size;
        return image_addr < overlap_end && overlap_cpu_addr < image_end;
    }

    vk::Image GetImage() const {
        return backing->image.image;
    }

    bool IsTracked() {
        return track_addr != 0 && track_addr_end != 0;
    }

    bool SafeToDownload() const {
        return True(flags & ImageFlagBits::GpuModified) && False(flags & (ImageFlagBits::Dirty));
    }

    // R8 can also be a colour mask. A target may already be bound before
    // FindRenderTarget records its first write in usage.
    bool CanAliasStencil() const {
        return !binding.is_target && !usage.render_target && !usage.storage &&
               !usage.depth_target && !usage.vo_surface;
    }

    void AssociateDepth(ImageId depth_image_id, u64 depth_image_uid) {
        depth_id = depth_image_id;
        depth_uid = depth_image_uid;
    }

    void DisassociateDepth() {
        depth_id = {};
        depth_uid = {};
    }

    ImageView& FindView(const ImageViewInfo& view_info, bool ensure_guest_samples = true);

    using Barriers = boost::container::small_vector<vk::ImageMemoryBarrier2, 32>;
    Barriers GetBarriers(vk::ImageLayout dst_layout, vk::AccessFlags2 dst_mask,
                         vk::PipelineStageFlags2 dst_stage,
                         std::optional<SubresourceRange> subres_range);
    void Transit(vk::ImageLayout dst_layout, vk::AccessFlags2 dst_mask,
                 std::optional<SubresourceRange> range, vk::CommandBuffer cmdbuf = {});
    // FAST_CPU_TRANSIT_NOOP (image.cpp): Transit to the state the whole image already holds.
    bool TransitIsNoop(vk::ImageLayout dst_layout, vk::AccessFlags2 dst_mask,
                       const std::optional<SubresourceRange>& range) const;
    void TransitFull(vk::ImageLayout dst_layout, vk::AccessFlags2 dst_mask,
                     std::optional<SubresourceRange> range, vk::CommandBuffer cmdbuf);
    void Upload(std::span<const vk::BufferImageCopy> upload_copies, vk::Buffer buffer, u64 offset);
    void Download(std::span<const vk::BufferImageCopy> download_copies, vk::Buffer buffer,
                  u64 offset, u64 download_size);

    void CopyImage(Image& src_image);
    void CopyImageWithBuffer(Image& src_image, vk::Buffer buffer, u64 offset);
    void CopyMip(Image& src_image, u32 mip, u32 slice);

    void Resolve(Image& src_image, const VideoCore::SubresourceRange& mrt0_range,
                 const VideoCore::SubresourceRange& mrt1_range);
    void Clear(const vk::ClearValue& clear_value, const VideoCore::SubresourceRange& range);

    void SetBackingSamples(u32 num_samples, bool copy_backing = true);

public:
    const Vulkan::Instance* instance;
    Vulkan::Scheduler* scheduler;
    BlitHelper* blit_helper;
    Common::SlotVector<ImageView>* slot_image_views;
    ImageInfo info;
    vk::ImageAspectFlags aspect_mask = vk::ImageAspectFlagBits::eColor;
    vk::SampleCountFlags supported_samples = vk::SampleCountFlagBits::e1;
    ImageFlagBits flags = ImageFlagBits::Dirty;
    VAddr track_addr = 0;
    VAddr track_addr_end = 0;
    ImageId depth_id{};
    u64 depth_uid{};

    // Resource state tracking
    vk::ImageUsageFlags usage_flags;
    vk::FormatFeatureFlags2 format_features;
    struct State {
        vk::PipelineStageFlags2 pl_stage = vk::PipelineStageFlagBits2::eAllCommands;
        vk::AccessFlags2 access_mask = vk::AccessFlagBits2::eNone;
        vk::ImageLayout layout = vk::ImageLayout::eUndefined;
    };
    struct BackingImage {
        UniqueImage image;
        State state;
        std::vector<State> subresource_states;
        boost::container::small_vector<ImageViewInfo, 4> image_view_infos;
        boost::container::small_vector<ImageViewId, 4> image_view_ids;
        u32 num_samples;
    };
    std::deque<BackingImage> backing_images;
    BackingImage* backing{};
    boost::container::static_vector<u64, 16> mip_hashes{};
    // Mips whose mip_hashes are a small image's snapshot baseline (MarkAsMaybeDirty), not the
    // hash of bytes uploaded into them: a bit each.
    u32 baseline_mips{};
    u64 image_uid{};
    void RenewIdentity() {
        image_uid = global_image_uid.Next();
    }
    // VR_RETILE_DEFER: bumped by every draw, storage, copy, resolve or upload write (whether a
    // deferred re-tile was recorded before the image changed).
    u64 write_serial{};
    u64 lru_id{};
    // Published only after UpdateImage checked flags/tracking under the cache lock.
    // Fault handlers invalidate before changing either field. The unlocked path reads
    // only this atomic marker, never flags or tracking addresses.
    alignas(std::atomic_ref<u64>::required_alignment) u64 fast_update_tick{~u64{0}};
    bool FastUpdateValid(u64 tick) const {
        return std::atomic_ref<const u64>(fast_update_tick).load(std::memory_order_acquire) == tick;
    }
    void InvalidateFastUpdate() {
        std::atomic_ref<u64>(fast_update_tick).store(~u64{0}, std::memory_order_release);
    }
    void PublishFastUpdate(u64 tick) {
        std::atomic_ref<u64>(fast_update_tick).store(tick, std::memory_order_release);
    }
    u64 tick_accessed_last{};
    // FAST bit 26 (bbport image.h:163): the GC period of this image's last LRU touch by
    // TextureCache::TouchImageOnce (recording thread) or, with FAST_CPU_LRU_TICK, GetImage (also a
    // guest thread's RegisterVideoOutSurface: the period it read once and touched at).
    u64 lru_touched_tick{~u64{0}};
    u64 hash{};
    // Sky detail (texture_cache/sky_detail.h): the sharper copy a sky or moon texture is sampled
    // through (FindTexture), made after its upload.
    std::shared_ptr<SkyDetail::Twin> sky_twin;

    // GPU-pass optimizations (vr_perf.h): this image's write counter (every transition that may
    // write it, GetBarriers), the draw whose bindings made the last one, the shader then
    // (VR_PERF_PROBE), and the last full resync of this image into a buffer (buffer_cache.cpp).
    u64 perf_write_seq{1};
    u64 perf_write_draw{0};
    u64 perf_write_ctx{0};
    PerfLogic::ResyncMemo perf_resync{};

    struct {
        u32 texture : 1;
        u32 storage : 1;
        u32 render_target : 1;
        u32 depth_target : 1;
        u32 vo_surface : 1;
    } usage{};

    struct {
        u32 is_bound : 1;
        u32 is_target : 1;
        u32 needs_rebind : 1;
        u32 force_general : 1;
    } binding{};

private:
    static Common::IncrementalIdProvider<u64> global_image_uid;
};

} // namespace VideoCore
