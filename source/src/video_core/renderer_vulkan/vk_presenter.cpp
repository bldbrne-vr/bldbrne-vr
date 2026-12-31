#include "common/frame_timeline.h"
#include "common/render_diagnostic.h"
#include "common/scm_rev.h"
#include "video_core/native_stereo/asymmetric_projection.h"
#include "video_core/native_stereo/capture_marker.h"
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "video_core/native_stereo/native_stereo.h"
#include "common/debug.h"
#include "common/elf_info.h"
#include "common/io_file.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "core/debug_state.h"
#include "core/devtools/layer.h"
#include "core/emulator_settings.h"
#include "core/libraries/system/systemservice.h"
#include "core/vr/bloodborne_quickitems.h"
#include "core/vr/desktop_mirror.h"
#include "core/vr/eye_cant.h"
#include "core/vr/graphics_settings.h"
#include "core/vr/graphics_status.h"
#include "core/vr/live_tune.h"
#include "core/vr/rifle_spear.h"
#include "core/vr/vitals.h"
#include "core/vr/riposte_style.h"
#include "core/vr/trick_weapons.h"
#include "core/vr/body_channel.h"
#include "core/vr/vr_page_runtime.h"
#include "core/vr/vr_session.h"
#include "core/vr/coop_down.h"
#include "core/vr/coop_flat_assist.h"
#include "imgui/friends_layer.h"
#include "imgui/invitation_prompt_layer.h"
#include "imgui/notifications_layer.h"
#include "imgui/renderer/imgui_core.h"
#include "imgui/renderer/imgui_impl_vulkan.h"
#include "imgui/shadnet_notifications_layer.h"
#include "sdl_window.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderdoc.h"
#include "video_core/renderer_vulkan/vr_native_turn.h"
#include "video_core/renderer_vulkan/openxr_presenter.h"
#include "video_core/renderer_vulkan/vk_flat_lamp.h"
#include "video_core/renderer_vulkan/vk_gpu_frame_timer.h"
#include "video_core/renderer_vulkan/vk_gpu_pass_profiler.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/renderer_vulkan/vk_presenter.h"
#include "video_core/renderer_vulkan/vk_gpu_crash.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/renderer_vulkan/vr_inframe.h"
#include "video_core/renderer_vulkan/vr_mirror_handoff.h"
#include "video_core/renderer_vulkan/vr_xr_size.h"
#include "video_core/host_shaders/vr_mirror_wide_comp.h"
#include "video_core/texture_cache/image.h"
#include "video_core/vma_fallback.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csetjmp>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <span>
#include <sstream>
#include <system_error>
#include <vector>
#include <imgui.h>
#include <stb_image_write.h>
#include <vk_mem_alloc.h>

namespace Vulkan {

bool CanBlitToSwapchain(const vk::PhysicalDevice physical_device, vk::Format format) {
    const vk::FormatProperties props{physical_device.getFormatProperties(format)};
    return static_cast<bool>(props.optimalTilingFeatures & vk::FormatFeatureFlagBits::eBlitDst);
}

[[nodiscard]] vk::ImageSubresourceLayers MakeImageSubresourceLayers() {
    return vk::ImageSubresourceLayers{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlit(s32 frame_width, s32 frame_height, s32 dst_width,
                                          s32 dst_height, s32 offset_x, s32 offset_y) {
    return vk::ImageBlit{
        .srcSubresource = MakeImageSubresourceLayers(),
        .srcOffsets =
            std::array{
                vk::Offset3D{
                    .x = 0,
                    .y = 0,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = frame_width,
                    .y = frame_height,
                    .z = 1,
                },
            },
        .dstSubresource = MakeImageSubresourceLayers(),
        .dstOffsets =
            std::array{
                vk::Offset3D{
                    .x = offset_x,
                    .y = offset_y,
                    .z = 0,
                },
                vk::Offset3D{
                    .x = offset_x + dst_width,
                    .y = offset_y + dst_height,
                    .z = 1,
                },
            },
    };
}

[[nodiscard]] vk::ImageBlit MakeImageBlitStretch(s32 frame_width, s32 frame_height,
                                                 s32 swapchain_width, s32 swapchain_height) {
    return MakeImageBlit(frame_width, frame_height, swapchain_width, swapchain_height, 0, 0);
}

static vk::Rect2D FitImage(s32 frame_width, s32 frame_height, s32 swapchain_width,
                           s32 swapchain_height) {
    float frame_aspect = static_cast<float>(frame_width) / frame_height;
    float swapchain_aspect = static_cast<float>(swapchain_width) / swapchain_height;

    u32 dst_width = swapchain_width;
    u32 dst_height = swapchain_height;

    if (frame_aspect > swapchain_aspect) {
        dst_height = static_cast<s32>(swapchain_width / frame_aspect);
    } else {
        dst_width = static_cast<s32>(swapchain_height * frame_aspect);
    }

    const s32 offset_x = (swapchain_width - dst_width) / 2;
    const s32 offset_y = (swapchain_height - dst_height) / 2;

    return vk::Rect2D{{offset_x, offset_y}, {dst_width, dst_height}};
}

[[nodiscard]] vk::ImageBlit MakeImageBlitFit(s32 frame_width, s32 frame_height, s32 swapchain_width,
                                             s32 swapchain_height) {
    const auto& dst_rect = FitImage(frame_width, frame_height, swapchain_width, swapchain_height);

    return MakeImageBlit(frame_width, frame_height, dst_rect.extent.width, dst_rect.extent.height,
                         dst_rect.offset.x, dst_rect.offset.y);
}

enum class ScreenshotKind : u8 {
    GameOnly,
    WithOverlays,
};

struct ScreenshotReadback {
    ScreenshotKind kind{};
    std::vector<std::filesystem::path> paths{};
    VideoCore::Buffer buffer;
    u32 width{};
    u32 height{};
    vk::Format format{};
    bool hdr_encoded{};

    ScreenshotReadback(const Instance& instance, Scheduler& scheduler, ScreenshotKind kind_,
                       std::vector<std::filesystem::path> paths_, const u32 width_,
                       const u32 height_, const vk::Format format_, const bool hdr_encoded_)
        : kind{kind_}, paths{std::move(paths_)},
          buffer{instance,
                 scheduler,
                 VideoCore::MemoryUsage::Download,
                 0,
                 vk::BufferUsageFlagBits::eTransferDst,
                 static_cast<u64>(width_) * static_cast<u64>(height_) * 4},
          width{width_}, height{height_}, format{format_}, hdr_encoded{hdr_encoded_} {}
};

static std::string SanitizeFilenameComponent(std::string value) {
    for (char& c : value) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (!std::isalnum(uc) && c != '_' && c != '-') {
            c = '_';
        }
    }
    if (value.empty()) {
        return "UNKNOWN";
    }
    return value;
}

static std::vector<std::filesystem::path> BuildScreenshotPaths(const ScreenshotKind kind,
                                                               const u32 count) {
    static std::atomic<u64> screenshot_sequence{0};
    std::vector<std::filesystem::path> paths{};
    if (count == 0) {
        return paths;
    }

    const auto& screenshots_dir = Common::FS::GetUserPath(Common::FS::PathType::ScreenshotsDir);
    std::filesystem::create_directories(screenshots_dir);

    const auto game_id =
        SanitizeFilenameComponent(std::string(Common::ElfInfo::Instance().GameSerial()));
    const auto now = std::chrono::system_clock::now();
    const auto now_time = std::chrono::system_clock::to_time_t(now);
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() %
        1000;

    std::tm local_tm{};
#ifdef _WIN32
    localtime_s(&local_tm, &now_time);
#else
    localtime_r(&now_time, &local_tm);
#endif

    std::ostringstream stamp;
    stamp << std::put_time(&local_tm, "%Y%m%d_%H%M%S") << '_' << std::setw(3) << std::setfill('0')
          << ms;

    const char* suffix = kind == ScreenshotKind::GameOnly ? "game" : "hud";
    const auto first_sequence = screenshot_sequence.fetch_add(count, std::memory_order_relaxed);

    paths.reserve(count);
    const auto stamp_str = stamp.str();
    for (u32 i = 0; i < count; ++i) {
        paths.emplace_back(screenshots_dir / fmt::format("{}_{}_{}_{:06}.png", game_id, stamp_str,
                                                         suffix, first_sequence + i));
    }

    return paths;
}

static float PqToNits(const float encoded) {
    // ST.2084 inverse EOTF
    constexpr float m1 = 2610.0f / 16384.0f;
    constexpr float m2 = 2523.0f / 32.0f;
    constexpr float c1 = 3424.0f / 4096.0f;
    constexpr float c2 = 2413.0f / 128.0f;
    constexpr float c3 = 2392.0f / 128.0f;

    const float v = std::clamp(encoded, 0.0f, 1.0f);
    const float vp = std::pow(v, 1.0f / m2);
    const float num = std::max(vp - c1, 0.0f);
    const float den = std::max(c2 - c3 * vp, 1e-6f);
    return 10000.0f * std::pow(num / den, 1.0f / m1);
}

static float ToneMapToSdrLinear(const float nits) {
    // Map absolute HDR luminance into SDR [0,1], preserving 100-nit white.
    constexpr float sdr_white_nits = 100.0f;
    const float x = std::max(nits, 0.0f) / sdr_white_nits;
    const float mapped = (2.0f * x) / (1.0f + x);
    return std::clamp(mapped, 0.0f, 1.0f);
}

static float LinearToSrgb(const float linear) {
    const float x = std::clamp(linear, 0.0f, 1.0f);
    if (x <= 0.0031308f) {
        return 12.92f * x;
    }
    return 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f;
}

static const std::array<float, 1024>& GetPqDecodeNitsLut() {
    static const std::array<float, 1024> lut = [] {
        std::array<float, 1024> values{};
        for (size_t i = 0; i < values.size(); ++i) {
            values[i] = PqToNits(static_cast<float>(i) / 1023.0f);
        }
        return values;
    }();
    return lut;
}

static const std::array<u8, 1024>& GetUnorm10ToU8Lut() {
    static const std::array<u8, 1024> lut = [] {
        std::array<u8, 1024> values{};
        for (size_t i = 0; i < values.size(); ++i) {
            values[i] = static_cast<u8>((i * 255u + 511u) / 1023u);
        }
        return values;
    }();
    return lut;
}

static void CopyImageToReadback(const vk::CommandBuffer& cmdbuf, const vk::Image image,
                                const vk::ImageLayout layout, ScreenshotReadback& readback, u32 layer = 0) {
    const vk::BufferImageCopy copy_region = {
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource =
            {
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .mipLevel = 0,
                .baseArrayLayer = layer,
                .layerCount = 1,
            },
        .imageOffset = {0, 0, 0},
        .imageExtent = {readback.width, readback.height, 1},
    };
    cmdbuf.copyImageToBuffer(image, layout, readback.buffer.Handle(), copy_region);
}

static bool ConvertReadbackToRgba8(const ScreenshotReadback& readback, std::vector<u8>& out_rgba) {
    const u64 pixel_count = static_cast<u64>(readback.width) * static_cast<u64>(readback.height);
    const u64 byte_size = pixel_count * 4;
    if (readback.buffer.mapped_data.size() < byte_size) {
        LOG_ERROR(Render_Vulkan, "Screenshot readback buffer size mismatch (have {}, need {})",
                  readback.buffer.mapped_data.size(), byte_size);
        return false;
    }

    const auto src =
        std::span<const u8>{readback.buffer.mapped_data.data(), static_cast<size_t>(byte_size)};
    out_rgba.resize(static_cast<size_t>(byte_size));

    switch (readback.format) {
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eR8G8B8A8Srgb:
        std::memcpy(out_rgba.data(), src.data(), out_rgba.size());
        for (u64 i = 0; i < pixel_count; ++i) {
            out_rgba[static_cast<size_t>(i) * 4 + 3] = 255;
        }
        return true;
    case vk::Format::eB8G8R8A8Unorm:
    case vk::Format::eB8G8R8A8Srgb:
        for (u64 i = 0; i < pixel_count; ++i) {
            const size_t o = static_cast<size_t>(i) * 4;
            out_rgba[o + 0] = src[o + 2];
            out_rgba[o + 1] = src[o + 1];
            out_rgba[o + 2] = src[o + 0];
            out_rgba[o + 3] = 255;
        }
        return true;
    case vk::Format::eA2R10G10B10UnormPack32: {
        const auto& pq_decode_lut = GetPqDecodeNitsLut();
        const auto& unorm10_to_u8 = GetUnorm10ToU8Lut();

        for (u64 i = 0; i < pixel_count; ++i) {
            const size_t o = static_cast<size_t>(i) * 4;
            const u32 packed = static_cast<u32>(src[o + 0]) | (static_cast<u32>(src[o + 1]) << 8) |
                               (static_cast<u32>(src[o + 2]) << 16) |
                               (static_cast<u32>(src[o + 3]) << 24);
            const u32 b = (packed >> 0) & 0x3FF;
            const u32 g = (packed >> 10) & 0x3FF;
            const u32 r = (packed >> 20) & 0x3FF;

            if (readback.hdr_encoded) {
                // Rec.2020 + PQ. Convert to SDR Rec.709 for PNG output.
                const float r2020 = pq_decode_lut[r];
                const float g2020 = pq_decode_lut[g];
                const float b2020 = pq_decode_lut[b];

                const float r709_nits = 1.6605f * r2020 - 0.5876f * g2020 - 0.0728f * b2020;
                const float g709_nits = -0.1246f * r2020 + 1.1329f * g2020 - 0.0083f * b2020;
                const float b709_nits = -0.0182f * r2020 - 0.1006f * g2020 + 1.1187f * b2020;

                const float r_srgb = LinearToSrgb(ToneMapToSdrLinear(r709_nits));
                const float g_srgb = LinearToSrgb(ToneMapToSdrLinear(g709_nits));
                const float b_srgb = LinearToSrgb(ToneMapToSdrLinear(b709_nits));

                out_rgba[o + 0] = static_cast<u8>(std::clamp(r_srgb, 0.0f, 1.0f) * 255.0f + 0.5f);
                out_rgba[o + 1] = static_cast<u8>(std::clamp(g_srgb, 0.0f, 1.0f) * 255.0f + 0.5f);
                out_rgba[o + 2] = static_cast<u8>(std::clamp(b_srgb, 0.0f, 1.0f) * 255.0f + 0.5f);
            } else {
                out_rgba[o + 0] = unorm10_to_u8[r];
                out_rgba[o + 1] = unorm10_to_u8[g];
                out_rgba[o + 2] = unorm10_to_u8[b];
            }
            out_rgba[o + 3] = 255;
        }
        return true;
    }
    case vk::Format::eA2B10G10R10UnormPack32: {
        const auto& pq_decode_lut = GetPqDecodeNitsLut();
        const auto& unorm10_to_u8 = GetUnorm10ToU8Lut();

        for (u64 i = 0; i < pixel_count; ++i) {
            const size_t o = static_cast<size_t>(i) * 4;
            const u32 packed = static_cast<u32>(src[o + 0]) | (static_cast<u32>(src[o + 1]) << 8) |
                               (static_cast<u32>(src[o + 2]) << 16) |
                               (static_cast<u32>(src[o + 3]) << 24);
            const u32 r = (packed >> 0) & 0x3FF;
            const u32 g = (packed >> 10) & 0x3FF;
            const u32 b = (packed >> 20) & 0x3FF;

            if (readback.hdr_encoded) {
                // HDR swapchain path is Rec.2020 + PQ. Convert to SDR Rec.709 for PNG output.
                const float r2020 = pq_decode_lut[r];
                const float g2020 = pq_decode_lut[g];
                const float b2020 = pq_decode_lut[b];

                const float r709_nits = 1.6605f * r2020 - 0.5876f * g2020 - 0.0728f * b2020;
                const float g709_nits = -0.1246f * r2020 + 1.1329f * g2020 - 0.0083f * b2020;
                const float b709_nits = -0.0182f * r2020 - 0.1006f * g2020 + 1.1187f * b2020;

                const float r_srgb = LinearToSrgb(ToneMapToSdrLinear(r709_nits));
                const float g_srgb = LinearToSrgb(ToneMapToSdrLinear(g709_nits));
                const float b_srgb = LinearToSrgb(ToneMapToSdrLinear(b709_nits));

                out_rgba[o + 0] = static_cast<u8>(std::clamp(r_srgb, 0.0f, 1.0f) * 255.0f + 0.5f);
                out_rgba[o + 1] = static_cast<u8>(std::clamp(g_srgb, 0.0f, 1.0f) * 255.0f + 0.5f);
                out_rgba[o + 2] = static_cast<u8>(std::clamp(b_srgb, 0.0f, 1.0f) * 255.0f + 0.5f);
            } else {
                out_rgba[o + 0] = unorm10_to_u8[r];
                out_rgba[o + 1] = unorm10_to_u8[g];
                out_rgba[o + 2] = unorm10_to_u8[b];
            }
            out_rgba[o + 3] = 255;
        }
        return true;
    }
    default:
        LOG_WARNING(Render_Vulkan, "Unsupported screenshot format: {}",
                    vk::to_string(readback.format));
        return false;
    }
}

static bool WritePng(const std::filesystem::path& path, const std::span<const u8> rgba,
                     const u32 width, const u32 height) {
    Common::FS::IOFile file(path, Common::FS::FileAccessMode::Create);
    if (!file.IsOpen()) {
        return false;
    }

    auto callback = [](void* context, void* data, int size) {
        const auto* f = static_cast<Common::FS::IOFile*>(context);
        f->WriteRaw<u8>(data, size);
    };
    return stbi_write_png_to_func(callback, &file, width, height, 4, rgba.data(), 0);
}

static void SavePendingScreenshots(const std::vector<ScreenshotReadback>& readbacks) {
    for (const auto& readback : readbacks) {
        if (readback.paths.empty()) {
            continue;
        }

        std::vector<u8> rgba;
        if (!ConvertReadbackToRgba8(readback, rgba)) {
            continue;
        }

        const auto& primary_path = readback.paths.front();
        if (!WritePng(primary_path, rgba, readback.width, readback.height)) {
            LOG_ERROR(Render_Vulkan, "Failed saving screenshot to {}", primary_path.string());
            continue;
        }

        LOG_INFO(Render_Vulkan, "Saved screenshot: {}", primary_path.string());

        std::ifstream file(primary_path, std::ios::binary);
        std::vector<u8> imgdata;
        if (file) {
            imgdata = std::vector<u8>(std::istreambuf_iterator<char>(file),
                                      std::istreambuf_iterator<char>());
        }
        shadNotifications::QueueNotification("Saved screenshot:\n" + primary_path.string(), 3.0f,
                                             shadNotifications::position::BottomRight, imgdata);

        for (size_t i = 1; i < readback.paths.size(); ++i) {
            const auto& path = readback.paths[i];
            std::error_code ec{};
            std::filesystem::copy_file(primary_path, path, std::filesystem::copy_options::none, ec);
            if (ec) {
                // Fallback for platforms/filesystems where copy_file can fail for transient
                // reasons.
                if (!WritePng(path, rgba, readback.width, readback.height)) {
                    LOG_ERROR(Render_Vulkan, "Failed saving screenshot to {}", path.string());
                    continue;
                }
            }

            LOG_INFO(Render_Vulkan, "Saved screenshot: {}", path.string());
            std::ifstream file(path, std::ios::binary);
            std::vector<u8> imgdata;
            if (file) {
                imgdata = std::vector<u8>(std::istreambuf_iterator<char>(file),
                                          std::istreambuf_iterator<char>());
            }
            shadNotifications::QueueNotification("Saved screenshot:\n" + path.string(), 3.0f,
                                                 shadNotifications::position::BottomRight, imgdata);
        }
    }
}

Presenter::Presenter(Frontend::WindowSDL& window_, AmdGpu::Liverpool* liverpool_)
    : window{window_}, liverpool{liverpool_},
      instance{window, EmulatorSettings.GetGpuId(), EmulatorSettings.IsVkValidationEnabled(),
               EmulatorSettings.IsVkCrashDiagnosticEnabled()},
      draw_scheduler{instance, true}, present_scheduler{instance}, flip_scheduler{instance},
      swapchain{instance, window},
      rasterizer{std::make_unique<Rasterizer>(instance, draw_scheduler, liverpool)},
      texture_cache{rasterizer->GetTextureCache()} {
    if (const char* mirror = std::getenv("VR_MIRROR_STABILIZE");
        OpenXRPresenter::IsRequested() && mirror && std::string_view{mirror} == "1") {
        mirror_stabilizer = std::make_unique<VR::DesktopMirror::Stabilizer>();
        LOG_INFO(Render_Vulkan, "Head stabilization enabled for the wide desktop mirror");
    }
    // VR_OUTPUT_FRAME_EXTRA=1..2 (tests only, VR): output frames beyond the desktop swapchain's
    // images. Stage A needs a free output frame before it prepares (and publishes) a frame, and the
    // present thread frees one per vblank, so a fast stage A waits up to a vblank (2026-11-05 frame
    // timeline, PGO at 120 Hz: 509 of 553 frames over 12 ms waited 7.4 ms on average). One more
    // frame cut late frames ~80% but queued deeper: camera -> display 50 -> 78 ms. Off.
    const u32 extra_frames = [] {
        const char* value = std::getenv("VR_OUTPUT_FRAME_EXTRA");
        if (value == nullptr || !OpenXRPresenter::IsRequested()) {
            return 0u;
        }
        return static_cast<u32>(std::clamp(std::atoi(value), 0, 2));
    }();
    const u32 num_images = swapchain.GetImageCount() + extra_frames;
    const vk::Device device = instance.GetDevice();
    LOG_INFO(Render_Vulkan, "Output frames: {} ({} desktop swapchain images + {} for VR)",
             num_images, swapchain.GetImageCount(), extra_frames);

    // Create presentation frames.
    present_frames.resize(num_images);
    for (u32 i = 0; i < num_images; i++) {
        Frame& frame = present_frames[i];
        frame.id = i;
        auto fence = Check<"create present done fence">(
            device.createFence({.flags = vk::FenceCreateFlagBits::eSignaled}));
        frame.present_done = fence;
        frame.desktop_acquire = Check<"create frame acquire semaphore">(device.createSemaphore({}));
        SetObjectName(device, frame.desktop_acquire, "Desktop acquire {}", i);
        free_queue.push(&frame);
    }

    fsr_settings.enable = EmulatorSettings.IsFsrEnabled();
    fsr_settings.use_rcas = EmulatorSettings.IsRcasEnabled();
    fsr_settings.rcas_attenuation =
        static_cast<float>(EmulatorSettings.GetRcasAttenuation() / 1000.f);

    fsr_pass.Create(device, instance.GetAllocator(), num_images);
    pp_pass.Create(device, swapchain.GetSurfaceFormat().format);

    if (OpenXRPresenter::IsRequested()) {
        if (OpenXRPresenter::IsRuntimeAvailable()) {
            openxr_presenter =
                std::make_unique<OpenXRPresenter>(instance, swapchain.GetSurfaceFormat().format);
            if (!openxr_presenter->IsReady()) {
                LOG_ERROR(Render_Vulkan, "OpenXR presenter could not start; VR is off");
                openxr_presenter.reset();
            } else {
                if (VR::GetSettings().desktop_mirror > 0) {
                    swapchain.StartMirrorWorker();
#ifdef _WIN32
                    if (instance.CrossGpuDesktop()) {
                        RENDER_DIAGNOSTIC_ONCE("VR desktop mirror on another GPU's screen: {}",
                            swapchain.FetchesAhead() ? "window images fetched ahead" : "standard");
                    }
#endif
                }
                VR::SetXrPresenterActive(true); // a VR run (gnmdriver.cpp: frame overlap)
                // DIBR stereo (stereo_mode 2): captured in the draw stream, warped at the flip.
                vr_warp = std::make_unique<VrStereoWarp>(instance, draw_scheduler);
                if (std::getenv("VR_DIBR_TIMING") != nullptr) {
                    vr_warp->EnableTiming(instance); // GPU times in the `VR dibr gpu:` line
                }
                vr_eye_images.resize(num_images);
                if (openxr_presenter->LateWarpEnabled()) {
                    // The late warp re-sees each frame's capture from the head at every XR frame's
                    // display time: the captures rotate through slots it keeps while it shows them.
                    vr_warp->EnableLateRing(openxr_presenter->LateBusyMask(),
                                            openxr_presenter->LateSlotsWanted());
                }
                rasterizer->SetVrStereoWarp(vr_warp.get());
                VrInFrame::Prewarm(instance);
                LOG_INFO(Render_Vulkan, "VR dibr: warp pipelines created");
                // The game's UI on its own layer: shadowed in the draw stream, resolved at the
                // flip.
                vr_ui_layer = std::make_unique<VrUiLayer>(instance, draw_scheduler);
                if (std::getenv("VR_UI_TIMING") != nullptr) {
                    vr_ui_layer->EnableTiming(instance); // GPU times in the `VR ui:` line
                }
                rasterizer->SetVrUiLayer(vr_ui_layer.get());
            }
        } else {
            LOG_ERROR(Render_Vulkan, "OpenXR runtime unavailable; VR is off");
        }
    }

    ImGui::Layer::AddLayer(Common::Singleton<Core::Devtools::Layer>::Instance());
    ImGui::Friends::Register();
    ImGui::ShadNetNotify::Register();
    ImGui::InvitationPrompt::Register();
}

static VrSourceReports source_reports;

// The emulator normally uses quick_exit, which skips the presenter destructor.
// This callback only reads a copy from the flip producer. It never references
// a presenter, frame or GPU resource during teardown.
void FlushVrSourceReport(bool closing) noexcept {
    try {
        VrSourceStats s;
        if (!source_reports.Take(closing, s)) return;
        const char* event = closing ? "exit" : "threshold";
        Common::RenderDiagnostic::Write(fmt::format(
            "VR native gameplay after reconstruction: upscaled={} fallback={} longest_run={} "
            "resolved_unused={} ui_incomplete={} held_menu={} held_other={} menu_fallback={} "
            "unconfirmed={} last_ui_failure={} last_reason={} focus_requested={} "
            "focus_last={} focus_switches={} gameplay_pairs={} history_resets={} "
            "resets(provider={} gap={} scale={} effect={} cut={} other={}) "
            "focus_crop_pct={} focus_preset_switches={} drs_last_pct={} drs_min_pct={} "
            "drs_changes={} event={}",
            s.upscaled, s.fallback, s.longest, s.unused, s.incomplete, s.held_menu,
            s.held_other, s.menu_fallback, s.unconfirmed, s.last_incomplete, s.reason,
            VrFocusSetting(s.requested_focus),
            s.LastModeName(), s.focus_switches, s.gameplay_pairs, s.history_resets,
            s.provider, s.gap, s.scale, s.effect, s.cut, s.other,
            s.focus_percent, s.preset_switches, s.render_percent,
            s.gameplay_pairs ? s.min_percent : 0, s.scale_changes, event));
    } catch (...) { /* Diagnostics must not interrupt rendering or exit. */ }
}

Presenter::~Presenter() {
    swapchain.StopMirrorWorker();
    ImGui::InvitationPrompt::Unregister();
    ImGui::ShadNetNotify::Unregister();
    ImGui::Friends::Unregister();
    ImGui::Layer::RemoveLayer(Common::Singleton<Core::Devtools::Layer>::Instance());

    if (openxr_presenter) {
        openxr_presenter->ShutdownLateWarp(); // the frame thread stops reading the captures
    }
    draw_scheduler.Finish();
    present_scheduler.Finish();
    flip_scheduler.Finish();
    VrNativeTurn::Shutdown(draw_scheduler); // stopped XR reader and drained capture writers
    native_fsr1_probe.reset(); // destroy imported views before their Frame images
    rasterizer->SetVrStereoWarp(nullptr);
    rasterizer->SetVrUiLayer(nullptr);
    Check(draw_scheduler.CommandBuffer().reset());
    Check(present_scheduler.CommandBuffer().reset());
    Check(flip_scheduler.CommandBuffer().reset());

    const vk::Device device = instance.GetDevice();
    for (auto& frame : present_frames) {
        vmaDestroyImage(instance.GetAllocator(), frame.image, frame.allocation);
        device.destroyImageView(frame.image_view);
        device.destroySemaphore(frame.desktop_acquire);
        device.destroyFence(frame.present_done);
    }
}

bool Presenter::IsVideoOutSurface(const AmdGpu::ColorBuffer& color_buffer) const {
    return std::ranges::find(vo_buffers_addr, color_buffer.Address()) != vo_buffers_addr.cend();
}

void Presenter::RecreateFrame(Frame* frame, u32 width, u32 height) {
    const vk::Device device = instance.GetDevice();
    if (frame->imgui_texture) {
        ImGui::Vulkan::RemoveTexture(frame->imgui_texture);
    }
    if (frame->image_view) {
        device.destroyImageView(frame->image_view);
    }
    if (frame->image) {
        vmaDestroyImage(instance.GetAllocator(), frame->image, frame->allocation);
    }

    const vk::Format format = swapchain.GetSurfaceFormat().format;
    const vk::ImageCreateInfo image_info = {
        .flags = vk::ImageCreateFlagBits::eMutableFormat,
        .imageType = vk::ImageType::e2D,
        .format = format,
        .extent = {width, height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = vk::SampleCountFlagBits::e1,
        .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst |
                 vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eSampled,
    };

    const VmaAllocationCreateInfo alloc_info = {
        .flags = VMA_ALLOCATION_CREATE_WITHIN_BUDGET_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        .requiredFlags = 0,
        .preferredFlags = 0,
        .pool = VK_NULL_HANDLE,
        .pUserData = nullptr,
    };

    VkImage unsafe_image{};
    VkImageCreateInfo unsafe_image_info = static_cast<VkImageCreateInfo>(image_info);

    const VkResult result = VideoCore::CreateWithFallback(
        "a frame image", alloc_info, [&](const VmaAllocationCreateInfo& ci) {
            return vmaCreateImage(instance.GetAllocator(), &unsafe_image_info, &ci, &unsafe_image,
                                  &frame->allocation, nullptr);
        });
    if (result != VK_SUCCESS) [[unlikely]] {
        LOG_CRITICAL(Render_Vulkan, "Failed allocating texture with error {}",
                     vk::to_string(vk::Result{result}));
        UNREACHABLE();
    }
    frame->image = vk::Image{unsafe_image};
    SetObjectName(device, frame->image, "Frame image #{}", frame->id);

    const vk::ImageViewCreateInfo view_info = {
        .image = frame->image,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange{
            .aspectMask = vk::ImageAspectFlagBits::eColor,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
    };
    auto view = Check<"create frame image view">(device.createImageView(view_info));
    frame->image_view = view;
    frame->width = width;
    frame->height = height;

    frame->imgui_texture = ImGui::Vulkan::AddTexture(view, vk::ImageLayout::eShaderReadOnlyOptimal);
    frame->is_hdr = swapchain.GetHDR();
}

Frame* Presenter::PrepareLastFrame() {
    // A redraw is optional too. Skip before changing the old frame's layout or ready tick.
    if (last_submit_frame == nullptr || swapchain.MirrorBusy()) {
        return nullptr;
    }

    Frame* frame = last_submit_frame;

    while (true) {
        vk::Result result = instance.GetDevice().waitForFences(frame->present_done, false,
                                                               std::numeric_limits<u64>::max());
        if (result == vk::Result::eSuccess) {
            break;
        }
        if (result == vk::Result::eTimeout) {
            continue;
        }
        GpuCrash::Report(result, "the desktop present's wait for a frame");
        ASSERT_MSG(result != vk::Result::eErrorDeviceLost,
                   "Device lost during waiting for a frame");
    }

    auto& scheduler = flip_scheduler;
    scheduler.EndRendering();
    const auto cmdbuf = scheduler.CommandBuffer();

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier =
        vk::ImageMemoryBarrier2{.srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
                                .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
                                .oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                                .newLayout = vk::ImageLayout::eGeneral,
                                .image = frame->image,
                                .subresourceRange{frame_subresources}};

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetMasterSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

static vk::Format GetFrameViewFormat(const Libraries::VideoOut::PixelFormat format) {
    switch (format) {
    case Libraries::VideoOut::PixelFormat::A8B8G8R8Srgb:
        return vk::Format::eR8G8B8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A8R8G8B8Srgb:
        return vk::Format::eB8G8R8A8Srgb;
    case Libraries::VideoOut::PixelFormat::A2R10G10B10:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Srgb:
    case Libraries::VideoOut::PixelFormat::A2R10G10B10Bt2020Pq:
        return vk::Format::eA2R10G10B10UnormPack32;
    default:
        break;
    }
    UNREACHABLE_MSG("Unknown format={}", static_cast<u32>(format));
    return {};
}

#include "video_core/native_stereo/native_present.inl"

void Presenter::RetireNativeTurn() {
    if (VrNativeTurn::RetirementPending()) {
        // XR has finished its last read. The ordinary stereo pair stays in
        // service. Raw views may still be in recorded canted-eye copies.
        for (auto& output : present_frames) {
            output.native_turn_lease.reset();
            if (output.native_turn_views[0] || output.native_turn_views[1])
                draw_scheduler.DeferOperation([views = std::move(output.native_turn_views)] {});
        }
        if (!turn_spares.empty())
            draw_scheduler.DeferOperation([spares = std::move(turn_spares)] {});
        turn_upgrade_cooldown = 0;
        VrNativeTurn::RetireCaptures(draw_scheduler);
    }
}

Frame* Presenter::PrepareFrame(const Libraries::VideoOut::BufferAttributeGroup& attribute,
                               VAddr cpu_address, const VR::FrameTag& vr_tag) {
    rasterizer->DrainDrawPipe();
    RetireNativeTurn();
    rasterizer->FlatUiNewFrame(); // (the flat lamp page: the frame's UI phase is over)
    auto desc = VideoCore::TextureCache::ImageDesc{attribute, cpu_address};
    const auto image_id = texture_cache.FindImage(desc);
    texture_cache.UpdateImage(image_id);

    Frame* frame = TakeRenderFrame();
    frame->vr_tag = vr_tag;
    frame->vr_stereo = false;
    frame->vr_eye_typed = false;
    frame->vr_published = false;
    frame->vr_xr_only = false;
    frame->vr_ui = {};
    frame->vr_scene_image = vk::Image{};
    frame->vr_desktop_eye = false;
    frame->vr_desktop_wide = false;

    const auto frame_subresources = vk::ImageSubresourceRange{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = VK_REMAINING_ARRAY_LAYERS,
    };

    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange{frame_subresources},
    };

    draw_scheduler.EndRendering();
    const auto cmdbuf = draw_scheduler.CommandBuffer();
    GpuPassProfiler::MarkAt(draw_scheduler, 0xF11F'0000'0001ull, GpuPassProfiler::Group::VrHost,
                            "flip: frame setup (barriers, screenshots)");
    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    VideoCore::ImageViewInfo view_info{};
    view_info.format = GetFrameViewFormat(attribute.attrib.pixel_format);
    // Exclude alpha from output frame to avoid blending with UI.
    view_info.mapping.a = vk::ComponentSwizzle::eOne;

    auto& image = texture_cache.GetImage(image_id);
    auto image_view = *image.FindView(view_info).image_view;
    const vk::Extent2D image_size = {image.info.size.width, image.info.size.height};
    expected_ratio = static_cast<float>(image_size.width) / static_cast<float>(image_size.height);
    VR::SetMainAspect(expected_ratio);
    game_extent = image_size;

    const u32 capture_game_only_count = VideoCore::ConsumeGameOnlyScreenshotRequests();
    std::vector<ScreenshotReadback> pending_screenshots;
    if (capture_game_only_count > 0) {
        pending_screenshots.reserve(1);
        const bool hdr_encoded =
            attribute.attrib.pixel_format == Libraries::VideoOut::PixelFormat::A2R10G10B10Bt2020Pq;
        pending_screenshots.emplace_back(
            instance, draw_scheduler, ScreenshotKind::GameOnly,
            BuildScreenshotPaths(ScreenshotKind::GameOnly, capture_game_only_count),
            image_size.width, image_size.height, view_info.format, hdr_encoded);
        auto& readback = pending_screenshots.back();

        // Capture the guest output before any host-side scaling (FSR/PP) is applied.
        image.Transit(vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead, {},
                      cmdbuf);
        CopyImageToReadback(cmdbuf, image.GetImage(), vk::ImageLayout::eTransferSrcOptimal,
                            readback);
    }

    if (NativeStereo::Enabled()) {
        const char* dir = std::getenv("VR_NATIVE_CAPTURE_DIR");
        if (!dir)
            dir = std::getenv("VR_NATIVE_AUDIT_DIR");
        if (dir && ScratchCapture::Consume(std::filesystem::path(dir)/"native_dump")) {
            // Test-only labelled native layers remain capturable when tracking loss
            // makes the compositor show a mono quad instead of a projection layer.
            std::string dump_label;
            const auto label_path = std::filesystem::path(dir) / "native_dump_label";
            {
                std::ifstream label_file(label_path);
                label_file >> dump_label;
            }
            ScratchCapture::Consume(label_path);
            if (dump_label != "tracking_before" && dump_label != "tracking_active" &&
                dump_label != "tracking_after")
                dump_label.clear();
            if (!dump_label.empty()) {
                const auto& record = vr_tag.record;
                LOG_INFO(Render_Vulkan,
                         "VR tracking native: label={} gameplay_s={:.3f} driven={} vfov={:.5f} "
                         "eye_left={:.5f}/{:.5f}",
                         dump_label, VR::GameplaySeconds(), record.driven, record.vfov,
                         record.eye_fov[0].angle_left, record.eye_fov[1].angle_left);
            }
            if (dump_label.empty())
                VideoCore::RequestScreenshot(VideoCore::ScreenshotRequest::WithOverlays);
            ASSERT_MSG(image.native_stereo, "Native final output is not layered");
            image.Transit(vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead, {}, cmdbuf);
            for (u32 eye=0; eye<2; ++eye) {
                std::vector<std::filesystem::path> paths{
                    std::filesystem::path(dir) /
                    (dump_label.empty() ? fmt::format("native_eye_{}.png", eye)
                                        : fmt::format("{}_native_eye_{}.png", dump_label, eye))};
                pending_screenshots.emplace_back(instance, draw_scheduler, ScreenshotKind::GameOnly,
                    std::move(paths), image_size.width, image_size.height, view_info.format, false);
                CopyImageToReadback(cmdbuf, image.GetImage(), vk::ImageLayout::eTransferSrcOptimal, pending_screenshots.back(), eye);
            }
            LOG_INFO(Render_Vulkan, "VR native stereo: captured both final colour layers {}x{}", image_size.width, image_size.height);
        }
    }

    if (vr_tag.immersive) {
        RENDER_DIAGNOSTIC_ONCE("immersive flip native_enabled={} source_layered={} source={}x{} format={} hdr={} warp={} xr={}",
            NativeStereo::Enabled(), image.native_stereo, image_size.width, image_size.height,
            static_cast<int>(view_info.format), frame->is_hdr, bool(vr_warp), bool(openxr_presenter));
        if (NativeStereo::Enabled() && !image.native_stereo) {
            RENDER_DIAGNOSTIC_ONCE("native immersive flip has no stereo source layers");
        }
    }
    // Continue with host-side passes that draw the displayed (scaled) frame.
    image.Transit(vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead, {},
                  cmdbuf);

    GpuPassProfiler::MarkAt(draw_scheduler, 0xF11F'0000'0002ull, GpuPassProfiler::Group::VrHost,
                            "flip: FSR 1 / scaling pass (desktop)");
    image_view = fsr_pass.Render(cmdbuf, image_view, image_size, {frame->width, frame->height},
                                 fsr_settings, frame->is_hdr);
    // vr.ini desktop_mirror_view right / left: the window shows that eye of a frame that goes to
    // the headset, so its post-process pass (it only feeds the window then) waits until that is
    // known.
    const auto mirror_view = VR::DesktopMirror::ViewFromNumber(VR::Tune::Get(
        "mirror.view", static_cast<float>(VR::GetSettings().desktop_mirror_view)));
    const u32 mirror_index = VR::DesktopMirror::EyeOf(mirror_view);
    const bool mirror_eye = vr_warp && openxr_presenter && !frame->is_hdr &&
                            !VR::LagTestEnabled() && mirror_view != VR::DesktopMirror::View::Game;
    auto frame_settings = pp_settings;
    if (vr_tag.immersive && !frame->is_hdr) {
        frame_settings.color_adjust = VR::Color::Get().Push();
    }
    if (!mirror_eye) {
        GpuPassProfiler::MarkAt(draw_scheduler, 0xF11F'0000'0003ull,
                                GpuPassProfiler::Group::VrHost,
                                "flip: post-process pass (desktop)");
        pp_pass.Render(cmdbuf, image_view, image_size, *frame, frame_settings);
    }
    if (vr_warp) {
        // The UI layer first (its veil goes into the scene the eyes are made from), then DIBR:
        // both eyes of this frame from its capture; the captures never outlive the flip.
        GpuPassProfiler::MarkAt(draw_scheduler, 0xF11F'0000'0004ull,
                                GpuPassProfiler::Group::VrHost, "VR UI layer resolve");
        RecordVrUi(cmdbuf, *frame, image_size);
        bool used_layer_scene = false;
        if (NativeStereo::Enabled()) {
            used_layer_scene = RecordNativeStereo(cmdbuf, *frame, image, image_size,
                                                   view_info.format, mirror_eye);
            if (S1Drs::enabled && frame->vr_tag.immersive &&
                rasterizer->DrsFrame().ShouldHold(used_layer_scene)) {
                // The present-thread fallback also honours hold. Let XR retain its last
                // complete pair until a normally projected fallback or reconstruction arrives.
                frame->vr_tag.hold = true;
            }
            if (vr_tag.immersive && image.native_stereo) {
                const auto& ui = rasterizer->VrUiFrame();
                vr_source_stats.NoteProvider(ui.temporal, !frame->vr_tag.hold && vr_tag.ui_class == 0);
                const bool fallback_report = vr_source_stats.Observe(
                    frame->vr_tag.hold, frame->vr_published, vr_tag.ui_class != 0, used_layer_scene, ui);
                if (vr_source_stats.SnapshotDue(fallback_report)) {
                    vr_source_stats.requested_focus =
                        VR::Graphics::upscale_focus.load(std::memory_order_relaxed);
                    source_reports.Publish(vr_source_stats);
                }
            } else {
                vr_source_stats.run = 0;
            }
        } else {
            GpuPassProfiler::MarkAt(draw_scheduler, 0xF11F'0000'0005ull,
                                    GpuPassProfiler::Group::VrHost, "VR DIBR stereo warp");
            RecordVrStereo(cmdbuf, *frame, image_size);
            GpuPassProfiler::MarkAt(draw_scheduler, 0xF11F'0000'0006ull,
                                    GpuPassProfiler::Group::VrHost, "VR UI eyes");
            RecordVrUiEyes(cmdbuf, *frame, image_size);
        }
        if (mirror_eye) {
            if (frame->vr_xr_only ||
                (frame->vr_published && frame->vr_stereo && frame->vr_eye_image[mirror_index] &&
                 frame->vr_eye_extent[mirror_index].width != 0 &&
                 frame->vr_eye_extent[mirror_index].height != 0)) {
                // Present either shows a retained eye or skips the window entirely.
                // Keep the frame image in the layout both paths expect.
                frame->vr_desktop_eye = !frame->vr_xr_only;
                frame->vr_desktop_eye_index = static_cast<u8>(mirror_index);
                // desktop_mirror_view=wide: the left eye's outer strip too (RecordMirrorEye).
                frame->vr_desktop_wide = mirror_view == VR::DesktopMirror::View::Wide &&
                                         frame->vr_eye_image[0] &&
                                         frame->vr_eye_extent[0].width != 0 &&
                                         frame->vr_eye_extent[0].height != 0;
                const vk::ImageMemoryBarrier2 to_general{
                    .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                    .srcAccessMask = vk::AccessFlagBits2::eNone,
                    .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                    .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
                    .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
                    .newLayout = vk::ImageLayout::eGeneral,
                    .image = frame->image,
                    .subresourceRange{frame_subresources},
                };
                cmdbuf.pipelineBarrier2(vk::DependencyInfo{
                    .imageMemoryBarrierCount = 1,
                    .pImageMemoryBarriers = &to_general,
                });
            } else {
                // Not a published pair (mono, AER, a held or refused frame): post-processed as
                // always. The VR passes may have moved the game's image (the HUD capture).
                texture_cache.GetImage(image_id).Transit(vk::ImageLayout::eShaderReadOnlyOptimal,
                                                         vk::AccessFlagBits2::eShaderRead, {},
                                                         cmdbuf);
                GpuPassProfiler::MarkAt(draw_scheduler, 0xF11F'0000'0003ull,
                                        GpuPassProfiler::Group::VrHost,
                                        "flip: post-process pass (desktop)");
                pp_pass.Render(cmdbuf, image_view, image_size, *frame, frame_settings);
            }
        }
        vr_warp->BeginFrame(0);
        vr_ui_layer->EndFrame();
        rasterizer->VrEndFrame(used_layer_scene);
    } else if (VR::FlatScreen()) {
        // The flat screen with our graphics (--flat-graphics): the same once-a-frame upkeep the
        // headset's flip does (the lamps chosen for the lamp shadows, the lamps' and the moon's
        // light in the air, the raised brickwork's depth, ...). Without it those stayed at their
        // first frame (the user, 2026-12-13: "I don't see the shadows" in flat).
        rasterizer->VrEndFrame();
    }

    // No allocations/formatting on unchanged frames; settings are sampled every
    // 120 immersive flips and changes must survive two polls (at most eight lines).
    static Common::RenderDiagnostic::SettingsSnapshot<std::array<int, 18>> settings_snapshot;
    if (settings_snapshot.Poll(vr_tag.immersive)) {
        const auto& settings = VR::GetSettings();
        const auto graphics = VR::Graphics::Accepted();
        const auto stereo = VR::GetStereo();
        const int ffr = VR::Graphics::foveation.load(std::memory_order_relaxed);
        const bool restart_needed = VR::Graphics::ResolutionRestartRequired();
        const bool shadows_busy = settings.shadows_busy.Load();
        const bool skip_hidden = settings.skip_hidden.Load();
        const int focus = VR::Graphics::upscale_focus.load(std::memory_order_relaxed);
        const std::array<int, 18> values{
            settings.lod_bias, settings.water_reflections, settings.shadows_far_reduced,
            shadows_busy, ffr, graphics.scale_percent, int(graphics.upscaler),
            int(VR::Graphics::EffectiveProfile(graphics)), graphics.dlss5,
            stereo.stereo ? stereo.mode : -1, NativeStereo::Enabled(),
            NativeStereo::LayerDrawsMode(), restart_needed, settings.canted_eyes,
            settings.camera_roll, skip_hidden, focus, static_cast<int>(vr_source_stats.last_mode)};
        if (settings_snapshot.Observe(values)) {
            try {
                const char* detail = settings.lod_bias == 0 ? "Performance" :
                    settings.lod_bias == -1 ? "Balanced" :
                    settings.lod_bias == -2 ? "Quality" : "Custom";
                constexpr std::array profiles{"Performance", "Balanced", "Quality",
                    "UltraPerformance", "UltraQuality", "BalancedPlus"};
                const auto profile = static_cast<unsigned>(VR::Graphics::EffectiveProfile(graphics));
                Common::RenderDiagnostic::Write(fmt::format(
                    "VR settings release={} distant_detail_config={}({}) water_reflections={} "
                    "far_shadows_reduced={} busy_shadows={} ffr_config={} ffr_available={} "
                    "ffr_env_override={} scale_accepted={}% upscaler_accepted={} preset={} neural={} "
                    "resolution_restart_needed={} stereo_mode={} native={} native_views={} "
                    "angled_screens={} camera_roll={} skip_hidden={} dynamic_resolution_enabled={} "
                    "focus_requested={} focus_last={} focus_switches={} history_resets={} "
                    "focus_preset_switches={}",
                    Common::g_scm_desc[0] ? Common::g_scm_desc : "unknown",
                    detail, settings.lod_bias, settings.water_reflections,
                    settings.shadows_far_reduced, shadows_busy,
                    ffr < 0 ? "Auto" : ffr == 0 ? "Off" : ffr == 1 ? "On" :
                        ffr == 2 ? "Performance" : ffr == 3 ? "Light" : "Unknown",
                    instance.IsFoveationEnabled(), instance.IsFoveationFixed(),
                    graphics.scale_percent, VR::Graphics::UpscalerName(graphics.upscaler),
                    profile < profiles.size() ? profiles[profile] : "Unknown", graphics.dlss5,
                    restart_needed,
                    !stereo.stereo ? "Mono" : stereo.mode == 2 ? "DIBR" :
                        stereo.mode == 1 ? "PerEye" : "ClipShift",
                    NativeStereo::Enabled(), NativeStereo::LayerDrawsMode() ? "Layers" : "Multiview",
                    settings.canted_eyes, settings.camera_roll, skip_hidden, S1Drs::enabled,
                    VrFocusSetting(focus), vr_source_stats.LastModeName(),
                    vr_source_stats.focus_switches, vr_source_stats.history_resets,
                    vr_source_stats.preset_switches));
            } catch (...) { /* Diagnostics must not interrupt rendering. */ }
        }
    }

    // One diagnostic window per process; loading/flat flips cannot consume it.
    // Eye allocations persist across Frame reuse; only count them as current when
    // this flip actually produced stereo. Recording a copy does not validate pixels.
    static Common::RenderDiagnostic::FirstStereoTransition first_transition;
    if (const auto sample = first_transition.Observe(vr_tag.immersive)) {
        try {
            const bool current = frame->vr_stereo;
            const auto left = current ? frame->vr_eye_extent[0] : vk::Extent2D{};
            const auto right = current ? frame->vr_eye_extent[1] : vk::Extent2D{};
            Common::RenderDiagnostic::Write(fmt::format(
                "first VR transition immersive_flip={}/120 saw_flat={} immersive={} valid={} hold={} "
                "native={} layered={} source={}x{} format={} hdr={} warp={} xr={} "
                "stereo={} copy_recorded={} L_present={} L={}x{} R_present={} R={}x{} "
                "ui_valid={} mirror_requested={} mirror_eye_active={} direct_layers={} graphics_status={}{}",
                sample, first_transition.saw_flat, vr_tag.immersive, vr_tag.valid, frame->vr_tag.hold,
                NativeStereo::Enabled(), image.native_stereo, image_size.width, image_size.height,
                static_cast<int>(view_info.format), frame->is_hdr, bool(vr_warp), bool(openxr_presenter),
                current, frame->vr_published, current && (frame->vr_xr_only || frame->vr_eye_image[0]),
                left.width, left.height, current && (frame->vr_xr_only || frame->vr_eye_image[1]),
                right.width, right.height, frame->vr_ui.valid, static_cast<int>(mirror_view),
                frame->vr_desktop_eye, frame->vr_xr_only,
                VR::Graphics::run_status.load(std::memory_order_relaxed),
                draw_scheduler.TakeFoveationStartupNote()));
        } catch (...) { /* Diagnostic formatting must not interrupt rendering. */ }
    }

    DebugState.game_resolution = {image_size.width, image_size.height};
    DebugState.output_resolution = {frame->width, frame->height};

    std::shared_ptr<std::vector<ScreenshotReadback>> deferred_screenshots{};
    if (!pending_screenshots.empty()) {
        deferred_screenshots =
            std::make_shared<std::vector<ScreenshotReadback>>(std::move(pending_screenshots));
        draw_scheduler.DeferPriorityOperation(
            [deferred_screenshots]() { SavePendingScreenshots(*deferred_screenshots); });
    }

    // Flush frame creation commands.
    frame->ready_semaphore = draw_scheduler.GetMasterSemaphore()->Handle();
    frame->ready_tick = draw_scheduler.CurrentTick();
    GpuPassProfiler::EndFrameAt(draw_scheduler); // FAST_GPU_PASS_PROFILE: the frame's last timestamp
    SubmitInfo info{};
    draw_scheduler.Flush(info);
    GpuFrameTimerMark(draw_scheduler, instance); // VR_GPU_TIMING only: the frame's GPU time
    draw_scheduler.FlushRecorder("presenter_handoff");
    if (frame->vr_published) {
        // DIBR: the eyes copied in this submission go to the headset once the GPU is done.
        openxr_presenter->PublishStereo(draw_scheduler.GetMasterSemaphore(), frame->ready_tick);
    }
    return frame;
}

Frame* Presenter::PrepareBlankFrame(bool present_thread) {
    rasterizer->DrainDrawPipe();
    if (!present_thread)
        RetireNativeTurn();
    rasterizer->FlatUiNewFrame(); // (the flat lamp page: the frame's UI phase is over)
    // Request a free presentation frame (the present thread's own; the GPU thread's reserved one).
    Frame* frame = present_thread ? GetRenderFrame() : TakeRenderFrame();
    frame->vr_stereo = false;
    frame->vr_eye_typed = false;
    frame->vr_published = false;
    frame->vr_xr_only = false;
    frame->vr_ui = {};
    frame->vr_scene_image = vk::Image{};
    frame->vr_desktop_eye = false;
    frame->vr_desktop_wide = false;
    if (vr_warp && !present_thread) {
        // A blank flip ends the frame being drawn too (GPU thread).
        vr_warp->BeginFrame(0);
        vr_ui_layer->EndFrame();
        rasterizer->VrEndFrame();
    } else if (!present_thread && VR::FlatScreen()) {
        rasterizer->VrEndFrame(); // (the flat screen: as above)
    }

    auto& scheduler = present_thread ? present_scheduler : draw_scheduler;
    scheduler.EndRendering();

    const auto cmdbuf = scheduler.CommandBuffer();

    constexpr vk::ImageSubresourceRange simple_subresource = {
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .levelCount = 1,
        .layerCount = 1,
    };
    const auto pre_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .dstAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const auto post_barrier = vk::ImageMemoryBarrier2{
        .srcStageMask = vk::PipelineStageFlagBits2::eColorAttachmentOutput,
        .srcAccessMask = vk::AccessFlagBits2::eColorAttachmentWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eFragmentShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = frame->image,
        .subresourceRange = simple_subresource,
    };

    const vk::RenderingAttachmentInfo attachment = {
        .imageView = frame->image_view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    const vk::RenderingInfo rendering_info = {
        .renderArea =
            {
                .extent = {frame->width, frame->height},
            },
        .layerCount = 1,
        .colorAttachmentCount = 1u,
        .pColorAttachments = &attachment,
    };

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &pre_barrier,
    });

    cmdbuf.beginRendering(rendering_info);
    cmdbuf.endRendering();

    cmdbuf.pipelineBarrier2(vk::DependencyInfo{
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &post_barrier,
    });

    // Flush frame creation commands.
    frame->ready_semaphore = scheduler.GetMasterSemaphore()->Handle();
    frame->ready_tick = scheduler.CurrentTick();
    GpuPassProfiler::EndFrameAt(scheduler); // FAST_GPU_PASS_PROFILE: draw scheduler only
    SubmitInfo info{};
    scheduler.Flush(info);
    return frame;
}

void Presenter::Present(Frame* frame, bool is_reusing_frame) {
    // Free the frame for reuse
    const auto free_frame = [&] {
        if (!is_reusing_frame) {
            // A direct XR frame has no desktop pixels to redraw. Keep the
            // window's last picture until a frame with desktop content arrives.
            last_submit_frame = frame->vr_xr_only ? nullptr : frame;
            std::scoped_lock fl{free_mutex};
            free_queue.push(frame);
            free_cv.notify_one();
        }
    };

    // Only the desktop copy is optional. Never drop a frame still needed by OpenXR,
    // a flat game, or a redraw of the last frame.
    const bool mirror_only = openxr_presenter && frame->vr_published && !is_reusing_frame;
    const auto mode = mirror_only ? Swapchain::AcquireMode::Poll : Swapchain::AcquireMode::Wait;
    if (mirror_only) {
        const s32 every = static_cast<s32>(std::lround(VR::Tune::Get(
            "mirror.every", static_cast<float>(VR::GetSettings().desktop_mirror))));
        ++mirror_published;
        if (mirror_published % 600 == 0) {
            LOG_INFO(Render_Vulkan,
                     "VR desktop mirror: {} frames to the headset, {} not presented on the desktop "
                     "(desktop_mirror {}), {} shown as an eye",
                     mirror_published, mirror_skipped, every, mirror_eye_shown);
        }
        const auto now = std::chrono::steady_clock::now();
        const s64 mirror_now_ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
        // A screenshot requested after the draw handoff stays queued. The
        // next draw sees the request and produces both retained eyes.
        const bool due = !frame->vr_xr_only &&
            ((VR::DesktopMirror::PresentsAt(every, mirror_now_ns, mirror_last_shown_ns) &&
              swapchain.MirrorReady(now)) ||
             VideoCore::PeekWithOverlaysScreenshotRequests() != 0);
        if (!due || !swapchain.AcquireNextImage(mode)) {
            // A busy window follows the normal mirror-skip path. Keep any screenshot queued
            // until acquisition succeeds. PrepareLastFrame still needs a readable image and
            // GetRenderFrame must wait for the producer before recycling it.
            const auto reset = instance.GetDevice().resetFences(frame->present_done);
            ASSERT_MSG(reset == vk::Result::eSuccess,
                       "Unexpected error resetting present done fence: {}", vk::to_string(reset));
            const auto skip_cmdbuf = present_scheduler.CommandBuffer();
            const vk::ImageMemoryBarrier to_read{
                .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .dstAccessMask = vk::AccessFlagBits::eColorAttachmentRead,
                .oldLayout = vk::ImageLayout::eGeneral,
                .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = frame->image,
                .subresourceRange{
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .baseMipLevel = 0,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = VK_REMAINING_ARRAY_LAYERS,
                },
            };
            skip_cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
                                        vk::PipelineStageFlagBits::eColorAttachmentOutput,
                                        vk::DependencyFlagBits::eByRegion, {}, {}, to_read);
            SubmitInfo skip_info{};
            skip_info.AddWait(frame->ready_semaphore, frame->ready_tick);
            skip_info.AddSignal(frame->present_done);
            present_scheduler.Flush(skip_info);
            ++mirror_skipped;
            free_frame();
            DebugState.IncFlipFrameNum();
            return;
        }
        mirror_last_shown_ns = mirror_now_ns;
    } else if (!swapchain.AcquireNextImage(mode)) {
        // The window changed again during recreation.
        LOG_WARNING(Render_Vulkan, "Skipping frame!");
        free_frame();
        return;
    }

    // Reset fence for queue submission. Do it here instead of GetRenderFrame() because we may
    // skip frame because of slow swapchain recreation. If a frame skip occurs, we skip signal
    // the frame's present fence and future GetRenderFrame() call will hang waiting for this frame.
    const auto reset_result = instance.GetDevice().resetFences(frame->present_done);
    ASSERT_MSG(reset_result == vk::Result::eSuccess,
               "Unexpected error resetting present done fence: {}", vk::to_string(reset_result));

    ImGuiID dockId = ImGui::Core::NewFrame(is_reusing_frame);

    const vk::Image swapchain_image = swapchain.Image();
    const vk::ImageView swapchain_image_view = swapchain.ImageView();

    auto& scheduler = present_scheduler;
    const auto cmdbuf = scheduler.CommandBuffer();
    // A held frame (VR::FrameTag::hold, a menu's open or close) is not given to the headset; a
    // DIBR frame handed over in the draw stream (Frame::vr_published) is there already.
    const bool vr_copy = openxr_presenter && !is_reusing_frame && frame->vr_tag.valid &&
                         !frame->vr_tag.hold && !frame->vr_published &&
                         frame->width == game_extent.width && frame->height == game_extent.height;
    const u32 capture_with_overlays_count = VideoCore::ConsumeWithOverlaysScreenshotRequests();
    std::vector<ScreenshotReadback> pending_screenshots;
    if (capture_with_overlays_count > 0) {
        pending_screenshots.reserve(1);
    }

    if (EmulatorSettings.IsVkHostMarkersEnabled()) {
        cmdbuf.beginDebugUtilsLabelEXT(vk::DebugUtilsLabelEXT{
            .pLabelName = "Present",
        });
    }

    {
        auto* profiler_ctx = instance.GetProfilerContext();
        TracyVkNamedZoneC(profiler_ctx, renderer_gpu_zone, cmdbuf, "Host frame",
                          MarkersPalette::GpuMarkerColor, profiler_ctx != nullptr);

        const vk::Extent2D extent = swapchain.GetExtent();
        const std::array pre_barriers{
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eNone,
                .dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .oldLayout = vk::ImageLayout::eUndefined,
                .newLayout = vk::ImageLayout::eColorAttachmentOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange{
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .baseMipLevel = 0,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = VK_REMAINING_ARRAY_LAYERS,
                },
            },
            vk::ImageMemoryBarrier{
                .srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite,
                .dstAccessMask = vk::AccessFlagBits::eColorAttachmentRead,
                .oldLayout = vk::ImageLayout::eGeneral,
                .newLayout = vk::ImageLayout::eShaderReadOnlyOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = frame->image,
                .subresourceRange{
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .baseMipLevel = 0,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = VK_REMAINING_ARRAY_LAYERS,
                },
            },
        };

        bool swapchain_copied_for_screenshot = false;

        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
                               vk::PipelineStageFlagBits::eColorAttachmentOutput,
                               vk::DependencyFlagBits::eByRegion, {}, {}, pre_barriers);

        // vr.ini desktop_mirror_view right / left: the window is that eye (the frame image holds
        // nothing); ImGui's frame ends without being drawn (the eye covers the whole window).
        // (An HDR window cannot take it: black. Its frame image was not drawn either way.)
        const bool mirror_eye = frame->vr_desktop_eye;
        if (mirror_eye) {
            ImGui::Render();
            RecordMirrorEye(cmdbuf, *frame, swapchain_image, extent);
            ++mirror_eye_shown;
        } else { // Draw the game
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0.0f});
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 1.0f));
            ImGui::SetNextWindowDockID(dockId, ImGuiCond_Once);
            if (ImGui::Begin("Display##game_display", nullptr, ImGuiWindowFlags_NoNav)) {
                auto game_texture = frame->imgui_texture;
                auto game_width = frame->width;
                auto game_height = frame->height;

                if (Libraries::SystemService::IsSplashVisible()) { // draw splash
                    if (!splash_img.has_value()) {
                        splash_img.emplace();
                        const auto& splash_data = Common::ElfInfo::Instance().GetSplashData();
                        if (!splash_data.empty()) {
                            splash_img = ImGui::RefCountedTexture::DecodePngTexture(splash_data);
                        }
                    }
                    if (auto& splash_image = this->splash_img.value()) {
                        auto [im_id, width, height] = splash_image.GetTexture();
                        game_texture = im_id;
                        game_width = width;
                        game_height = height;
                    }
                }

                ImVec2 contentArea = ImGui::GetContentRegionAvail();
                SetExpectedGameSize((s32)contentArea.x, (s32)contentArea.y);

                const auto imgRect =
                    FitImage(game_width, game_height, (s32)contentArea.x, (s32)contentArea.y);
                ImVec2 offset{
                    static_cast<float>(imgRect.offset.x),
                    static_cast<float>(imgRect.offset.y),
                };
                ImVec2 size{
                    static_cast<float>(imgRect.extent.width),
                    static_cast<float>(imgRect.extent.height),
                };

                ImGui::SetCursorPos(ImGui::GetCursorStartPos() + offset);
                ImGui::Image(game_texture, size);
                // Co-op on the flat screen (coop_down.h): the VR notice card's lines on a soft dark
                // band over the picture: the title, the countdown's seconds large, the hint under.
                if (!VR::HasHeadset() && VR::CoopDown::Active()) {
                    const auto kind = VR::CoopDown::Current();
                    const std::string text = VR::CoopDown::Text(VR::CoopDown::Now(), kind);
                    if (!text.empty()) {
                        const std::string title = VR::CoopDown::Title(kind, text);
                        const std::string big = VR::CoopDown::Big(kind, text);
                        const std::string help = VR::CoopDown::Help(kind);
                        const ImVec2 origin = ImGui::GetItemRectMin();
                        const float unit = std::max(18.0f, size.y * 0.028f);
                        const bool quiet = VR::CoopDown::WorldNotice(kind);
                        const float title_px = quiet ? unit : unit * 1.5f, big_px = unit * 3.0f, help_px = unit;
                        const float band_h = quiet ? unit * 2.6f :
                            (big.empty() ? 0.0f : big_px) + title_px + help_px + unit * 2.2f;
                        const float band_y = origin.y + 0.26f * size.y;
                        auto* draw = ImGui::GetForegroundDrawList();
                        const float cx = origin.x + 0.5f * size.x, half = 0.30f * size.x;
                        const ImU32 dark = IM_COL32(0, 0, 0, quiet ? 95 : 190), clear = IM_COL32(0, 0, 0, 0);
                        draw->AddRectFilledMultiColor({cx - half - unit * 4, band_y}, {cx - half, band_y + band_h},
                                                      clear, dark, dark, clear);
                        draw->AddRectFilled({cx - half, band_y}, {cx + half, band_y + band_h}, dark);
                        draw->AddRectFilledMultiColor({cx + half, band_y}, {cx + half + unit * 4, band_y + band_h},
                                                      dark, clear, clear, dark);
                        const ImU32 rule = IM_COL32(160, 130, 75, 150);
                        draw->AddLine({cx - half, band_y}, {cx + half, band_y}, rule, 1.0f);
                        draw->AddLine({cx - half, band_y + band_h}, {cx + half, band_y + band_h}, rule, 1.0f);
                        const float scale = 1.0f / ImGui::GetFontSize();
                        float y = band_y + unit * 0.8f;
                        const auto line = [&](const std::string& s, float px, ImU32 ink) {
                            const float w = ImGui::CalcTextSize(s.c_str()).x * px * scale;
                            draw->AddText(nullptr, px, {cx - 0.5f * w, y}, ink, s.c_str());
                            y += px + unit * 0.3f;
                        };
                        line(title, title_px, IM_COL32(189, 214, 214, 255));
                        if (!big.empty())
                            line(big, big_px, IM_COL32(196, 160, 92, 255));
                        line(help, help_px, IM_COL32(186, 182, 150, 255));
                    }
                }
                // The lamp page on the flat screen (vk_flat_lamp.h): over the picture.
                if (!VR::HasHeadset()) {
                    const auto now = VR::CoopDown::Now();
                    if (!VR::CoopDown::Active() && VR::FlatAssist::channel.Visible(now)) {
                        using VR::FlatAssist::Result;
                        const auto assist = VR::FlatAssist::channel.Display(now);
                        const char* label = assist.result == Result::Sent ? "Blood Vial sent"
                                          : assist.result == Result::Empty ? "No Blood Vials left"
                                          : assist.result == Result::Denied ? "Could not give Blood Vial"
                                          : assist.release ? "Release Triangle and center the left stick"
                                          : "Triangle   Tap to heal yourself   /   Hold 1.25 s to give your ally a vial";
                        const auto origin = ImGui::GetItemRectMin();
                        const float text_w = std::max(1.f, ImGui::CalcTextSize(label).x);
                        const float px = std::min(std::max(16.f, size.y * .026f),
                                                  .86f * size.x * ImGui::GetFontSize() / text_w);
                        const float w = text_w * px / ImGui::GetFontSize();
                        const float x = origin.x + (size.x - w) * .5f, y = origin.y + size.y * .77f;
                        auto* draw = ImGui::GetForegroundDrawList();
                        draw->AddRectFilled({x - px, y - px * .5f}, {x + w + px, y + px * 1.6f},
                                            IM_COL32(0, 0, 0, 190));
                        draw->AddText(nullptr, px, {x, y}, IM_COL32(225, 220, 192, 255), label);
                        if (assist.progress > 0.f) {
                            draw->AddLine({x, y + px * 1.3f}, {x + w * assist.progress, y + px * 1.3f},
                                          IM_COL32(196, 160, 92, 255), 3.f);
                        }
                    }
                    FlatLamp::Frame(ImGui::GetItemRectMin(), size, ImGui::GetIO().DeltaTime);
                }
                if (VR::LagTestEnabled() && frame->vr_tag.valid) {
                    const auto id = frame->vr_tag.record.id;
                    const std::string text =
                        fmt::format("rec {} expects {}", id, (id & 1) ? "RIGHT" : "LEFT");
                    ImGui::GetForegroundDrawList()->AddText(nullptr, 48.0f, ImVec2{40.0f, 120.0f},
                                                            IM_COL32(255, 255, 0, 255),
                                                            text.c_str());
                }

                if (EmulatorSettings.IsNullGPU()) {
                    Core::Devtools::Layer::DrawNullGpuNotice();
                }
            }
            ImGui::End();
            ImGui::PopStyleVar(3);
            ImGui::PopStyleColor();
            ImGui::Core::Render(cmdbuf, swapchain_image_view, swapchain.GetExtent());
        }
        // Where the swapchain image is now: as ImGui drew it, or the eye's copy.
        const vk::ImageLayout drawn_layout = mirror_eye ? vk::ImageLayout::eTransferDstOptimal
                                                        : vk::ImageLayout::eColorAttachmentOptimal;
        const vk::AccessFlags drawn_access = mirror_eye ? vk::AccessFlagBits::eTransferWrite
                                                        : vk::AccessFlagBits::eColorAttachmentWrite;
        const vk::PipelineStageFlags drawn_stage =
            mirror_eye ? vk::PipelineStageFlagBits::eTransfer
                       : vk::PipelineStageFlagBits::eColorAttachmentOutput;

        // A UI-layer frame's eyes are the scene without its UI (the UI goes on its layer): the
        // warped eyes, or the mono eye image made from the scene copy. Without either (the mono
        // eye could not be made, or DIBR eyes that do not fit fall back to the frame's own image)
        // the eyes carry the UI themselves, so the frame's UI layers are left out (never twice).
        bool ui_free_eyes = frame->vr_scene_image;
        if (vr_copy && frame->vr_stereo) {
            OpenXRPresenter::StereoEyes eyes{};
            eyes.native = NativeStereo::Enabled();
            for (u32 i = 0; i < 2; ++i) {
                eyes.image[i] = frame->vr_eye_image[i];
                eyes.extent[i] = frame->vr_eye_extent[i];
                eyes.crop[i] = {frame->vr_eye_fov[i], frame->vr_eye_rect[i]};
            }
            eyes.eye_offset_m = frame->vr_eye_offset_m;
            if (openxr_presenter->CopyStereoFrame(
                    cmdbuf, eyes, frame->vr_scene_image ? frame->vr_scene_image : frame->image,
                    {frame->width, frame->height}, frame->vr_tag, *scheduler.GetMasterSemaphore())) {
                ui_free_eyes = true;
            }
        } else if (vr_copy) {
            openxr_presenter->CopyFrame(
                cmdbuf, frame->vr_scene_image ? frame->vr_scene_image : frame->image,
                {frame->width, frame->height}, frame->vr_tag);
        }
        if (vr_copy) {
            openxr_presenter->CopyUiFrame(
                cmdbuf,
                frame->vr_ui.valid && !ui_free_eyes ? OpenXRPresenter::UiFrame{} : frame->vr_ui,
                frame->vr_tag);
        }

        if (capture_with_overlays_count > 0) {
            pending_screenshots.emplace_back(
                instance, scheduler, ScreenshotKind::WithOverlays,
                BuildScreenshotPaths(ScreenshotKind::WithOverlays, capture_with_overlays_count),
                extent.width, extent.height,
                swapchain.GetHDR() ? vk::Format::eA2B10G10R10UnormPack32
                                   : swapchain.GetSurfaceFormat().format,
                swapchain.GetHDR());
            auto& readback = pending_screenshots.back();

            const vk::ImageMemoryBarrier to_transfer{
                .srcAccessMask = drawn_access,
                .dstAccessMask = vk::AccessFlagBits::eTransferRead,
                .oldLayout = drawn_layout,
                .newLayout = vk::ImageLayout::eTransferSrcOptimal,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = swapchain_image,
                .subresourceRange{
                    .aspectMask = vk::ImageAspectFlagBits::eColor,
                    .baseMipLevel = 0,
                    .levelCount = 1,
                    .baseArrayLayer = 0,
                    .layerCount = VK_REMAINING_ARRAY_LAYERS,
                },
            };

            cmdbuf.pipelineBarrier(drawn_stage, vk::PipelineStageFlagBits::eTransfer,
                                   vk::DependencyFlagBits::eByRegion, {}, {}, to_transfer);
            CopyImageToReadback(cmdbuf, swapchain_image, vk::ImageLayout::eTransferSrcOptimal,
                                readback);
            swapchain_copied_for_screenshot = true;
        }

        const vk::AccessFlags post_src_access_mask =
            swapchain_copied_for_screenshot ? vk::AccessFlagBits::eTransferRead : drawn_access;
        const vk::ImageLayout post_old_layout =
            swapchain_copied_for_screenshot ? vk::ImageLayout::eTransferSrcOptimal : drawn_layout;
        const vk::ImageMemoryBarrier post_barrier{
            .srcAccessMask = post_src_access_mask,
            .dstAccessMask = vk::AccessFlagBits::eNone,
            .oldLayout = post_old_layout,
            .newLayout = vk::ImageLayout::ePresentSrcKHR,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = swapchain_image,
            .subresourceRange{
                .aspectMask = vk::ImageAspectFlagBits::eColor,
                .baseMipLevel = 0,
                .levelCount = 1,
                .baseArrayLayer = 0,
                .layerCount = VK_REMAINING_ARRAY_LAYERS,
            },
        };
        cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                               vk::PipelineStageFlagBits::eAllCommands,
                               vk::DependencyFlagBits::eByRegion, {}, {}, post_barrier);

        if (profiler_ctx) {
            TracyVkCollect(profiler_ctx, cmdbuf);
        }
    }
    if (EmulatorSettings.IsVkHostMarkersEnabled()) {
        cmdbuf.endDebugUtilsLabelEXT();
    }

    // Flush vulkan commands.
    std::shared_ptr<std::vector<ScreenshotReadback>> deferred_screenshots{};
    if (!pending_screenshots.empty()) {
        deferred_screenshots =
            std::make_shared<std::vector<ScreenshotReadback>>(std::move(pending_screenshots));
        scheduler.DeferPriorityOperation(
            [deferred_screenshots]() { SavePendingScreenshots(*deferred_screenshots); });
    }

    SubmitInfo info{};
    // GetRenderFrame (or PrepareLastFrame for a redraw) already waited for this
    // frame's previous present_done. Only now give its spent semaphore back.
    info.AddWait(swapchain.TakeImageAcquiredSemaphore(frame->desktop_acquire));
    info.AddWait(frame->ready_semaphore, frame->ready_tick);
    info.AddSignal(swapchain.GetPresentReadySemaphore());
    info.AddSignal(frame->present_done);
    const u64 present_tick = scheduler.CurrentTick();
    scheduler.Flush(info);
    if (vr_copy) {
        openxr_presenter->ReleaseFrame(scheduler.GetMasterSemaphore(), present_tick);
    }

    // The worker needs only the swapchain image and present-ready semaphore. The existing
    // present_done fence still covers every GPU read of this frame and both eyes.
    swapchain.Present(mode);

    free_frame();
    if (!is_reusing_frame) {
        DebugState.IncFlipFrameNum();
    }
}

void Presenter::RecordMirrorEye(vk::CommandBuffer cmdbuf, Frame& frame, vk::Image target,
                                vk::Extent2D extent) {
    using S = vk::PipelineStageFlagBits;
    using A = vk::AccessFlagBits;
    using L = vk::ImageLayout;
    constexpr vk::ImageSubresourceRange color{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    constexpr vk::ImageSubresourceLayers color_layers{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    const auto barrier = [&](vk::Image image, L from, L to, A src_access, A dst_access) {
        return vk::ImageMemoryBarrier{
            .srcAccessMask = src_access,
            .dstAccessMask = dst_access,
            .oldLayout = from,
            .newLayout = to,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image,
            .subresourceRange = color,
        };
    };
    // The window's image, whatever it held (ImGui did not draw it this frame).
    cmdbuf.pipelineBarrier(S::eColorAttachmentOutput | S::eTransfer, S::eTransfer, {}, {}, {},
                           barrier(target, L::eUndefined, L::eTransferDstOptimal, A::eNone,
                                   A::eTransferWrite));
    const auto format = swapchain.GetSurfaceFormat().format;
    const bool window_bgra = format == vk::Format::eB8G8R8A8Unorm;
    const bool window_rgba = format == vk::Format::eR8G8B8A8Unorm;
    const u32 e = std::min<u32>(frame.vr_desktop_eye_index, 1u);
    const auto typed_of = [&](u32 i) {
        return (frame.native_eyes[i] && frame.vr_eye_image[i] == frame.native_eyes[i]->image) ||
               (frame.native_fit_eyes[i] &&
                frame.vr_eye_image[i] == frame.native_fit_eyes[i]->image) ||
               frame.vr_eye_typed; // DIBR's in left-handed play
    };
    const bool typed_srgb = typed_of(e);
    // Native eyes are typed sRGB images, unlike DIBR's RGBA_UNORM byte containers.
    // Blitting them decodes sRGB and already understands their channel order. Use an
    // sRGB intermediate in the window's order to encode again before the raw copy.
    // The old UNORM intermediate both lost that encoding and swapped R/B twice.
    const vk::Format mid_format = typed_srgb
        ? (window_bgra ? vk::Format::eB8G8R8A8Srgb : vk::Format::eR8G8B8A8Srgb)
        : (VR::DesktopMirror::IntermediateBgra(frame.vr_eye_bgra, window_bgra)
               ? vk::Format::eB8G8R8A8Unorm
               : vk::Format::eR8G8B8A8Unorm);
    const vk::Extent2D eye = frame.vr_eye_extent[e];
    if ((!window_bgra && !window_rgba) || extent.width == 0 || extent.height == 0) {
        // Not an 8-bit window (never in VR): black.
        cmdbuf.clearColorImage(target, L::eTransferDstOptimal,
                               vk::ClearColorValue{std::array{0.0f, 0.0f, 0.0f, 1.0f}}, color);
        return;
    }
    // desktop_mirror_view=wide (core/vr/desktop_mirror.h Wide): the right eye and the left eye's
    // outer strip, when the eyes are the same kind of image and look the same way (within about
    // half a degree; canted screens, left-handed play's mirrored eyes: the right eye alone).
    VR::DesktopMirror::WideLayout wide{};
    if (frame.vr_desktop_wide && e == 1 && frame.vr_eye_image[0] && typed_of(0) == typed_srgb &&
        !VR::MirrorWorld()) {
        const auto head = VR::GetHead();
        const auto& q0 = head.eye_pose[0].orientation;
        const auto& q1 = head.eye_pose[1].orientation;
        const float dot = q0.x * q1.x + q0.y * q1.y + q0.z * q1.z + q0.w * q1.w;
        if (head.valid && std::abs(dot) > 0.99999f) {
            const auto& f0 = frame.vr_eye_fov[0];
            const auto& f1 = frame.vr_eye_fov[1];
            const vk::Extent2D eye0 = frame.vr_eye_extent[0];
            // The left eye turned to line up with the right one at desktop_mirror_join_m.
            const float join_m = VR::Tune::Get("mirror.join_m",
                                               VR::GetSettings().desktop_mirror_join_m);
            const float shift =
                VR::DesktopMirror::LeftEyeShift(2.0f * frame.vr_eye_offset_m, join_m);
            wide = VR::DesktopMirror::Wide(
                VR::DesktopMirror::AlignLeftEye(
                    VR::DesktopMirror::TanOf(f0.angle_left, f0.angle_right, f0.angle_up,
                                             f0.angle_down),
                    shift),
                eye0.width, eye0.height,
                VR::DesktopMirror::TanOf(f1.angle_left, f1.angle_right, f1.angle_up,
                                         f1.angle_down),
                eye.width, eye.height, extent.width, extent.height);
            wide.l_shift = shift;
        }
    }
    if (frame.vr_desktop_wide) {
        const s8 state = wide.ok ? 1 : 0;
        if (state != mirror_wide_state ||
            (wide.ok && std::abs(wide.half_x - mirror_wide_half_x) > 1e-3f)) {
            if (wide.ok) {
                LOG_INFO(Render_Vulkan,
                         "VR desktop mirror: wide view {:.1f} x {:.1f} degrees, centred; the right "
                         "eye into window x {}..{}, the left eye's strip into x 0..{}",
                         2.0 * std::atan(wide.half_x) * 57.29578,
                         2.0 * std::atan(wide.half_y) * 57.29578, wide.main.dst.x, extent.width,
                         wide.strip ? wide.side.dst.width : 0u);
            } else {
                LOG_INFO(Render_Vulkan, "VR desktop mirror: the wide view cannot be made for "
                                        "these eyes; the right eye alone");
            }
            mirror_wide_state = state;
            mirror_wide_half_x = wide.half_x;
        }
    }
    // The blend pass (one compute dispatch into the window's picture); the blits below join
    // hard where it cannot run.
    if (wide.ok && RecordMirrorWide(cmdbuf, frame, target, extent, wide, window_bgra)) {
        return;
    }
    if (!mirror_image || mirror_extent != extent || mirror_format != mid_format) {
        if (mirror_image) {
            // In use by the window's last presents: freed once they are done.
            present_scheduler.DeferOperation(
                [old = std::move(mirror_image)]() mutable { old.Destroy(); });
        }
        mirror_image = VideoCore::UniqueImage(instance.GetDevice(), instance.GetAllocator());
        mirror_image.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = mid_format,
            .extent{.width = extent.width, .height = extent.height, .depth = 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
            .sharingMode = vk::SharingMode::eExclusive,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        SetObjectName(instance.GetDevice(), static_cast<vk::Image>(mirror_image),
                      "VR desktop mirror {}x{}", extent.width, extent.height);
        mirror_extent = extent;
        mirror_format = mid_format;
        LOG_INFO(Render_Vulkan,
                 "VR desktop mirror: the {} eye ({}x{}, {} bytes) into the {}x{} {} window",
                 e == 0 ? "left" : "right", eye.width, eye.height,
                 frame.vr_eye_bgra ? "BGRA" : "RGBA", extent.width, extent.height,
                 vk::to_string(format));
    }
    // The eye: written by the warp and left in eTransferSrcOptimal for the headset copy in the
    // same queue's earlier submission (whose barrier covers this read too).
    cmdbuf.pipelineBarrier(S::eTransfer, S::eTransfer, {}, {}, {},
                           barrier(mirror_image, L::eUndefined, L::eTransferDstOptimal, A::eNone,
                                   A::eTransferWrite));
    const auto blit_of = [&](const VR::DesktopMirror::Rect& src,
                             const VR::DesktopMirror::Rect& dst) {
        return vk::ImageBlit{
            .srcSubresource = color_layers,
            .srcOffsets = std::array{
                vk::Offset3D{src.x, src.y, 0},
                vk::Offset3D{src.x + static_cast<s32>(src.width),
                             src.y + static_cast<s32>(src.height), 1}},
            .dstSubresource = color_layers,
            .dstOffsets = std::array{
                vk::Offset3D{dst.x, dst.y, 0},
                vk::Offset3D{dst.x + static_cast<s32>(dst.width),
                             dst.y + static_cast<s32>(dst.height), 1}},
        };
    };
    if (wide.ok) {
        cmdbuf.blitImage(frame.vr_eye_image[1], L::eTransferSrcOptimal, mirror_image,
                         L::eTransferDstOptimal, blit_of(wide.main.src, wide.main.dst),
                         vk::Filter::eLinear);
        if (wide.strip) {
            cmdbuf.blitImage(frame.vr_eye_image[0], L::eTransferSrcOptimal, mirror_image,
                             L::eTransferDstOptimal, blit_of(wide.side.src, wide.side.dst),
                             vk::Filter::eLinear);
        }
    } else {
        const auto crop = VR::DesktopMirror::CentreCrop(eye.width, eye.height, extent.width,
                                                        extent.height);
        cmdbuf.blitImage(frame.vr_eye_image[e], L::eTransferSrcOptimal, mirror_image,
                         L::eTransferDstOptimal,
                         blit_of(crop, {0, 0, extent.width, extent.height}),
                         vk::Filter::eLinear);
    }
    cmdbuf.pipelineBarrier(S::eTransfer, S::eTransfer, {}, {}, {},
                           barrier(mirror_image, L::eTransferDstOptimal, L::eTransferSrcOptimal,
                                   A::eTransferWrite, A::eTransferRead));
    // The bytes as they are (core/vr/desktop_mirror.h: the blit put them in the window's order).
    const vk::ImageCopy copy{
        .srcSubresource = color_layers,
        .dstSubresource = color_layers,
        .extent{.width = extent.width, .height = extent.height, .depth = 1},
    };
    cmdbuf.copyImage(mirror_image, L::eTransferSrcOptimal, target, L::eTransferDstOptimal, copy);
}

bool Presenter::RecordMirrorWide(vk::CommandBuffer cmdbuf, Frame& frame, vk::Image target,
                                 vk::Extent2D extent, const VR::DesktopMirror::WideLayout& wide,
                                 bool window_bgra) {
    using L = vk::ImageLayout;
    using S = vk::PipelineStageFlagBits2;
    using A = vk::AccessFlagBits2;
    if (mirror_wide_failed) {
        return false;
    }
    const vk::Device device = instance.GetDevice();
    // The frame's own eye images, read in place: DIBR's through their RGBA8 views (their bytes:
    // the headset's, BGRA when frame.vr_eye_bgra), or native stereo's own eyes (2026-11-29: the
    // headset's wide view still joined hard, as every native frame took the blits) through views
    // of their own sRGB format, decoded by the sampler and encoded again in the shader. The rest
    // (left-handed play's typed eyes, native eyes scaled to fit the headset): the blits.
    std::array<vk::ImageView, 2> views{};
    bool typed = false;
    const auto dibr = [&] {
        if (frame.id >= vr_eye_images.size()) {
            return false;
        }
        const auto& eyes = vr_eye_images[frame.id];
        for (u32 i = 0; i < 2; ++i) {
            if (!eyes.view[i] || static_cast<vk::Image>(eyes.image[i]) != frame.vr_eye_image[i] ||
                eyes.format[i] != vk::Format::eR8G8B8A8Unorm) {
                return false;
            }
        }
        return true;
    };
    if (dibr()) {
        const auto& eyes = vr_eye_images[frame.id];
        views = {*eyes.view[0], *eyes.view[1]};
    } else {
        for (u32 i = 0; i < 2; ++i) {
            const auto& eye = frame.native_eyes[i];
            if (!eye || frame.vr_eye_image[i] != eye->image) {
                return false;
            }
        }
        for (u32 i = 0; i < 2; ++i) {
            auto& view = frame.native_eye_views[i]; // reset whenever its eye image is remade
            if (!view) {
                auto made = device.createImageViewUnique({
                    .image = frame.native_eyes[i]->image,
                    .viewType = vk::ImageViewType::e2D,
                    .format = frame.native_eyes[i]->image_ci.format,
                    .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
                });
                if (made.result != vk::Result::eSuccess) {
                    return false;
                }
                view = std::move(made.value);
            }
            views[i] = *view;
        }
        typed = true;
    }
    if (!mirror_wide_pipeline) {
        const auto fail = [&](std::string_view what) {
            LOG_ERROR(Render_Vulkan,
                      "VR desktop mirror: the wide view's blend ({}) failed; it joins without "
                      "blending",
                      what);
            mirror_wide_failed = true;
            return false;
        };
        auto sampler = device.createSamplerUnique({
            .magFilter = vk::Filter::eLinear,
            .minFilter = vk::Filter::eLinear,
            .mipmapMode = vk::SamplerMipmapMode::eNearest,
            .addressModeU = vk::SamplerAddressMode::eClampToEdge,
            .addressModeV = vk::SamplerAddressMode::eClampToEdge,
            .addressModeW = vk::SamplerAddressMode::eClampToEdge,
            .maxLod = 0.0f,
        });
        if (sampler.result != vk::Result::eSuccess) {
            return fail("sampler");
        }
        const std::array<vk::DescriptorSetLayoutBinding, 3> bindings{{
            {.binding = 0,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler,
             .descriptorCount = 1,
             .stageFlags = vk::ShaderStageFlagBits::eCompute},
            {.binding = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler,
             .descriptorCount = 1,
             .stageFlags = vk::ShaderStageFlagBits::eCompute},
            {.binding = 2,
             .descriptorType = vk::DescriptorType::eStorageImage,
             .descriptorCount = 1,
             .stageFlags = vk::ShaderStageFlagBits::eCompute},
        }};
        auto set_layout = device.createDescriptorSetLayoutUnique({
            .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
            .bindingCount = static_cast<u32>(bindings.size()),
            .pBindings = bindings.data(),
        });
        if (set_layout.result != vk::Result::eSuccess) {
            return fail("descriptor set layout");
        }
        const vk::PushConstantRange push_range{
            .stageFlags = vk::ShaderStageFlagBits::eCompute,
            .offset = 0,
            .size = 64,
        };
        const vk::DescriptorSetLayout set = *set_layout.value;
        auto layout = device.createPipelineLayoutUnique({
            .setLayoutCount = 1,
            .pSetLayouts = &set,
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &push_range,
        });
        if (layout.result != vk::Result::eSuccess) {
            return fail("pipeline layout");
        }
        const vk::ShaderModule module =
            Compile(HostShaders::VR_MIRROR_WIDE_COMP, vk::ShaderStageFlagBits::eCompute, device);
        if (!module) {
            return fail("shader");
        }
        auto pipeline = device.createComputePipelineUnique(
            {}, vk::ComputePipelineCreateInfo{
                    .stage{
                        .stage = vk::ShaderStageFlagBits::eCompute,
                        .module = module,
                        .pName = "main",
                    },
                    .layout = *layout.value,
                });
        device.destroyShaderModule(module);
        if (pipeline.result != vk::Result::eSuccess) {
            return fail("pipeline");
        }
        mirror_wide_sampler = std::move(sampler.value);
        mirror_wide_set_layout = std::move(set_layout.value);
        mirror_wide_layout = std::move(layout.value);
        mirror_wide_pipeline = std::move(pipeline.value);
    }
    constexpr vk::ImageSubresourceRange color{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .baseMipLevel = 0,
        .levelCount = 1,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    if (!mirror_wide_image || mirror_wide_extent != extent) {
        if (mirror_wide_image) {
            // In use by the window's last presents: freed once they are done.
            present_scheduler.DeferOperation(
                [old = std::move(mirror_wide_image), view = std::move(mirror_wide_view)]() mutable {
                    view.reset();
                    old.Destroy();
                });
        }
        mirror_wide_image = VideoCore::UniqueImage(device, instance.GetAllocator());
        mirror_wide_image.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = vk::Format::eR8G8B8A8Unorm,
            .extent{.width = extent.width, .height = extent.height, .depth = 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc,
            .sharingMode = vk::SharingMode::eExclusive,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        auto view = device.createImageViewUnique({
            .image = static_cast<vk::Image>(mirror_wide_image),
            .viewType = vk::ImageViewType::e2D,
            .format = vk::Format::eR8G8B8A8Unorm,
            .subresourceRange = color,
        });
        if (view.result != vk::Result::eSuccess) {
            mirror_wide_image.Destroy();
            mirror_wide_failed = true;
            return false;
        }
        mirror_wide_view = std::move(view.value);
        mirror_wide_extent = extent;
        SetObjectName(device, static_cast<vk::Image>(mirror_wide_image),
                      "VR desktop mirror wide {}x{}", extent.width, extent.height);
    }
    const auto barrier = [&](vk::Image image, L from, L to, vk::PipelineStageFlags2 src_stage,
                             vk::AccessFlags2 src_access, vk::PipelineStageFlags2 dst_stage,
                             vk::AccessFlags2 dst_access) {
        return vk::ImageMemoryBarrier2{
            .srcStageMask = src_stage,
            .srcAccessMask = src_access,
            .dstStageMask = dst_stage,
            .dstAccessMask = dst_access,
            .oldLayout = from,
            .newLayout = to,
            .image = image,
            .subresourceRange = color,
        };
    };
    // The eyes: from the headset copy's transfer reads to sampling, and back after (as the
    // canted-eye pass reads them in place); the output written whole.
    const std::array<vk::ImageMemoryBarrier2, 3> to_blend{
        barrier(frame.vr_eye_image[0], L::eTransferSrcOptimal, L::eGeneral, S::eAllCommands,
                A::eMemoryWrite, S::eComputeShader, A::eShaderSampledRead),
        barrier(frame.vr_eye_image[1], L::eTransferSrcOptimal, L::eGeneral, S::eAllCommands,
                A::eMemoryWrite, S::eComputeShader, A::eShaderSampledRead),
        barrier(static_cast<vk::Image>(mirror_wide_image), L::eUndefined, L::eGeneral,
                S::eAllCommands, A::eMemoryRead | A::eMemoryWrite, S::eComputeShader,
                A::eShaderStorageWrite),
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = static_cast<u32>(to_blend.size()),
                             .pImageMemoryBarriers = to_blend.data()});
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *mirror_wide_pipeline);
    const std::array<vk::DescriptorImageInfo, 3> images{{
        {.sampler = *mirror_wide_sampler, .imageView = views[0], .imageLayout = L::eGeneral},
        {.sampler = *mirror_wide_sampler, .imageView = views[1], .imageLayout = L::eGeneral},
        {.imageView = *mirror_wide_view, .imageLayout = L::eGeneral},
    }};
    std::array<vk::WriteDescriptorSet, 3> writes{};
    for (u32 i = 0; i < 3; ++i) {
        writes[i] = {
            .dstBinding = i,
            .descriptorCount = 1,
            .descriptorType = i < 2 ? vk::DescriptorType::eCombinedImageSampler
                                    : vk::DescriptorType::eStorageImage,
            .pImageInfo = &images[i],
        };
    }
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *mirror_wide_layout, 0, writes);
    // Mirrors WidePush in vr_mirror_wide.comp.
    struct WidePush {
        float l_tan[4];
        float r_tan[4];
        float view[4];
        s32 size[4];
    } push{};
    static_assert(sizeof(WidePush) == 64);
    const auto tangents = [](const VR::Fov& f, float (&t)[4]) {
        t[0] = std::tan(f.angle_left);
        t[1] = std::tan(f.angle_right);
        t[2] = std::tan(f.angle_up);
        t[3] = std::tan(f.angle_down);
    };
    tangents(frame.vr_eye_fov[0], push.l_tan);
    tangents(frame.vr_eye_fov[1], push.r_tan);
    push.l_tan[0] -= wide.l_shift; // AlignLeftEye, as the layout was made with
    push.l_tan[1] -= wide.l_shift;
    push.view[0] = wide.half_x;
    push.view[1] = wide.half_y;
    push.view[2] = wide.band_lo;
    push.view[3] = wide.band_hi;
    push.size[0] = static_cast<s32>(extent.width);
    push.size[1] = static_cast<s32>(extent.height);
    push.size[2] = VR::DesktopMirror::WideSwapsRB(typed, frame.vr_eye_bgra, window_bgra) ? 1 : 0;
    push.size[3] = typed ? 1 : 0; // the eyes read decoded: mixed in linear light, encoded again
    if (mirror_stabilizer) {
        const auto& camera = frame.vr_tag.record;
        if (frame.vr_tag.immersive && !frame.vr_tag.menu && camera.driven) {
            const auto [x, y] = mirror_stabilizer->Shift(
                {camera.tick_ns, camera.turn_serial, camera.space_serial, camera.head_yaw,
                 camera.head_pitch},
                wide.half_x, wide.half_y);
            // A shift of the sampling point is equivalent to an opposite shift of the
            // bounds and blend band. Keep the wide mirror shader and its GPU work as-is.
            for (auto* fov : {&push.l_tan, &push.r_tan}) {
                (*fov)[0] -= x;
                (*fov)[1] -= x;
                (*fov)[2] -= y;
                (*fov)[3] -= y;
            }
            push.view[0] *= VR::DesktopMirror::Stabilizer::Crop;
            push.view[1] *= VR::DesktopMirror::Stabilizer::Crop;
            push.view[2] -= x;
            push.view[3] -= x;
        } else {
            mirror_stabilizer->Reset();
        }
    }
    cmdbuf.pushConstants(*mirror_wide_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push),
                         &push);
    cmdbuf.dispatch((extent.width + 7) / 8, (extent.height + 7) / 8, 1);
    const std::array<vk::ImageMemoryBarrier2, 3> after{
        barrier(frame.vr_eye_image[0], L::eGeneral, L::eTransferSrcOptimal, S::eComputeShader,
                A::eShaderSampledRead, S::eAllCommands, A::eMemoryRead),
        barrier(frame.vr_eye_image[1], L::eGeneral, L::eTransferSrcOptimal, S::eComputeShader,
                A::eShaderSampledRead, S::eAllCommands, A::eMemoryRead),
        barrier(static_cast<vk::Image>(mirror_wide_image), L::eGeneral, L::eTransferSrcOptimal,
                S::eComputeShader, A::eShaderStorageWrite, S::eCopy, A::eTransferRead),
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = static_cast<u32>(after.size()),
                             .pImageMemoryBarriers = after.data()});
    // The bytes as they are, into the window (in eTransferDstOptimal: RecordMirrorEye).
    constexpr vk::ImageSubresourceLayers color_layers{
        .aspectMask = vk::ImageAspectFlagBits::eColor,
        .mipLevel = 0,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
    cmdbuf.copyImage(static_cast<vk::Image>(mirror_wide_image), L::eTransferSrcOptimal, target,
                     L::eTransferDstOptimal,
                     vk::ImageCopy{
                         .srcSubresource = color_layers,
                         .dstSubresource = color_layers,
                         .extent{.width = extent.width, .height = extent.height, .depth = 1},
                     });
    return true;
}

Frame* Presenter::GetRenderFrame() {
    // Wait for free presentation frames
    Frame* frame;
    Common::FrameTimeline::FrameWaitStart();
    {
        std::unique_lock lock{free_mutex};
        free_cv.wait(lock, [this] { return !free_queue.empty(); });
        LOG_DEBUG(Render_Vulkan, "Got render frame, remaining {}", free_queue.size() - 1);

        // Take the frame from the queue
        frame = free_queue.front();
        free_queue.pop();
    }

    const vk::Device device = instance.GetDevice();
    vk::Result result{};

    const auto wait = [&]() {
        result = device.waitForFences(frame->present_done, false, std::numeric_limits<u64>::max());
        return result;
    };

    // Wait for the presentation to be finished so all frame resources are free
    while (wait() != vk::Result::eSuccess) {
        GpuCrash::Report(result, "the desktop present's wait for its frame's presentation");
        ASSERT_MSG(result != vk::Result::eErrorDeviceLost,
                   "Device lost during waiting for a frame");
        // Retry if the waiting times out
        if (result == vk::Result::eTimeout) {
            continue;
        }
    }
    Common::FrameTimeline::FrameWaitEnd();

    if (frame->width != expected_frame_width || frame->height != expected_frame_height ||
        frame->is_hdr != swapchain.GetHDR()) {
        RecreateFrame(frame, expected_frame_width, expected_frame_height);
    }

    return frame;
}

// VR (2026-11-05): the wait for a free output frame is the pipeline's latency cap (one frame
// being prepared, one waiting for its vblank, one in flight), but it sat between a finished
// frame and its publication to the headset (PrepareFrame: the frame first, the eyes published at
// its end), holding that frame back up to a vblank (frame timeline, PGO at 120 Hz: 509 of 553
// frames over 12 ms). Taken right after a flip is handed over instead, the same wait comes before
// the next frame's commands: the same cap and game timing, the finished frame published at once.
void Presenter::ReserveRenderFrame() {
    static const bool enabled = [] {
        const char* value = std::getenv("VR_FRAME_PREACQUIRE");
        return value == nullptr || value[0] != '0';
    }();
    if (enabled && openxr_presenter && reserved_frame == nullptr) {
        reserved_frame = GetRenderFrame();
    }
}

Frame* Presenter::TakeRenderFrame() {
    Frame* frame = std::exchange(reserved_frame, nullptr);
    if (frame == nullptr) {
        return GetRenderFrame();
    }
    if (frame->width != expected_frame_width || frame->height != expected_frame_height ||
        frame->is_hdr != swapchain.GetHDR()) {
        RecreateFrame(frame, expected_frame_width, expected_frame_height);
    }
    return frame;
}

void Presenter::SetExpectedGameSize(s32 width, s32 height) {
    if (openxr_presenter && game_extent.width > 0 && game_extent.height > 0) {
        // VR: keep presentation frames at the game's resolution for the headset.
        expected_frame_width = game_extent.width;
        expected_frame_height = game_extent.height;
        return;
    }
    const float ratio = (float)width / (float)height;

    expected_frame_height = height;
    expected_frame_width = width;
    if (ratio > expected_ratio) {
        expected_frame_width = static_cast<s32>(height * expected_ratio);
    } else {
        expected_frame_height = static_cast<s32>(width / expected_ratio);
    }
}

} // namespace Vulkan
