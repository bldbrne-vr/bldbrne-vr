// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

// SPIR-V 1.5 separates ShaderLayer from ShaderViewportIndex. The default stays
// unchanged for existing shaders, shader caches and precompiled pipelines.
enum class HostSpirv { V1_3, V1_5 };

/// Compiles host GLSL into device-independent words using the same options as Compile().
std::vector<u32> CompileGlsl(std::string_view code, vk::ShaderStageFlagBits stage,
                             std::vector<std::string> defines = {},
                             HostSpirv version = HostSpirv::V1_3);

/**
 * @brief Creates a vulkan shader module from GLSL by converting it to SPIR-V using glslang.
 * @param code The string containing GLSL code.
 * @param stage The pipeline stage the shader will be used in.
 * @param device The vulkan device handle.
 */
vk::ShaderModule Compile(std::string_view code, vk::ShaderStageFlagBits stage, vk::Device device,
                         std::vector<std::string> defines = {});

/// Optional GLSL pass with a fallback. Returns a null handle if compilation or creation fails.
vk::ShaderModule TryCompile(std::string_view code, vk::ShaderStageFlagBits stage, vk::Device device,
                            std::vector<std::string> defines = {},
                            HostSpirv version = HostSpirv::V1_3);

/**
 * @brief Creates a vulkan shader module from SPIR-V bytecode.
 * @param code The SPIR-V bytecode data.
 * @param device The vulkan device handle
 */
vk::ShaderModule CompileSPV(std::span<const u32> code, vk::Device device);

} // namespace Vulkan
