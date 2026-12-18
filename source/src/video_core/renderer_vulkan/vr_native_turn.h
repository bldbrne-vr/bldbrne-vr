// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR
// (https://github.com/bldbrne-vr/bldbrne-vr). Licensed, at your option, under the GNU Affero
// General Public License v3.0 or later (LICENSES/AGPL-3.0-or-later.txt) or under the General
// Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep
// every copyright notice, credit Bldbrne-VR, and meet the conditions of the licence you choose.

#pragma once

// Each published capture holds one ring slot until the last queued or displayed pair
// releases it. Depth and colour are recorded on the draw scheduler. The XR consumer
// submits its reads to the same graphics queue before releasing its reference.
#include <array>
#include <atomic>
#include <memory>
#include "common/polyfill_thread.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vr_held_bounds.h"

namespace Vulkan {
class Instance;
class Scheduler;
class RecorderProxy;
} // namespace Vulkan

namespace Vulkan::VrNativeTurn {

constexpr u32 Slots = 4;
HeldModels& Models();

// Built privately on a worker. Only Start publishes the capture state to draws.
struct DepthPipeline {
    vk::UniqueDescriptorSetLayout set_layout;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline pipeline;
};
DepthPipeline PrepareDepth(vk::Device device, std::stop_token stop);
bool Start(const Instance& instance, DepthPipeline depth);
// In smooth mode keep the pipelines warm for live on/off comparisons.
// Snap suspends the entire feature, including optional mutable eye upgrades.
bool Ready();
bool Enabled();
bool Turning(u64 record);
// XR requests retirement only after its last GPU read. The draw owner
// hands off resources at the next ordered flip and acknowledges on its GPU tick.
void Suspend();
void RequestRetirement();
bool RetirementPending();
bool CanStart();
void RetireCaptures(Scheduler& scheduler);
void Stop();
void Shutdown(Scheduler& scheduler);

struct SlotView {
    u64 epoch{}; // a queued pair may outlive a snap/smooth round trip
    u64 generation{};
    u64 record{0};
    vk::ImageView inv_z{};                  // 2D array, 2 layers, eGeneral
    std::array<vk::ImageView, 2> colour{};  // eShaderReadOnlyOptimal
    std::array<vk::Image, 2> borrowed{};    // restore eTransferSrcOptimal after every warp
    std::array<vk::Extent2D, 2> eye_size{}; // the eye images' size
    std::array<vk::Rect2D, 2> crops{};      // each eye in the captured depth image
    std::array<HeldBox, MaxHeld> held{};    // the frame's held models (HeldModels)
    u32 held_count{0};
};

bool Current(const SlotView& slot);

// The draw stream, at the composite, outside a render pass: both eyes' scene depth (`depth`: an
// R32F 2D-array view of the depth aspect, 2 layers, `layout`), `world` texels from its top-left,
// as 1/z into a free slot for the frame drawn with camera record `record`. `inv_near`, `inv_range`
// (1/near - 1/far), `depth_min`, `inv_span`: the projection's and the scene pass's depth range.
// The generation for this frame. Zero means no capture was recorded.
u64 CaptureDepth(Scheduler& scheduler, const RecorderProxy& cmd, vk::ImageView depth,
                 vk::ImageLayout layout, vk::Extent2D world, float inv_near, float inv_range,
                 float depth_min, float inv_span, u64 record, u32 drop);

// Attach a native pair to the matching depth generation. With two UNORM views
// the presenter leases its images (eTransferSrcOptimal) until the last reader
// releases the slot. Otherwise copy both eyes into slot-owned storage.
std::shared_ptr<const SlotView> CaptureColour(Scheduler& scheduler, vk::CommandBuffer cmd,
                                              const std::array<vk::Image, 2>& images,
                                              const std::array<vk::ImageView, 2>& views,
                                              const std::array<vk::Extent2D, 2>& sizes,
                                              const std::array<vk::Rect2D, 2>& crops,
                                              vk::Extent2D render, u64 record, u64 generation);
void SetSpareBytes(u64 size);
u64 CaptureBytes();

} // namespace Vulkan::VrNativeTurn
