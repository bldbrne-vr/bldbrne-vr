#include "video_core/native_stereo/draw_registers.h"
#include "video_core/native_stereo/owned_optional_reuse.h"
#include "video_core/native_stereo/profile_scopes.h"
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "video_core/native_stereo/native_stereo.h"
#include "video_core/native_stereo/lighting_reconstruction.h"
#include "core/vr/honed_steel.h"
#include "core/vr/vr_session.h"
#include <ranges>

#include "common/hash.h"
#include "common/io_file.h"
#include "common/path_util.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/runtime_info.h"
#include "shader_recompiler/ir/passes/billboard_face_eye.h"
#include "shader_recompiler/ir/passes/light_shadow.h"
#include "shader_recompiler/ir/passes/ambient_occlusion.h"
#include "shader_recompiler/ir/passes/moon_shadow.h"
#include "shader_recompiler/ir/passes/reflections.h"
#include "shader_recompiler/ir/passes/bounce_light.h"
#include "shader_recompiler/ir/passes/fog_light.h"
#include "shader_recompiler/ir/passes/cinematic_look.h"
#include "shader_recompiler/ir/passes/parallax.h"
#include "shader_recompiler/ir/passes/particle_air.h"
#include "shader_recompiler/ir/passes/air_light.h"
#include "shader_recompiler/ir/passes/fog_grid.h"
#include "shader_recompiler/ir/passes/moon_shafts.h"
#include "shader_recompiler/ir/passes/specular_aa.h"
#include "shader_recompiler/ir/passes/wet_blood.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/cache_storage.h"
#include "video_core/startup_compile.h"
#include "video_core/fast_render.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_compile_trace.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_serialization.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_record.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/renderer_vulkan/vr_dibr_upscale.h"
#include "video_core/renderer_vulkan/vr_merged_eyes.h"

namespace Vulkan {
namespace {
template<class Info, class Attribs>
void ProjectSpecializationInputs(const Info& info, const Attribs* attribs, PerfMemo::Projection& out) {
    static const bool prepared = [] {
        const char* setting = std::getenv("VR_PREFLIGHT_PROJECTION");
        return !setting || setting[0] != '0';
    }();
    if (!prepared) { PerfMemo::ProjectStage(info, attribs, out); return; }
    PerfMemo::ProjectStagePreflight(info, attribs, out);
    if (PerfMemo::CheckMode()) {
        PerfMemo::Projection reference;
        PerfMemo::ProjectStage(info, attribs, reference);
        ASSERT_MSG(out.count == reference.count && out.overflow == reference.overflow &&
            std::memcmp(out.words.data(), reference.words.data(), out.count * sizeof(u32)) == 0,
            "Preflight projection mismatch");
    }
}
}


using Shader::LogicalStage;
using Shader::Output;
using Shader::Stage;

constexpr static auto SpirvVersion1_6 = 0x00010600U;

constexpr static std::array DescriptorHeapSizes = {
    vk::DescriptorPoolSize{vk::DescriptorType::eUniformBuffer, 8192},
    vk::DescriptorPoolSize{vk::DescriptorType::eStorageBuffer, 8192},
    vk::DescriptorPoolSize{vk::DescriptorType::eSampledImage, 8192},
    vk::DescriptorPoolSize{vk::DescriptorType::eStorageImage, 1024},
    vk::DescriptorPoolSize{vk::DescriptorType::eSampler, 1024},
};

// The lamp shadows live (2026-11-21, the user: "if I start the game with shadows to off (game's).
// I still want to be able to turn on our own and see them in action. And performance should
// adjust"): the level and the tier from the settings in force, latched once a frame
// (VrLatchGraphics, the frame's end on the GPU thread) and at the first call; the environment's
// overrides (tests) read once (getenv locks the environment). Every program's key carries its own
// level or tier (RuntimeInfo::vr_light_shadows; the AO pass's mask writer VrAoLampLow / High) and
// is made with it (light_shadow.h SceneMaps::TierScope), so a switch builds the new permutations
// and the old ones stay for a switch back; the CPU's upkeep follows the latched level. Until
// 2026-11-21 both were read once and the menu's row applied at the next start.
namespace {
std::atomic<u8> g_lamp_level{0};
std::atomic<bool> g_lamp_latched{false};
std::mutex g_lamp_latch_mutex;
// Latches the settings in force; true when the level or the tier changed.
bool LatchLampShadows() {
    std::scoped_lock lock{g_lamp_latch_mutex};
    namespace Shadows = Shader::Optimization::LightShadow;
    static const char* const tier_override = std::getenv("VR_LIGHT_SHADOW_DETAIL");
    static const char* const enabled_override = std::getenv("VR_LIGHT_SHADOWS");
    const auto request = VR::GetLampShadowRequest();
    const u32 tier = tier_override ? Shadows::TierOf(tier_override) : request.tier;
    const bool enabled = Shadows::Enabled(VR::GraphicsOn(), request.enabled, enabled_override);
    const u8 level = Shadows::Level(enabled, tier);
    namespace Scene = Shader::Optimization::LightShadow::SceneMaps;
    const u32 old_tier = Scene::g_edge_tier.exchange(tier, std::memory_order_relaxed);
    const u8 old_level = g_lamp_level.exchange(level, std::memory_order_relaxed);
    const bool first = !g_lamp_latched.exchange(true, std::memory_order_release);
    return !first && (old_level != level || old_tier != tier);
}
} // Anonymous namespace

u32 VrLightShadowTier() {
    if (!g_lamp_latched.load(std::memory_order_acquire)) {
        LatchLampShadows();
    }
    return Shader::Optimization::LightShadow::SceneMaps::g_edge_tier.load(std::memory_order_relaxed);
}

u8 VrLightShadowLevel() {
    if (!g_lamp_latched.load(std::memory_order_acquire)) {
        LatchLampShadows();
    }
    return g_lamp_level.load(std::memory_order_relaxed);
}

bool VrLatchGraphics() {
    if (!LatchLampShadows()) {
        return false;
    }
    // (Every memo of a program's permutation sees the new keys anyway; this drops them at once.)
    PerfMemo::BumpEpoch();
    LOG_INFO(Render_Vulkan, "VR graphics: lamp shadows now {} (live: the lamp programs and the AO "
                            "pass's mask writer of that level are made or taken again)",
             g_lamp_level.load(std::memory_order_relaxed) == 0
                 ? "the game's"
                 : std::array{"Low", "Medium", "High"}[std::min<u32>(VrLightShadowTier(), 2u)]);
    return true;
}

bool VrLampShadowsOn() {
    return VrLightShadowLevel() != 0;
}

bool VrSceneMapsOn() {
    return Shader::Optimization::LightShadow::SceneMaps::Enabled() && VrLampShadowsOn();
}

bool VrSceneMaskOn() {
    return Shader::Optimization::LightShadow::SceneMaps::Mask() && VrLampShadowsOn();
}

// A fragment program's new-graphics key bits in this session (RuntimeInfo::vr_ambient_occlusion,
// vr_composite_light): the one rule for the draw path (`regs`: the draw's registers) and the
// start-up build's list records (null: a record made with other settings, vk_shader_prebuild.cpp
// Retarget). Two bits are the draw's, not the program's: raised brickwork's colour targets and lit
// smoke's blending; without registers the record's own bits say whether its draw had them.
void VrFragmentBits(Shader::RuntimeInfo& info, u64 lighting_hash, const AmdGpu::Regs* regs) {
    const u8 recorded_composite = info.vr_composite_light;
    info.vr_ambient_occlusion = 0;
    info.vr_composite_light = 0;
    const bool lighting_program =
        lighting_hash != 0 &&
        (Shader::Optimization::AmbientOcclusion::IsAoProgram(lighting_hash) ||
         Shader::Optimization::MoonShadow::IsShadowMaskProgram(lighting_hash) ||
         Shader::Optimization::Reflections::IsTraceProgram(lighting_hash) ||
         Shader::Optimization::Reflections::IsCompositeProgram(lighting_hash) ||
         Shader::Optimization::BounceLight::IsCompositeProgram(lighting_hash));
    // The game's AO pass computes ours (ambient_occlusion.h): only its programs.
    if (lighting_program) {
        static const char* const ao_override = std::getenv("VR_AMBIENT_OCCLUSION");
        // ... and its moon-shadow mask ours (moon_shadow.h): only its programs too.
        static const char* const moon_override = std::getenv("VR_MOON_SHADOWS");
        const u64 ps_hash = lighting_hash;
        const bool ps_upscaler =
            VR::Graphics::Accepted().upscaler != VR::Graphics::Upscaler::Off;
        const bool ao_program = Shader::Optimization::AmbientOcclusion::IsAoProgram(ps_hash);
        const bool ao_ours = ao_program && Shader::Optimization::AmbientOcclusion::Enabled(
                                               VR::GraphicsOn(), VR::GetSettings().ambient_occlusion,
                                               ao_override);
        // ... or, our AO off, the lamp shadows' mask alone (the game's AO kept).
        const bool ao_mask_only =
            ao_program && Shader::Optimization::AmbientOcclusion::MaskOnly(
                              ao_ours, VrLampShadowsOn(),
                              Shader::Optimization::LightShadow::SceneMaps::Mask());
        // ... and with the lamp shadows on, their work in the same pass (RuntimeInfo::
        // VrAoLampShadows: the scene maps, the mask).
        const bool ao_lamps = (ao_ours || ao_mask_only) &&
                              Shader::Optimization::LightShadow::SceneMaps::Enabled() &&
                              VrLampShadowsOn();
        info.vr_ambient_occlusion = u8(
            (ao_ours ? Shader::RuntimeInfo::VrAmbientOcclusionBit
             : ao_mask_only
                 ? (Shader::RuntimeInfo::VrAmbientOcclusionBit | Shader::RuntimeInfo::VrAoMaskOnly)
                 : 0) |
            (ao_lamps ? Shader::RuntimeInfo::VrAoLampShadows |
                            Shader::Optimization::LightShadow::AoTierBits(VrLightShadowTier())
                      : 0) |
            (Shader::Optimization::MoonShadow::IsShadowMaskProgram(ps_hash) &&
                     Shader::Optimization::MoonShadow::Enabled(
                         VR::GraphicsOn(), VR::GetSettings().moon_shadows,
                         moon_override)
                 ? Shader::RuntimeInfo::VrMoonShadows
                 : 0));
        // Wet streets (reflections.h): the game's trace ours, its composite counting the
        // reflection once; only their programs, only with wet_streets (the eboot switch is
        // made at the start; without it the game's trace never runs).
        static const char* const reflections_override = std::getenv("VR_REFLECTIONS_TRACE");
        if (Shader::Optimization::Reflections::Enabled(
                VR::GraphicsOn(), VR::GetSettings().wet_streets, reflections_override)) {
            if (Shader::Optimization::Reflections::IsTraceProgram(ps_hash)) {
                info.vr_ambient_occlusion |=
                    Shader::RuntimeInfo::VrReflections |
                    (ps_upscaler ? Shader::RuntimeInfo::VrReflectionsJitter : 0);
            } else if (Shader::Optimization::Reflections::IsCompositeProgram(ps_hash)) {
                // Blood on glossy floors (reflections.h Blood*): its own key bit.
                static const char* const blood_override = std::getenv("VR_BLOOD_REFLECTION");
                info.vr_ambient_occlusion |=
                    Shader::RuntimeInfo::VrReflectionComposite |
                    (Shader::Optimization::Reflections::BloodEnabled(
                         VR::GraphicsOn(), VR::GetSettings().wet_streets, blood_override)
                         ? Shader::RuntimeInfo::VrBloodFloors
                         : 0);
            }
        }
        // With our AO, the same composite's shine by the specular occlusion
        // (ambient_occlusion.h SpecOcclusion).
        static const char* const spec_override = std::getenv("VR_SPEC_OCCLUSION");
        if (Shader::Optimization::Reflections::IsCompositeProgram(ps_hash) &&
            Shader::Optimization::AmbientOcclusion::SpecEnabled(
                Shader::Optimization::AmbientOcclusion::Enabled(
                    VR::GraphicsOn(), VR::GetSettings().ambient_occlusion,
                    ao_override),
                spec_override)) {
            info.vr_ambient_occlusion |= Shader::RuntimeInfo::VrSpecularOcclusion;
        }
        static const char* const bounce_override = std::getenv("VR_BOUNCE_LIGHT");
        static const char* const fog_override = std::getenv("VR_FOG_LIGHT");
        static const char* const shafts_override = std::getenv("VR_MOON_SHAFTS");
        const bool composite = Shader::Optimization::BounceLight::IsCompositeProgram(ps_hash);
        info.vr_composite_light = u8(
            (composite && Shader::Optimization::BounceLight::Enabled(
                              VR::GraphicsOn(), VR::GetSettings().bounce_light,
                              bounce_override)
                 ? Shader::RuntimeInfo::VrCompositeBounce
                 : 0) |
            (composite && Shader::Optimization::FogLight::Enabled(
                              VR::GraphicsOn(), VR::GetSettings().fog_light,
                              fog_override)
                 ? Shader::RuntimeInfo::VrCompositeFog
                 : 0) |
            (composite && Shader::Optimization::MoonShafts::Enabled(
                              VR::GraphicsOn(), VR::MoonGlowOn(),
                              shafts_override)
                 ? Shader::RuntimeInfo::VrCompositeShafts
                 : 0));
    }
    // Less shimmer on shiny details (specular_aa.h): the light programs and the ambient
    // composite read a widened gloss; in VR, with or without an upscaler. Wet, glistening
    // blood (wet_blood.h): the _Bloody_ G-buffer programs. Told apart by hash first (a
    // binary search each), then only the startup override and VR itself.
    // The air pass (air_light.h): the shadow mask's blur computes the moonlight in the air,
    // the scene's copy applies it (and the sky's halos). By hash first.
    if (lighting_hash != 0 &&
        (Shader::Optimization::AirLight::IsComputeProgram(lighting_hash) ||
         Shader::Optimization::AirLight::IsHalfProgram(lighting_hash) ||
         Shader::Optimization::AirLight::IsApplyProgram(lighting_hash))) {
        static const char* const air_shafts = std::getenv("VR_MOON_SHAFTS");
        static const char* const air_fog = std::getenv("VR_FOG_LIGHT");
        const bool shafts = Shader::Optimization::MoonShafts::Enabled(
            VR::GraphicsOn(), VR::MoonGlowOn(), air_shafts);
        const bool fog = Shader::Optimization::FogLight::Enabled(
            VR::GraphicsOn(), VR::GetSettings().fog_light, air_fog);
        if (Shader::Optimization::AirLight::Pass() &&
            (Shader::Optimization::AirLight::IsApplyProgram(lighting_hash) ? shafts || fog : shafts)) {
            info.vr_composite_light |= Shader::RuntimeInfo::VrAirPass;
            // The mist from the fog grid (fog_grid.h, VR_FOG_GRID=1): its own key bit.
            if (Shader::Optimization::FogGrid::Enabled()) {
                info.vr_composite_light |= Shader::RuntimeInfo::VrFogGrid;
            }
        }
    }
    if (lighting_hash != 0) {
        static const char* const spec_aa_override = std::getenv("VR_SPEC_AA");
        static const char* const wet_blood_override = std::getenv("VR_WET_BLOOD");
        if (Shader::Optimization::SpecularAa::IsLightingProgram(lighting_hash) &&
            Shader::Optimization::SpecularAa::Enabled(
                VR::GraphicsOn(), VR::GetSettings().ambient_occlusion, spec_aa_override)) {
            info.vr_ambient_occlusion |= Shader::RuntimeInfo::VrSpecularAa;
        } else if (Shader::Optimization::WetBlood::IsBloodProgram(lighting_hash) &&
                   Shader::Optimization::WetBlood::Enabled(
                       VR::GraphicsOn(), VR::GetSettings().ambient_occlusion,
                       wet_blood_override)) {
            info.vr_composite_light |= Shader::RuntimeInfo::VrWetBlood;
        }
        // Deeper stones (parallax.h): the three parallax programs, with Shading.
        if (Shader::Optimization::Parallax::IsParallaxProgram(lighting_hash)) {
            static const char* const parallax_override = std::getenv("VR_PARALLAX");
            if (Shader::Optimization::Parallax::Enabled(
                    VR::GraphicsOn(), VR::GetSettings().ambient_occlusion, parallax_override)) {
                info.vr_composite_light |= Shader::RuntimeInfo::VrParallax;
            }
        } else {
            // Raised brickwork (parallax.h BumpGaps; vr.ini raised_bricks): the map's G-buffer
            // programs only (BumpGaps::MapPrograms: never a character's skin, hair or cloth),
            // five or more colour targets (the pass checks the bump map's shape).
            static const char* const gaps_override = std::getenv("VR_BUMP_GAPS");
            if (Shader::Optimization::BumpGaps::IsMapProgram(lighting_hash) &&
                Shader::Optimization::BumpGaps::Enabled(
                    VR::GraphicsOn(), VR::GetSettings().raised_bricks, gaps_override)) {
                u32 targets = 0;
                for (u32 cb = 0; regs && cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
                    targets += regs->color_buffers[cb] && regs->color_target_mask.GetMask(cb);
                }
                if (regs ? targets >= 5 : (recorded_composite & Shader::RuntimeInfo::VrBumpGaps) != 0) {
                    info.vr_composite_light |= Shader::RuntimeInfo::VrBumpGaps;
                }
            }
        }
        // Lit smoke (particle_air.h): the soft particle programs, alpha-blended draws only
        // (straight or premultiplied; an additive fire is its own light), with the lights in
        // the air (whose lights it reads).
        if (Shader::Optimization::ParticleAir::IsParticleProgram(lighting_hash)) {
            static const char* const air_override = std::getenv("VR_PARTICLE_AIR");
            using Factor = AmdGpu::BlendControl::BlendFactor;
            bool blended = (recorded_composite & Shader::RuntimeInfo::VrParticleAir) != 0;
            bool premul = (recorded_composite & Shader::RuntimeInfo::VrParticleAirPremul) != 0;
            if (regs) {
                const auto& blend = regs->blend_control[0];
                const bool straight = blend.color_src_factor == Factor::SrcAlpha;
                premul = blend.color_src_factor == Factor::One;
                blended = blend.enable && blend.color_dst_factor == Factor::OneMinusSrcAlpha &&
                          (straight || premul);
            }
            if (blended &&
                Shader::Optimization::ParticleAir::Enabled(
                    VR::GraphicsOn(), VR::GetSettings().fog_light,
                    air_override)) {
                info.vr_composite_light |=
                    Shader::RuntimeInfo::VrParticleAir |
                    (premul ? Shader::RuntimeInfo::VrParticleAirPremul : 0);
            }
        }
    }
    // Eye adaptation (cinematic_look.h): the tone map's exposure follows the view's brightness.
    if (lighting_hash != 0 &&
        Shader::Optimization::CinematicLook::IsToneMapProgram(lighting_hash)) {
        static const char* const adapt_override = std::getenv("VR_EYE_ADAPT");
        if (Shader::Optimization::CinematicLook::AdaptEnabled(
                VR::GraphicsOn(), VR::GetSettings().eye_adaptation, adapt_override)) {
            info.vr_ambient_occlusion |= Shader::RuntimeInfo::VrEyeAdaptation;
        }
    }
}

static u32 MapOutputs(std::span<Shader::OutputMap, 3> outputs, const AmdGpu::VsOutputControl& ctl) {
    u32 num_outputs = 0;

    if (ctl.vs_out_misc_enable) {
        auto& misc_vec = outputs[num_outputs++];
        misc_vec[0] = ctl.use_vtx_point_size ? Output::PointSize : Output::None;
        misc_vec[1] = ctl.use_vtx_edge_flag
                          ? Output::EdgeFlag
                          : (ctl.use_vtx_gs_cut_flag ? Output::GsCutFlag : Output::None);
        misc_vec[2] =
            ctl.use_vtx_kill_flag
                ? Output::KillFlag
                : (ctl.use_vtx_render_target_idx ? Output::RenderTargetIndex : Output::None);
        misc_vec[3] = ctl.use_vtx_viewport_idx ? Output::ViewportIndex : Output::None;
    }

    if (ctl.vs_out_ccdist0_enable) {
        auto& ccdist0 = outputs[num_outputs++];
        ccdist0[0] = ctl.IsClipDistEnabled(0)
                         ? Output::ClipDist0
                         : (ctl.IsCullDistEnabled(0) ? Output::CullDist0 : Output::None);
        ccdist0[1] = ctl.IsClipDistEnabled(1)
                         ? Output::ClipDist1
                         : (ctl.IsCullDistEnabled(1) ? Output::CullDist1 : Output::None);
        ccdist0[2] = ctl.IsClipDistEnabled(2)
                         ? Output::ClipDist2
                         : (ctl.IsCullDistEnabled(2) ? Output::CullDist2 : Output::None);
        ccdist0[3] = ctl.IsClipDistEnabled(3)
                         ? Output::ClipDist3
                         : (ctl.IsCullDistEnabled(3) ? Output::CullDist3 : Output::None);
    }

    if (ctl.vs_out_ccdist1_enable) {
        auto& ccdist1 = outputs[num_outputs++];
        ccdist1[0] = ctl.IsClipDistEnabled(4)
                         ? Output::ClipDist4
                         : (ctl.IsCullDistEnabled(4) ? Output::CullDist4 : Output::None);
        ccdist1[1] = ctl.IsClipDistEnabled(5)
                         ? Output::ClipDist5
                         : (ctl.IsCullDistEnabled(5) ? Output::CullDist5 : Output::None);
        ccdist1[2] = ctl.IsClipDistEnabled(6)
                         ? Output::ClipDist6
                         : (ctl.IsCullDistEnabled(6) ? Output::CullDist6 : Output::None);
        ccdist1[3] = ctl.IsClipDistEnabled(7)
                         ? Output::ClipDist7
                         : (ctl.IsCullDistEnabled(7) ? Output::CullDist7 : Output::None);
    }

    return num_outputs;
}

const Shader::RuntimeInfo& PipelineCache::BuildRuntimeInfo(PipelineSelection& selection, Stage stage, LogicalStage l_stage,
                                                           u32 view_mask) {
    ScratchProfile::Cpu scratch_runtime(32,"PipelineCache::BuildRuntimeInfo");
    auto& info = selection.runtime_infos[u32(l_stage)];
    const auto& regs = *selection.regs;
    const auto BuildCommon = [&](const auto& program) {
        info.num_user_data = program.settings.num_user_regs;
        info.num_input_vgprs = program.settings.vgpr_comp_cnt;
        info.num_allocated_vgprs = program.NumVgprs();
        info.fp_denorm_mode32 = program.settings.fp_denorm_mode32;
        info.fp_denorm_mode16_64 = program.settings.fp_denorm_mode64;
        info.fp_round_mode32 = program.settings.fp_round_mode32;
        info.fp_round_mode16_64 = program.settings.fp_round_mode64;
    };
    info.Initialize(stage);
    info.native_stereo = NativeStereo::Enabled();
    // This override is startup-only. getenv scans/locks the process environment;
    // do not repeat it for every shader selection on the draw workers.
    static const char* const billboard_override = std::getenv("VR_BILLBOARD_FACE_EYE");
    info.billboard_face_eye = Shader::Optimization::BillboardFaceEye::Enabled(
        info.native_stereo, VR::GraphicsOn(), billboard_override);
    if (stage == Stage::Vertex || stage == Stage::Fragment) info.vr_motion = selection.vr_motion;
    info.native_multiview = info.native_stereo && stage != Stage::Compute && view_mask == 3;
    // VrPushData: each draw pushes its projection, light tiles and cut radii
    // (Rasterizer::VrNativeDrawValues); the runtime info only says that a permutation reads them,
    // so no camera is read here and one permutation serves every camera, tile and radius.
    const bool vr_push =
        info.native_stereo && stage != Stage::Compute && profile.SupportsVrPushData();
    // The geometry stage emits final positions too (ApplyStereoShift before each EmitVertex):
    // particles expanded there from their own camera block need the same per-eye remap.
    if (NativeStereo::AsymmetricProjection() && info.native_multiview &&
        (stage == Stage::Vertex || stage == Stage::Geometry)) {
        if (vr_push) {
            info.native_asymmetric = true;
        } else {
            // Preparation workers carry their camera: VR::DrawFrameRecord locks record_mutex.
            info.native_projection = NativeStereo::DrawProjection(
                selection.camera ? *selection.camera : VR::DrawFrameRecord());
        }
    }
    // A light rectangle with a tile of its own. With VrPushData the tile's registers decide (the
    // bounds are pushed; a draw whose camera has no projection pushes a test every pixel passes).
    const bool light_tile =
        stage == Stage::Fragment && info.native_multiview &&
        (vr_push ? NativeStereo::LightTile(regs)
                 : NativeStereo::LightScissors(
                       regs, selection.camera ? *selection.camera : VR::DrawFrameRecord(),
                       info.native_light_bounds));
    if (light_tile) {
        const auto* vs=regs.ProgramForStage(u32(Stage::Vertex));
        info.native_light_scissor=vs && vs->Address<u32*>() &&
            NativeProjection::LightRectangleShader(selection.prepared_vertex_hash
                ? *selection.prepared_vertex_hash : AmdGpu::GetParams(*vs).hash);
        if (!info.native_light_scissor) info.native_light_bounds={};
        info.vr_light_shadows = info.native_light_scissor ? VrLightShadowLevel() : u8{0};
    } else {
        info.native_light_bounds={};
        // The flat screen (--flat-graphics: one view, no eye tiles): the game's light rectangles take
        // the lamp shadows too, with no per-eye scissor (the user, 2026-12-13: "make the new
        // shadows/ao/bounce/fog etc work in flat properly (without perf hit anywhere else)"; their
        // lamps are chosen by the flat flip's VrEndFrame, vk_presenter.cpp). The headset never
        // reaches this: its light rectangles are multiview, the rule above.
        if (stage == Stage::Fragment && !info.native_multiview && VR::FlatScreen()) {
            const auto* vs = regs.ProgramForStage(u32(Stage::Vertex));
            if (vs && vs->Address<u32*>() &&
                NativeProjection::LightRectangleShader(selection.prepared_vertex_hash
                    ? *selection.prepared_vertex_hash : AmdGpu::GetParams(*vs).hash)) {
                info.vr_light_shadows = VrLightShadowLevel();
            }
        }
    }
    switch (stage) {
    case Stage::Local: {
        BuildCommon(regs.ls_program);
        Shader::TessellationDataConstantBuffer tess_constants{};
        const auto* hull_info = selection.infos[u32(Shader::LogicalStage::TessellationControl)];
        hull_info->ReadTessConstantBuffer(tess_constants);
        info.ls_info.ls_stride = tess_constants.ls_stride;
        break;
    }
    case Stage::Hull: {
        BuildCommon(regs.hs_program);
        info.hs_info.num_input_control_points = regs.ls_hs_config.hs_input_control_points;
        info.hs_info.num_threads = regs.ls_hs_config.hs_output_control_points;
        info.hs_info.tess_type = regs.tess_config.type;
        info.hs_info.offchip_lds_enable = regs.hs_program.settings.oc_lds_en;

        // We need to initialize most hs_info fields after finding the V# with tess constants
        break;
    }
    case Stage::Export: {
        BuildCommon(regs.es_program);
        info.es_info.vertex_data_size = regs.vgt_esgs_ring_itemsize;
        if (l_stage == LogicalStage::TessellationEval) {
            info.es_vs_info.tess_type = regs.tess_config.type;
            info.es_vs_info.tess_topology = regs.tess_config.topology;
            info.es_vs_info.tess_partitioning = regs.tess_config.partitioning;
        }
        break;
    }
    case Stage::Vertex: {
        BuildCommon(regs.vs_program);
        info.vs_info.user_clip_plane_mask = selection.vr_fs_cut == Shader::VrCut::BladeMouth
                                               ? Shader::VertexRuntimeInfo::BladeMouthMask
                                               : regs.clipper_control.user_clip_plane_enable;
        if (Shader::VrCut::IsHone(selection.vr_fs_cut))
            info.vs_info.user_clip_plane_mask = Shader::VertexRuntimeInfo::HoneMask |
                                                (VR::HonedSteel::ShaderRevision << 8) |
                                                (selection.vr_fs_cut & 3u);
        info.vs_info.step_rate_0 = regs.vgt_instance_step_rate_0;
        info.vs_info.step_rate_1 = regs.vgt_instance_step_rate_1;
        info.vs_info.num_outputs = MapOutputs(info.vs_info.outputs, regs.vs_output_control);
        info.vs_info.emulate_depth_negative_one_to_one =
            !instance.IsDepthClipControlSupported() &&
            regs.clipper_control.clip_space == AmdGpu::ClipSpace::MinusWToW;
        info.vs_info.tess_emulated_primitive =
            regs.primitive_type == AmdGpu::PrimitiveType::RectList ||
            regs.primitive_type == AmdGpu::PrimitiveType::QuadList;
        info.vs_info.clip_disable = regs.IsClipDisabled();
        info.vs_info.foreground_probe = selection.vr_probe_mode;
        if (l_stage == LogicalStage::TessellationEval) {
            info.es_vs_info.tess_type = regs.tess_config.type;
            info.es_vs_info.tess_topology = regs.tess_config.topology;
            info.es_vs_info.tess_partitioning = regs.tess_config.partitioning;
        }
        break;
    }
    case Stage::Geometry: {
        BuildCommon(regs.gs_program);
        auto& gs_info = info.gs_info;
        gs_info.num_outputs = MapOutputs(gs_info.outputs, regs.vs_output_control);
        gs_info.output_vertices = regs.vgt_gs_max_vert_out;
        gs_info.num_invocations =
            regs.vgt_gs_instance_cnt.IsEnabled() ? regs.vgt_gs_instance_cnt.count : 1;
        if (regs.stage_enable.raw == AmdGpu::ShaderStageEnable::LsHsEsGs) {
            gs_info.in_primitive = [&]() {
                switch (regs.tess_config.topology) {
                case AmdGpu::TessellationTopology::Point:
                    return AmdGpu::PrimitiveType::PointList;
                case AmdGpu::TessellationTopology::Line:
                    return AmdGpu::PrimitiveType::LineList;
                case AmdGpu::TessellationTopology::TriangleCw:
                case AmdGpu::TessellationTopology::TriangleCcw:
                    return AmdGpu::PrimitiveType::TriangleList;
                default:
                    UNREACHABLE();
                }
            }();
        } else {
            gs_info.in_primitive = regs.primitive_type;
        }
        for (u32 stream_id = 0; stream_id < Shader::GsMaxOutputStreams; ++stream_id) {
            gs_info.out_primitive[stream_id] =
                regs.vgt_gs_out_prim_type.GetPrimitiveType(stream_id);
        }
        gs_info.in_vertex_data_size = regs.vgt_esgs_ring_itemsize;
        gs_info.out_vertex_data_size = regs.vgt_gs_vert_itemsize[0];
        gs_info.mode = regs.vgt_gs_mode.mode;
        const auto params_vc = AmdGpu::GetParams(regs.vs_program);
        gs_info.vs_copy = params_vc.code;
        gs_info.vs_copy_hash = params_vc.hash;
        DumpShader(gs_info.vs_copy, gs_info.vs_copy_hash, Shader::Stage::Vertex, 0, "copy.bin");
        break;
    }
    case Stage::Fragment: {
        BuildCommon(regs.ps_program);
        // The new graphics' programs (VrFragmentBits; 2026-11-11: this runs twice a draw, so every
        // other program is told apart by its hash alone, before any setting is read).
        const auto* const ps = regs.ProgramForStage(u32(Stage::Fragment));
        const u64 lighting_hash = ps && ps->Address<u32*>() ? AmdGpu::GetParams(*ps).hash : 0;
        VrFragmentBits(info, lighting_hash, &regs);
        info.fs_info.en_flags = regs.ps_input_ena;
        info.fs_info.addr_flags = regs.ps_input_addr;
        info.fs_info.num_inputs = regs.num_interp;
        info.fs_info.z_export_format = regs.z_export_format;
        u8 stencil_ref_export_enable = regs.depth_shader_control.stencil_op_val_export_enable |
                                       regs.depth_shader_control.stencil_test_val_export_enable;
        info.fs_info.mrtz_mask = regs.depth_shader_control.z_export_enable |
                                 (stencil_ref_export_enable << 1) |
                                 (regs.depth_shader_control.mask_export_enable << 2) |
                                 (regs.depth_shader_control.coverage_to_mask_enable << 3);
        const auto& cb0_blend = regs.blend_control[0];
        if (cb0_blend.enable) {
            info.fs_info.dual_source_blending =
                LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.color_dst_factor) ||
                LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.color_src_factor);
            if (cb0_blend.separate_alpha_blend) {
                info.fs_info.dual_source_blending |=
                    LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.alpha_dst_factor) ||
                    LiverpoolToVK::IsDualSourceBlendFactor(cb0_blend.alpha_src_factor);
            }
        } else {
            info.fs_info.dual_source_blending = false;
        }
        const auto& ps_inputs = regs.ps_inputs;
        for (u32 i = 0; i < regs.num_interp; i++) {
            info.fs_info.inputs[i] = {
                .param_index = u8(ps_inputs[i].input_offset),
                .is_default = bool(ps_inputs[i].use_default),
                .is_flat = bool(ps_inputs[i].flat_shade),
                .default_value = u8(ps_inputs[i].default_value),
            };
        }
        for (u32 i = 0; i < Shader::MaxColorBuffers; i++) {
            info.fs_info.color_buffers[i] = selection.graphics_key.color_buffers[i];
        }
        // Lowered user clip planes ride the same emulation path as guest-exported distances, so
        // the fragment side arms whenever the hardware vertex stage lowers them, keeping its input
        // locations in sync with the shifted vertex outputs.
        const bool lowers_user_clip_planes =
            regs.clipper_control.user_clip_plane_enable &&
            !regs.stage_enable.IsStageEnabled(static_cast<u32>(Stage::Geometry));
        info.fs_info.clip_distance_emulation =
            ((regs.vs_output_control.clip_distance_enable &&
              !regs.stage_enable.IsStageEnabled(static_cast<u32>(Stage::Local))) ||
             lowers_user_clip_planes) &&
            profile.needs_clip_distance_emulation;
        // 0 except while GetVrCutPipeline builds a permutation; VrPushData: only its flag (the
        // draw pushes the radii).
        if (Shader::VrCut::IsHone(selection.vr_fs_cut)) {
            // The revision gives a changed material a new disk-cache key; the low bits still
            // identify this one fragment permutation for all four blades.
            info.fs_info.vr_cut = Shader::VrCut::Hone | (VR::HonedSteel::ShaderRevision << 16);
            break;
        }
        if (selection.vr_fs_cut == Shader::VrCut::BladeMouth) {
            info.fs_info.vr_cut = 0; // the blade is clipped entirely in the vertex stage
            break;
        }
        info.fs_info.vr_cut = vr_push && selection.vr_fs_cut != 0 &&
                                      Shader::VrCut::MonocularEye(selection.vr_fs_cut) < 0
                                  ? 1u : selection.vr_fs_cut;
        break;
    }
    case Stage::Compute: {
        const auto& cs_pgm = *selection.compute;
        info.num_user_data = cs_pgm.settings.num_user_regs;
        info.num_allocated_vgprs = cs_pgm.settings.num_vgprs * 4;
        info.cs_info.workgroup_size = {cs_pgm.num_thread_x.full, cs_pgm.num_thread_y.full,
                                       cs_pgm.num_thread_z.full};
        info.cs_info.tgid_enable = {cs_pgm.IsTgidEnabled(0), cs_pgm.IsTgidEnabled(1),
                                    cs_pgm.IsTgidEnabled(2)};
        info.cs_info.shared_memory_size = cs_pgm.SharedMemSize();
        break;
    }
    default:
        break;
    }
    return info;
}

PipelineCache::PipelineCache(const Instance& instance_, Scheduler& scheduler_,
                             AmdGpu::Liverpool* liverpool_)
    : instance{instance_}, scheduler{scheduler_}, liverpool{liverpool_},
      desc_heap{instance, scheduler.GetMasterSemaphore(), DescriptorHeapSizes} {
    if (Shader::EyeSpec::Enabled() && NativeStereo::Enabled()) {
        eye_spec_compiler = std::make_unique<EyeSpecVariants::Compiler>();
        EyeSpecVariants::g_compiler.store(eye_spec_compiler.get(), std::memory_order_release);
        LOG_INFO(Render_Vulkan, "VR eye spec: on (eye-shared buffer variants, VR_EYE_SPEC=1)");
    }
    const auto& vk12_props = instance.GetVk12Properties();
    profile = Shader::Profile{
        .max_viewport_width = instance.GetMaxViewportWidth(),
        .max_viewport_height = instance.GetMaxViewportHeight(),
        .max_shared_memory_size = instance.MaxComputeSharedMemorySize(),
        .max_push_constant_size = instance.GetPhysicalDevice().getProperties().limits.maxPushConstantsSize,
        .supported_spirv = SpirvVersion1_6,
        .subgroup_size = instance.SubgroupSize(),
        .support_int8 = instance.IsShaderInt8Supported(),
        .support_int16 = instance.IsShaderInt16Supported(),
        .support_int64 = instance.IsShaderInt64Supported(),
        .support_float16 = instance.IsShaderFloat16Supported(),
        .support_float64 = instance.IsShaderFloat64Supported(),
        .supports_denorm_behavior_independence =
            vk12_props.denormBehaviorIndependence != vk::ShaderFloatControlsIndependence::eNone,
        .supports_rounding_mode_independence =
            vk12_props.roundingModeIndependence != vk::ShaderFloatControlsIndependence::eNone,
        .support_fp16_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat16),
        .support_fp16_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat16),
        .support_fp16_round_to_zero = bool(vk12_props.shaderRoundingModeRTZFloat16),
        .support_fp32_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat32),
        .support_fp32_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat32),
        .support_fp32_round_to_zero = bool(vk12_props.shaderRoundingModeRTZFloat32),
        .support_fp64_denorm_preserve = bool(vk12_props.shaderDenormPreserveFloat64),
        .support_fp64_denorm_flush = bool(vk12_props.shaderDenormFlushToZeroFloat64),
        .support_fp64_round_to_zero = bool(vk12_props.shaderRoundingModeRTZFloat64),
        .support_fp16_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat16),
        .support_fp32_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat32),
        .support_fp64_signed_zero_inf_nan_preserve =
            bool(vk12_props.shaderSignedZeroInfNanPreserveFloat64),
        .supports_image_load_store_lod = instance_.IsImageLoadStoreLodSupported(),
        .supports_native_cube_calc = instance_.IsAmdGcnShaderSupported(),
        .supports_trinary_minmax = instance_.IsAmdShaderTrinaryMinMaxSupported(),
        .supports_buffer_fp32_atomic_min_max =
            instance_.IsShaderAtomicFloatBuffer32MinMaxSupported(),
        .supports_image_fp32_atomic_min_max = instance_.IsShaderAtomicFloatImage32MinMaxSupported(),
        .supports_buffer_int64_atomics = instance_.IsBufferInt64AtomicsSupported(),
        .supports_shared_int64_atomics = instance_.IsSharedInt64AtomicsSupported(),
        .supports_workgroup_explicit_memory_layout =
            instance_.IsWorkgroupMemoryExplicitLayoutSupported(),
        .supports_amd_shader_explicit_vertex_parameter =
            instance_.IsAmdShaderExplicitVertexParameterSupported(),
        .supports_fragment_shader_barycentric = instance_.IsFragmentShaderBarycentricSupported(),
        .supports_fragment_shading_rate = instance_.IsFoveationEnabled(),
        .needs_manual_interpolation = instance.IsFragmentShaderBarycentricSupported() &&
                                      instance.GetDriverID() == vk::DriverId::eNvidiaProprietary,
        .needs_lds_barriers = instance.GetDriverID() == vk::DriverId::eNvidiaProprietary ||
                              instance.GetDriverID() == vk::DriverId::eMesaKosmickrisp,
        .needs_buffer_offsets = instance.StorageMinAlignment() > 4,
        .needs_unorm_fixup = instance.GetDriverID() == vk::DriverId::eMesaKosmickrisp,
        .needs_clip_distance_emulation = instance.GetDriverID() == vk::DriverId::eNvidiaProprietary,
        .supports_shader_stencil_export = instance_.IsShaderStencilExportSupported(),
        // (Of native stereo only: one view's shaders do not change with the eyes' choice.)
        .native_layer_draws = NativeStereo::Enabled() && NativeStereo::LayerDrawsMode(),
        .one_view_push = !NativeStereo::Enabled() && VR::FlatScreen(),
        .uniform_constants = instance_.UsesUniformConstants(),
    };
    if (profile.uniform_constants) {
        // (Before the first buffer is bound: what makes the card's writes visible to shaders.)
        VideoCore::g_shader_read_access |= vk::AccessFlagBits2::eUniformRead;
    }
    // (Before the game's code is patched: memory_patcher.cpp ApplyHeadsetResolution reads it.)
    VR::Graphics::fine_light_tiles.store(UsesVrPushData(), std::memory_order_relaxed);
    if (NativeStereo::Enabled()) {
        if (UsesVrPushData()) {
            LOG_INFO(Render_Vulkan,
                     "VR push data: on ({} of {} push-constant bytes): each draw pushes its "
                     "projection, light tiles, body cutaway and object-motion buffers; the shaders "
                     "bake none of them (motion variants are cached on disk)",
                     Shader::VrPushData::End, profile.max_push_constant_size);
        } else {
            LOG_INFO(Render_Vulkan,
                     "VR push data: off ({} push-constant bytes, {} needed): the projection, light "
                     "tiles, body cutaway and object-motion buffers are baked into the shader "
                     "permutations (motion variants are never cached on disk)",
                     profile.max_push_constant_size, Shader::VrPushData::End);
        }
    }
    VideoCore::StartupCompile::Display startup_progress;
    WarmUp();
    ShaderRecord::ReplayIfAsked(profile); // VR_SHADER_REPLAY (test tooling)

    auto [cache_result, cache] = instance.GetDevice().createPipelineCacheUnique({});
    ASSERT_MSG(cache_result == vk::Result::eSuccess, "Failed to create pipeline cache: {}",
               vk::to_string(cache_result));
    pipeline_cache = std::move(cache);
    PrebuildFromList(); // VR_SHADER_LIST: the startup shader build
    Storage::DataBase::Instance().PackInBackground(); // the next start reads one pack file
    InitAsyncPipelines(); // bit 40: state only; the compile threads start on first use
    // The warm-up's pipelines: a later compile names what differs from them. And every module it
    // loaded, also one whose pipelines it did not load (a stale stage beside it, the other
    // mode's, a motion variant without an upscaler): a pipeline using it translated nothing, so
    // it is not a new permutation (logs only).
    if constexpr (Common::Log::Enabled) {
        for (const auto& [key, pipeline] : graphics_pipelines) {
            if (pipeline) {
                compile_reasons.Add(key, std::hash<GraphicsPipelineKey>{}(key));
            }
        }
        for (const auto& [pgm_hash, program] : program_cache) {
            for (const auto& permutation : program->modules) {
                if (permutation.module && permutation.spec.Valid()) {
                    compile_reasons.AddModule(permutation.id);
                }
            }
        }
    }
}

// The preparation implementation stops its workers before destroying program metadata.

// VR_LATE_SELECT (LateSelection): on unless '0'; 'v' compares.
static const char g_late_select = [] {
    const char* const value = std::getenv("VR_LATE_SELECT");
    return value && (value[0] == '0' || value[0] == 'v') ? value[0] : '1';
}();

bool PipelineCache::LateSelection::On() {
    return g_late_select != '0';
}

bool PipelineCache::DrawTablesHeld() {
    for (const auto& input : ScratchDraw::active_inputs) {
        const auto& srt = static_cast<const Shader::Info*>(input.owner)->srt_info;
        if (!srt.walker_func) {
            continue; // nothing but its registers
        }
        held_tables.assign(srt.flattened_bufsize_dw, 0);
        std::memcpy(held_tables.data(), input.user.data(), input.user.size_bytes());
        srt.walker_func(input.user.data(), held_tables.data());
        if (!std::ranges::equal(held_tables, input.flat)) {
            return false;
        }
    }
    return true;
}

const GraphicsPipeline* PipelineCache::ReselectGraphicsPipeline(const GraphicsPipeline* base,
                                                                u32 view_mask) {
    const auto selection_lock = LockSelection();
    const LateSelection late{selection, base};
    return GetGraphicsPipeline(view_mask);
}

const GraphicsPipeline* PipelineCache::SelectGraphicsPipeline(u32 view_mask, AsyncWait wait,
                                                              AsyncInFlight* in_flight) {
    const auto selection_lock = LockSelection();
    selection.regs = &ScratchDraw::Registers(liverpool);
    selection.stale = false;
    ScratchProfile::Cpu scratch_cpu(20,"PipelineCache::GetGraphicsPipeline");
    if (!RefreshGraphicsKey(selection, view_mask)) {
        return nullptr;
    }
    static const u64 verify_every = [] {
        const char* value = std::getenv("FAST_SELECTION_VERIFY");
        return value ? std::strtoull(value, nullptr, 0) : 0ULL;
    }();
    if (verify_every && ++selection_sequence % verify_every == 0) {
        // Exercise an independent register source. Shader inputs stay pinned to this
        // draw: the check must not refresh shared Info pointers into its temporary regs.
        std::array<ScratchDraw::Inputs, MaxShaderStages> snapshots{};
        size_t count = 0;
        for (const auto* info : selection.infos) {
            if (!info) continue;
            if (const auto* current = ScratchDraw::Find(info)) snapshots[count] = *current;
            else snapshots[count] = {info, info->UserData(), info->FlatUserData(), info->ProgramBase()};
            ++count;
        }
        ScratchDraw::Scope pinned{{snapshots.data(), count}};
        const auto original = selection.graphics_key;
        auto regs = std::make_unique<AmdGpu::Regs>(*selection.regs);
        regs->polygon_control.provoking_vtx_last = static_cast<AmdGpu::ProvokingVtxLast>(u32(regs->polygon_control.provoking_vtx_last) ^ 1u);
        PipelineSelection independent{};
        independent.regs = regs.get();
        independent.vr_probe_mode = selection.vr_probe_mode;
        independent.vr_motion = selection.vr_motion;
        independent.vr_fs_cut = selection.vr_fs_cut;
        auto expected = original;
        expected.provoking_vtx_last = static_cast<AmdGpu::ProvokingVtxLast>(u32(expected.provoking_vtx_last) ^ 1u);
        ASSERT_MSG(RefreshGraphicsKey(independent, view_mask) &&
                       independent.graphics_key == expected && selection.graphics_key == original,
                   "Independent pipeline selection changed shared state or ignored its registers");
        ++selection_verified;
        if ((selection_verified & 127) == 0)
            LOG_INFO(Render_Vulkan, "FAST selection state: verified={} mismatches=0", selection_verified);
    }
    // Bit 40 (vk_pipeline_async.cpp): a pipeline compiled, or compiling, on a compile thread is
    // installed (waited for unless this draw may be skipped or deferred) instead of compiling it
    // here.
    if (FastRender::On(AsyncPipelinesBit)) {
        if (const auto found = graphics_pipelines.find(selection.graphics_key);
            found != graphics_pipelines.end() && found->second) {
            return found->second.get();
        }
        const GraphicsPipeline* async_result = nullptr;
        if (AsyncGraphicsPipeline(selection, wait, async_result, in_flight)) {
            return async_result;
        }
    }
    const auto [it, is_new] = graphics_pipelines.try_emplace(selection.graphics_key);
    if (is_new) {
        const u64 async_start = FastRender::On(AsyncPipelinesBit) ? AsyncNowNs() : 0;
        const auto pipeline_hash = std::hash<GraphicsPipelineKey>{}(selection.graphics_key);
        CompileTrace::Scope compile_trace("graphics", pipeline_hash);
        CompileReason::Tags reason{}; // for the stall time
        LOG_INFO(Render_Vulkan, "Compiling graphics pipeline {:#x} why: {}", pipeline_hash,
                 compile_reasons.Pipeline(selection.graphics_key, pipeline_hash,
                                          CompileReason::VariantOf(selection), true, reason));

        GraphicsPipeline::SerializationSupport sdata{};
        it.value() = std::make_unique<GraphicsPipeline>(
            instance, scheduler, desc_heap, profile, selection.graphics_key, *pipeline_cache, selection.infos,
            selection.runtime_infos, selection.fetch_shader, selection.modules, sdata, false,
            selection.positions, selection.vertex_output_locations);

        // Not the probe's, nor a motion variant with its buffers' addresses baked in (without
        // VrPushData: this process's allocations).
        if (selection.vr_probe_mode == 0 && !selection.vr_motion.Baked()) RegisterPipelineData(selection.graphics_key, pipeline_hash, sdata);
        ++num_new_pipelines;
        if (view_predicting) // FAST_CPU_VIEW_PREDICT: its multiview twin is not built
            CountViewPredict(ViewBuilt);
        NoteSyncGraphicsPipeline(selection.graphics_key, pipeline_hash, async_start, reason);

        if (EmulatorSettings.IsShaderCollect()) {
            for (auto stage = 0; stage < MaxShaderStages; ++stage) {
                if (selection.infos[stage]) {
                    auto& m = selection.modules[stage];
                    module_related_pipelines[m].emplace_back(selection.graphics_key);
                }
            }
        }
        selection.fetch_shader.reset();
    }
    return it->second.get();
}

bool PipelineCache::UsesVrPushData() const {
    return NativeStereo::Enabled() && profile.SupportsVrPushData();
}

bool PipelineCache::PushesVrCut() const {
    return (NativeStereo::Enabled() || profile.one_view_push) && profile.SupportsVrPushData();
}

const GraphicsPipeline* PipelineCache::GetVrCutPipeline(const GraphicsPipeline* base, u32 cut,
                                                        bool wait) {
    const auto selection_lock = LockSelection();
    if (base == nullptr || cut == 0) {
        return base;
    }
    cut = VrCutVariant(cut); // VrPushData: one variant per base, the draw pushes the radii
    const VrCutKey key{base, cut};
    if (const auto it = vr_cut_pipelines.find(key); it != vr_cut_pipelines.end()) {
        return it->second;
    }
    // Bit 40: still compiling for an earlier draw that did not wait (its job's state alone).
    if (const auto it = vr_cut_pending.find(key); it != vr_cut_pending.end()) {
        if (!wait && AsyncPending(it->second)) {
            NoteVrVariantDeferred(false);
            return nullptr;
        }
        vr_cut_pending.erase(it); // ready (installed below), or waited for now
    }
    const Shader::Info* fs = nullptr;
    for (const auto* stage : base->GetStages()) {
        if (stage != nullptr && stage->l_stage == Shader::LogicalStage::Fragment) {
            fs = stage;
        }
    }
    const GraphicsPipeline* variant = nullptr;
    if (cut == Shader::VrCut::BladeMouth || (fs && (Shader::VrCut::IsHone(cut) ||
        !fs->stores.Get(Shader::IR::Attribute::SampleMask)))) {
        // The same registers as `base` (this draw's), with the cutaway in the fragment program's
        // runtime info: a permutation of that program, so a pipeline of its own.
        selection.vr_fs_cut = cut;
        AsyncInFlight in_flight;
        {
            const LateSelection late{selection, base};
            variant = SelectGraphicsPipeline(base->GetGraphicsKey().probe_view_mask,
                                             wait ? AsyncWait::Wait : AsyncWait::Never, &in_flight);
        }
        selection.vr_fs_cut = 0;
        if (selection.stale) {
            return nullptr; // not remembered: a later draw asks again
        }
        if (in_flight) {
            // Still compiling: not remembered; later draws ask its job, then install it.
            vr_cut_pending.insert_or_assign(key, std::move(in_flight));
            return nullptr;
        }
        if (variant == base) {
            variant = nullptr;
        }
    }
    const char* const outcome = variant != nullptr
                                    ? "built"
                                    : "not possible (no fragment shader or it writes the sample "
                                      "mask)";
    if (Shader::VrCut::IsHone(cut)) {
        LOG_INFO(Render_Vulkan, "VR honed steel: native material for part {}: {}", cut & 3u, outcome);
    } else if (PushesVrCut()) {
        LOG_INFO(Render_Vulkan,
                 "VR cut: pipeline {:#x} with the body cutaway (every cut, its radii pushed per "
                 "draw): {}",
                 reinterpret_cast<uintptr_t>(base), outcome);
    } else {
        LOG_INFO(Render_Vulkan, "VR cut: pipeline {:#x} with the body cutaway ({} .. {} mm): {}",
                 reinterpret_cast<uintptr_t>(base), cut & 0xFFFFu, (cut >> 16) & 0x7FFFu, outcome);
    }
    if (variant) vr_cut_values.insert_or_assign(variant, cut);
    vr_cut_pipelines.emplace(key, variant);
    return variant;
}

const GraphicsPipeline* PipelineCache::GetVrMotionPipeline(const GraphicsPipeline* base,
                                                          const Shader::VrMotion& motion,
                                                          bool wait, bool* deferred) {
    const auto selection_lock = LockSelection();
    // Native stereo's multiview G-buffer passes; the DIBR upscaler's single-view ones
    // (vr_dibr_upscale.h).
    const u32 views = NativeStereo::Enabled() ? 3u : DibrUpscale::Requested() ? 0u : ~0u;
    if (!base || !motion.enabled || !motion.params_address || !motion.positions_address ||
        base->GetGraphicsKey().probe_view_mask != views)
        return nullptr;
    const auto& key = base->GetGraphicsKey();
    const auto& regs = ScratchDraw::Registers(liverpool);
    // The spare varyings and MRT are available only on the ordinary VS/PS G-buffer path.
    if (key.num_samples != 1 || key.num_color_attachments > 7 ||
        std::popcount(key.mrt_mask) < 5 || (key.mrt_mask & (1u << 7)) ||
        regs.clipper_control.clip_disable ||
        key.prim_type == AmdGpu::PrimitiveType::RectList ||
        key.prim_type == AmdGpu::PrimitiveType::QuadList) return nullptr;
    const Shader::Info* vs{};
    const Shader::Info* fs{};
    for (const auto* stage : base->GetStages()) {
        if (!stage) continue;
        if (stage->stage == Stage::Vertex && stage->l_stage == LogicalStage::Vertex) vs = stage;
        else if (stage->stage == Stage::Fragment && stage->l_stage == LogicalStage::Fragment) fs = stage;
        else return nullptr;
    }
    if (!vs || !fs || vs->uses_reserved_motion_varyings || (fs->mrt_mask & (1u << 7)))
        return nullptr;
    // VrPushData: only the flag (the draw pushes the addresses), so new buffers find it too.
    const Shader::VrMotion variant_motion = VrMotionVariant(motion);
    if (const auto it = vr_motion_pipelines.find(base);
        it != vr_motion_pipelines.end() && it->second.motion == variant_motion) return it->second.variant;
    // Bit 40: still compiling for an earlier draw that did not wait (its job's state alone).
    if (const auto it = vr_motion_pending.find(base); it != vr_motion_pending.end()) {
        if (!wait && it->second.motion == variant_motion && AsyncPending(it->second.job)) {
            NoteVrVariantDeferred(true);
            if (deferred != nullptr) {
                *deferred = true;
            }
            return nullptr;
        }
        vr_motion_pending.erase(it); // ready (installed below), another variant, or waited for
    }
    selection.regs = &regs;
    // Check this shader's actual clip emulation below. The driver capability alone
    // is true for every NVIDIA pipeline and must not reject ordinary Gbuffer draws.
    // Validate fragment interpolation/blend requirements before entering the shader emitter.
    const auto& fragment =
        BuildRuntimeInfo(selection, Stage::Fragment, LogicalStage::Fragment, key.probe_view_mask).fs_info;
    if (fragment.dual_source_blending) return nullptr;
    const u32 clip_shift = fragment.clip_distance_emulation ? 1 : 0;
    for (u32 i = 0; i < fragment.num_inputs - clip_shift; ++i)
        if (!fragment.inputs[i].IsDefault() &&
            fragment.inputs[i].param_index + clip_shift >= Shader::VrMotion::CurrentLocation)
            return nullptr;
    const auto saved_cut = selection.vr_fs_cut;
    const auto cut = vr_cut_values.find(base);
    selection.vr_fs_cut = cut == vr_cut_values.end() ? 0 : cut->second;
    // Its permutations and key as any pipeline's (the motion slot added): with VrPushData the
    // warm-up preloaded them, and GetGraphicsPipeline finds that pipeline without a compile.
    selection.vr_motion = variant_motion;
    AsyncInFlight in_flight;
    const auto* variant = [&] {
        const LateSelection late{selection, base};
        return SelectGraphicsPipeline(key.probe_view_mask,
                                      wait ? AsyncWait::Wait : AsyncWait::Never, &in_flight);
    }();
    selection.vr_motion = {};
    selection.vr_fs_cut = saved_cut;
    if (selection.stale) {
        // Not remembered: a later draw asks again (this one goes with the camera's motion only).
        if (deferred != nullptr) {
            *deferred = true;
        }
        return nullptr;
    }
    if (in_flight) {
        // Still compiling: not remembered; later draws ask its job, then install it.
        vr_motion_pending.insert_or_assign(base,
                                           VrMotionPending{variant_motion, std::move(in_flight)});
        if (deferred != nullptr) {
            *deferred = true;
        }
        return nullptr;
    }
    vr_motion_pipelines.insert_or_assign(base, VrMotionEntry{variant_motion, variant});
    return variant;
}

const GraphicsPipeline* PipelineCache::GetVrCapturePipeline(const GraphicsPipeline* base) {
    const auto selection_lock = LockSelection();
    if (!base || !UsesVrPushData() || base->HasVrMotion() || base->HasVrCapture()) {
        return nullptr;
    }
    if (const auto it = vr_capture_pipelines.find(base); it != vr_capture_pipelines.end()) {
        return it->second;
    }
    if (const auto it = vr_capture_pending.find(base); it != vr_capture_pending.end()) {
        if (AsyncPending(it->second)) {
            NoteVrVariantDeferred(true);
            return nullptr;
        }
        vr_capture_pending.erase(it); // ready: installed below
    }
    const auto& key = base->GetGraphicsKey();
    const auto& regs = ScratchDraw::Registers(liverpool);
    const auto remember_none = [&] {
        vr_capture_pipelines.emplace(base, nullptr);
        return nullptr;
    };
    if (key.num_samples != 1 || regs.clipper_control.clip_disable ||
        key.prim_type == AmdGpu::PrimitiveType::RectList ||
        key.prim_type == AmdGpu::PrimitiveType::QuadList) {
        return remember_none();
    }
    for (const auto* stage : base->GetStages()) {
        if (!stage) continue;
        const bool vertex = stage->stage == Stage::Vertex && stage->l_stage == LogicalStage::Vertex;
        const bool fragment =
            stage->stage == Stage::Fragment && stage->l_stage == LogicalStage::Fragment;
        if (!vertex && !fragment) {
            return remember_none();
        }
        if (vertex && stage->uses_reserved_motion_varyings) {
            return remember_none();
        }
    }
    selection.regs = &regs;
    const auto saved_cut = selection.vr_fs_cut;
    selection.vr_fs_cut = 0;
    selection.vr_motion = Shader::VrMotion::CaptureVariant();
    AsyncInFlight in_flight;
    const auto* variant = [&] {
        const LateSelection late{selection, base};
        return SelectGraphicsPipeline(key.probe_view_mask, AsyncWait::Never, &in_flight);
    }();
    selection.vr_motion = {};
    selection.vr_fs_cut = saved_cut;
    if (selection.stale) {
        return nullptr;
    }
    if (in_flight) {
        vr_capture_pending.insert_or_assign(base, std::move(in_flight));
        return nullptr;
    }
    if (variant != nullptr && !variant->HasVrCapture()) {
        variant = nullptr;
    }
    vr_capture_pipelines.insert_or_assign(base, variant);
    return variant;
}

const ComputePipeline* PipelineCache::GetComputePipeline() {
    const auto selection_lock = LockSelection();
    selection.regs = &ScratchDraw::Registers(liverpool);
    selection.compute = &ScratchDraw::ComputeRegisters(liverpool);
    if (!RefreshComputeKey(selection)) {
        return nullptr;
    }
    const auto [it, is_new] = compute_pipelines.try_emplace(compute_key);
    if (is_new) {
        const auto pipeline_hash = std::hash<ComputePipelineKey>{}(compute_key);
        CompileTrace::Scope compile_trace("compute", pipeline_hash);
        LOG_INFO(Render_Vulkan, "Compiling compute pipeline {:#x}", pipeline_hash);

        ComputePipeline::SerializationSupport sdata{};
        it.value() = std::make_unique<ComputePipeline>(instance, scheduler, desc_heap, profile,
                                                       *pipeline_cache, compute_key, *selection.infos[0],
                                                       selection.modules[0], sdata, false);
        RegisterPipelineData(compute_key, sdata);
        ++num_new_pipelines;

        if (EmulatorSettings.IsShaderCollect()) {
            auto& m = selection.modules[0];
            module_related_pipelines[m].emplace_back(compute_key);
        }
    }
    const ComputePipeline* pipeline = it->second.get();
    if (const auto* merged = pipeline->Merged();
        merged && merged->state.load(std::memory_order_acquire) == MergedEyes::State::Wanted)
        [[unlikely]] {
        BuildMergedEyes(*pipeline);
    }
    return pipeline;
}

void PipelineCache::BuildMergedEyes(const ComputePipeline& pipeline) {
    const auto& merged = pipeline.MergedShared();
    auto expected = MergedEyes::State::Wanted;
    if (!merged->state.compare_exchange_strong(expected, MergedEyes::State::Compiling,
                                               std::memory_order_acq_rel)) {
        return;
    }
    const auto owner_start = std::chrono::steady_clock::now();
    const auto& base = pipeline.GetStage(LogicalStage::Compute);
    const auto fail = [&](const char* why) {
        LOG_INFO(Render_Vulkan, "VR merged eyes: cs {:08x} stays two launches: {}",
                 base.pgm_hash, why);
        MergedEyes::g_stats.failed.fetch_add(1, std::memory_order_relaxed);
        merged->state.store(MergedEyes::State::Failed, std::memory_order_release);
    };
    if (EmulatorSettings.IsPatchShaders()) {
        return fail("shader patches are on");
    }
    // This dispatch's program and registers: the ones the pipeline was selected for.
    const auto params = AmdGpu::GetParams(*selection.compute);
    if (params.hash != base.pgm_hash) {
        return fail("another program");
    }
    const auto& runtime_info =
        BuildRuntimeInfo(selection, Stage::Compute, LogicalStage::Compute, 0);
    if (!runtime_info.native_stereo) {
        return fail("not native stereo");
    }
    // The translation runs on the compile thread, where the guest may rewrite or unmap the program
    // and the tables its user data point to, and the next dispatch replaces these registers: all
    // it reads is copied here. The program's code. This dispatch's user data and flattened user
    // data as the pipeline binds them (GetProgram has just walked them into the program's Info,
    // `base`, or a recording packet owns them: UserData/FlatUserData give either): every sharp
    // the translation reads is in them. The walker that flattened them: the translation's own is
    // compared with it, never run (Shader::SrtSnapshot); equal, the variant's SPIR-V also reads
    // the flat buffer this dispatch binds at the right offsets. The base address stays a number
    // (inline constant buffers' fixup; nothing is read there while translating).
    const auto user = base.UserData();
    if (user.size() != Shader::ShaderParams::NumShaderUserData) {
        return fail("no user data");
    }
    const auto flat = base.FlatUserData();
    const auto* const walker = reinterpret_cast<const u8*>(base.srt_info.walker_func);
    struct Inputs {
        std::vector<u32> code;
        std::array<u32, Shader::ShaderParams::NumShaderUserData> user;
        std::vector<u32> flat;
        std::vector<u8> walker;
        VAddr program_base;
        u64 hash;
        Shader::RuntimeInfo runtime_info;
        Shader::Profile profile;
    };
    Inputs inputs{
        .code = std::vector<u32>(params.code.begin(), params.code.end()),
        .flat = std::vector<u32>(flat.begin(), flat.end()),
        .walker = std::vector<u8>(walker, walker + base.srt_info.walker_func_size),
        .program_base = params.Base(),
        .hash = params.hash,
        .runtime_info = runtime_info,
        .profile = profile,
    };
    std::ranges::copy(user, inputs.user.begin());
    if (!merged_compiler) {
        merged_compiler = std::make_unique<MergedEyes::Compiler>(instance.GetDevice());
    }
    auto translate = [in = std::move(inputs)](const MergedEyes::Variant& variant,
                                              Shader::Pools& pools,
                                              std::vector<u32>& spv) mutable -> const char* {
        const Shader::ShaderParams params{.user_data = in.user, .code = in.code, .hash = in.hash};
        Shader::Info info(Stage::Compute, LogicalStage::Compute, params);
        info.pgm_base = in.program_base;
        Shader::SrtSnapshot srt{.flat = in.flat, .walker = in.walker};
        const auto program = Shader::TranslateProgram(params.code, pools, info, in.runtime_info,
                                                      in.profile, &srt);
        if (srt.differs) {
            return "its flattened user data are laid out unlike the pipeline's";
        }
        const bool special_buffer = std::ranges::any_of(info.buffers, [](const auto& buffer) {
            return buffer.buffer_type != Shader::BufferType::Guest &&
                   buffer.buffer_type != Shader::BufferType::Flatbuf;
        });
        if (info.translation_failed) {
            return "translation failed";
        }
        if (info.vr_screen_rect.Valid()) {
            return "a screen-rect shader";
        }
        if (info.uses_dma || special_buffer) {
            return "raw memory, emulated shared memory or a special buffer";
        }
        if (ComputePipeline::LayoutBindings(info) != variant.bindings) {
            return "its translation's descriptor layout differs";
        }
        Shader::Backend::Bindings binding{};
        spv = Shader::Backend::SPIRV::EmitSPIRV(in.profile, in.runtime_info, program, binding,
                                                true);
        return nullptr;
    };
    merged_compiler->Submit(merged, std::move(translate));
    LOG_INFO(Render_Vulkan, "VR merged eyes: cs {:08x}: queued, owner {} us", base.pgm_hash,
             std::chrono::duration_cast<std::chrono::microseconds>(
                 std::chrono::steady_clock::now() - owner_start)
                 .count());
}

bool PipelineCache::RefreshGraphicsKey(PipelineSelection& selection, u32 view_mask, PrepGraphicsContext* prep) {
    std::memset(&selection.graphics_key, 0, sizeof(GraphicsPipelineKey));
    const auto& regs = *selection.regs;
    auto& key = selection.graphics_key;
    key.probe_view_mask = view_mask;

    const bool db_enabled = regs.depth_buffer.DepthValid() || regs.depth_buffer.StencilValid();

    key.z_format = regs.depth_buffer.DepthValid() ? regs.depth_buffer.z_info.format
                                                  : AmdGpu::DepthBuffer::ZFormat::Invalid;
    key.stencil_format = regs.depth_buffer.StencilValid()
                             ? regs.depth_buffer.stencil_info.format
                             : AmdGpu::DepthBuffer::StencilFormat::Invalid;
    key.depth_clamp_enable = !regs.depth_render_override.disable_viewport_clamp;
    key.depth_clip_enable = regs.clipper_control.ZclipEnable();
    key.clip_space = regs.clipper_control.clip_space;
    key.provoking_vtx_last = regs.polygon_control.provoking_vtx_last;
    key.prim_type = regs.primitive_type;
    key.polygon_mode = regs.polygon_control.PolyMode();
    key.patch_control_points =
        regs.stage_enable.hs_en ? regs.ls_hs_config.hs_input_control_points : 0;
    key.logic_op = regs.color_control.rop3;
    key.depth_samples = db_enabled ? regs.depth_buffer.NumSamples() : 1;
    key.num_samples = key.depth_samples;
    key.cb_shader_mask = regs.color_shader_mask;

    const bool skip_cb_binding =
        regs.color_control.mode == AmdGpu::ColorControl::OperationMode::Disable;

    // First pass to fill render target information needed by shader recompiler
    for (s32 cb = 0; cb < AmdGpu::NUM_COLOR_BUFFERS && !skip_cb_binding; ++cb) {
        const auto& col_buf = regs.color_buffers[cb];
        if (!col_buf || !regs.color_target_mask.GetMask(cb)) {
            // No attachment bound or writing to it is disabled.
            continue;
        }

        // Fill color target information
        auto& color_buffer = key.color_buffers[cb];
        color_buffer.data_format = col_buf.GetDataFmt();
        color_buffer.num_format = col_buf.GetNumberFmt();
        color_buffer.num_conversion = col_buf.GetNumberConversion();
        color_buffer.export_format = regs.color_export_format.GetFormat(cb);
        color_buffer.swizzle = col_buf.Swizzle();
    }

    // Compile and bind shader stages
    if (!RefreshGraphicsStages(selection, view_mask, prep)) {
        return false;
    }

    // Second pass to mask out render targets not written by shader and fill remaining info
    u8 color_samples = 0;
    bool all_color_samples_same = true;
    for (s32 cb = 0; cb < key.num_color_attachments && !skip_cb_binding; ++cb) {
        const auto& col_buf = regs.color_buffers[cb];
        const u32 target_mask = regs.color_target_mask.GetMask(cb);
        if (!col_buf || !target_mask) {
            continue;
        }
        if ((key.mrt_mask & (1u << cb)) == 0) {
            std::memset(&key.color_buffers[cb], 0, sizeof(Shader::PsColorBuffer));
            continue;
        }

        // Fill color blending information
        if (regs.blend_control[cb].enable && !col_buf.info.blend_bypass) {
            key.blend_controls[cb] = regs.blend_control[cb];
        }

        // Apply swizzle to target mask
        key.write_masks[cb] =
            vk::ColorComponentFlags{key.color_buffers[cb].swizzle.ApplyMask(target_mask)};

        // Fill color samples
        const u8 prev_color_samples = std::exchange(color_samples, col_buf.NumSamples());
        all_color_samples_same &= color_samples == prev_color_samples || prev_color_samples == 0;
        key.color_samples[cb] = color_samples;
        key.num_samples = std::max(key.num_samples, color_samples);
    }
    // The bound targets past the last one the fragment program writes are no attachments either
    // (GraphicsPipeline reads color_buffers below num_color_attachments only): cleared too, so
    // draws that differ only there share one pipeline. Only with a fragment program: every cached
    // key with one is stale with its fragment metas (VrFragmentRevision), the others stay valid.
    if (selection.infos[u32(LogicalStage::Fragment)]) {
        for (u32 cb = key.num_color_attachments; cb < AmdGpu::NUM_COLOR_BUFFERS; ++cb) {
            std::memset(&key.color_buffers[cb], 0, sizeof(Shader::PsColorBuffer));
        }
    }

    // Force all color samples to match depth samples to avoid unsupported MSAA configuration
    if (color_samples != 0) {
        const bool depth_mismatch = db_enabled && color_samples != key.depth_samples;
        if (!all_color_samples_same && !instance.IsMixedAnySamplesSupported() ||
            all_color_samples_same && depth_mismatch && !instance.IsMixedDepthSamplesSupported()) {
            key.color_samples.fill(key.depth_samples);
            key.num_samples = key.depth_samples;
        }
    }

    if (selection.vr_motion.enabled && !selection.vr_motion.Capture()) {
        // The guest MRT mask stays unchanged: target 7 is host-owned, not a guest image.
        constexpr auto slot = Shader::VrMotion::Output;
        key.num_color_attachments = slot + 1;
        key.color_buffers[slot] = {};
        key.color_buffers[slot].data_format = AmdGpu::DataFormat::Format32_32_32_32;
        key.color_buffers[slot].num_format = AmdGpu::NumberFormat::Float;
        key.blend_controls[slot] = {};
        key.write_masks[slot] = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                                vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
        key.color_samples[slot] = 1;
    }
    if (selection.vr_probe_mode) {
        key.probe_view_mask = selection.vr_probe_mode == 2 ? 3 : 0;
        key.num_color_attachments = 0;
        key.z_format = AmdGpu::DepthBuffer::ZFormat::Z32Float;
        key.stencil_format = AmdGpu::DepthBuffer::StencilFormat::Invalid;
        key.num_samples = key.depth_samples = 1;
    }
    return true;
}

const GraphicsPipeline* PipelineCache::GetForegroundProbePipeline(const GraphicsPipeline* base, u32 mode) {
    const auto selection_lock = LockSelection();
    const VrCutKey key{base, mode};
    if (auto it = probe_pipelines.find(key); it != probe_pipelines.end()) return it->second;
    selection.vr_probe_mode = mode;
    const auto* result = ReselectGraphicsPipeline(base, base->GetGraphicsKey().probe_view_mask);
    selection.vr_probe_mode = 0;
    if (selection.stale) {
        return nullptr;
    }
    probe_pipelines.emplace(key, result);
    return result;
}

bool PipelineCache::RefreshGraphicsStages(PipelineSelection& selection, u32 view_mask, PrepGraphicsContext* prep) {
    const auto& regs = *selection.regs;
    auto& key = selection.graphics_key;
    static const bool reuse_fetch = [] {
        const char* setting = std::getenv("VR_REUSE_FETCH_STORAGE");
        return !setting || setting[0] != '0';
    }();
    std::optional<Shader::Gcn::FetchShaderData> spare_fetch;
    if (reuse_fetch) spare_fetch = std::move(selection.fetch_shader);
    selection.fetch_shader = std::nullopt;

    Shader::Backend::Bindings binding{};
    const auto bind_stage = [&](Shader::Stage stage_in, Shader::LogicalStage stage_out) -> bool {
        const auto stage_in_idx = static_cast<u32>(stage_in);
        const auto stage_out_idx = static_cast<u32>(stage_out);
        if (!regs.stage_enable.IsStageEnabled(stage_in_idx)) {
            key.stage_hashes[stage_out_idx] = 0;
            selection.infos[stage_out_idx] = nullptr;
            return false;
        }

        const auto* pgm = regs.ProgramForStage(stage_in_idx);
        if (!pgm || !pgm->Address<u32*>()) {
            key.stage_hashes[stage_out_idx] = 0;
            selection.infos[stage_out_idx] = nullptr;
            return false;
        }

        if (prep) {
            if (!PrepareGraphicsStage(selection, stage_in, stage_out, binding, view_mask, *prep)) {
                prep->failed = true;
                return false;
            }
            return true;
        }
        const auto params = AmdGpu::GetParams(*pgm);
        std::optional<Shader::Gcn::FetchShaderData> fetch_shader_;
        std::tie(selection.infos[stage_out_idx], selection.modules[stage_out_idx], fetch_shader_,
                 key.stage_hashes[stage_out_idx]) =
            GetProgram(selection, stage_in, stage_out, params, binding, reuse_fetch ? &spare_fetch : nullptr,
                       view_mask);
        if (fetch_shader_) {
            // This local is consumed immediately and never read again. Preserve
            // the owned metadata while avoiding a second attribute-vector allocation.
            static const bool move_fetch = [] {
                const char* setting = std::getenv("VR_MOVE_FETCH_METADATA");
                return !setting || setting[0] != '0';
            }();
            if (move_fetch) selection.fetch_shader = std::move(fetch_shader_);
            else selection.fetch_shader = fetch_shader_;
        }
        return true;
    };

    selection.infos.fill(nullptr);
    selection.modules.fill(nullptr);

    bind_stage(Stage::Fragment, LogicalStage::Fragment);

    const auto* fs_info = selection.infos[static_cast<u32>(LogicalStage::Fragment)];
    key.mrt_mask = fs_info ? fs_info->mrt_mask : 0u;
    key.num_color_attachments = std::bit_width(key.mrt_mask);

    switch (regs.stage_enable.raw) {
    case AmdGpu::ShaderStageEnable::VgtStages::EsGs:
        if (!instance.IsGeometryStageSupported()) {
            LOG_WARNING(Render_Vulkan, "Geometry shader stage unsupported, skipping");
            return false;
        }
        if (regs.vgt_gs_mode.onchip || regs.vgt_strmout_config.raw) {
            LOG_WARNING(Render_Vulkan, "Geometry shader features unsupported, skipping");
            return false;
        }
        if (!bind_stage(Stage::Export, LogicalStage::Vertex)) {
            return false;
        }
        if (!bind_stage(Stage::Geometry, LogicalStage::Geometry)) {
            return false;
        }
        break;
    case AmdGpu::ShaderStageEnable::VgtStages::LsHs:
        if (!instance.IsTessellationSupported()) {
            return false;
        }
        if (!bind_stage(Stage::Hull, LogicalStage::TessellationControl)) {
            return false;
        }
        if (!bind_stage(Stage::Vertex, LogicalStage::TessellationEval)) {
            return false;
        }
        if (!bind_stage(Stage::Local, LogicalStage::Vertex)) {
            return false;
        }
        break;
    case AmdGpu::ShaderStageEnable::VgtStages::LsHsEsGs:
        if (!instance.IsTessellationSupported()) {
            return false;
        }
        if (!instance.IsGeometryStageSupported()) {
            LOG_WARNING(Render_Vulkan, "Geometry shader stage unsupported, skipping");
            return false;
        }
        if (regs.vgt_gs_mode.onchip || regs.vgt_strmout_config.raw) {
            LOG_WARNING(Render_Vulkan, "Geometry shader features unsupported, skipping");
            return false;
        }
        if (!bind_stage(Stage::Hull, LogicalStage::TessellationControl)) {
            return false;
        }
        if (!bind_stage(Stage::Export, LogicalStage::TessellationEval)) {
            return false;
        }
        if (!bind_stage(Stage::Local, LogicalStage::Vertex)) {
            return false;
        }
        if (!bind_stage(Stage::Geometry, LogicalStage::Geometry)) {
            return false;
        }
        break;
    case AmdGpu::ShaderStageEnable::VgtStages::Vs:
        bind_stage(Stage::Vertex, LogicalStage::Vertex);
        break;
    default:
        UNREACHABLE_MSG("unhandled stage_en: {}", (u32)regs.stage_enable.raw);
    }

    if (prep && prep->failed) return false;
    if (selection.stale) return false; // (LateSelection)
    const auto* vs_info = selection.infos[static_cast<u32>(Shader::LogicalStage::Vertex)];
    std::optional<ScratchDraw::Inputs> vertex_input;
    std::optional<ScratchDraw::Scope> vertex_scope;
    if (prep && vs_info) {
        // The worker's private copy: user/flat words and V#s it read under its fault guard.
        const auto* owned = prep->inputs[u32(LogicalStage::Vertex)];
        if (!owned) return false;
        vertex_input = ScratchDraw::Inputs{vs_info, owned->user, owned->info.flattened_ud_buf,
                                           owned->info.pgm_base, owned->register_reads};
        vertex_scope.emplace(std::span<const ScratchDraw::Inputs>{&*vertex_input, 1});
    }
    // (A late selection: the draw came with a pipeline, so it has them.)
    if (vs_info && selection.fetch_shader && !selection.late_base) {
        // A vertex buffer the game gave no table for (its table pointer is null, so its V# reads as
        // zeros: info.h ReadUdReg): there is nothing to draw from, and drawing it lost the GPU
        // device (the Laurence fight's shadow pass, 2026-11-18). No pipeline, so no draw, as for
        // the other draws this function refuses.
        const auto* snapshot = ScratchDraw::Find(vs_info);
        for (const auto& attrib : selection.fetch_shader->attributes) {
            if (!attrib.HasVertexBuffer(*vs_info, snapshot)) [[unlikely]] {
                static std::atomic<u32> noted{0};
                if (noted.fetch_add(1, std::memory_order_relaxed) < 8) {
                    LOG_WARNING(Render_Vulkan,
                                "Draw left out: vertex program {:#x} has a missing vertex buffer table "
                                "or an empty descriptor",
                                vs_info->pgm_hash);
                }
                return false;
            }
        }
    }
    if (vs_info && selection.fetch_shader && !instance.IsVertexInputDynamicState()) {
        // Without vertex input dynamic state, the pipeline needs to specialize on format.
        // Stride will still be handled outside the pipeline using dynamic state.
        u32 vertex_binding = 0;
        for (const auto& attrib : selection.fetch_shader->attributes) {
            const auto& buffer = attrib.GetSharp(*vs_info);
            ASSERT_MSG(vertex_binding < MaxVertexBufferCount,
                       "Vertex attribute binding count exceeded limit: {} >= {}", vertex_binding,
                       MaxVertexBufferCount);
            if (prep) {
                const auto format = LiverpoolToVK::TrySurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt());
                if (!format) return false;
                key.vertex_buffer_formats[vertex_binding++] = *format;
            } else {
                key.vertex_buffer_formats[vertex_binding++] =
                    LiverpoolToVK::SurfaceFormat(buffer.GetDataFmt(), buffer.GetNumberFmt());
            }
        }
    }

    return true;
}

bool PipelineCache::RefreshComputeKey(PipelineSelection& selection) {
    Shader::Backend::Bindings binding{};
    const auto& cs_pgm = *selection.compute;
    const auto cs_params = AmdGpu::GetParams(cs_pgm);
    std::tie(selection.infos[0], selection.modules[0], selection.fetch_shader, compute_key.value) =
        GetProgram(selection, Shader::Stage::Compute, LogicalStage::Compute, cs_params, binding);
    return true;
}

// `runtime_info` is the translation's own copy: TranslateProgram may change it
// (InjectClipDistanceAttributes counts the emulated clip distances as one more input), while the
// caller's permutation keeps the selection's values, as every later selection builds them.
vk::ShaderModule PipelineCache::CompileModule(Shader::Info& info, Shader::RuntimeInfo runtime_info,
                                              const std::span<const u32>& code, size_t perm_idx,
                                              u64 reason_hash, Shader::Backend::Bindings& binding,
                                              std::vector<u32>& spv_out,
                                              const Program::ModuleList* existing,
                                              const Shader::StageSpecialization* wanted) {
    CompileTrace::Scope compile_trace("module", info.pgm_hash);
    if (VR::GameplaySeconds() >= 20.0)
        FastRender::g_counters.gameplay_compiles.fetch_add(1, std::memory_order_relaxed);
    LOG_INFO(Render_Vulkan, "Compiling {} shader {:#x} {}why: {}", info.stage, info.pgm_hash,
             perm_idx != 0 ? "(permutation) " : "",
             compile_reasons.Module(existing, wanted, reason_hash));
    DumpShader(code, info.pgm_hash, info.stage, perm_idx, "bin");

    // VR_SHADER_RECORD (vk_shader_record.h): the inputs before the translation changes them.
    std::optional<ShaderRecord::Entry> record_entry;
    if (ShaderRecord::RecordOn()) [[unlikely]] {
        record_entry.emplace();
        const auto user = info.UserData();
        std::copy_n(user.begin(), std::min(user.size(), record_entry->user.size()),
                    record_entry->user.begin());
        record_entry->program_base = info.pgm_base;
        record_entry->runtime_info = runtime_info;
        record_entry->binding = binding;
        Shader::g_translation_capture = &record_entry->capture;
        Shader::Gcn::g_fetch_capture = &record_entry->fetch;
    }
    const auto ir_program = Shader::TranslateProgram(code, pools, info, runtime_info, profile);
    info.uses_reserved_motion_varyings = info.l_stage == LogicalStage::Vertex &&
        (info.stores.GetAny(Shader::IR::Attribute::Param0 + (Shader::VrMotion::CurrentLocation - 1)) ||
         info.stores.GetAny(Shader::IR::Attribute::Param0 + Shader::VrMotion::CurrentLocation) ||
         info.stores.GetAny(Shader::IR::Attribute::Param0 + Shader::VrMotion::PreviousLocation));
    auto spv = Shader::Backend::SPIRV::EmitSPIRV(profile, runtime_info, ir_program, binding);
    DumpShader(spv, info.pgm_hash, info.stage, perm_idx, "spv");
    if (record_entry) [[unlikely]] {
        Shader::g_translation_capture = nullptr;
        Shader::Gcn::g_fetch_capture = nullptr;
        ShaderRecord::Record(info, *record_entry, spv); // its caller names it (Commit)
    }

    vk::ShaderModule module;

    auto patch = GetShaderPatch(info.pgm_hash, info.stage, perm_idx, "spv");
    const bool is_patched = patch && EmulatorSettings.IsPatchShaders();
    if (is_patched) {
        LOG_INFO(Loader, "Loaded patch for {} shader {:#x}", info.stage, info.pgm_hash);
        module = CompileSPV(*patch, instance.GetDevice());
    } else {
        module = CompileSPV(spv, instance.GetDevice());
    }

    const auto name = GetShaderName(info.stage, info.pgm_hash, perm_idx);
    Vulkan::SetObjectName(instance.GetDevice(), module, name);
    if (EmulatorSettings.IsShaderCollect()) {
        DebugState.CollectShader(name, info.l_stage, module, spv, code,
                                 patch ? *patch : std::span<const u32>{}, is_patched);
    }
    // The caller writes it (a new program's id needs the specialization, built from the
    // translation's Info).
    spv_out = std::move(spv);
    return module;
}

// FAST_CPU_PERM_IDS: a permutation's id that no other permutation of `program` has (a 64-bit
// collision takes the next candidate: deterministic, but not its content's, so `cacheable` is
// false and nothing of it is written to disk).
static u64 UniquePermutationId(const Program& program, u64 id, bool& cacheable) {
    cacheable = true;
    while (program.HasId(id)) {
        LOG_WARNING(Render_Vulkan, "Permutation id {:#018x} of program {:#x} is another's: this "
                                   "permutation is not cached on disk",
                    id, program.info.pgm_hash);
        id = PipelineCachePolicy::NextId(id);
        cacheable = false;
    }
    return id;
}

bool SameResources(const Shader::Info& a, const Shader::Info& b) {
    if (a.buffers.size() != b.buffers.size() || a.images.size() != b.images.size() ||
        a.samplers.size() != b.samplers.size() || a.fmasks.size() != b.fmasks.size() ||
        a.ud_mask.mask != b.ud_mask.mask ||
        a.srt_info.flattened_bufsize_dw != b.srt_info.flattened_bufsize_dw) {
        return false;
    }
    for (size_t i = 0; i < a.buffers.size(); ++i) {
        const auto& x = a.buffers[i];
        const auto& y = b.buffers[i];
        if (x.sharp_idx != y.sharp_idx || x.used_types != y.used_types ||
            x.buffer_type != y.buffer_type || x.instance_attrib != y.instance_attrib ||
            x.is_written != y.is_written || x.is_formatted != y.is_formatted ||
            x.uniform_dwords != y.uniform_dwords ||
            std::memcmp(&x.inline_cbuf, &y.inline_cbuf, sizeof(x.inline_cbuf)) != 0) {
            return false;
        }
    }
    for (size_t i = 0; i < a.images.size(); ++i) {
        const auto& x = a.images[i];
        const auto& y = b.images[i];
        if (x.sharp_idx != y.sharp_idx || x.is_depth != y.is_depth || x.is_atomic != y.is_atomic ||
            x.is_array != y.is_array || x.is_written != y.is_written || x.is_r128 != y.is_r128 ||
            x.mip_fallback_mode != y.mip_fallback_mode ||
            x.constant_mip_index != y.constant_mip_index) {
            return false;
        }
    }
    for (size_t i = 0; i < a.samplers.size(); ++i) {
        const auto& x = a.samplers[i];
        const auto& y = b.samplers[i];
        if (x.sharp_idx != y.sharp_idx || x.is_inline_sampler != y.is_inline_sampler ||
            x.associated_image != y.associated_image || x.disable_aniso != y.disable_aniso ||
            std::memcmp(&x.inline_sampler, &y.inline_sampler, sizeof(x.inline_sampler)) != 0) {
            return false;
        }
    }
    for (size_t i = 0; i < a.fmasks.size(); ++i) {
        if (a.fmasks[i].sharp_idx != b.fmasks[i].sharp_idx) {
            return false;
        }
    }
    // ... and what the rasterizer reads from the stage per draw beside them: a parallax
    // permutation took a first permutation's "no height image" (vr_bump_image) and drew flat
    // (2026-11-13, a code review); the screen rectangle, the light shadows', the moon shadow's
    // and the reflections' hookups the same way.
    const auto& ra = a.vr_screen_rect;
    const auto& rb = b.vr_screen_rect;
    if (a.vr_bump_image != b.vr_bump_image || ra.binding != rb.binding || ra.image != rb.image ||
        ra.dst != rb.dst || ra.src != rb.src || ra.end != rb.end) {
        return false;
    }
    const auto& la = a.vr_light_shadow;
    const auto& lb = b.vr_light_shadow;
    if (la.on != lb.on || la.matrix_buffer != lb.matrix_buffer || la.light_buffer != lb.light_buffer ||
        la.depth_image != lb.depth_image || la.game_shadowed != lb.game_shadowed ||
        la.count != lb.count || la.stride != lb.stride) {
        return false;
    }
    const auto& ma = a.vr_moon_shadow;
    const auto& mb = b.vr_moon_shadow;
    if (ma.on != mb.on || ma.reversed != mb.reversed || ma.cascades_buffer != mb.cascades_buffer ||
        ma.params_buffer != mb.params_buffer || ma.depth_image != mb.depth_image ||
        ma.shadow_compare != mb.shadow_compare || ma.shadow_raw != mb.shadow_raw) {
        return false;
    }
    const auto& fa = a.vr_reflection;
    const auto& fb = b.vr_reflection;
    if (fa.on != fb.on || fa.jitter != fb.jitter || fa.buffer != fb.buffer ||
        fa.depth_image != fb.depth_image || fa.normal_image != fb.normal_image ||
        fa.colour_image != fb.colour_image) {
        return false;
    }
    const auto& ua = a.vr_reflection_upsample;
    const auto& ub = b.vr_reflection_upsample;
    return ua.on == ub.on && ua.buffer == ub.buffer && ua.depth_image == ub.depth_image &&
           ua.colour_image == ub.colour_image;
}

bool BindingsLineUp(std::span<const Shader::Info* const> infos,
                    std::span<const Shader::Backend::Bindings> starts) {
    Shader::Backend::Bindings at{};
    for (size_t i = 0; i < infos.size() && i < starts.size(); ++i) {
        if (infos[i] == nullptr) {
            continue;
        }
        if (!infos[i]->MatchesBindingStart(starts[i], at)) {
            return false;
        }
        infos[i]->AddBindings(at);
    }
    return true;
}

// A new permutation's translation: kept as its own Info when it declares other resources than the
// program's (null: it shares the program's). Once per compile, never per draw.
std::shared_ptr<Shader::Info> PipelineCache::OwnResources(Shader::Info&& translated,
                                                          const Shader::Info& program_info,
                                                          size_t perm_idx) {
    if (SameResources(translated, program_info)) {
        return {};
    }
    LOG_INFO(Render_Vulkan,
             "Shader {} {:#x} permutation {}: resources of its own ({} buffers, {} images, {} "
             "samplers; the program's first: {}, {}, {}): its pipelines take its own layout",
             translated.stage, translated.pgm_hash, perm_idx, translated.buffers.size(),
             translated.images.size(), translated.samplers.size(), program_info.buffers.size(),
             program_info.images.size(), program_info.samplers.size());
    return std::make_shared<Shader::Info>(std::move(translated));
}

PipelineCache::Result PipelineCache::GetProgram(PipelineSelection& selection,
    Stage stage, LogicalStage l_stage, const Shader::ShaderParams& params,
    Shader::Backend::Bindings& binding, std::optional<Shader::Gcn::FetchShaderData>* spare_fetch,
    u32 view_mask) {
    ScratchProfile::Cpu scratch_cpu(21,"PipelineCache::GetProgram");
    auto runtime_info = BuildRuntimeInfo(selection, stage, l_stage, view_mask);
    const auto selection_start = binding;
    // LateSelection. A motion variant is only drawn with: its draw's resources are bound by then,
    // with the pipeline it came with (without dynamic vertex input its creation reads the vertex
    // descriptors). Any other pipeline is bound with, from the tables.
    bool late_variant =
        selection.late_base && selection.vr_motion.enabled &&
        (stage == Stage::Fragment || instance.IsVertexInputDynamicState());
    const auto give_up = [&]() -> Result {
        selection.stale = true;
        NoteLateSelection(LateStale);
        return {};
    };
    const auto finish = [&](Program& program, size_t index) -> Result {
        if (PrepVerifyInterval() || FastRender::On(GraphicsPrepBit))
            OnProgramSelected(program, index, runtime_info, selection_start);
        const auto& module = program.modules[index];
        selection.SetOutputs(stage, l_stage, module.outputs);
        // A permutation with resources of its own (Program::Module::info): its Info, with this
        // draw's user data as the program's got (a recording packet's own copy aside).
        Shader::Info* stage_info = &program.info;
        if (module.info) [[unlikely]] {
            stage_info = module.info.get();
            if (!ScratchDraw::Find(stage_info) && !late_variant) {
                stage_info->pgm_base = params.Base();
                stage_info->user_data = params.user_data;
                stage_info->RefreshFlatBuf();
                if (selection.late_base && !DrawTablesHeld()) {
                    return give_up();
                }
            }
        }
        // The stage hash: the permutation's name (its id with FAST_CPU_PERM_IDS, else
        // HashCombine(program, index); pipeline_cache_policy.h), the disk cache's name.
        return {stage_info, module.module,
                ScratchOwned::CopyForReturn(module.spec.fetch_shader_data, spare_fetch), module.id};
    };
    auto it_pgm = program_cache.find(params.hash);
    if (it_pgm == program_cache.end()) {
        auto program = std::make_unique<Program>(stage, l_stage, params);
        std::vector<u32> spv;
        const auto module = CompileModule(program->info, runtime_info, params.code, 0,
                                          HashCombine(params.hash, u64{0}), binding, spv);
        // The translation found the colour targets the program writes: its first permutation
        // keeps only those, as every later selection of it does (the SPIR-V never read the rest).
        if (stage == Stage::Fragment) {
            const bool fixup = profile.needs_unorm_fixup;
            runtime_info.fs_info.KeepWrittenColorBuffers(program->info.mrt_mask, fixup);
            selection.runtime_infos[u32(l_stage)].fs_info.KeepWrittenColorBuffers(
                program->info.mrt_mask, fixup);
        }
        auto spec = Shader::StageSpecialization(program->info, runtime_info, profile, selection_start);
        // The program's first permutation: no other to collide with.
        const u64 perm_id = PermutationIds() ? PermutationId(params.hash, spec)
                                             : HashCombine(params.hash, u64{0});
        ShaderRecord::Commit(perm_id); // VR_SHADER_RECORD
        // Physical motion-buffer addresses are process/device allocations, never disk data: a
        // motion permutation is written only when the draw pushes them (VrPushData).
        const ShaderOutputs outputs{program->info};
        if (!runtime_info.vr_motion.Baked()) {
            RegisterShaderBinary(std::move(spv), perm_id, params.hash, 0);
            RegisterShaderMeta(program->info, spec.fetch_shader_data, spec, perm_id, 0,
                               outputs);
        }
        program->AddPermut(module, std::move(spec), perm_id, outputs);
        auto* published = program.get();
        {
            std::unique_lock lock(programs_mutex);
            program_cache.emplace(params.hash, std::move(program));
        }
        return finish(*published, 0);
    }

    auto& program = it_pgm.value();
    auto& info = program->info;
    // Only the colour targets this program writes are part of its permutations (a draw that
    // binds other targets too, or other formats for them, selects the same one): the spec memo
    // and the comparison below see the masked bytes, a new permutation compiles from them.
    if (stage == Stage::Fragment) {
        const bool fixup = profile.needs_unorm_fixup;
        runtime_info.fs_info.KeepWrittenColorBuffers(info.mrt_mask, fixup);
        selection.runtime_infos[u32(l_stage)].fs_info.KeepWrittenColorBuffers(info.mrt_mask, fixup);
    }
    // A recording packet already owns this program's user data and flattened tables.
    // Rare view-mask/cutaway re-selection must not walk its guest pointers again.
    const Program::Module* came_with = nullptr; // the draw's own permutation (LateSelection)
    const bool owned = ScratchDraw::Find(&info) != nullptr;
    if (!owned && selection.late_base && l_stage != LogicalStage::TessellationControl &&
        l_stage != LogicalStage::TessellationEval) {
        const u64 id = selection.late_base->stage_hashes[u32(l_stage)];
        const auto found = std::ranges::find_if(program->modules, [&](const auto& m) {
            return m.id == id && m.spec.Valid();
        });
        came_with = found != program->modules.end() ? &*found : nullptr;
    }
    // (How many bindings a written image takes is in its descriptor.)
    late_variant = late_variant && std::ranges::none_of(info.images, [](const auto& image) {
        return image.is_written;
    });
    if (!owned && !(came_with && late_variant)) {
        info.pgm_base = params.Base(); // Inline cbuffer address fixup on the producer.
        info.user_data = params.user_data;
        ScratchProfile::Cpu scratch_flat(22, "Shader::RefreshFlatBuf");
        info.RefreshFlatBuf();
    }

    // perf_spec_memo (vk_perf_memo.h): the same inputs as a recent use of this program build an
    // equal specialization, so the permutation that use resolved to is this one too. Not for the
    // tessellation stages (their specialization also reads the tessellation constants in memory)
    // nor the geometry stage.
    const bool memo = !came_with && PerfMemo::g_switches.Get().spec_memo &&
                      l_stage != LogicalStage::TessellationControl &&
                      l_stage != LogicalStage::TessellationEval && l_stage != LogicalStage::Geometry;
    PerfMemo::Projection proj;
    bool proj_valid = false;
    int memo_idx = -1;
    const Shader::Backend::Bindings start = binding;
    if (memo) {
        memo_idx = FindSpecMemo(selection, *program, stage, l_stage, start, proj, proj_valid);
        if (memo_idx >= 0) {
            ++spec_counters.hits;
            if (!PerfMemo::CheckMode()) {
                program->InfoOf(size_t(memo_idx)).AddBindings(binding);
                return finish(*program, memo_idx);
            }
        } else {
            ++spec_counters.misses;
        }
    }
    auto spec = [&] {
        ScratchProfile::Cpu scratch_spec(35,"PipelineCache::BuildSpecialization");
        if (came_with) {
            // The same draw, so the same resources, fetch shader and bindings before it: only
            // what the variant is compiled for differs.
            NoteLateSelection(LateFromBase);
            auto same = came_with->spec;
            same.info = &info;
            same.runtime_info = runtime_info;
            same.start = binding;
            return same;
        }
        return Shader::StageSpecialization(info, runtime_info, profile, binding);
    }();
    if (came_with && g_late_select == 'v') [[unlikely]] {
        VerifyLateSelection(*program, params, runtime_info, binding, spec);
    }
    // Bound from the tables as they are now (or chosen from them): only if they are the draw's.
    if (selection.late_base && !owned && !(came_with && late_variant) && !DrawTablesHeld()) {
        return give_up();
    }

    size_t perm_idx = program->modules.size();

    vk::ShaderModule module{};

    const auto it = [&] {
        ScratchProfile::Cpu scratch_search(36,"PipelineCache::FindPermutation");
        return std::ranges::find(program->modules, spec, &Program::Module::spec);
    }();
    if (memo_idx >= 0) {
        // VR_PERF_CHECK=1: the memo's answer against the full comparison (which is used).
        ++spec_counters.checked;
        const s64 orig =
            it == program->modules.end() ? -1 : std::distance(program->modules.begin(), it);
        if (orig != memo_idx && spec_counters.NoteMismatch()) {
            LOG_WARNING(Render_Vulkan,
                        "VR perf check: spec memo mismatch #{}: program {:#x} stage {} (logical "
                        "{}) binding start {}/{}/{}: memo permutation {}, the full comparison {} "
                        "of {}",
                        spec_counters.total_mismatches, params.hash, stage, u32(l_stage), start.unified,
                        start.buffer, start.user_data, memo_idx, orig, program->modules.size());
        }
    }
    std::optional<Shader::Gcn::FetchShaderData> memo_fs;
    if (memo) {
        memo_fs = spec.fetch_shader_data;
    }
    // A translation reads the tables again, whoever owns them for the draw.
    const bool translates = it == program->modules.end() || !it->module;
    if (translates && selection.late_base && !DrawTablesHeld()) {
        return give_up();
    }
    // True: they changed under it, and what it made is dropped.
    const auto spoiled = [&](vk::ShaderModule made) {
        if (!selection.late_base || DrawTablesHeld()) {
            return false;
        }
        instance.GetDevice().destroyShaderModule(made);
        return true;
    };
    if (it == program->modules.end()) {
        bool cacheable = true;
        const u64 perm_id =
            PermutationIds()
                ? UniquePermutationId(*program, PermutationId(params.hash, spec), cacheable)
                : HashCombine(params.hash, u64(perm_idx));
        auto new_info = Shader::Info(stage, l_stage, params);
        std::vector<u32> spv;
        module = CompileModule(new_info, runtime_info, params.code, perm_idx, perm_id, binding,
                               spv, &program->modules, &spec);
        if (spoiled(module)) {
            return give_up();
        }
        ShaderRecord::Commit(perm_id); // VR_SHADER_RECORD
        const ShaderOutputs outputs{new_info};
        auto own = OwnResources(std::move(new_info), info, perm_idx);

        if (cacheable && !runtime_info.vr_motion.Baked()) {
            RegisterShaderBinary(std::move(spv), perm_id, params.hash, perm_idx);
            // The meta holds the permutation's own resources (a cached one loads with them).
            RegisterShaderMeta(own ? *own : info, spec.fetch_shader_data, spec, perm_id, perm_idx,
                               outputs);
        }
        std::unique_lock lock(programs_mutex);
        program->AddPermut(module, std::move(spec), perm_id, outputs, std::move(own));
    } else if (!it->module) {
        // Bit 40 warm-up (vk_pipeline_serialization.cpp): the driver rejected a cached pipeline
        // built from this permutation, so its cached module was dropped. Compile it again at its
        // own index and under its own id, keeping the cache's names and the other pipelines' keys
        // valid.
        perm_idx = std::distance(program->modules.begin(), it);
        const u64 perm_id = it->id;
        auto new_info = Shader::Info(stage, l_stage, params);
        std::vector<u32> spv;
        module = CompileModule(new_info, runtime_info, params.code, perm_idx, perm_id, binding,
                               spv, &program->modules, &spec);
        if (spoiled(module)) {
            return give_up();
        }
        ShaderRecord::Commit(perm_id); // VR_SHADER_RECORD
        const ShaderOutputs outputs{new_info};
        auto own = OwnResources(std::move(new_info), info, perm_idx);
        if (!runtime_info.vr_motion.Baked()) {
            RegisterShaderBinary(std::move(spv), perm_id, params.hash, perm_idx);
            RegisterShaderMeta(own ? *own : info, spec.fetch_shader_data, spec, perm_id, perm_idx,
                               outputs);
        }
        std::unique_lock lock(programs_mutex);
        ++programs_generation;
        program->InsertPermut(module, std::move(spec), perm_idx, perm_id, outputs, std::move(own));
    } else {
        module = it->module;
        perm_idx = std::distance(program->modules.begin(), it);
        program->InfoOf(perm_idx).AddBindings(binding);
    }
    if (memo) {
        StoreSpecMemo(selection, *program, stage, l_stage, start, memo_fs, proj, proj_valid, u32(perm_idx));
    }
    return finish(*program, perm_idx);
}

void PipelineCache::NoteLateSelection(LateCount what) {
    if constexpr (Common::Log::Enabled) {
        ++late_counts[what];
        const u64 all = late_counts[LateFromBase] + late_counts[LateStale];
        if ((all & (all - 1)) == 0) { // the 1st, 2nd, 4th, ...
            LOG_INFO(Render_Vulkan,
                     "VR_LATE_SELECT: {} permutations taken from the draw's own, {} selections "
                     "given up (tables gone); checked {} wrong {}",
                     late_counts[LateFromBase], late_counts[LateStale], late_counts[LateChecked],
                     late_counts[LateWrong]);
        }
    }
}

// VR_LATE_SELECT=v: the permutation the tables give, while they are still the draw's, against the
// one taken from the draw's own.
void PipelineCache::VerifyLateSelection(Program& program, const Shader::ShaderParams& params,
                                        const Shader::RuntimeInfo& runtime_info,
                                        const Shader::Backend::Bindings& binding,
                                        const Shader::StageSpecialization& taken) {
    Shader::Info read = program.info;
    read.pgm_base = params.Base();
    read.user_data = params.user_data;
    read.RefreshFlatBuf();
    const Shader::StageSpecialization full(read, runtime_info, profile, binding);
    if (!DrawTablesHeld()) {
        return;
    }
    const auto place = [&](const Shader::StageSpecialization& spec) {
        return std::ranges::find(program.modules, spec, &Program::Module::spec) -
               program.modules.begin();
    };
    NoteLateSelection(LateChecked);
    if (place(full) != place(taken)) {
        NoteLateSelection(LateWrong);
        LOG_ERROR(Render_Vulkan,
                  "VR_LATE_SELECT=v: program {:#x}: permutation {} from the tables, {} from the "
                  "draw's own, of {}",
                  params.hash, place(full), place(taken), program.modules.size());
    }
}

int PipelineCache::FindSpecMemo(PipelineSelection& selection, Program& program, Stage stage, LogicalStage l_stage,
                                const Shader::Backend::Bindings& start,
                                PerfMemo::Projection& proj, bool& proj_valid) {
    ScratchProfile::Cpu scratch_memo(33,"PipelineCache::FindSpecMemo");
    proj_valid = false;
    const u32 now = PerfMemo::Epoch();
    const auto& info = program.info;
    const Shader::RuntimeInfo& rt = selection.runtime_infos[u32(l_stage)];
    const u32* fs_code = info.has_fetch_shader
                             ? Shader::Gcn::GetFetchShaderCode(info, info.fetch_shader_sgpr_base)
                             : nullptr;
    const bool recent_first = Program::SpecMru();
    const auto count = program.spec_memo.size(); // Always two or eight (power of two).
    for (size_t probe = 0; probe < count; ++probe) {
        const size_t index = recent_first ? ((program.spec_memo_recent + probe) & (count - 1)) : probe;
        const auto& m = program.spec_memo[index];
        if (m.epoch != now || m.stage != stage || m.l_stage != l_stage || m.start != start ||
            m.perm_idx >= program.modules.size() || m.fs_code != fs_code) {
            continue;
        }
        // BuildRuntimeInfo starts from a memset, so equal bytes are equal register values.
        if (std::memcmp(m.runtime_info.data(), &rt, sizeof(rt)) != 0) {
            continue;
        }
        if (fs_code != nullptr &&
            (m.fs_words.empty() ||
             std::memcmp(fs_code, m.fs_words.data(), m.fs_words.size() * sizeof(u32)) != 0)) {
            continue;
        }
        if (!proj_valid) {
            // The fetch shader's words are the remembered ones, so its attributes are too.
        { ScratchProfile::Cpu scratch_project(34,"PipelineCache::ProjectStage");
            ProjectSpecializationInputs(info, m.fs_data ? &m.fs_data->attributes : nullptr, proj);
        }
            proj_valid = true;
        }
        if (proj.Equals(m.proj)) {
            if (recent_first) program.spec_memo_recent = static_cast<u32>(index);
            return static_cast<int>(m.perm_idx);
        }
    }
    return -1;
}

void PipelineCache::StoreSpecMemo(PipelineSelection& selection, Program& program, Stage stage, LogicalStage l_stage,
                                  const Shader::Backend::Bindings& start,
                                  const std::optional<Shader::Gcn::FetchShaderData>& fs_data,
                                  PerfMemo::Projection& proj, bool proj_valid, u32 perm_idx) {
    ScratchProfile::Cpu scratch_store(37,"PipelineCache::StoreSpecMemo");
    const auto& info = program.info;
    if (info.has_fetch_shader && (!fs_data || fs_data->size == 0)) {
        return;
    }
    if (!proj_valid) {
        { ScratchProfile::Cpu scratch_project(34,"PipelineCache::ProjectStage");
        ProjectSpecializationInputs(info, fs_data ? &fs_data->attributes : nullptr, proj);
        }
    }
    if (!proj.Usable()) {
        return;
    }
    const Shader::RuntimeInfo& rt = selection.runtime_infos[u32(l_stage)];
    const u32* fs_code = info.has_fetch_shader
                             ? Shader::Gcn::GetFetchShaderCode(info, info.fetch_shader_sgpr_base)
                             : nullptr;
    // The entry of the same stage, binding start, runtime info and fetch shader is refreshed;
    // otherwise the older entry is replaced.
    Program::SpecMemo* slot = nullptr;
    for (auto& m : program.spec_memo) {
        if (m.epoch != 0 && m.stage == stage && m.l_stage == l_stage && m.start == start &&
            m.fs_code == fs_code && std::memcmp(m.runtime_info.data(), &rt, sizeof(rt)) == 0 &&
            (!Program::SpecVariantHistory() ||
             (proj.Equals(m.proj) &&
              (fs_code == nullptr ||
               (m.fs_words.size() == (fs_data->size + 3) / 4 &&
                std::memcmp(fs_code, m.fs_words.data(), m.fs_words.size() * sizeof(u32)) == 0))))) {
            slot = &m;
            break;
        }
    }
    if (slot == nullptr) {
        slot = &program.spec_memo[program.spec_memo_next];
        program.spec_memo_next = (program.spec_memo_next + 1) % program.spec_memo.size();
    }
    if (Program::SpecMru())
        program.spec_memo_recent = static_cast<u32>(slot - program.spec_memo.data());
    auto& m = *slot;
    m.epoch = PerfMemo::Epoch();
    m.perm_idx = perm_idx;
    m.stage = stage;
    m.l_stage = l_stage;
    m.start = start;
    std::memcpy(m.runtime_info.data(), &rt, sizeof(rt));
    m.fs_code = fs_code;
    if (fs_code != nullptr) {
        m.fs_words.assign(fs_code, fs_code + (fs_data->size + 3) / 4);
        m.fs_data = fs_data;
    } else {
        m.fs_words.clear();
        m.fs_data.reset();
    }
    proj.StoreTo(m.proj);
}

std::optional<vk::ShaderModule> PipelineCache::ReplaceShader(vk::ShaderModule module,
                                                             std::span<const u32> spv_code) {
    scheduler.Finish(); // retire commands referencing the pipelines replaced below
    const auto selection_lock = LockSelection();
    std::unique_lock program_lock(programs_mutex);
    ++programs_generation;
    // Bit 40: no compile thread may still use a module destroyed below (the generation bump
    // above makes every job that has not started yet stale).
    DrainAsyncPipelines();
    if (eye_spec_compiler) {
        eye_spec_compiler->Drain(); // VR_EYE_SPEC: recipes name the modules too
    }
    vr_cut_pending.clear(); // their jobs are stale now, and their bases may go below
    vr_motion_pending.clear();
    std::optional<vk::ShaderModule> new_module{};
    PerfMemo::BumpEpoch(); // perf_spec_memo: the selection.modules change
    for (const auto& [_, program] : program_cache) {
        for (auto& m : program->modules) {
            if (m.module == module) {
                const auto& d = instance.GetDevice();
                d.destroyShaderModule(m.module);
                m.module = CompileSPV(spv_code, d);
                new_module = m.module;
            }
        }
    }
    if (module_related_pipelines.contains(module)) {
        auto& pipeline_keys = module_related_pipelines[module];
        for (auto& key : pipeline_keys) {
            if (std::holds_alternative<GraphicsPipelineKey>(key)) {
                auto& changed_key = std::get<GraphicsPipelineKey>(key);
                graphics_pipelines.erase(changed_key);
                vr_cut_pipelines.clear(); // may point at the erased pipeline
                vr_cut_prebuilt.clear();
            } else if (std::holds_alternative<ComputePipelineKey>(key)) {
                auto& compute_key = std::get<ComputePipelineKey>(key);
                compute_pipelines.erase(compute_key);
            }
        }
    }
    return new_module;
}

std::string PipelineCache::GetShaderName(Shader::Stage stage, u64 hash,
                                         std::optional<size_t> perm) {
    if (perm) {
        return fmt::format("{}_{:#018x}_{}", stage, hash, *perm);
    }
    return fmt::format("{}_{:#018x}", stage, hash);
}

void PipelineCache::DumpShader(std::span<const u32> code, u64 hash, Shader::Stage stage,
                               size_t perm_idx, std::string_view ext) {
    if (!EmulatorSettings.IsDumpShaders()) {
        return;
    }

    using namespace Common::FS;
    const auto dump_dir = GetUserPath(PathType::ShaderDir) / "dumps";
    if (!std::filesystem::exists(dump_dir)) {
        std::filesystem::create_directories(dump_dir);
    }
    const auto filename = fmt::format("{}.{}", GetShaderName(stage, hash, perm_idx), ext);
    const auto file = IOFile{dump_dir / filename, FileAccessMode::Create};
    file.WriteSpan(code);
}

std::optional<std::vector<u32>> PipelineCache::GetShaderPatch(u64 hash, Shader::Stage stage,
                                                              size_t perm_idx,
                                                              std::string_view ext) {

    using namespace Common::FS;
    const auto patch_dir = GetUserPath(PathType::ShaderDir) / "patch";
    if (!std::filesystem::exists(patch_dir)) {
        std::filesystem::create_directories(patch_dir);
    }
    const auto filename = fmt::format("{}.{}", GetShaderName(stage, hash, perm_idx), ext);
    const auto filepath = patch_dir / filename;
    if (!std::filesystem::exists(filepath)) {
        return {};
    }
    const auto file = IOFile{patch_dir / filename, FileAccessMode::Read};
    std::vector<u32> code(file.GetSize() / sizeof(u32));
    file.Read(code);
    return code;
}
} // namespace Vulkan
