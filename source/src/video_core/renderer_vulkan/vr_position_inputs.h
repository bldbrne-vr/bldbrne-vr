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

    constexpr void Set(Shader::Stage stage, PositionInputs inputs) {
        if (stage == Shader::Stage::Vertex || stage == Shader::Stage::Export) {
            producer = inputs;
        } else if (stage == Shader::Stage::Geometry) {
            geometry = inputs;
        }
    }

    constexpr const PositionInputs& For(Shader::Stage stage) const {
        return stage == Shader::Stage::Geometry ? geometry : producer;
    }
};

} // namespace Vulkan
