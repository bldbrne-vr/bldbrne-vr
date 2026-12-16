// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

// The native turn warp (vr.ini native_turn_warp, with late_warp_motion): native stereo's eyes seen
// again at every XR frame with the world turned by the game camera's motion since the frame was
// drawn (smooth stick turns), the hunter's body (his body capsules, as the late warp's) left where
// it was drawn. Before it, NativeTurnFollow (openxr_presenter.cpp) moved the submitted eye poses,
// so the runtime turned the whole picture, the arms and the weapon with the world (the R-stick
// ghosting the owner reported, 2026-12-15).
//
// The capture (this file): a ring of Slots slots, each one native frame's
//   - 1/z of both eyes (R32F, the render's size, layer = eye; 0 = sky), from the scene depth at the
//     composite (Rasterizer, the draw stream: CaptureDepth);
//   - both eye images (8-bit UNORM copies of their bytes, the eye images' size), from the pair's
//     copy to the headset (Presenter, CopyStereoFrame: CaptureColour), the same frame by its camera
//     record.
// The OpenXR frame thread reads a published slot (Get) through VrLateWarp::RenderNative, after the
// frame's GPU work (the pair's timeline tick); a slot it shows or has queued is busy (SetBusy) and
// never written. Captures whose record does not match are dropped (logged): that frame keeps
// NativeTurnFollow.

#include <array>
#include <atomic>
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {
class Instance;
class RecorderProxy;
} // namespace Vulkan

namespace Vulkan::VrNativeTurn {

constexpr u32 Slots = 4;
constexpr u32 MaxHeld = 4; // held models' boxes a frame

// A model the hunter holds (VrCapeSkip: a tilted piece of his at a hand's weapon point), as a box
// in the game world (game units): its mesh's bounds placed by its object transform. `axes`: the
// box's three half-extent vectors (columns, world axes), `center` its centre.
struct HeldBox {
    u64 record{0};
    u32 hand{0}; // 0 left, 1 right
    std::array<float, 3> center{};
    std::array<float, 9> axes{};
};
// The draw stream's producer: a held model of the frame drawn with camera record `record`.
void AddHeldBox(const HeldBox& box);

// vr.ini native_turn_warp (VR_NATIVE_WARP=0/1 overrides); any thread.
[[nodiscard]] bool Enabled();

struct SlotView {
    bool valid{false};
    u64 record{0};
    vk::Extent2D world{};                    // the render's size (inv_z)
    vk::ImageView inv_z{};                   // 2D array, 2 layers, eGeneral
    std::array<vk::ImageView, 2> colour{};   // eShaderReadOnlyOptimal
    std::array<vk::Extent2D, 2> eye_size{};  // the eye images' size
    std::array<vk::Rect2D, 2> crops{};       // each eye image's part of the render ...
    vk::Extent2D render{};                   // ... of this size (the depth's is `world`)
    std::array<HeldBox, MaxHeld> held{};     // the frame's held models (AddHeldBox)
    u32 held_count{0};
};

// The draw stream, at the composite, outside a render pass: both eyes' scene depth (`depth`: an
// R32F 2D-array view of the depth aspect, 2 layers, `layout`), `world` texels from its top-left,
// as 1/z into a free slot for the frame drawn with camera record `record`. `inv_near`, `inv_range`
// (1/near - 1/far), `depth_min`, `inv_span`: the projection's and the scene pass's depth range.
// False: nothing recorded (no free slot, no pipeline).
bool CaptureDepth(const Instance& instance, vk::CommandBuffer cmd, vk::ImageView depth,
                  vk::ImageLayout layout, vk::Extent2D world, float inv_near, float inv_range,
                  float depth_min, float inv_span, u64 record);

// The presenter's copy of a native pair (its command buffer, after the depth's draw stream):
// `images` (eTransferSrcOptimal, an 8-bit RGBA/BGRA format) copied into the slot CaptureDepth
// filled for `record`; `crops`: their parts of the `render`-sized scene (the upscaler's output
// with DLSS / FSR: the depth, at the input size, is read scaled). Its index, or -1 (no depth for this frame: logged when the record differs).
s32 CaptureColour(const Instance& instance, vk::CommandBuffer cmd,
                  const std::array<vk::Image, 2>& images, const std::array<vk::Extent2D, 2>& sizes,
                  const std::array<vk::Rect2D, 2>& crops, vk::Extent2D render, u64 record);

// The frame thread: a published slot (invalid for -1 or a slot written again since).
[[nodiscard]] SlotView Get(s32 slot);

// The presenter (xr_mutex): the slots it shows or has queued.
void SetBusy(u32 mask);

} // namespace Vulkan::VrNativeTurn
