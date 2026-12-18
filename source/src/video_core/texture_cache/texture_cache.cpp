// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <bit>
#include <cstdio>
#include <cstring>
#include <optional>
#include <xxhash.h>

#include "common/assert.h"
#include "video_core/ds_ab.h"
#include "common/slow_scope.h"
#include "common/crash_record.h"
#include "common/debug.h"
#include "common/div_ceil.h"
#include "common/hash.h"
#include "common/scope_exit.h"
#include "core/emulator_settings.h"
#include "core/memory.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/fast_render.h"
#include "video_core/page_manager.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/download_log.h"
#include "video_core/texture_cache/host_compatibility.h"
#include "video_core/texture_cache/texture_cache.h"
#include "video_core/vram_report.h"
#include <array>
#include "video_core/texture_cache/tile_manager.h"

namespace VideoCore {

static constexpr u64 PageShift = 12;
static constexpr u64 NumFramesBeforeRemoval = 32;

namespace {
// Zero means that we could not establish a baseline. A real zero digest simply
// takes the regular refresh path. Called only for ambiguous page invalidations.
u64 SmallImageFingerprint(const ImageInfo& info, std::span<u64> baseline_mips = {},
                          u32* seeded = nullptr) {
    u64 hash{};
    if (info.guest_size <= 2 * TRACKER_BYTES_PER_PAGE) {
        Core::Memory::Instance()->TryInspectBacking(info.guest_address, info.guest_size,
            [&](std::span<const u8> bytes) {
                hash = XXH3_64bits(bytes.data(), bytes.size());
                // RefreshImage compares guest bytes per mip for GPU-written images. Capture
                // the same baselines before releasing the pages so a CPU edit to one mip
                // cannot upload stale guest bytes over an untouched GPU-written sibling.
                ASSERT(baseline_mips.size() <= info.mips_layout.size());
                for (size_t m = 0; m < baseline_mips.size(); ++m) {
                    const auto& mip = info.mips_layout[m];
                    if (mip.offset <= bytes.size() && mip.size <= bytes.size() - mip.offset) {
                        baseline_mips[m] = mip.size == bytes.size() ? hash
                            : XXH3_64bits(bytes.data() + mip.offset, mip.size);
                        if (seeded != nullptr) {
                            *seeded |= 1u << m;
                        }
                    }
                }
            });
    }
    return hash;
}

// A square texture that gains one mip level at a time keeps its image: the image is made with
// room for the whole chain where the driver asks no more memory for it, and each new level is
// uploaded into it (no new image, no copy). On since 2026-11-18 (the user's call; eight mock runs
// with it on, 8 GB pressure among them: 14 to 164 images kept a run, no fault).
// VR_TEST_MIP_REUSE=0: off, a new image at every level as before.
const bool test_mip_reuse = [] {
    const auto* value = std::getenv("VR_TEST_MIP_REUSE");
    return !value || value[0] != '0';
}();

bool IsGrowingMipChain(const ImageInfo& old, const ImageInfo& next) {
    const auto plain = [](const ImageInfo& i) {
        return i.type == AmdGpu::ImageType::Color2D && i.resources.layers == 1 &&
               i.num_samples == 1 && i.num_bits == 32 && i.size.depth == 1 &&
               !i.props.is_block && !i.props.is_depth && !i.props.is_volume &&
               !i.props.has_stencil && !i.meta_info.cmask_addr && !i.meta_info.fmask_addr &&
               !i.meta_info.htile_addr && !i.stencil_addr;
    };
    if (!plain(next) || !plain(old) || old.guest_address != next.guest_address ||
        old.guest_size >= next.guest_size || next.guest_address > UINT64_MAX - next.guest_size ||
        old.size != next.size || next.size.width != next.size.height ||
        (next.size.width != 256 && next.size.width != 512 && next.size.width != 1024) ||
        old.resources.levels == 0 || next.resources.levels != old.resources.levels + 1 ||
        next.resources.levels > std::bit_width(next.size.width) ||
        (next.pixel_format != vk::Format::eR8G8B8A8Unorm &&
         next.pixel_format != vk::Format::eR8G8B8A8Uint) ||
        old.pixel_format != next.pixel_format || old.pitch != next.pitch ||
        old.tile_mode != next.tile_mode || old.array_mode != next.array_mode ||
        old.bank_swizzle != next.bank_swizzle || old.alt_tile != next.alt_tile ||
        old.props.is_pow2 != next.props.is_pow2 || old.props.is_tiled != next.props.is_tiled) {
        return false;
    }
    for (u32 m = 0; m < old.resources.levels; ++m) {
        const auto& a = old.mips_layout[m];
        const auto& b = next.mips_layout[m];
        if (a.offset != b.offset || a.size != b.size || a.pitch != b.pitch ||
            a.height != b.height || u64{a.offset} + a.size > old.guest_size) {
            return false;
        }
    }
    const auto& tail = next.mips_layout[old.resources.levels];
    return tail.size && tail.offset >= old.guest_size &&
           u64{tail.offset} + tail.size <= next.guest_size;
}

// FAST_CPU_LRU_TICK (on unless '0'; read once at start-up, a plain load per GetImage): GetImage
// touches an image's LRU entry at most once per GC period, as TouchImageOnce does (bbport
// TextureCache::TouchImage, texture_cache.cpp:1396-1402). It touched it on every call: an
// out-of-line call, a std::deque index (one 32-byte item per block, so _Getblock and a cold
// line per touch) and a compare, about 3% of Stage B (several calls per draw). A skipped touch
// is one Touch would have done nothing for: GetImageTouch.
const bool g_lru_tick = [] {
    const char* value = std::getenv("FAST_CPU_LRU_TICK");
    return !value || value[0] != '0';
}();
// FAST_CPU_LRU_TICK_VERIFY=1: no touch is skipped; each one the tick would have skipped is
// checked to change nothing (LOG_ERROR on a mismatch).
const bool g_lru_tick_verify = [] {
    const char* value = std::getenv("FAST_CPU_LRU_TICK_VERIFY");
    return value && value[0] == '1';
}();
} // namespace

const bool TextureCache::lru_tick_skip = g_lru_tick && !g_lru_tick_verify;

TextureCache::TextureCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                           AmdGpu::Liverpool* liverpool_, BufferCache& buffer_cache_,
                           PageManager& tracker_)
    : instance{instance_}, scheduler{scheduler_}, liverpool{liverpool_},
      buffer_cache{buffer_cache_}, tracker{tracker_}, blit_helper{instance, scheduler},
      tile_manager{instance, scheduler, buffer_cache.GetUtilityBuffer(MemoryUsage::Stream)},
      sky_detail{instance, scheduler}, readback_linear_images{EmulatorSettings.IsReadbackLinearImagesEnabled()} {

    u32 max_samplers = instance.GetMaxSamplerAllocationCount();
    trigger_gc_samplers = max_samplers * 3 / 4;
    pressure_gc_samplers = max_samplers * 7 / 8;
    critical_gc_samplers = max_samplers * 15 / 16;

    // Set up garbage collection parameters.
    if (!instance.CanReportMemoryUsage()) {
        trigger_gc_memory = 0;
        pressure_gc_memory = DEFAULT_PRESSURE_GC_MEMORY;
        critical_gc_memory = DEFAULT_CRITICAL_GC_MEMORY;
        return;
    }

    start_budget = static_cast<s64>(instance.GetTotalMemoryBudget());
    SetMemoryMarks(start_budget);
}

void TextureCache::SetMemoryMarks(s64 budget) {
    const s64 min_spacing_expected = budget - 1_GB;
    const s64 mem_threshold = std::min<s64>(budget, TARGET_GC_THRESHOLD);
    const s64 min_vacancy_expected = (6 * mem_threshold) / 10;
    pressure_gc_memory = static_cast<u64>(std::max<u64>(
        std::min(budget - min_vacancy_expected, min_spacing_expected), DEFAULT_PRESSURE_GC_MEMORY));
    // Within a small margin of the budget (TextureMemory::CriticalMark).
    critical_gc_memory = static_cast<u64>(
        TextureMemory::CriticalMark(budget, static_cast<s64>(pressure_gc_memory)));
    trigger_gc_memory = static_cast<u64>((budget - mem_threshold) / 2);
    marks_budget = budget;
    LOG_INFO(Render_Vulkan,
             "Texture cache: VRAM budget {} MiB, eviction from {} MiB, under pressure from {} "
             "MiB, critical from {} MiB",
             budget >> 20, trigger_gc_memory >> 20, pressure_gc_memory >> 20,
             critical_gc_memory >> 20);
}

void TextureCache::ReviseMemoryMarks(bool live) {
    if (start_budget <= 0) {
        return;
    }
    const auto now = instance.QueryMemoryBudget();
    auto revised = TextureMemory::RevisedBudget(marks_budget, start_budget,
                                                static_cast<s64>(now.budget),
                                                static_cast<s64>(instance.GetDeviceLocalCap()));
    if (live) {
        revised = live_budget.Confirm(revised);
        // Windows moving the game's memory to system memory counts, whatever its budget reads.
        // Once per new Windows reading. None (the counters unavailable or stale) or the same one
        // again: the watch keeps its state, holding the marks while active, counting nothing.
        auto spill = TextureMemory::SpillWatch::Answer{spill_watch.Active(), std::nullopt};
        if (now.residency_sample != 0 && now.residency_sample != spill_sample) {
            spill_sample = now.residency_sample;
            spill = spill_watch.Step(static_cast<s64>(now.usage), static_cast<s64>(now.spilled),
                                     marks_budget);
        }
        if (Common::Log::Enabled && ++spill_readings % 15 == 0) {
            LOG_INFO(Render_Vulkan, "{}: residency: Vulkan's VRAM use {} MiB, resident {} MiB, "
                     "system memory {} MiB (its own {} MiB): spilled {} MiB",
                     "Texture cache", now.usage >> 20, now.resident >> 20, now.non_local >> 20,
                     now.host >> 20, now.spilled >> 20);
        }
        if (spill.hold) {
            revised = spill.budget;
            if (spill.budget) {
                LOG_WARNING(Render_Vulkan,
                            "{}: Windows keeps {} MiB of the game's {} MiB in VRAM (the rest is "
                            "in system memory) while its budget reads {} MiB: the marks drop to "
                            "{} MiB",
                            "Texture cache", now.resident >> 20, now.usage >> 20, now.budget >> 20,
                            *spill.budget >> 20);
            }
        } else if (spill_was_active) {
            LOG_INFO(Render_Vulkan, "{}: the game is all in VRAM again: Windows' budget sets "
                     "the marks again", "Texture cache");
        }
        spill_was_active = spill_watch.Active();
    }
    if (!revised) {
        return;
    }
    std::scoped_lock lock{mutex};
    LOG_INFO(Render_Vulkan,
             "Texture cache: {} Windows' budget for the game is {} MiB (its use {} MiB): "
             "the marks follow it, {} -> {} MiB",
             live ? "during play" : "at a load", now.budget >> 20, now.usage >> 20,
             marks_budget >> 20, *revised >> 20);
    SetMemoryMarks(*revised);
}

TextureCache::~TextureCache() = default;

void TextureCache::ProcessDownloadImages() {
    std::unique_lock lk{download_images_mutex};
    if (download_images.empty()) {
        return;
    }
    for (const ImageId image_id : download_images) {
        DownloadImageMemory(image_id, false); // written back after the one wait below
    }
    download_images.clear();
    scheduler.Finish();
    scheduler.PopPendingOperations();
}

void TextureCache::DownloadImageMemory(ImageId image_id, bool sync) {
    Image& image = slot_images[image_id];
    if (False(image.flags & ImageFlagBits::GpuModified)) {
        return;
    }
    auto& download_buffer = buffer_cache.GetUtilityBuffer(MemoryUsage::Download);
    const u32 download_size = image.info.pitch * image.info.size.height * image.info.size.depth *
                              image.info.resources.layers * (image.info.num_bits / 8);
    ASSERT(download_size <= image.info.guest_size);
    const auto [download, offset] = download_buffer.Map(download_size);
    download_buffer.Commit();
    const vk::BufferImageCopy image_download = {
        .bufferOffset = offset,
        .bufferRowLength = image.info.pitch,
        .bufferImageHeight = image.info.size.height,
        .imageSubresource =
            {
                .aspectMask = image.info.props.is_depth ? vk::ImageAspectFlagBits::eDepth
                                                        : vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {image.info.size.width, image.info.size.height, image.info.size.depth},
    };
    scheduler.EndRendering();
    const auto cmdbuf = scheduler.Commands();
    image.Transit(vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead, {});
    cmdbuf.copyImageToBuffer(image.GetImage(), vk::ImageLayout::eTransferSrcOptimal,
                             download_buffer.Handle(), image_download);

    // FAST_CPU_GUARD: each write is logged (download_log.h), so the constants Stage A copied
    // before it are rebound by B from the guest bytes.
    if (sync) {
        scheduler.Finish();
        g_download_log.Begin(image.info.guest_address, download_size);
        Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(image.info.guest_address),
                                                  download, download_size);
        g_download_log.End();
    } else {
        scheduler.DeferPriorityOperation(
            [this, device_addr = image.info.guest_address, download, download_size] {
                g_download_log.Begin(device_addr, download_size);
                Core::Memory::Instance()->TryWriteBacking(std::bit_cast<u8*>(device_addr), download,
                                                          download_size);
                g_download_log.End();
            });
    }
}

void TextureCache::MarkAsMaybeDirty(ImageId image_id, Image& image) {
    image.InvalidateFastUpdate();
    if (False(image.flags & ImageFlagBits::MaybeCpuDirty)) {
        // A second fault on this shared page may occur after the guest has written
        // some bytes. Only the first fault on a fully watched, clean image is a baseline.
        const bool can_snapshot = image.IsTracked() && False(image.flags & ImageFlagBits::Dirty) &&
                                  image.track_addr == image.info.guest_address &&
                                  image.track_addr_end - image.track_addr == image.info.guest_size;
        const std::span<u64> baseline_mips = True(image.flags & ImageFlagBits::GpuModified)
            ? std::span<u64>{image.mip_hashes.data(), image.mip_hashes.size()} : std::span<u64>{};
        u32 seeded = 0;
        image.hash = can_snapshot ? SmallImageFingerprint(image.info, baseline_mips, &seeded) : 0;
        image.baseline_mips |= seeded;
    }
    image.flags |= ImageFlagBits::MaybeCpuDirty;
    UntrackImage(image_id);
}

void TextureCache::InvalidateMemory(VAddr addr, size_t size, TextureMemory::Invalidation source) {
    if (size == 0) {
        return;
    }
    std::scoped_lock lock{mutex};
    const auto pages_start = PageManager::GetPageAddr(addr);
    const auto pages_end = PageManager::GetNextPageAddr(addr + size - 1);
    ForEachImageInRegion(pages_start, pages_end - pages_start, [&](ImageId image_id, Image& image) {
        const auto image_begin = image.info.guest_address;
        const auto image_end = image.info.guest_address + image.info.guest_size;
        if (image.Overlaps(addr, size)) {
            // Untrack the entire notification range as before. Only confirmed writes may
            // discard mip baselines; RefreshImage compares the others on their next use.
            if (image.baseline_mips != 0) {
                TextureMemory::ForgetWrittenBaselines(image, addr, size, source);
            }
            image.InvalidateFastUpdate();
            image.flags |= ImageFlagBits::CpuDirty;
            UntrackImage(image_id);
        } else if (image.info.guest_size <= 2 * TRACKER_BYTES_PER_PAGE -
                                           (image_begin - PageManager::GetPageAddr(image_begin))) {
            // At most two pages. Capture the baseline before either page is released:
            // writes on the first released page can precede a fault on the second.
            MarkAsMaybeDirty(image_id, image);
        } else if (pages_end < image_end) {
            // This page access may or may not modify the image.
            // We should not mark it as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            // Remove tracking from this page only.
            UntrackImageHead(image_id);
        } else if (image_begin < pages_start) {
            // This page access does not modify the image but the page should be untracked.
            // We should not mark this image as dirty now. If it really was modified
            // it will receive more invalidations on its other pages.
            UntrackImageTail(image_id);
        } else {
            // Image begins and ends on this page so it can not receive any more invalidations.
            // We will check it's hash later to see if it really was modified.
            MarkAsMaybeDirty(image_id, image);
        }
    });
}

void TextureCache::InvalidateMemoryFromGPU(VAddr address, size_t max_size) {
    std::scoped_lock lock{mutex};
    // Mark the image at the written address, then follow images stored right after it
    // (e.g. the chroma planes after a luma plane; upstream #5599).
    const VAddr end = address + max_size;
    VAddr next = address;
    while (next < end) {
        VAddr next_end = 0;
        ForEachImageWithAddress(next, [&](ImageId image_id, Image& image) {
            // Ensure image is reuploaded when accessed again.
            image.InvalidateFastUpdate();
            image.flags |= ImageFlagBits::GpuDirty;
            next_end = std::max<VAddr>(next_end, next + image.info.guest_size);
        });
        next = next_end > next ? next_end : end;
    }
}

void TextureCache::UnmapMemory(VAddr cpu_addr, size_t size) {
    std::scoped_lock lk{mutex};

    ImageIds deleted_images;
    ForEachImageInRegion(cpu_addr, size, [&](ImageId id, Image&) { deleted_images.push_back(id); });
    for (const ImageId id : deleted_images) {
        // TODO: Download image data back to host.
        FreeImage(id);
    }
}

ImageId TextureCache::ResolveDepthOverlap(const ImageInfo& requested_info, BindingType binding,
                                          ImageId cache_image_id) {
    auto& cache_image = slot_images[cache_image_id];

    if (!cache_image.info.props.is_depth && !requested_info.props.is_depth) {
        return {};
    }

    const bool stencil_match =
        requested_info.props.has_stencil == cache_image.info.props.has_stencil;
    const bool bpp_match = requested_info.num_bits == cache_image.info.num_bits;

    // If an image in the cache has less slices we need to expand it
    bool recreate = !cache_image.info.resources.Contains(requested_info.resources);

    switch (binding) {
    case BindingType::Texture:
        // The guest requires a depth sampled texture, but cache can offer only Rxf. Need to
        // recreate the image.
        recreate |= requested_info.props.is_depth && !cache_image.info.props.is_depth;
        break;
    case BindingType::Storage:
        // If the guest is going to use previously created depth as storage, the image needs to be
        // recreated. (TODO: Probably a case with linear rgba8 aliasing is legit)
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::RenderTarget:
        // Render target can have only Rxf format. If the cache contains only Dx[S8] we need to
        // re-create the image.
        ASSERT(!requested_info.props.is_depth);
        recreate |= cache_image.info.props.is_depth;
        break;
    case BindingType::DepthTarget:
        // The guest has requested previously allocated texture to be bound as a depth target.
        // In this case we need to convert Rx float to a Dx[S8] as requested
        recreate |= !cache_image.info.props.is_depth;

        // The guest is trying to bind a depth target and cache has it. Need to be sure that aspects
        // and bpp match
        recreate |= cache_image.info.props.is_depth && !(stencil_match && bpp_match);
        break;
    default:
        break;
    }

    if (recreate) {
        auto new_info = requested_info;
        new_info.resources = std::max(requested_info.resources, cache_image.info.resources);
        const auto new_image_id = InsertImage(new_info);
        RegisterImage(new_image_id);

        // Insertion may grow slot storage and move every image.
        auto& source_image = slot_images[cache_image_id];
        // Inherit image usage
        auto& new_image = slot_images[new_image_id];
        // Layers or levels the source did not have start initialised (upstream #5229).
        new_image.usage = source_image.usage;
        if (new_info.num_samples == 1 &&
            (new_info.resources.layers > source_image.info.resources.layers ||
             new_info.resources.levels > source_image.info.resources.levels)) {
            RefreshImage(new_image);
        }
        new_image.flags &= ~ImageFlagBits::Dirty;
        // When creating a depth buffer through overlap resolution don't clear it on first use.
        new_image.info.meta_info.htile_clear_mask = 0;

        if (source_image.info.num_samples == 1 && new_info.num_samples == 1) {
            // Perform depth<->color copy using the intermediate copy buffer.
            // maintenance8 permits only specific color/depth format pairs, not arbitrary
            // equal-byte formats (e.g. RGBA8 -> D32S8 at reduced render resolutions).
            // Preserve bit reinterpretation through the buffer path for cross-aspect copies.
            // Same aspects only (upstream #5261): D32 <-> D32S8 goes through the buffer.
            if (instance.IsMaintenance8Supported() &&
                source_image.info.props.is_depth == new_info.props.is_depth &&
                source_image.aspect_mask == new_image.aspect_mask) {
                new_image.CopyImage(source_image);
            } else {
                const auto& copy_buffer = buffer_cache.GetUtilityBuffer(MemoryUsage::DeviceLocal);
                new_image.CopyImageWithBuffer(source_image, copy_buffer.Handle(), 0);
            }
        } else if (source_image.info.num_samples == 1 && new_info.props.is_depth &&
                   new_info.num_samples > 1) {
            // Perform a rendering pass to transfer the channels of source as samples in dest.
            source_image.Transit(vk::ImageLayout::eShaderReadOnlyOptimal,
                                 vk::AccessFlagBits2::eShaderRead, {});
            new_image.Transit(vk::ImageLayout::eDepthAttachmentOptimal,
                              vk::AccessFlagBits2::eDepthStencilAttachmentWrite, {});
            // The destination's actual sample count (upstream #5595: host limits).
            blit_helper.ReinterpretColorAsMsDepth(
                new_info.size.width, new_info.size.height,
                static_cast<u32>(new_image.backing->image.image_ci.samples),
                source_image.info.pixel_format, new_info.pixel_format, source_image.GetImage(),
                new_image.GetImage());
        } else {
            LOG_WARNING(Render_Vulkan, "Unimplemented depth overlap copy");
        }

        // Free the cache image.
        FreeImage(cache_image_id);
        return new_image_id;
    }

    // Will be handled by view
    return cache_image_id;
}

std::tuple<ImageId, int, int> TextureCache::ResolveOverlap(const ImageInfo& image_info,
                                                           BindingType binding,
                                                           ImageId cache_image_id,
                                                           ImageId merged_image_id) {
    auto& cache_image = slot_images[cache_image_id];
    const bool safe_to_delete =
        scheduler.CurrentTick() - cache_image.tick_accessed_last > NumFramesBeforeRemoval;

    // Equal address
    if (image_info.guest_address == cache_image.info.guest_address) {
        const u32 lhs_block_size = image_info.num_bits * image_info.num_samples;
        const u32 rhs_block_size = cache_image.info.num_bits * cache_image.info.num_samples;
        if (image_info.BlockDim() != cache_image.info.BlockDim() ||
            lhs_block_size != rhs_block_size) {
            // Very likely this kind of overlap is caused by allocation from a pool.
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        if (const auto depth_image_id = ResolveDepthOverlap(image_info, binding, cache_image_id)) {
            return {depth_image_id, -1, -1};
        }

        // Compressed view of uncompressed image with same block size.
        if (image_info.props.is_block && !cache_image.info.props.is_block) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        if (image_info.guest_size == cache_image.info.guest_size &&
            (image_info.type == AmdGpu::ImageType::Color3D ||
             cache_image.info.type == AmdGpu::ImageType::Color3D)) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        const bool guest_size_only =
            image_info.tile_mode == cache_image.info.tile_mode &&
            image_info.size == cache_image.info.size &&
            image_info.pitch == cache_image.info.pitch && image_info.resources.levels == 1 &&
            cache_image.info.resources.levels == 1 && image_info.resources.layers == 1 &&
            cache_image.info.resources.layers == 1;

        // Size and resources are less than or equal, use image view.
        if (image_info.pixel_format != cache_image.info.pixel_format ||
            image_info.guest_size <= cache_image.info.guest_size || guest_size_only) {
            auto result_id = merged_image_id ? merged_image_id : cache_image_id;
            const auto& result_image = slot_images[result_id];
            const bool is_compatible =
                IsVulkanFormatCompatible(result_image.info.pixel_format, image_info.pixel_format);
            return {is_compatible ? result_id : ImageId{}, -1, -1};
        }

        // Size and resources are greater, expand the image.
        if (image_info.type == cache_image.info.type &&
            !cache_image.info.resources.Contains(image_info.resources)) {
            return {ExpandImage(image_info, cache_image_id), -1, -1};
        }

        // Size is greater but resources are not, because the tiling mode is different.
        // Likely the address is reused for a image with a different tiling mode.
        if (image_info.tile_mode != cache_image.info.tile_mode) {
            if (safe_to_delete) {
                FreeImage(cache_image_id);
            }
            return {merged_image_id, -1, -1};
        }

        // Enhanced debug logging for unreachable case
        // Calculate expected size based on format and dimensions
        u64 expected_size =
            (static_cast<u64>(image_info.size.width) * static_cast<u64>(image_info.size.height) *
             static_cast<u64>(image_info.size.depth) * static_cast<u64>(image_info.num_bits) / 8);
        LOG_ERROR(Render_Vulkan,
                  "Unresolvable image overlap with equal memory address:\n"
                  "=== OLD IMAGE (cached) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  Last accessed:  tick {}\n"
                  "  Safe to delete: {}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== NEW IMAGE (requested) ===\n"
                  "  Address:        {:#x}\n"
                  "  Size:           {:#x} bytes\n"
                  "  Format:         {}\n"
                  "  Type:           {}\n"
                  "  Width:          {}\n"
                  "  Height:         {}\n"
                  "  Depth:          {}\n"
                  "  Pitch:          {}\n"
                  "  Mip levels:     {}\n"
                  "  Array layers:   {}\n"
                  "  Samples:        {}\n"
                  "  Tile mode:      {:#x}\n"
                  "  Block size:     {} bits\n"
                  "  Is block-comp:  {}\n"
                  "  Guest size:     {:#x}\n"
                  "  isPow2:         {}\n"
                  "  Alt tile:       {}\n"
                  "\n"
                  "=== COMPARISON ===\n"
                  "  Same format:           {}\n"
                  "  Same type:             {}\n"
                  "  Same tile mode:        {}\n"
                  "  Same block size:       {}\n"
                  "  Same BlockDim:         {}\n"
                  "  Same pitch:            {}\n"
                  "  Same pow2:             {}\n"
                  "  Same alt tile:         {}\n"
                  "  Old resources <= new:  {} (old: {}, new: {})\n"
                  "  Old size <= new size:  {}\n"
                  "  Expected size (calc):  {} bytes\n"
                  "  Size ratio (new/expected): {:.2f}x\n"
                  "  Size ratio (new/old):  {:.2f}x\n"
                  "  Old vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  New vs expected diff:  {} bytes ({:+.2f}%)\n"
                  "  Merged image ID:       {}\n"
                  "  Binding type:          {}\n"
                  "  Current tick:          {}\n"
                  "  Age (ticks since last access): {}",

                  // Old image details
                  cache_image.info.guest_address, cache_image.info.guest_size,
                  vk::to_string(cache_image.info.pixel_format),
                  static_cast<int>(cache_image.info.type), cache_image.info.size.width,
                  cache_image.info.size.height, cache_image.info.size.depth, cache_image.info.pitch,
                  cache_image.info.resources.levels, cache_image.info.resources.layers,
                  cache_image.info.num_samples, static_cast<u32>(cache_image.info.tile_mode),
                  cache_image.info.num_bits, +cache_image.info.props.is_block,
                  cache_image.info.guest_size, cache_image.tick_accessed_last, safe_to_delete,
                  bool(cache_image.info.props.is_pow2), cache_image.info.alt_tile,

                  // New image details
                  image_info.guest_address, image_info.guest_size,
                  vk::to_string(image_info.pixel_format), static_cast<int>(image_info.type),
                  image_info.size.width, image_info.size.height, image_info.size.depth,
                  image_info.pitch, image_info.resources.levels, image_info.resources.layers,
                  image_info.num_samples, static_cast<u32>(image_info.tile_mode),
                  image_info.num_bits, image_info.props.is_block, image_info.guest_size,
                  bool(image_info.props.is_pow2), image_info.alt_tile,

                  // Comparison
                  (image_info.pixel_format == cache_image.info.pixel_format),
                  (image_info.type == cache_image.info.type),
                  (image_info.tile_mode == cache_image.info.tile_mode),
                  (image_info.num_bits == cache_image.info.num_bits),
                  (image_info.BlockDim() == cache_image.info.BlockDim()),
                  (image_info.pitch == cache_image.info.pitch),
                  (image_info.props.is_pow2 == cache_image.info.props.is_pow2),
                  (image_info.alt_tile == cache_image.info.alt_tile),
                  (cache_image.info.resources <= image_info.resources),
                  cache_image.info.resources.levels, image_info.resources.levels,
                  (cache_image.info.guest_size <= image_info.guest_size), expected_size,

                  // Size ratios
                  static_cast<double>(image_info.guest_size) / expected_size,
                  static_cast<double>(image_info.guest_size) / cache_image.info.guest_size,

                  // Difference between actual and expected sizes with percentages
                  static_cast<s64>(cache_image.info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(cache_image.info.guest_size) / expected_size - 1.0) * 100.0,

                  static_cast<s64>(image_info.guest_size) - static_cast<s64>(expected_size),
                  (static_cast<double>(image_info.guest_size) / expected_size - 1.0) * 100.0,

                  merged_image_id.index, static_cast<int>(binding), scheduler.CurrentTick(),
                  scheduler.CurrentTick() - cache_image.tick_accessed_last);

        UNREACHABLE_MSG("Encountered unresolvable image overlap with equal memory address.");
    }

    // Right overlap, the image requested is a possible subresource of the image from cache.
    if (image_info.guest_address > cache_image.info.guest_address) {
        if (auto mip = image_info.MipOf(cache_image.info); mip >= 0) {
            if (auto slice = image_info.SliceOf(cache_image.info, mip); slice >= 0) {
                return {cache_image_id, mip, slice};
            }
        }

        // Image isn't a subresource but a chance overlap.
        if (safe_to_delete) {
            FreeImage(cache_image_id);
        }

        return {{}, -1, -1};
    } else {
        // Left overlap, the image from cache is a possible subresource of the image requested
        if (auto mip = cache_image.info.MipOf(image_info); mip >= 0) {
            if (auto slice = cache_image.info.SliceOf(image_info, mip); slice >= 0) {
                // We have a larger image created and a separate one, representing a subres of it
                // bound as render target. In this case we need to rebind render target.
                if (cache_image.binding.is_target) {
                    cache_image.binding.needs_rebind = 1u;
                    if (merged_image_id) {
                        GetImage(merged_image_id).binding.is_target = 1u;
                    }

                    FreeImage(cache_image_id);
                    return {merged_image_id, -1, -1};
                }

                // If we don't have an allocated image, we create one here
                // Otherwise it's later created from guest memory and the GPU data is lost
                // And reads/writes go to different images (upstream #5433).
                if (!merged_image_id) {
                    merged_image_id = InsertImage(image_info);
                    RegisterImage(merged_image_id);
                    RefreshImage(slot_images[merged_image_id]);
                    TrackImage(merged_image_id);
                }
                auto& merged_image = slot_images[merged_image_id];
                merged_image.CopyMip(cache_image, mip, slice);
                FreeImage(cache_image_id);
            }
        }
    }

    return {merged_image_id, -1, -1};
}

ImageId TextureCache::ExpandImage(const ImageInfo& info, ImageId image_id) {
    const auto& old = slot_images[image_id];
    const u32 reserve = test_mip_reuse && info.resources.levels == 2 && old.native_stereo &&
                                IsGrowingMipChain(old.info, info)
                            ? std::bit_width(info.size.width)
                            : 0;
    const auto new_image_id = InsertImage(info, reserve);
    RegisterImage(new_image_id);

    auto& src_image = slot_images[image_id];
    auto& new_image = slot_images[new_image_id];

    // Only carry over the old contents when they hold GPU-written data that guest memory lacks.
    // A CPU-dirty source is stale (e.g. a streamed texture rewritten in a reused pool slot);
    // copying it would overwrite the fresh upload with old data.
    const bool src_has_gpu_data = src_image.SafeToDownload(); // GPU-modified, not dirty

    RefreshImage(new_image);
    if (src_has_gpu_data) {
        new_image.CopyImage(src_image);
    }

    if (src_image.binding.is_bound || src_image.binding.is_target) {
        src_image.binding.needs_rebind = 1u;
    }

    FreeImage(image_id);

    TrackImage(new_image_id);
    new_image.flags &= ~ImageFlagBits::Dirty;
    if (src_has_gpu_data) {
        new_image.flags |= ImageFlagBits::GpuModified;
    }
    return new_image_id;
}

bool TextureCache::TryGrowMipChain(const ImageInfo& info, ImageId id) {
    auto& image = slot_images[id];
    if (!image.native_stereo || !image.backing ||
        image.backing->image.image_ci.mipLevels < info.resources.levels ||
        image.backing_images.size() != 1 || image.backing->num_samples != 1 ||
        image.binding.is_bound || image.binding.is_target || image.binding.needs_rebind ||
        image.binding.force_general || image.scene_proxy || image.sky_twin || image.depth_id ||
        image.usage.vo_surface || True(image.flags & ImageFlagBits::Dirty) ||
        image.track_addr != image.info.guest_address ||
        image.track_addr_end != image.info.guest_address + image.info.guest_size ||
        !IsGrowingMipChain(image.info, info) || buffer_cache.IsRetileSource(id)) {
        return false;
    }
    if (readback_linear_images) {
        std::scoped_lock lock{download_images_mutex};
        if (download_images.contains(id)) {
            return false;
        }
    }

    const auto old_levels = image.info.resources.levels;
    auto& states = image.backing->subresource_states;
    if (states.empty()) {
        states.resize(old_levels, image.backing->state);
    }
    // The spare physical levels have never been transitioned or exposed through a view.
    states.resize(info.resources.levels);
    image.InvalidateFastUpdate();
    image.RenewIdentity();
    ++registry_epoch;

    const auto old_end = image.track_addr_end;
    const auto new_end = info.guest_address + info.guest_size;
    // Several small mips can share one CPU page. Add a watcher only when the image
    // crosses into a new page, so its eventual UntrackImage balances every increment.
    if (tracker.GetPageAddr(old_end - 1) != tracker.GetPageAddr(new_end - 1)) {
        const auto first_new_page = tracker.GetNextPageAddr(old_end - 1);
        tracker.UpdatePageWatchers<true>(first_new_page, new_end - first_new_page);
    }
    image.track_addr_end = new_end;
    const u64 old_last_bucket = (old_end - 1) >> Traits::PageBits;
    const u64 new_last_bucket = (new_end - 1) >> Traits::PageBits;
    for (u64 bucket = old_last_bucket + 1; bucket <= new_last_bucket; ++bucket) {
        page_table[bucket].push_back(id);
    }
    total_used_memory += Common::AlignUp(info.guest_size, 1024) -
                         Common::AlignUp(image.info.guest_size, 1024);
    image.info.mips_layout[old_levels] = info.mips_layout[old_levels];
    image.info.resources.levels = info.resources.levels;
    image.info.guest_size = info.guest_size;
    image.mip_hashes.assign(info.resources.levels, 0);
    image.baseline_mips = 0;
    image.flags = ImageFlagBits::Registered | ImageFlagBits::GpuDirty;
    RefreshImage(image, old_levels);
    return true;
}

ImageId TextureCache::FindImage(ImageDesc& desc, bool exact_fmt) {
    FastRender::AssertRecordingAccess();
    const auto& info = desc.info;
    ASSERT(info.guest_address != 0);

    std::scoped_lock lock{mutex};
    ImageIds image_ids;
    ImageId image_id{};

    // A perfect match found before, while no image was registered or unregistered since, is
    // still the perfect match: skip the page-table walk.
    auto& memo = find_image_memo[((info.guest_address >> 8) ^ (info.guest_address >> 20) ^
                                  info.guest_size ^ static_cast<u64>(info.pixel_format) * 31) &
                                 (FindImageMemoSize - 1)];
    if (memo.epoch == registry_epoch.load() && memo.guest_address == info.guest_address &&
        memo.guest_size == info.guest_size && memo.size == info.size &&
        memo.pixel_format == info.pixel_format && memo.type == info.type &&
        memo.exact_fmt == exact_fmt) {
        image_id = memo.image_id;
    } else {
        ForEachImageInRegion(info.guest_address, info.guest_size,
                             [&](ImageId id, Image&) { image_ids.push_back(id); });

        // Check for a perfect match first
        for (const auto& cache_id : image_ids) {
            auto& cache_image = slot_images[cache_id];
            if (cache_image.info.guest_address != info.guest_address) {
                continue;
            }
            if (cache_image.info.guest_size != info.guest_size) {
                continue;
            }
            if (cache_image.info.size != info.size) {
                continue;
            }
            if (!IsVulkanFormatCompatible(cache_image.info.pixel_format, info.pixel_format) ||
                (cache_image.info.type != info.type && info.size != Extent3D{1, 1, 1})) {
                continue;
            }
            if (exact_fmt && info.pixel_format != cache_image.info.pixel_format) {
                continue;
            }
            image_id = cache_id;
        }
        if (image_id) {
            memo = {.guest_address = info.guest_address,
                    .guest_size = info.guest_size,
                    .size = info.size,
                    .pixel_format = info.pixel_format,
                    .type = info.type,
                    .exact_fmt = exact_fmt,
                    .epoch = registry_epoch.load(),
                    .image_id = image_id};
        }
    }

    // Try to resolve overlaps (if any)
    int view_mip{-1};
    int view_slice{-1};
    if (!image_id && test_mip_reuse && image_ids.size() == 1 &&
        info.resources.levels > slot_images[image_ids.front()].info.resources.levels &&
        TryGrowMipChain(info, image_ids.front())) {
        image_id = image_ids.front();
    }
    if (!image_id) {
        for (const auto& cache_id : image_ids) {
            view_mip = -1;
            view_slice = -1;

            const auto& merged_info = image_id ? slot_images[image_id].info : info;
            auto [overlap_image_id, overlap_view_mip, overlap_view_slice] =
                ResolveOverlap(merged_info, desc.type, cache_id, image_id);
            if (overlap_image_id) {
                image_id = overlap_image_id;
                view_mip = overlap_view_mip;
                view_slice = overlap_view_slice;
            }
        }
    }

    if (image_id) {
        Image& image_resolved = slot_images[image_id];
        if (exact_fmt && info.pixel_format != image_resolved.info.pixel_format) {
            // Cannot reuse this image as we need the exact requested format.
            image_id = {};
        } else if (!image_resolved.info.resources.Contains(info.resources)) {
            // The image was clearly picked up wrong.
            FreeImage(image_id);
            image_id = {};
            LOG_WARNING(Render_Vulkan, "Image overlap resolve failed");
        }
    }
    // Create and register a new image
    if (!image_id) {
        image_id = InsertImage(info);
        RegisterImage(image_id);
    }

    Image& image = slot_images[image_id];
    image.tick_accessed_last = scheduler.CurrentTick();
    TouchImage(image);

    // If the image requested is a subresource of the image from cache record its location.
    if (view_mip > 0) {
        desc.view_info.range.base.level = view_mip;
    }
    if (view_slice > 0) {
        desc.view_info.range.base.layer = view_slice;
    }

    return image_id;
}

void TextureCache::MarkFound(ImageId image_id) {
    std::scoped_lock lock{mutex};
    Image& image = slot_images[image_id];
    image.tick_accessed_last = scheduler.CurrentTick();
    TouchImage(image);
}

ImageId TextureCache::FindImageFromRange(VAddr address, size_t size, bool ensure_valid) {
    ImageIds image_ids;
    ForEachImageWithAddress(address, [&](ImageId image_id, Image& image) {
        if (ensure_valid && !image.SafeToDownload()) {
            return;
        }
        image_ids.push_back(image_id);
    });
    if (image_ids.size() == 1) {
        // Sometimes image size might not exactly match with requested buffer size
        // If we only found 1 candidate image use it without too many questions.
        return image_ids.back();
    }
    if (!image_ids.empty()) {
        for (s32 i = 0; i < image_ids.size(); ++i) {
            Image& image = slot_images[image_ids[i]];
            if (image.info.guest_size == size) {
                return image_ids[i];
            }
        }
        LOG_WARNING(Render_Vulkan,
                    "Failed to find exact image match for copy addr={:#x}, size={:#x}", address,
                    size);
    }
    return {};
}

ImageView& TextureCache::FindTexture(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    if (desc.type == BindingType::Storage) {
        image.flags |= ImageFlagBits::GpuModified;
        ++image.write_serial;
        if (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8) &&
            image.info.guest_address != 0) {
            std::unique_lock lk{download_images_mutex};
            download_images.emplace(image_id);
        }
    }
    UpdateImage(image_id);
    // Sky detail: a sky or moon texture sampled as the game samples it, through its sharper copy.
    if (image.sky_twin && desc.type == BindingType::Texture && !image.binding.force_general &&
        !image.binding.is_target) {
        if (ImageView* view = image.sky_twin->View(desc.view_info)) {
            return *view;
        }
    }
    return image.FindView(desc.view_info);
}

bool TextureCache::RegisterMeta(VAddr address, MetaDataInfo info) {
    const auto it = surface_metas.find(address);
    if (it == surface_metas.end()) {
        surface_metas.emplace(address, info);
        return true;
    }
    auto& registered = it.value();
    if (registered.type != info.type || registered.owner_uid != info.owner_uid) {
        registered = info;
        return true;
    }
    // Preserve the current clear state when the same render target is rebound.
    registered.owner_id = info.owner_id;
    registered.num_samples = info.num_samples;
    return false;
}

void TextureCache::UnregisterMeta(VAddr address, u64 owner_uid) {
    const auto it = surface_metas.find(address);
    if (it != surface_metas.end() && it->second.owner_uid == owner_uid) {
        surface_metas.erase(it);
    }
}

ImageView& TextureCache::FindRenderTarget(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    image.flags |= ImageFlagBits::GpuModified;
    ++image.write_serial;
    if (readback_linear_images && (!image.info.props.is_tiled || image.info.size.width <= 8)) {
        std::unique_lock lk{download_images_mutex};
        download_images.emplace(image_id);
    }
    image.usage.render_target = 1u;
    UpdateImage(image_id);

    // Register meta data for this color buffer (a new entry starts cleared: MetaClearEpoch)
    const auto register_meta = [&](VAddr& current, VAddr address, MetaType type) {
        if (current != address) {
            UnregisterMeta(current, image.image_uid);
            current = address;
        }
        if (address && RegisterMeta(address, MetaDataInfo{
                                                 .type = type,
                                                 .owner_id = image_id,
                                                 .owner_uid = image.image_uid,
                                                 .num_samples = image.info.num_samples,
                                             })) {
            meta_clear_epoch.fetch_add(1, std::memory_order_relaxed);
        }
    };
    register_meta(image.info.meta_info.cmask_addr, desc.info.meta_info.cmask_addr,
                  MetaType::CMask);
    register_meta(image.info.meta_info.fmask_addr, desc.info.meta_info.fmask_addr,
                  MetaType::FMask);

    return image.FindView(desc.view_info, false);
}

ImageView& TextureCache::FindDepthTarget(ImageId image_id, const ImageDesc& desc) {
    Image& image = slot_images[image_id];
    image.flags |= ImageFlagBits::GpuModified;
    ++image.write_serial;
    image.usage.depth_target = 1u;
    UpdateImage(image_id);

    // Register meta data for this depth buffer (a new entry: MetaClearEpoch)
    const VAddr htile_addr = desc.info.meta_info.htile_addr;
    if (image.info.meta_info.htile_addr != htile_addr) {
        UnregisterMeta(image.info.meta_info.htile_addr, image.image_uid);
        image.info.meta_info.htile_addr = htile_addr;
    }
    if (htile_addr && RegisterMeta(htile_addr,
                                   MetaDataInfo{
                                       .type = MetaType::HTile,
                                       .owner_id = image_id,
                                       .owner_uid = image.image_uid,
                                       .num_samples = image.info.num_samples,
                                       .clear_mask = image.info.meta_info.htile_clear_mask,
                                   })) {
        meta_clear_epoch.fetch_add(1, std::memory_order_relaxed);
    }

    AssociateStencil(image_id, desc.info);

    // Creating a stencil may have moved the slot storage.
    return slot_images[image_id].FindView(desc.view_info, false);
}

void TextureCache::AssociateStencil(ImageId depth_id, const ImageInfo& depth_info) {
    if (depth_info.stencil_addr == 0 || depth_info.stencil_addr == depth_info.guest_address ||
        !depth_info.props.has_stencil || depth_info.stencil_size == 0) {
        return;
    }
    ImageId stencil_id{};
    ForEachImageInRegion(
        depth_info.stencil_addr, depth_info.stencil_size, [&](ImageId image_id, Image& image) {
            if (image.info.guest_address != depth_info.stencil_addr) {
                return;
            }
            if (image.info.pixel_format == vk::Format::eUndefined ||
                Vulkan::LiverpoolToVK::IsFormatStencilCompatible(image.info.pixel_format)) {
                stencil_id = image_id;
            }
        });
    if (!stencil_id) {
        std::scoped_lock lock{mutex};
        ImageInfo info{};
        info.guest_address = depth_info.stencil_addr;
        info.guest_size = depth_info.stencil_size;
        info.size = depth_info.size;
        stencil_id = InsertImage(info);
        RegisterImage(stencil_id);
    }
    Image& stencil_image = slot_images[stencil_id];
    TouchImage(stencil_image);
    stencil_image.AssociateDepth(depth_id, slot_images[depth_id].image_uid);
}

void TextureCache::RefreshImage(Image& image) {
    RefreshImage(image, 0);
}

void TextureCache::RefreshImage(Image& image, u32 first_mip) {
    // Timed after the clean return: the "texture upload" totals count real refreshes only
    // (VR_DS_AB=a's off windows: timed before it, as before).
    std::optional<Common::Slow::Scope> slow;
    if (!DsAb::FixesOn()) [[unlikely]] {
        slow.emplace(Common::Slow::RefreshImage, image.info.guest_size);
    }
    if (False(image.flags & ImageFlagBits::Dirty) || image.info.num_samples > 1) {
        return;
    }
    if (!slow) {
        slow.emplace(Common::Slow::RefreshImage, image.info.guest_size);
    }
    RENDERER_TRACE;
    TRACE_HINT(fmt::format("{:x}:{:x}", image.info.guest_address, image.info.guest_size));

    if ((image.flags & ImageFlagBits::Dirty) == ImageFlagBits::MaybeCpuDirty &&
        image.hash != 0 && image.hash == SmallImageFingerprint(image.info)) {
        image.flags &= ~ImageFlagBits::MaybeCpuDirty;
        return;
    }

    ++image.write_serial; // the normal refresh path can replace the image's contents
    const u32 num_layers = image.info.resources.layers;
    const u32 num_mips = image.info.resources.levels;
    const bool is_gpu_modified = True(image.flags & ImageFlagBits::GpuModified);
    const bool is_gpu_dirty = True(image.flags & ImageFlagBits::GpuDirty);

    boost::container::small_vector<vk::BufferImageCopy, 14> image_copies;
    for (u32 m = first_mip; m < num_mips; m++) {
        const u32 width = std::max(image.info.size.width >> m, 1u);
        const u32 height = std::max(image.info.size.height >> m, 1u);
        const u32 depth =
            image.info.props.is_volume ? std::max(image.info.size.depth >> m, 1u) : 1u;
        const auto [mip_size, mip_pitch, mip_height, mip_offset] = image.info.mips_layout[m];

        // Protect GPU modified resources from accidental CPU reuploads.
        if (is_gpu_modified && !is_gpu_dirty) {
            const u8* addr = std::bit_cast<u8*>(image.info.guest_address);
            const u64 hash = XXH3_64bits(addr + mip_offset, mip_size);
            if (image.mip_hashes[m] == hash) {
                continue;
            }
            image.mip_hashes[m] = hash;
            image.baseline_mips &= ~(1u << m); // uploaded from these bytes now
        }

        const u32 extent_width = mip_pitch ? std::min(mip_pitch, width) : width;
        const u32 extent_height = mip_height ? std::min(mip_height, height) : height;
        image_copies.push_back({
            .bufferOffset = mip_offset,
            .bufferRowLength = mip_pitch,
            .bufferImageHeight = mip_height,
            .imageSubresource{
                .aspectMask = image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
                .mipLevel = m,
                .baseArrayLayer = 0,
                .layerCount = num_layers,
            },
            .imageOffset = {0, 0, 0},
            .imageExtent = {extent_width, extent_height, depth},
        });
    }

    if (image_copies.empty()) {
        image.flags &= ~ImageFlagBits::Dirty;
        return;
    }

    // FAST bit 39 copy-chain probe (counters only): bytes an image-sourced copy just wrote are
    // uploaded into an image again.
    if (FastRender::On(TileManager::TileFromImage)) [[unlikely]] {
        TileManager::NoteImageRefresh(image);
    }

    scheduler.EndRendering();

    // The whole image from a range the game filled with zeros and nothing wrote since (a fill
    // note, BufferCache::DeferFill: a new render target at a load): cleared, in place of a buffer
    // of its size made only to be copied from once.
    if (first_mip == 0 && image_copies.size() == num_mips && !image.info.props.is_depth &&
        !image.info.props.is_block &&
        buffer_cache.IsPendingZeroFill(image.info.guest_address, image.info.guest_size)) {
        if (BufferCache::FillNoteVerify()) {
            // (A test: the upload as before, the bytes it reads compared with zero.)
            buffer_cache.VerifyZeroFill(image.info.guest_address, image.info.guest_size);
        } else {
            image.Clear(vk::ClearValue{}, SubresourceRange{.base = {.level = 0, .layer = 0},
                                                           .extent = image.info.resources});
            image.flags &= ~ImageFlagBits::Dirty;
            buffer_cache.NoteFillCleared(image.info.guest_size);
            return;
        }
    }

    // A bump map with a height made for it (bump_height.h): its own bytes with that height in
    // blue, while the guest's are still the ones it was made from.
    const u8* const bump_bytes =
        bump_heights.Bytes(image.info.guest_address, image.info.guest_size,
                           std::bit_cast<const u8*>(image.info.guest_address));
    const auto [in_buffer, in_offset, staging] =
        bump_bytes != nullptr
            ? buffer_cache.ObtainBufferForBytes(bump_bytes, image.info.guest_size)
            : buffer_cache.ObtainBufferForImage(image.info.guest_address, image.info.guest_size);
    SCOPE_EXIT {
        if (staging) {
            staging->Retire();
        }
    };
    if (auto barrier = in_buffer->GetBarrier(vk::AccessFlagBits2::eTransferRead,
                                             vk::PipelineStageFlagBits2::eTransfer)) {
        scheduler.Commands().pipelineBarrier2(vk::DependencyInfo{
            .dependencyFlags = vk::DependencyFlagBits::eByRegion,
            .bufferMemoryBarrierCount = 1,
            .pBufferMemoryBarriers = &barrier.value(),
        });
    }

    // FAST bit 61 (TileManager::UploadDetile): a tiled colour image is detiled straight into its
    // layers, with Upload's final state; nothing was recorded when it returns false.
    // Sky detail: after the upload, a sky or moon gets its sharper copy (another texture loses
    // one). Views bound through the old state are looked up again: the bind memo keeps views per
    // registry epoch.
    const auto sky = [&] {
        if (sky_detail.AfterUpload(image)) {
            ++registry_epoch;
        }
    };
    if (FastRender::On(TileManager::UploadDetile) &&
        tile_manager.DetileIntoImage(
            image, std::span<const vk::BufferImageCopy>{image_copies.data(), image_copies.size()},
            in_buffer->Handle(), in_offset)) {
        image.flags &= ~ImageFlagBits::Dirty;
        sky();
        return;
    }

    const auto [buffer, offset] =
        tile_manager.DetileImage(in_buffer->Handle(), in_offset, image.info);
    for (auto& copy : image_copies) {
        copy.bufferOffset += offset;
    }

    image.Upload(image_copies, buffer, offset);
    sky();
}

vk::Sampler TextureCache::GetSampler(const AmdGpu::Sampler& sampler,
                                     AmdGpu::BorderColorBuffer border_color_base,
                                     const bool is_depth) {
    // FAST bit 23: a per-thread direct-mapped memo skips the hash, mutex, map lookup and LRU
    // touch per sampler per draw. Keyed by the S# and its use (a compare fetch, upstream #5020).
    // Garbage collection bumps the generation (retired samplers
    // are destroyed through deferred operations); hits refresh the LRU every 256th use.
    static constexpr auto SamplerMemo = static_cast<FastRender::Bit>(23);
    static_assert(sizeof(AmdGpu::Sampler) == 16);
    struct MemoEntry {
        AmdGpu::Sampler key;
        u64 generation;
        vk::Sampler handle;
        u32 uses;
        bool is_depth;
        bool valid;
    };
    thread_local std::array<MemoEntry, 64> memo{};
    MemoEntry* entry = nullptr;
    if (FastRender::On(SamplerMemo)) {
        u64 words[2];
        std::memcpy(words, &sampler, sizeof(words));
        entry = &memo[((words[0] ^ (words[1] * 0x9E3779B97F4A7C15ull) ^ u64(is_depth)) *
                       0xC2B2AE3D27D4EB4Full) >>
                      58];
        if (entry->valid &&
            entry->generation == sampler_generation.load(std::memory_order_acquire) &&
            entry->is_depth == is_depth &&
            std::memcmp(&entry->key, &sampler, sizeof(sampler)) == 0 && (++entry->uses & 255) != 0)
            return entry->handle;
    }
    // Compare and plain uses of one S# need separate samplers.
    const u64 hash = HashCombine(XXH3_64bits(&sampler, sizeof(sampler)), is_depth);

    std::scoped_lock lock{samplers_mutex};
    const auto [it, new_sampler] =
        samplers.try_emplace(hash, instance, sampler, border_color_base, is_depth);
    if (new_sampler) {
        samplers.at(hash).lru_id = sampler_lru_cache.Insert(hash, gc_tick);
    } else {
        sampler_lru_cache.Touch(it->second.lru_id, gc_tick);
    }
    if (entry)
        *entry = {sampler, sampler_generation.load(std::memory_order_relaxed), it->second.Handle(), 1,
                  is_depth, true};
    return it->second.Handle();
}

void TextureCache::RegisterImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered),
               "Trying to register an already registered image");
    image.flags |= ImageFlagBits::Registered;
    ++registry_epoch; // FindImage's memo
    total_used_memory += Common::AlignUp(image.info.guest_size, 1024);
    image.lru_id = lru_cache.Insert(image_id, gc_tick);
    ForEachPage(image.info.guest_address, image.info.guest_size,
                [this, image_id](u64 page) { page_table[page].push_back(image_id); });
}

void TextureCache::UnregisterImage(ImageId image_id) {
    // VR_RETILE_DEFER: a pending re-tile of this image is recorded while it still exists.
    buffer_cache.MaterializeRetilesFrom(image_id);
    Image& image = slot_images[image_id];
    image.InvalidateFastUpdate();
    ASSERT_MSG(True(image.flags & ImageFlagBits::Registered),
               "Trying to unregister an already unregistered image");
    image.flags &= ~ImageFlagBits::Registered;
    ++registry_epoch; // FindImage's memo
    lru_cache.Free(image.lru_id);
    total_used_memory -= Common::AlignUp(image.info.guest_size, 1024);
    ForEachPage(image.info.guest_address, image.info.guest_size, [this, image_id](u64 page) {
        const auto page_it = page_table.find(page);
        if (page_it == nullptr) {
            UNREACHABLE_MSG("Unregistering unregistered page=0x{:x}", page << PageShift);
            return;
        }
        auto& image_ids = *page_it;
        const auto vector_it = std::ranges::find(image_ids, image_id);
        if (vector_it == image_ids.end()) {
            ASSERT_MSG(false, "Unregistering unregistered image in page=0x{:x}", page << PageShift);
            return;
        }
        image_ids.erase(vector_it);
    });
}

void TextureCache::TrackImage(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_begin == image.track_addr && image_end == image.track_addr_end) {
        return;
    }

    if (!image.IsTracked()) {
        // Re-track the whole image
        image.track_addr = image_begin;
        image.track_addr_end = image_end;
        tracker.UpdatePageWatchers<1>(image_begin, image.info.guest_size);
    } else {
        if (image_begin < image.track_addr) {
            TrackImageHead(image_id);
        }
        if (image.track_addr_end < image_end) {
            TrackImageTail(image_id);
        }
    }
}

void TextureCache::TrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_begin = image.info.guest_address;
    if (image_begin == image.track_addr) {
        return;
    }
    ASSERT(image.track_addr != 0 && image_begin < image.track_addr);
    const auto size = image.track_addr - image_begin;
    image.track_addr = image_begin;
    tracker.UpdatePageWatchers<1>(image_begin, size);
}

void TextureCache::TrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    if (!(image.flags & ImageFlagBits::Registered)) {
        return;
    }
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (image_end == image.track_addr_end) {
        return;
    }
    ASSERT(image.track_addr_end != 0 && image.track_addr_end < image_end);
    const auto addr = image.track_addr_end;
    const auto size = image_end - image.track_addr_end;
    image.track_addr_end = image_end;
    tracker.UpdatePageWatchers<1>(addr, size);
}

void TextureCache::UntrackImage(ImageId image_id) {
    auto& image = slot_images[image_id];
    image.InvalidateFastUpdate();
    if (!image.IsTracked()) {
        return;
    }
    const auto addr = image.track_addr;
    const auto size = image.track_addr_end - image.track_addr;
    image.track_addr = 0;
    image.track_addr_end = 0;
    if (size != 0) {
        tracker.UpdatePageWatchers<false>(addr, size);
    }
}

void TextureCache::UntrackImageHead(ImageId image_id) {
    auto& image = slot_images[image_id];
    image.InvalidateFastUpdate();
    const auto image_begin = image.info.guest_address;
    if (!image.IsTracked() || image_begin < image.track_addr) {
        return;
    }
    const auto addr = tracker.GetNextPageAddr(image_begin);
    const auto size = addr - image_begin;
    image.track_addr = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers<false>(image_begin, size);
}

void TextureCache::UntrackImageTail(ImageId image_id) {
    auto& image = slot_images[image_id];
    image.InvalidateFastUpdate();
    const auto image_end = image.info.guest_address + image.info.guest_size;
    if (!image.IsTracked() || image.track_addr_end < image_end) {
        return;
    }
    ASSERT(image.track_addr_end != 0);
    const auto addr = tracker.GetPageAddr(image_end);
    const auto size = image_end - addr;
    image.track_addr_end = addr;
    if (image.track_addr == image.track_addr_end) {
        // This image spans only 2 pages and both are modified,
        // but the image itself was not directly affected.
        // Cehck its hash later.
        MarkAsMaybeDirty(image_id, image);
    }
    tracker.UpdatePageWatchers<false>(addr, size);
}

void TextureCache::GarbageCollectImages() {
    if constexpr (Common::Log::Enabled) {
        // Experiments (logs-on builds only): VR_TEXTURE_GC_FILE names a file read once a second;
        // "0" in it turns the collector off live, anything else (or no file) leaves it on.
        static const char* const file = std::getenv("VR_TEXTURE_GC_FILE");
        static u64 checked_second = 0;
        static bool enabled = true;
        if (file != nullptr) {
            const u64 now_second = static_cast<u64>(
                std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now().time_since_epoch())
                    .count());
            if (now_second != checked_second) {
                checked_second = now_second;
                bool on = true;
                if (FILE* f = std::fopen(file, "r")) {
                    on = std::fgetc(f) != '0';
                    std::fclose(f);
                }
                if (on != enabled) {
                    enabled = on;
                    LOG_WARNING(Render_Vulkan, "Texture GC: {} (VR_TEXTURE_GC_FILE)",
                                on ? "ON" : "OFF");
                }
            }
            if (!enabled) {
                return;
            }
        }
    }
    if (instance.CanReportMemoryUsage()) {
        total_used_memory = instance.GetDeviceMemoryUsage();
    }
    if (total_used_memory < trigger_gc_memory) {
        return;
    }
    std::scoped_lock lock{mutex};
    u32 evictions = 0, writebacks = 0;
    u64 writeback_us = 0;
    // Each synchronous write-back below is a full GPU wait under this lock: at most this many per
    // pass bounds the hitch on a GPU short of memory (a pass may evict 20-40 images). Later ones
    // stay first in line, untouched, for the next pass a frame later (2026-10-18).
    constexpr u32 MaxSyncWritebacksPerPass = 4;
    u32 sync_writebacks = 0;
    bool pressured = false;
    bool aggresive = false;
    u64 ticks_to_destroy = 0;
    size_t num_deletions = 0;

    const u64 second = static_cast<u64>(std::chrono::duration_cast<std::chrono::seconds>(
                                            std::chrono::steady_clock::now().time_since_epoch())
                                            .count());
    u64 below_tick = 0;
    // emergency: still over the critical mark after evicting what was unused for a second.
    const auto configure = [&](bool allow_aggressive, bool emergency = false) {
        pressured = total_used_memory >= pressure_gc_memory;
        aggresive = allow_aggressive && total_used_memory >= critical_gc_memory;
        ticks_to_destroy = aggresive ? 160 : pressured ? 80 : 16;
        ticks_to_destroy = std::min(ticks_to_destroy, gc_tick);
        below_tick = gc_tick - ticks_to_destroy;
        if (!emergency) {
            below_tick = std::min(
                below_tick,
                reclaim_age.Before(second, TextureMemory::IdleSeconds(pressured, aggresive)));
        }
        num_deletions = aggresive ? 40 : pressured ? 20 : 10;
    };
    const auto can_evict = [&](ImageId image_id) {
        const auto& image = slot_images[image_id];
        const bool download = image.SafeToDownload();
        // As in bbport: skipped images neither spend the budget nor stay first in line.
        // Keep GPU-written tiled images: this branch cannot download them correctly. Keep
        // GPU-written two-eye images too: the write-back carries the left eye only, so the image
        // made again from the game's memory would show the left eye's picture to the right eye.
        if (((image.info.IsTiled() || image.native_stereo) && download) ||
            (download && !pressured)) {
            lru_cache.Touch(image.lru_id, gc_tick);
            return false;
        }
        if (download && sync_writebacks >= MaxSyncWritebacksPerPass) {
            return false;
        }
        return true;
    };
    bool critical_ran = false;
    const auto clean_up = [&](ImageId image_id) {
        const bool download = slot_images[image_id].SafeToDownload();
        if (critical_ran) {
            critical_backoff.Evicted(slot_images[image_id].info.guest_address,
                                     slot_images[image_id].info.guest_size);
        }
        if (download) {
            ++sync_writebacks;
            // bbport: finish the write-back while the image still protects its guest pages.
            // A deferred write-back after FreeImage could overwrite newly reused guest memory.
            const auto started = Common::Log::Enabled ? std::chrono::steady_clock::now()
                                                     : std::chrono::steady_clock::time_point{};
            DownloadImageMemory(image_id, true);
            if constexpr (Common::Log::Enabled) {
                ++writebacks;
                writeback_us += std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::steady_clock::now() - started).count();
            }
        }
        FreeImage(image_id);
        ++evictions;
        if (total_used_memory < critical_gc_memory) {
            if (aggresive) {
                num_deletions >>= 2;
                aggresive = false;
                return;
            }
            if (pressured && total_used_memory < pressure_gc_memory) {
                num_deletions >>= 1;
                pressured = false;
            }
        }
    };

    // Try to remove anything old enough and not high priority.
    configure(false);
    TextureMemory::Collect(lru_cache, below_tick, num_deletions, can_evict, clean_up);

    // Over the critical mark the passes below go further; resting when what they evict comes
    // straight back (TextureMemory::CriticalBackoff: the gentle pass above still runs).
    if (critical_backoff.Advance(second)) {
        LOG_INFO(Render_Vulkan,
                 "Texture GC: over the critical mark ({} of {} MiB) {} s running, {} of the {} "
                 "MiB its passes evicted came straight back: they rest {} s",
                 total_used_memory >> 20, critical_gc_memory >> 20,
                 2 * TextureMemory::CriticalBackoff::WindowSeconds,
                 critical_backoff.LastReturned() >> 20, critical_backoff.LastEvicted() >> 20,
                 TextureMemory::CriticalBackoff::BackoffSeconds);
    }
    const bool critical_allowed = critical_backoff.Allowed(second);
    if (critical_allowed && total_used_memory >= critical_gc_memory) {
        // If we are still over the critical limit, run an aggressive GC
        critical_ran = true;
        configure(true);
        TextureMemory::Collect(lru_cache, below_tick, num_deletions, can_evict, clean_up);
    }
    if (critical_allowed && total_used_memory >= critical_gc_memory) {
        // Still over it: what was used a moment ago goes too (out of memory otherwise).
        configure(true, true);
        TextureMemory::Collect(lru_cache, below_tick, num_deletions, can_evict, clean_up);
    }
    if (critical_ran) {
        critical_backoff.Ran(second);
    }
    if constexpr (Common::Log::Enabled) {
        if (evictions != 0) {
            struct Stats { u64 evictions{}, writebacks{}, writeback_us{}, next_report{}; };
            static thread_local Stats stats;
            stats.evictions += evictions;
            stats.writebacks += writebacks;
            stats.writeback_us += writeback_us;
            const u64 second = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            if (second >= stats.next_report) {
                LOG_WARNING(Render_Vulkan, "Texture GC: evictions={} writebacks={} writeback_us={} "
                            "used_estimate_mib={}", stats.evictions, stats.writebacks,
                            stats.writeback_us, total_used_memory >> 20);
                stats = {.next_report = second + 5};
            }
        }
    }

}

void TextureCache::GarbageCollectSamplers() {
    total_used_samplers = samplers.size();
    if (total_used_samplers < trigger_gc_samplers) {
        return;
    }
    std::scoped_lock lock{samplers_mutex};
    bool pressured = false;
    bool aggresive = false;
    u64 ticks_to_destroy = 0;
    size_t num_deletions = 0;

    const auto configure = [&](bool allow_aggressive) {
        pressured = total_used_samplers >= pressure_gc_samplers;
        aggresive = allow_aggressive && total_used_samplers >= critical_gc_samplers;
        ticks_to_destroy = aggresive ? 160 : pressured ? 80 : 16;
        ticks_to_destroy = std::min(ticks_to_destroy, gc_tick);
        num_deletions = aggresive ? 40 : pressured ? 20 : 10;
    };
    const auto clean_up = [&](u64 hash) {
        if (num_deletions == 0) {
            return true;
        }
        --num_deletions;
        const size_t lru_id = samplers.at(hash).lru_id;
        auto retired = std::move(samplers.at(hash));
        samplers.erase(hash);
        sampler_generation.fetch_add(1, std::memory_order_release);
        scheduler.DeferOperation([retired = std::move(retired)]() {});
        sampler_lru_cache.Free(lru_id);
        return false;
    };

    // Try to remove anything old enough and not high priority.
    configure(false);
    sampler_lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);

    if (total_used_samplers >= critical_gc_samplers) {
        // If we are still over the critical limit, run an aggressive GC
        configure(true);
        sampler_lru_cache.ForEachItemBelow(gc_tick - ticks_to_destroy, clean_up);
    }
}

void TextureCache::RunGarbageCollector(u64 transition_request) {
    const auto second = std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    reclaim_age.Record(static_cast<u64>(second), gc_tick);
    SCOPE_EXIT {
        ++gc_tick;
    };
    // Sky detail: your images read since the last frame replace their filtered copies.
    if (sky_detail.Poll()) {
        bool changed = false;
        for (auto& image : slot_images) {
            changed |= sky_detail.Upgrade(image);
        }
        sky_detail.EndUpgrades();
        if (changed) {
            ++registry_epoch; // bound views are looked up again
        }
    }
    // VR_VRAM_REPORT: every 10 s, the cache's memory by time since last use and kind, to size
    // what evicting GPU-written tiled images (never collected, see can_evict) would free.
    if (VramReport::Enabled()) {
        static u64 reported_second = 0;
        if (static_cast<u64>(second) >= reported_second + 10) {
            reported_second = static_cast<u64>(second);
            std::scoped_lock lock{mutex};
            const u64 t10 = reclaim_age.Before(second, 10), t60 = reclaim_age.Before(second, 60);
            // [kind][age]: kind 0 GPU-written tiled, 1 GPU-written linear, 2 other; age 0 <10 s,
            // 1 10-60 s, 2 over 60 s.
            std::array<std::array<std::pair<u64, u32>, 3>, 3> bytes{};
            for (const auto& image : slot_images) {
                if (!image.backing || False(image.flags & ImageFlagBits::Registered))
                    continue;
                const u64 tick = lru_cache.TickOf(image.lru_id);
                const u32 age = tick >= t10 ? 0 : (t60 && tick < t60) ? 2 : 1;
                const u32 kind = True(image.flags & ImageFlagBits::GpuModified)
                                     ? (image.info.IsTiled() ? 0 : 1)
                                     : 2;
                bytes[kind][age].first += image.backing->image.SizeBytes();
                ++bytes[kind][age].second;
            }
            const auto text = [&](u32 kind) {
                return fmt::format("<10 s {} MiB ({}), 10-60 s {} MiB ({}), >60 s {} MiB ({})",
                                   bytes[kind][0].first >> 20, bytes[kind][0].second,
                                   bytes[kind][1].first >> 20, bytes[kind][1].second,
                                   bytes[kind][2].first >> 20, bytes[kind][2].second);
            };
            LOG_INFO(Render_Vulkan,
                     "VR VRAM report: texture cache by last use: GPU-written tiled {}; GPU-written "
                     "linear {}; other {}",
                     text(0), text(1), text(2));
        }
    }

    // A load (a warp, a death, a new map): the marks follow Windows' budget for the game now,
    // which other programs move (ReviseMemoryMarks). Once per request, as TransitionCleanup.
    if (const u64 sequence = transition_request >> 1; sequence != revised_sequence) {
        revised_sequence = sequence;
        ReviseMemoryMarks();
    } else if (live_budget.Due(static_cast<u64>(second))) {
        ReviseMemoryMarks(true); // during play too (TextureMemory::LiveBudget)
    }
    if (const auto cutoff = transition_cleanup.Step(second, transition_request, gc_tick, [&] {
            // Same threshold and accounting as normal GC. Query only when a pass is due.
            const u64 usage = instance.CanReportMemoryUsage() ? instance.GetDeviceMemoryUsage()
                                                            : total_used_memory;
            return usage >= pressure_gc_memory;
        })) {
        const auto started = std::chrono::steady_clock::now();
        u64 freed;
        {
            std::scoped_lock lock{mutex};
            freed = ReclaimMemoryFor(0, 0, u64{256} << 20, *cutoff, 128);
        }
        LOG_INFO(Render_Vulkan, "Texture transition cleanup: request={} released={} MiB ms={:.2f}",
                 transition_request, freed >> 20,
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started)
                     .count());
    }
    GarbageCollectImages();
    GarbageCollectSamplers();
}

void TextureCache::TouchImage(const Image& image) {
    lru_cache.Touch(image.lru_id, gc_tick);
}

void TextureCache::GetImageTouch(Image& image) {
    if (!g_lru_tick) {
        TouchImage(image); // FAST_CPU_LRU_TICK=0: every GetImage touches, as before
        return;
    }
    auto& s = lru_tick_stats;
    // gc_tick is read once: GetImage also runs on a guest thread (Presenter::
    // RegisterVideoOutSurface) while the recording owner may advance it (RunGarbageCollector,
    // OnSubmit's ordered task). The tick stored below must be the one the entry was touched at,
    // or a touch at G followed by a store of G + 1 would skip the image's touches for all of
    // period G + 1.
    const u64 tick = gc_tick;
    const auto report = [&] {
        LOG_INFO(Render_Vulkan,
                 "FAST_CPU_LRU_TICK: GetImage LRU touches={} verified={} mismatches={} "
                 "(gc tick {})",
                 s.touches, s.verified, s.mismatches, tick);
    };
    if (image.lru_touched_tick == tick) {
        // FAST_CPU_LRU_TICK_VERIFY (GetImage skips nothing then): a touch the tick skips. Touch
        // changes an entry only when its tick is below gc_tick, so this one must find it at
        // gc_tick or above. It is done all the same.
        const u64 entry_tick = lru_cache.TickOf(image.lru_id);
        lru_cache.Touch(image.lru_id, tick);
        if constexpr (Common::Log::Enabled) {
            ++s.verified;
            if (entry_tick < tick && ++s.mismatches <= 64) {
                LOG_ERROR(Render_Vulkan,
                          "FAST_CPU_LRU_TICK verify: image {:#x} (uid {}, registered {}) was "
                          "touched in GC period {} but its LRU entry {} is at {}; the touch is "
                          "done, mismatch #{}",
                          image.info.guest_address, image.image_uid,
                          True(image.flags & ImageFlagBits::Registered), tick, image.lru_id,
                          entry_tick, s.mismatches);
            }
            if ((s.verified & 0x3FFFFF) == 0) {
                report();
            }
        }
        return;
    }
    // Its entry's tick is now at least gc_tick (Touch raised it, or Insert set it when this
    // registration began), and entry ticks only rise: until RunGarbageCollector's ++gc_tick,
    // touching it again changes nothing. That holds for every entry this image may own in the
    // period, as a registration begun meanwhile inserts at gc_tick, and for its freed entry
    // (Free keeps the tick, a reuse inserts at gc_tick), so a skip is exact in every case the
    // touch is. Same lock rules as the touch (none: TouchImage's); with the one read above, a
    // guest thread's touch racing the increment stores the period it touched in, so the
    // recording owner's next GetImage touches again, as it did before the switch.
    lru_cache.Touch(image.lru_id, tick); // TouchImage at `tick`
    image.lru_touched_tick = tick;
    if constexpr (Common::Log::Enabled) {
        if ((++s.touches & 0xFFFF) == 0) {
            report();
        }
    }
}

void TextureCache::NoteTargetFreed(ImageId image_id, u32 line) {
    const Image& image = slot_images[image_id];
    if (!image.usage.render_target && !image.usage.depth_target) {
        return;
    }
    static std::atomic<u64> count{0};
    const u64 n = count.fetch_add(1, std::memory_order_relaxed);
    if (n < 64 || (n & 255) == 0) {
        LOG_INFO(Render_Vulkan,
                 "Texture target freed #{}: {}x{} {:#x} {} uid {} flags {:#x} unused {} ticks "
                 "(lru {}), freed at texture_cache line {}",
                 n + 1, image.info.size.width, image.info.size.height, image.info.guest_address,
                 image.usage.depth_target ? "depth" : "colour", image.image_uid,
                 static_cast<u32>(image.flags), scheduler.CurrentTick() - image.tick_accessed_last,
                 gc_tick - lru_cache.TickOf(image.lru_id), line);
    }
}

ImageId TextureCache::InsertImage(const ImageInfo& info) {
    return InsertImage(info, 0);
}

ImageId TextureCache::InsertImage(const ImageInfo& info, u32 capacity) {
    critical_backoff.Created(info.guest_address); // under FindImage's lock, as the GC's
    const auto image_id =
        slot_images.insert(instance, scheduler, blit_helper, slot_image_views, info, capacity);
    if (!slot_images[image_id].allocation_failed) {
        return image_id;
    }
    u64 freed = 0;
    const bool recovered = TextureMemory::Recover(
        info.guest_size,
        [&](u64 bytes) {
            freed += ReclaimMemoryFor<true>(info.guest_address, info.guest_size, bytes);
        },
        [&] { return slot_images[image_id].RetryAllocation(); });
    LOG_WARNING(Render_Vulkan, "Texture allocation recovery: {} MiB released, recovered={}",
                freed >> 20, recovered);
    if (!recovered) {
        Common::CrashRecord::Note("out of memory: texture allocation failed after cache cleanup");
    }
    ASSERT_MSG(recovered, "Failed allocating image after texture-cache recovery");
    return image_id;
}

u64 TextureCache::ReclaimMemory(u64 bytes) {
    std::scoped_lock lock{mutex};
    return ReclaimMemoryFor<true>(0, 0, bytes);
}

template <bool FreeNow>
u64 TextureCache::ReclaimMemoryFor(VAddr addr, size_t size, u64 bytes, u64 max_tick,
                                 size_t image_limit) {
    const auto second = std::chrono::duration_cast<std::chrono::seconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    const u64 cutoff = std::min(max_tick, reclaim_age.Before(static_cast<u64>(second)));
    const u64 open_tick = scheduler.CurrentTick();
    boost::container::small_vector<ImageId, 64> victims;
    u64 freed = 0;
    lru_cache.ForEachItemBelow(cutoff, [&](ImageId id) {
        if (freed >= bytes || victims.size() >= image_limit) {
            return true;
        }
        const auto& image = slot_images[id];
        if (buffer_cache.IsRetileSource(id)) {
            return false; // VR_RETILE_DEFER: deleted at once below, before its re-tile ran
        }
        const TextureMemory::Candidate candidate{
            .lru_tick = lru_cache.TickOf(image.lru_id),
            .submission_tick = image.tick_accessed_last,
            .gpu_valid_data = image.SafeToDownload(),
            .retained = bool(image.scene_proxy) || image.usage.vo_surface ||
                        image.binding.is_bound || image.binding.is_target ||
                        True(image.flags & ImageFlagBits::Picked),
            .overlaps = size != 0 && image.Overlaps(addr, size),
        };
        if (TextureMemory::CanReclaim(candidate, cutoff, open_tick)) {
            victims.push_back(id);
            // Use actual VMA sizes: stereo layers and extra sample backings also consume memory.
            for (const auto& backing : image.backing_images) {
                freed += backing.image.SizeBytes();
            }
        }
        return false;
    });
    if (victims.empty()) {
        return 0;
    }
    // Never submit the partially prepared draw: only wait for earlier, already submitted ticks.
    // All unsubmitted uses are protected by the LRU/current-tick and binding checks above.
    scheduler.WaitSubmitted();
    if constexpr (FreeNow) {
        // The retry needs the memory now: taken out before DeleteImage (so the background free
        // has none to defer past the current tick) and freed once the views are gone. The GPU is
        // done with these images (the wait above); a hitch here beats the crash a failed retry is.
        boost::container::small_vector<UniqueImage::Released, 16> memory;
        for (const auto id : victims) {
            UntrackImage(id);
            UnregisterImage(id);
            for (auto& backing : slot_images[id].backing_images) {
                if (backing.image) {
                    memory.push_back(backing.image.Release());
                }
            }
            DeleteImage(id, true);
        }
        for (const auto& released : memory) {
            UniqueImage::DestroyReleased(released);
        }
    } else {
        for (const auto id : victims) {
            UntrackImage(id);
            UnregisterImage(id);
            DeleteImage(id, true);
        }
    }
    return freed;
}

void TextureCache::DeleteImage(ImageId image_id, bool immediate) {
    Image& image = slot_images[image_id];
    ASSERT_MSG(!image.IsTracked(), "Image was not untracked");
    ASSERT_MSG(False(image.flags & ImageFlagBits::Registered), "Image was not unregistered");

    // Remove any registered meta areas.
    const auto& meta_info = image.info.meta_info;
    // Only the entries still this image's (another image may hold the address now).
    if (meta_info.cmask_addr) {
        UnregisterMeta(meta_info.cmask_addr, image.image_uid);
    }
    if (meta_info.fmask_addr) {
        UnregisterMeta(meta_info.fmask_addr, image.image_uid);
    }
    if (meta_info.htile_addr) {
        UnregisterMeta(meta_info.htile_addr, image.image_uid);
    }

    {
        std::unique_lock lk{download_images_mutex};
        if (download_images.contains(image_id)) {
            download_images.erase(image_id);
        }
    }

    // Reclaim image and any image views it references.
    if (immediate) {
        EraseImage(image_id);
    } else {
        scheduler.DeferOperation([this, image_id] { EraseImage(image_id); });
    }
}

// FAST_BACKGROUND_FREE ('1' on, off by default; read once at start-up. 2026-10-24: no hitch
// it removes measured yet, ~2-3% fps at the sewers spot): an erased image's memory is
// freed on the scheduler's background thread once the GPU has passed the current tick, not here.
// vmaDestroyImage of a dedicated allocation is a ~1 ms driver call: a texture GC pass's 237
// evictions freed here, in one deferred-operations call inside a submission, stopped the recorder
// for 238 ms with stage B and the GPU thread waiting behind it (2026-10-24). The views (their
// native stereo registry) and the slots are still released here, on the recording thread.
static const bool g_background_free = [] {
    const char* value = std::getenv("FAST_BACKGROUND_FREE");
    return value && value[0] == '1';
}();

void TextureCache::EraseImage(ImageId image_id) {
    Image& image = slot_images[image_id];
    for (auto& backing : image.backing_images) {
        for (const ImageViewId image_view_id : backing.image_view_ids) {
            slot_image_views.erase(image_view_id);
        }
    }
    if (g_background_free || FastRender::On(FastRender::BackgroundFree)) {
        boost::container::small_vector<UniqueImage::Released, 2> memory;
        for (auto& backing : image.backing_images) {
            if (backing.image) {
                memory.push_back(backing.image.Release());
            }
        }
        if (!memory.empty()) {
            scheduler.DeferPriorityOperation([memory] {
                for (const auto& released : memory) {
                    UniqueImage::DestroyReleased(released);
                }
            });
        }
    }
    slot_images.erase(image_id);
}

} // namespace VideoCore
