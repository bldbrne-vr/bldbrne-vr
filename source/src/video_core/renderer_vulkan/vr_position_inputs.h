// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include "shader_recompiler/runtime_info.h"

namespace Vulkan {

// The position producer is the vertex shader or the export shader feeding
// geometry. Geometry may also read camera data using its own buffer indices.
struct PositionInputs {
    u64 camera{};
    u64 projection{};
};

struct GraphicsPositionInputs {
    PositionInputs producer{};
    PositionInputs geometry{};

    constexpr void Set(Shader::HwStage stage, PositionInputs inputs) {
        if (stage == Shader::HwStage::Vertex || stage == Shader::HwStage::Export) {
            producer = inputs;
        } else if (stage == Shader::HwStage::Geometry) {
            geometry = inputs;
        }
    }

    constexpr const PositionInputs& For(Shader::HwStage stage) const {
        return stage == Shader::HwStage::Geometry ? geometry : producer;
    }
};

} // namespace Vulkan
