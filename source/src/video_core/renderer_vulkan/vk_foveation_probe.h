// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <memory>
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vr_foveation_check.h"

namespace Vulkan {
class Instance;

namespace Foveation {

// Use the very same layer offsets and copy regions in the test and in the scene.
// Callers have transitioned the rate map to transfer destination layout.
inline void UploadRateMap(vk::CommandBuffer cmd, vk::Buffer buffer, vk::Image image,
                          std::uint32_t nx, std::uint32_t ny, bool two_layers) {
    const auto layers = two_layers ? 2u : 1u;
    std::array<vk::BufferImageCopy, 2> regions{};
    for (std::uint32_t layer = 0; layer < layers; ++layer) {
        regions[layer] = vk::BufferImageCopy{
            .bufferOffset = vk::DeviceSize(layer) * nx * ny,
            .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, layer, 1},
            .imageExtent = {nx, ny, 1},
        };
    }
    cmd.copyBufferToImage(buffer, image, vk::ImageLayout::eTransferDstOptimal, layers,
                          regions.data());
}

// Owned by the first draw tick. No game descriptors, images or queue submissions.
class LayerProbe {
public:
    static std::unique_ptr<LayerProbe> Create(const Instance& instance, bool layer_draws);
    virtual ~LayerProbe() = default;
    virtual void Record(vk::CommandBuffer cmd) const = 0;
    virtual LayerCheck Read() const = 0;
};

} // namespace Foveation
} // namespace Vulkan
