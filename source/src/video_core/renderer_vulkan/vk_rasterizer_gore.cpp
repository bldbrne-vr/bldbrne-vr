// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

// Severed pieces in the game's own scene pass (vr_gore_scene.h), the rasterizer's side: after a
// character's draw into the scene's G-buffer, while a weapon that cuts is held or pieces are
// about, that character's light set is noted, and once a frame the pieces of the frame's camera
// record are drawn there too. VrInjectInFrame then leaves those out (VrGoreStrip); it draws them
// itself, with its own light, in any frame this could not: the pipeline not built yet, no
// character drawn, models not up.

#include "video_core/native_stereo/draw_memory.h"
#include "video_core/native_stereo/draw_registers.h"
#include "video_core/native_stereo/native_stereo.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <memory>

#include "common/logging/log.h"
#include "core/memory.h"
#include "core/vr/bloodborne_sever.h"
#include "core/vr/inframe.h"
#include "core/vr/live_tune.h"
#include "core/vr/sever_reveal.h"
#include "core/vr/vr_session.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vr_gore_light.h"
#include "video_core/renderer_vulkan/vr_gore_scene.h"
#include "video_core/renderer_vulkan/vr_inframe.h"
#include "video_core/renderer_vulkan/vr_item_projection.h"

namespace Vulkan {

namespace {
namespace F = VR::InFrame;

// VR_GORE_SCENE=0: the in-frame pass alone, as before 2026-12-27 (tests).
bool GoreSceneOn() {
    static const bool on = [] {
        const char* v = std::getenv("VR_GORE_SCENE");
        return v == nullptr || v[0] != '0';
    }();
    return on;
}

// The character this draw is of: its place and its light set (GoreLight::Read). One character a
// draw (not a crowd of them in one: those have a table), with a skeleton.
bool CharacterOf(const GraphicsPipeline& pipeline, Core::MemoryManager& memory,
                 GoreLight::Source& out) {
    const auto& vs = pipeline.GetStage(Shader::LogicalStage::Vertex);
    const auto* const fs =
        pipeline.GetStages()[static_cast<std::size_t>(Shader::LogicalStage::Fragment)];
    if (fs == nullptr) {
        return false;
    }
    bool skeleton = false;
    for (const auto& desc : vs.buffers) {
        if (desc.IsSpecial()) {
            continue;
        }
        const auto sharp = desc.GetSharp(vs);
        const u32 size = sharp.Valid() ? static_cast<u32>(sharp.GetSize()) : 0u;
        skeleton = skeleton || (sharp.GetStride() == 16 && size >= 640 && size != 864 &&
                                size <= 16384);
    }
    if (!skeleton) {
        return false;
    }
    for (const auto& desc : fs->buffers) {
        if (desc.IsSpecial()) {
            continue;
        }
        const auto sharp = desc.GetSharp(*fs);
        if (!sharp.Valid() || sharp.GetSize() != GoreLight::ConstantBytes ||
            sharp.base_address == 0) {
            continue;
        }
        std::array<float, GoreLight::ConstantFloats> c{};
        const auto* const guest = reinterpret_cast<const void*>(sharp.base_address);
        if (const void* const kept = ScratchDraw::MemorySource(guest, sizeof(c)); kept != guest) {
            std::memcpy(c.data(), kept, sizeof(c));
        } else if (memory.IsValidMapping(sharp.base_address)) {
            // (As the buffer cache reads it: memory the game gave back meanwhile reads as zeros,
            // no place and no set.)
            memory.CopySparseMemory(sharp.base_address, reinterpret_cast<u8*>(c.data()), sizeof(c));
        }
        return GoreLight::Read(c.data(), out);
    }
    return false;
}
static_assert(F::MaxRenderItems == 192); // (vk_rasterizer.h's declaration)
} // Anonymous namespace

struct Rasterizer::VrGore {
    VrGore(const Instance& instance, Scheduler& scheduler) : scene{instance, scheduler} {}

    VrGoreScene scene;
    GoreLight::Sources lights;
    vk::Extent2D extent{}; // the scene's size, as VrInjectInFrame found it
    bool done{false};      // this frame's pieces: drawn, or not to be
    bool waiting{false};   // ... `list` is this frame's, their light not known yet
    u64 list_id{0};        // (its camera record)
    std::array<u32, F::MaxItems> groups{};
    u32 group_count{0};
    F::List list{};
    F::Bends bends{};
    std::array<VrGoreScene::Draw, VrGoreScene::MaxDraws> draws{};
};

void Rasterizer::VrGoreFree::operator()(VrGore* gore) const {
    delete gore;
}

void Rasterizer::VrGoreEndFrame() {
    // With the weapon in hand and nothing cut, only until the pipeline is there.
    const u32 awake = VR::Bloodborne::SeverAwake();
    vr_gore_on = awake != 0 && GoreSceneOn() &&
                 ((awake & VR::Bloodborne::SeverAwakePieces) != 0 || !vr_gore || !vr_gore->scene.Warm());
    if (vr_gore) {
        vr_gore->lights.EndFrame();
        vr_gore->done = false;
        vr_gore->waiting = false;
        vr_gore->group_count = 0;
    }
}

bool Rasterizer::VrGorePass(const GraphicsPipeline& pipeline) {
    return (pipeline.GetGraphicsKey().mrt_mask & 0x3Fu) == 0x3Fu;
}

void Rasterizer::VrGoreSceneExtent(vk::Extent2D extent) {
    if (vr_gore) {
        vr_gore->extent = extent;
    }
}

void Rasterizer::VrGoreAfterDraw(const GraphicsPipeline* pipeline, const RenderState& state) {
    if (vr_gore && vr_gore->done && vr_gore->lights.Settled()) {
        vr_gore_on = false; // (nothing more to draw or to read this frame)
        return;
    }
    const auto& key = pipeline->GetGraphicsKey();
    const bool stereo = NativeStereo::Enabled();
    if ((key.mrt_mask >> 6) != 0 || key.num_samples != 1 || // (VrGorePass: the first six are)
        state.probe_view_mask != (stereo ? 3u : 0u) ||
        !state.depth_stencil_attachment.has_depth || !vr_inframe || !vr_inframe->Active() ||
        std::as_const(ScratchDraw::Registers(liverpool)).num_instances.NumInstances() != 1) {
        return;
    }
    GoreLight::Source character;
    if (!CharacterOf(*pipeline, *memory, character)) {
        return;
    }
    if (!vr_gore) {
        vr_gore.reset(new VrGore(instance, scheduler));
        vr_inframe->KeepMaps();
    }
    auto& g = *vr_gore;
    const bool another = g.lights.Note(character);
    if (g.done || (g.waiting && !another) || !g.lights.Told() ||
        (g.extent.width != 0 &&
         (g.extent.width != state.width || g.extent.height != state.height))) {
        return;
    }
    // The game's own pass as its pipelines are made for it (GraphicsPipeline), with the upscalers'
    // motion target when this draw's has it.
    VrGoreScene::Target target{};
    target.count = state.num_color_attachments;
    for (u32 i = 0; i < std::min<u32>(target.count, 6); ++i) {
        const auto& col = key.color_buffers[i];
        target.color[i] = instance.GetSupportedFormat(
            LiverpoolToVK::SurfaceFormat(col.data_format, col.num_format),
            vk::FormatFeatureFlagBits2::eColorAttachment);
    }
    if (target.count > 6) {
        target.color[target.count - 1] = vk::Format::eR32G32B32A32Sfloat; // (VrObjectMotion's)
    }
    const auto depth =
        instance.GetSupportedFormat(LiverpoolToVK::DepthFormat(key.z_format, key.stencil_format),
                                    vk::FormatFeatureFlagBits2::eDepthStencilAttachment);
    target.depth = depth;
    target.stencil = key.stencil_format != AmdGpu::DepthBuffer::StencilFormat::Invalid
                         ? depth
                         : vk::Format::eUndefined;
    target.layers = stereo && NativeStereo::LayerDraws();
    target.view_mask = stereo && !target.layers ? 3u : 0u;
    if (!g.scene.Ready(target) || (VR::Bloodborne::SeverAwake() & VR::Bloodborne::SeverAwakePieces) == 0 ||
        VR::Tune::Get("gore.scene", 1.0f) <= 0.0f) {
        return;
    }
    // The state the draw before left: this character's.
    const auto& dynamic = scheduler.GetDynamicState();
    if (!dynamic.depth_test_enabled || !dynamic.depth_write_enabled || dynamic.viewports.empty()) {
        return;
    }
    const VR::CameraRecord rec = VrItemRecord();
    if (rec.menu || !rec.driven || !rec.has_projection) {
        return;
    }
    const bool same = g.waiting && g.list_id == rec.id;
    if (!same && !F::PeekSever(rec.id, g.list)) {
        return;
    }
    const float aspect = rec.proj_aspect > 0.0f
                             ? rec.proj_aspect
                             : static_cast<float>(state.width) / static_cast<float>(state.height);
    const auto projections = ItemProjection::Eyes(rec, aspect, stereo);
    const auto reach = ItemProjection::Reach(projections);
    const float eye = ItemProjection::EyeHalfWidth(rec, stereo);
    if (!same && F::CullInvisible(g.list, rec.proj_vfov, aspect, eye, reach[0], reach[1]) == 0) {
        g.done = true;
        return;
    }
    g.waiting = true;
    g.list_id = rec.id;
    // A cut's models go in together or not at all (its first draw: every one of them, and the
    // reveal told once they are in: core/vr/sever_reveal.h).
    struct Group {
        u32 token;
        u32 count;
        bool first, ok;
    };
    std::array<Group, F::MaxItems> groups;
    u32 group_count = 0;
    const auto group_of = [&](u32 token) -> Group& {
        for (u32 i = 0; i < group_count; ++i) {
            if (groups[i].token == token) {
                return groups[i];
            }
        }
        return groups[group_count++] = {token, 0, false, true};
    };
    std::array<VrInFrame::SceneModel, F::MaxItems> models;
    for (u32 i = 0; i < g.list.count; ++i) {
        const auto& item = g.list.items[i];
        if (item.mesh != F::MeshId::Model || item.group == 0) {
            continue;
        }
        Group& group = group_of(item.group);
        ++group.count;
        group.first = group.first || item.reveal_first;
        group.ok = group.ok && !item.upload_only &&
                   vr_inframe->SceneModelOf(static_cast<s32>(item.tex_key), models[i]);
    }
    for (u32 i = 0; i < group_count; ++i) {
        Group& group = groups[i];
        group.ok = group.ok &&
                   !(group.first && VR::Sever::g_reveals.Waiting(group.token, group.count));
    }
    u32 count = 0;
    bool skinned = false;
    const auto& to_world = g.list.world_view;
    for (u32 i = 0; i < g.list.count; ++i) {
        const auto& item = g.list.items[i];
        if (item.mesh != F::MeshId::Model || item.group == 0) {
            continue;
        }
        Group& group = group_of(item.group);
        if (!group.ok) {
            continue;
        }
        const std::array<float, 3> at{
            to_world[0] * item.mv[3] + to_world[1] * item.mv[7] + to_world[2] * item.mv[11] +
                to_world[3],
            to_world[4] * item.mv[3] + to_world[5] * item.mv[7] + to_world[6] * item.mv[11] +
                to_world[7],
            to_world[8] * item.mv[3] + to_world[9] * item.mv[7] + to_world[10] * item.mv[11] +
                to_world[11]};
        if (count >= g.draws.size()) {
            group.ok = false;
            continue;
        }
        const GoreLight::Set* const light = g.lights.For(item.group, item.stump, at, item.body);
        if (light == nullptr) {
            return; // (not known yet: after the next character's draw)
        }
        auto& d = g.draws[count++];
        d.piece.mv = item.mv;
        d.piece.light = light->rows;
        // (z: how much of it is drawn, negative for skin and clothes, positive for the wound.)
        const float opacity = std::clamp(item.opacity, 0.001f, 1.0f);
        d.piece.misc = {light->number, light->row12, item.flesh ? opacity : -opacity, item.age};
        d.vertices = models[i].vertices;
        d.indices = models[i].indices;
        d.index_type = models[i].index_type;
        d.index_count = models[i].index_count;
        d.maps = models[i].maps;
        d.sampler = vr_inframe->ModelSampler();
        d.skin = models[i].skin;
        d.bend = item.bend;
        skinned = skinned || d.skin;
    }
    g.done = true;
    VrGoreScene::View view{};
    view.world_view = to_world;
    const float tan_half = std::tan(0.5f * rec.proj_vfov);
    const float p11 = tan_half > 1e-4f ? 1.0f / tan_half : 1.0f;
    const float p00 = p11 / std::max(aspect, 1e-3f);
    // (The game's viewport turns the picture over: its clip space has y up.)
    const float up = dynamic.viewports[0].height < 0.0f ? 1.0f : -1.0f;
    for (u32 e = 0; e < 2; ++e) {
        const auto& p = projections[e];
        view.proj[e] = {p00 * p.x_scale, up * p11 * p.y_scale, p.x_offset, up * p.y_offset};
    }
    const float n = rec.near_z, f = rec.far_z;
    view.depth_eye = {f / (f - n), -n * f / (f - n), stereo ? -eye : 0.0f, eye};
    static_assert(F::Bends::Max == VrGoreScene::MaxBends);
    if (!skinned || !F::PeekBends(rec.id, g.bends)) {
        g.bends.count = 0; // (a stump's skin as it was at its cut)
    }
    if (!g.scene.Record(scheduler.Commands(), target, view, {g.draws.data(), count},
                        {g.bends.rows.data(), g.bends.count})) {
        return;
    }
    // Our pipeline replaced part of the game's state: its next draw sets all of it again.
    scheduler.GetDynamicState().Invalidate();
    for (u32 i = 0; i < group_count; ++i) {
        const Group& group = groups[i];
        if (!group.ok) {
            continue;
        }
        g.groups[g.group_count++] = group.token;
        if (group.first) {
            for (u32 e = 0; e < (stereo ? 2u : 1u); ++e) {
                VR::Sever::g_reveals.Drawn(group.token, group.count, e, stereo ? 3u : 1u);
            }
        }
    }
    static u32 logs = 0;
    if (logs < 24 && (logs == 0 || g.groups[0] != 0)) {
        static u32 last_groups = 0;
        if (last_groups != g.group_count) {
            last_groups = g.group_count;
            ++logs;
            LOG_INFO(Render_Vulkan,
                     "VR gore: {} models of {} cuts in the scene pass ({} characters' light sets; "
                     "the first's {} {:.3f} {:.3f} {:.3f}; stencil {})",
                     count, g.group_count, g.lights.Count(),
                     static_cast<u32>(g.draws[0].piece.misc[0]), g.draws[0].piece.light[3],
                     g.draws[0].piece.light[7], g.draws[0].piece.light[11],
                     dynamic.stencil_front_reference);
        }
    }
}

void Rasterizer::VrGoreStrip(F::RenderList& list) {
    if (!vr_gore || vr_gore->group_count == 0) {
        return;
    }
    const auto begin = vr_gore->groups.begin(), end = begin + vr_gore->group_count;
    u32 kept = 0;
    for (u32 i = 0; i < list.count; ++i) {
        const auto& item = list.items[i];
        if (item.mesh == F::MeshId::Model && item.group != 0 && !item.upload_only &&
            std::find(begin, end, item.group) != end) {
            continue;
        }
        if (kept != i) {
            list.items[kept] = item;
        }
        ++kept;
    }
    list.count = kept;
}

} // namespace Vulkan
