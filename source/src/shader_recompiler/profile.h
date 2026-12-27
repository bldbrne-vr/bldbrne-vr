// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"
#include "shader_recompiler/vr_push_data.h"

namespace Shader {

struct Profile {
    u32 max_viewport_width{};
    u32 max_viewport_height{};
    u32 max_shared_memory_size{};
    u32 max_push_constant_size{};
    u32 supported_spirv{0x00010000};
    u32 subgroup_size{};
    bool support_int8{};
    bool support_int16{};
    bool support_int64{};
    bool support_float16{};
    bool support_float64{};
    bool supports_denorm_behavior_independence{};
    bool supports_rounding_mode_independence{};
    bool support_fp16_denorm_preserve{};
    bool support_fp16_denorm_flush{};
    bool support_fp16_round_to_zero{};
    bool support_fp32_denorm_preserve{};
    bool support_fp32_denorm_flush{};
    bool support_fp32_round_to_zero{};
    bool support_fp64_denorm_preserve{};
    bool support_fp64_denorm_flush{};
    bool support_fp64_round_to_zero{};
    bool support_fp16_signed_zero_inf_nan_preserve{};
    bool support_fp32_signed_zero_inf_nan_preserve{};
    bool support_fp64_signed_zero_inf_nan_preserve{};
    bool supports_image_load_store_lod{};
    bool supports_native_cube_calc{};
    bool supports_trinary_minmax{};
    bool supports_buffer_fp32_atomic_min_max{};
    bool supports_image_fp32_atomic_min_max{};
    bool supports_buffer_int64_atomics{};
    bool supports_shared_int64_atomics{};
    bool supports_workgroup_explicit_memory_layout{};
    bool supports_amd_shader_explicit_vertex_parameter{};
    bool supports_fragment_shader_barycentric{};
    // Attachment shading rates on (fixed foveated rendering): a fragment shader may read its
    // fragment's size (ShadingRateKHR; the lamp shadows' AO pass, light_shadow.h SceneMaps).
    bool supports_fragment_shading_rate{};
    bool has_broken_spirv_clamp{};
    bool lower_left_origin_mode{};
    bool needs_manual_interpolation{};
    bool needs_lds_barriers{};
    bool needs_buffer_offsets{};
    bool needs_unorm_fixup{};
    bool needs_clip_distance_emulation{};
    bool supports_shader_stencil_export{};
    // Native stereo both-eye stages take the eye from vr_hud's sign bit and the last vertex stage
    // writes gl_Layer (NativeStereo::LayerDraws), instead of multiview's ViewIndex.
    bool native_layer_draws{};
    // The flat screen with our graphics (one view): its graphics stages carry VrPushData too, for
    // the raised brickwork's depth and the stone detail. (Until 2026-12-24 a flat session drew two
    // eyes and had the block from native stereo.)
    bool one_view_push{};
    // Buffers read only at fixed places are uniform buffers (uniform_constants.h).
    bool uniform_constants{};

    // Native stereo graphics: the per-draw VR values follow PushData in the push constants
    // (VrPushData) instead of being baked into each shader permutation. Derived from the limit
    // above, so the profile the pipeline cache keeps (and compares) is unchanged by it.
    bool SupportsVrPushData() const {
        return max_push_constant_size >= VrPushData::End;
    }

    bool operator==(const Profile&) const = default;
};

} // namespace Shader
