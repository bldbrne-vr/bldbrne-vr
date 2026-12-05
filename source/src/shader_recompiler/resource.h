// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <bit>
#include <cstring>
#include "common/types.h"
#include "shader_recompiler/ir/type.h"
#include "shader_recompiler/vr_push_data.h"
#include "video_core/amdgpu/resource.h"

#include <boost/container/static_vector.hpp>

namespace Shader {

static constexpr u32 NUM_USER_DATA_REGS = 16;
static constexpr u32 NUM_IMAGES = 64;
static constexpr u32 NUM_BUFFERS = 40;
static constexpr u32 NUM_SAMPLERS = 16;
static constexpr u32 NUM_FMASKS = 8;

using SharpLocation = u16;

constexpr SharpLocation UNKNOWN_LOCATION = std::numeric_limits<u16>::max();

template <typename T>
struct SharpFetch {
    static constexpr std::size_t N = sizeof(T) / sizeof(u32);
    static_assert(N <= 8);

    std::array<u32, N> immediates;
    std::array<SharpLocation, N> offsets;
    u8 load_mask;

    bool operator==(const SharpFetch&) const = default;

    template <u32 num_dwords = N>
        requires(num_dwords <= N)
    constexpr bool Fetch(const u32* flatbuf, T* out) const {
        u8 mask = load_mask;
        for (u32 i = 0; i < num_dwords; i++) {
            if (offsets[i] == UNKNOWN_LOCATION) {
                return false;
            }
        }
        std::array<u32, num_dwords> out_dw;
        for (u32 i = 0; i < num_dwords; i++) {
            out_dw[i] = (mask & 1) ? flatbuf[offsets[i]] : immediates[i];
            mask >>= 1;
        }
        std::memcpy(out, out_dw.data(), sizeof(out_dw));
        return true;
    }
};

/// A sharp that is no guest data: every dword an immediate (the VR passes' own buffers, whose
/// placeholder V# carries only their size).
template <typename T>
constexpr SharpFetch<T> ImmediateSharpFetch(const T& sharp) {
    SharpFetch<T> fetch{};
    fetch.immediates = std::bit_cast<std::array<u32, SharpFetch<T>::N>>(sharp);
    fetch.offsets.fill(0);
    fetch.load_mask = 0;
    return fetch;
}

enum class SharpFetchPostOp : u8 {
    None,
    // For buffers
    BitwiseOrDw1WithImm,
    OffsetByProgramBase,
    ClearStrideAndBitshiftDw2WithImm,
    // For images,
    ConvertCubeTo2DArray,
    BitwiseAndDw1WithImm,
    // For samplers
    DisableAnisoIfSingleLod,
    ForceRepeatXyzClamp,
    ForceLastTexelXyClamp,
    ClearAnisoRatioAndThreshold,
};

enum class BufferType : u8 {
    Guest,
    Flatbuf,
    BdaPagetable,
    FaultBuffer,
    GdsBuffer,
    SharedMemory,
    ClipPlanes,
    OrderedCountUtility,
    VrFogLights, // the light composite's lights in the air (ir/passes/fog_light.h)
    VrMoonShafts, // the light composite's moonlight in the air (ir/passes/moon_shafts.h)
    VrGrade, // cinematic grade parameters
    VrParticleLights, // the soft particles' lights (ir/passes/particle_air.h)
    VrAdaptation,     // eye adaptation's state, written by the tone map (ir/passes/cinematic_look.h)
    VrBodyCapsules,   // the hunter's body for the lamp shadows (ir/passes/body_shadow.h)
    VrBodyMaps,       // his body's depth maps from the lamps near him (body_shadow.h MaxMaps)
    VrSceneMaps,
    VrShadowMask,     // each half-res pixel's shadow from the slot lamps (light_shadow.h SceneMaps::Mask)
    VrShadowCasters,  // enemies and NPCs out of view, as capsules (light_shadow.h SceneMaps::Caster*)      // the lamps' cubes of the nearest surfaces (light_shadow.h SceneMaps)
    VrShadowGrid,     // the blockers both eyes have seen round him (light_shadow.h Grid), written
                      // by the lamp programs themselves
    VrDepthPyramid,   // the AO pass's depth in blocks, nearest and farthest (light_shadow.h
                      // SceneMaps::Pyramid; vr_depth_pyramid.h)
    VrAir,            // the air pass's parameters (ir/passes/air_light.h)
    VrAirCells,       // its half-size cells: the moonlight in the air, written by the shadow
                      // mask's blur, read by the scene's copy
    VrAirProbe,       // the moon's colour, summed by the light composite (host-visible)
    VrFogGrid,        // the fog grid's cells, both eyes' (ir/passes/fog_grid.h; vr_fog_grid.h):
                      // written by a dispatch of our own, read by the scene's copy
    VrShadowEdges,    // the edge pass's two bits a lamp a pixel (light_shadow.h EdgePass)
};

// VR host images (vr_host_image.cpp): an image a shader reads that is none of its draw's own, a
// slot the rasterizer fills with a T# it captured at another draw (the moon's shadow atlas for
// the light composite, ir/passes/moon_shafts.h). Such an ImageResource has vr_host =
// slot (no user-data fetch); GetSharp gives the slot's T#, or a null image
// while it has none. The T# stays until another one is captured (a preparation worker that reads
// it ahead of the draw sees the same image).
enum class VrHostImage : u32 {
    MoonAtlas = 0,
    AirDepth, // the eye depth the moon's shadow pass reads (ir/passes/air_light.h)
    Count,
};
AmdGpu::Image GetVrHostImage(VrHostImage slot);
// True when the slot's T# changed.
bool SetVrHostImage(VrHostImage slot, const AmdGpu::Image& image);
// The same for a buffer (a guest buffer of another draw, bound as that draw binds it: its GPU
// contents): a BufferResource of type Guest with vr_host = slot.
enum class VrHostBuffer : u32 {
    MoonSets = 0, // the directional light's light-set table (ir/passes/moon_shafts.h)
    Count,
};
AmdGpu::Buffer GetVrHostBuffer(VrHostBuffer slot);
bool SetVrHostBuffer(VrHostBuffer slot, const AmdGpu::Buffer& buffer);

// A resource that is no VR host slot.
inline constexpr u32 NoVrHost = ~0u;

struct BufferResource {
    SharpFetch<AmdGpu::Buffer> sharp_fetch{};
    IR::Type used_types{};
    BufferType buffer_type{};
    bool is_written{};
    bool is_formatted{};
    SharpFetchPostOp post_op{};
    u32 post_op_dw1_mask{};
    u32 post_op_dw2_shift{};
    u32 vr_host{NoVrHost}; // a VR host buffer's slot (VrHostBuffer)

    bool IsSpecial() const noexcept {
        return buffer_type != BufferType::Guest;
    }

    constexpr bool IsVrHost() const noexcept {
        return vr_host < static_cast<u32>(VrHostBuffer::Count);
    }

    constexpr AmdGpu::Buffer GetSharp(const auto& info) const noexcept {
        AmdGpu::Buffer buffer;
        if (IsVrHost()) {
            buffer = GetVrHostBuffer(static_cast<VrHostBuffer>(vr_host));
            return buffer.Valid() ? buffer : AmdGpu::Buffer::Null();
        }
        if (!sharp_fetch.Fetch(info.flattened_ud_buf.data(), &buffer)) {
            return AmdGpu::Buffer::Null();
        }
        if (post_op == SharpFetchPostOp::BitwiseOrDw1WithImm) {
            reinterpret_cast<u32*>(&buffer)[1] |= post_op_dw1_mask;
        } else if (post_op == SharpFetchPostOp::ClearStrideAndBitshiftDw2WithImm) {
            buffer.stride = 0;
            buffer.num_records <<= post_op_dw2_shift;
        } else if (post_op == SharpFetchPostOp::OffsetByProgramBase) {
            buffer.base_address += info.ProgramBase(); // address fixup
        }
        if (!buffer.Valid()) {
            return AmdGpu::Buffer::Null();
        }
        return buffer;
    }
};
using BufferResourceList = boost::container::static_vector<BufferResource, NUM_BUFFERS>;

enum class MipStorageFallbackMode : u16 {
    None,
    DynamicIndex,
    ConstantIndex,
};

struct ImageResource {
    SharpFetch<AmdGpu::Image> sharp_fetch{};
    bool is_depth{};
    bool is_atomic{};
    bool is_array{};
    bool is_written{};
    bool is_r128{};
    u8 constant_mip_index{};
    MipStorageFallbackMode mip_fallback_mode{};
    SharpFetchPostOp post_op{};
    u32 post_op_dw1_mask{};
    u32 vr_host{NoVrHost}; // a VR host image's slot (VrHostImage)

    constexpr bool IsVrHost() const noexcept {
        return vr_host < static_cast<u32>(VrHostImage::Count);
    }

    constexpr AmdGpu::Image GetSharp(const auto& info) const noexcept {
        AmdGpu::Image image{};
        if (IsVrHost()) {
            image = GetVrHostImage(static_cast<VrHostImage>(vr_host));
        } else if (!Fetch(info.flattened_ud_buf.data(), &image)) {
            return AmdGpu::Image::Null(is_depth);
        }
        if (post_op == SharpFetchPostOp::ConvertCubeTo2DArray) {
            image.type = u64(AmdGpu::ImageType::Color2DArray);
            image.depth = (image.depth + 1) * 6 - 1;
        } else if (post_op == SharpFetchPostOp::BitwiseAndDw1WithImm) {
            reinterpret_cast<u32*>(&image)[1] &= post_op_dw1_mask;
        }
        if (!image.Valid()) {
            image = AmdGpu::Image::Null(is_depth);
        } else if (is_depth) {
            const auto data_fmt = image.GetDataFmt();
            if (data_fmt != AmdGpu::DataFormat::Format16 &&
                data_fmt != AmdGpu::DataFormat::Format32) {
                image = AmdGpu::Image::Null(true);
            }
        }
        return image;
    }

    constexpr bool Fetch(const u32* flatbuf, AmdGpu::Image* out) const {
        if (!is_r128) {
            // Fetch full 8 byte T#
            return sharp_fetch.Fetch(flatbuf, out);
        }
        // Fetch r128 T# and fix pitch
        if (!sharp_fetch.Fetch<4>(flatbuf, out)) {
            return false;
        }
        out->pitch = out->width;
        return true;
    }

    u32 NumBindings(const auto& info) const {
        const AmdGpu::Image tsharp = GetSharp(info);
        return (mip_fallback_mode == MipStorageFallbackMode::DynamicIndex)
                   ? (tsharp.last_level - tsharp.base_level + 1)
                   : 1;
    }
};
using ImageResourceList = boost::container::static_vector<ImageResource, NUM_IMAGES>;

struct SamplerResource {
    SharpFetch<AmdGpu::Sampler> sharp_fetch{};
    SharpFetchPostOp post_op{};
    SharpLocation post_op_tsharp_dw3_off{};
    bool is_depth{};

    constexpr AmdGpu::Sampler GetSharp(const auto& info) const noexcept {
        AmdGpu::Sampler sampler{};
        sharp_fetch.Fetch(info.flattened_ud_buf.data(), &sampler);
        if (post_op == SharpFetchPostOp::DisableAnisoIfSingleLod) {
            const u32 tsharp_dw3 = info.flattened_ud_buf[post_op_tsharp_dw3_off];
            if (((tsharp_dw3 >> 12) & 0xff) == 0) {
                sampler.max_aniso.Assign(AmdGpu::AnisoRatio::One);
            }
        } else if (post_op == SharpFetchPostOp::ForceRepeatXyzClamp) {
            sampler.clamp_x.Assign(AmdGpu::ClampMode::Wrap);
            sampler.clamp_y.Assign(AmdGpu::ClampMode::Wrap);
            sampler.clamp_z.Assign(AmdGpu::ClampMode::Wrap);
        } else if (post_op == SharpFetchPostOp::ForceLastTexelXyClamp) {
            sampler.clamp_x.Assign(AmdGpu::ClampMode::ClampLastTexel);
            sampler.clamp_y.Assign(AmdGpu::ClampMode::ClampLastTexel);
            sampler.clamp_z.Assign(AmdGpu::ClampMode::Wrap);
        } else if (post_op == SharpFetchPostOp::ClearAnisoRatioAndThreshold) {
            sampler.max_aniso.Assign(AmdGpu::AnisoRatio::One);
            sampler.aniso_threshold.Assign(0);
        }
        return sampler;
    }
};
using SamplerResourceList = boost::container::static_vector<SamplerResource, NUM_SAMPLERS>;

struct FMaskResource {
    SharpLocation sharp_idx;

    constexpr AmdGpu::Image GetSharp(const auto& info) const noexcept {
        return info.template ReadUdSharp<AmdGpu::Image>(sharp_idx);
    }
};
using FMaskResourceList = boost::container::static_vector<FMaskResource, NUM_FMASKS>;

struct PushData {
    static constexpr u32 XOffsetIndex = 0;
    static constexpr u32 YOffsetIndex = 1;
    static constexpr u32 XScaleIndex = 2;
    static constexpr u32 YScaleIndex = 3;
    static constexpr u32 UdRegsIndex = 4;
    static constexpr u32 BufOffsetIndex = UdRegsIndex + NUM_USER_DATA_REGS / 4;
    static constexpr u32 VrShiftIndex = BufOffsetIndex + 3;
    static constexpr u32 VrHudIndex = BufOffsetIndex + 4;
    // In native graphics only, vr_hud carries these small integer flags as a float.
    static constexpr u32 NativeWorld = 1;
    static constexpr u32 NativeCameraPaired = 2;
    static constexpr u32 NativeProjectionPaired = 4;
    // Layer draws (NativeStereo::LayerDraws): the right eye's copy of a both-eye draw pushes
    // vr_hud with its sign bit set (the flags are >= 0: their value is its absolute value).
    static constexpr u32 NativeRightEyeBit = 0x8000'0000u;


    float xoffset;
    float yoffset;
    float xscale;
    float yscale;
    std::array<u32, NUM_USER_DATA_REGS> ud_regs;
    std::array<u8, NUM_BUFFERS> buf_offsets;
    float vr_shift; // VR stereo: clip-space x offset for perspective geometry
    float vr_hud;   // VR HUD panel: round(v) = scale * 16, remainder = stereo offset;
                    // < -1: aa_mode=taa jitter, y = v + 2 and x = vr_shift (NDC, times w)

    void AddOffset(u32 binding, u32 offset) {
        ASSERT(offset < 256 && binding < buf_offsets.size());
        buf_offsets[binding] = offset;
    }
};
static_assert(sizeof(PushData) <= 128,
              "PushData size is greater than minimum size guaranteed by Vulkan spec");
// Native stereo graphics: the per-draw VR values follow PushData (vr_push_data.h).
static_assert(sizeof(PushData) == VrPushData::Begin &&
              PushData::VrHudIndex + 1 == VrPushData::SceneInverseIndex);

} // namespace Shader
