// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <array>
#include <future>
#include <span>
#include <vector>

#include <vk_mem_alloc.h>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;
class Scheduler;
class RecorderProxy;

// Severed pieces and the wounds they leave (core/vr/bloodborne_sever.cpp), drawn into the game's
// own scene pass: its G-buffer, before its lights (the user, 2026-12-27: "dismembered parts are
// lit weirdly as if they do not take light from nearby lights"; until then the in-frame pass drew
// them over the lit scene with a light of its own). The game's lamps, moon, shadows, ambient
// light, fog and reflections then light them as the body they came off.
//
// Recorded inside the game's open pass, right after one of a character's draws there (its
// viewport, depth and stencil state are the characters'), once a frame: Rasterizer's
// VrGoreAfterDraw picks the moment and the light set. One pipeline for each kind of pass (its
// targets' formats, one view, two by multiview or two by layers), built on a worker; until it is
// ready, and wherever this pass cannot draw, the in-frame pass draws them as before.
class VrGoreScene {
public:
    static constexpr u32 MaxTargets = 8;
    static constexpr u32 MaxDraws = 96;
    static constexpr u32 MaxBends = 128;
    using Bend = std::array<float, 12>; // a bone's turn since the cut, 3 rows of 4

    struct Target {
        std::array<vk::Format, MaxTargets> color{};
        u32 count{0};
        vk::Format depth{};
        vk::Format stencil{};
        u32 view_mask{0};
        bool layers{false}; // two eyes as two layers, a draw each
        bool operator==(const Target&) const = default;
    };
    // The start of the buffer, then a Piece a draw (vr_gore.vert / .frag, std430).
    struct View {
        std::array<float, 12> world_view{};           // world <- view, rotation rows
        std::array<std::array<float, 4>, 2> proj{};   // an eye: x, y scale, x, y offset
        std::array<float, 4> depth_eye{};             // depth's two terms, the eyes' x
    };
    struct Piece {
        std::array<float, 12> mv{};
        std::array<float, 16> light{};
        std::array<float, 4> misc{};
    };
    static_assert(sizeof(View) == 96 && sizeof(Piece) == 128);
    struct Draw {
        Piece piece{};
        vk::Buffer vertices{};
        vk::Buffer indices{};
        vk::IndexType index_type{};
        u32 index_count{0};
        std::array<vk::ImageView, 4> maps{}; // albedo, normal, specular colour, gloss
        vk::Sampler sampler{};
        vk::Buffer skin{}; // set: its vertices' bones and shares, 8 bytes each, from `bend` on
        u32 bend{0};
    };

    VrGoreScene(const Instance& instance, Scheduler& scheduler);
    ~VrGoreScene();
    VrGoreScene(const VrGoreScene&) = delete;
    VrGoreScene& operator=(const VrGoreScene&) = delete;

    // The pipeline for this pass is there (asked for: built on a worker the first time).
    bool Ready(const Target& target);
    // A pipeline is there: a first cut need not wait for one.
    [[nodiscard]] bool Warm() const {
        return failed || !pipelines.empty();
    }
    // Into the open pass; false: nothing recorded. The caller's dynamic state (viewport, scissor,
    // depth and stencil) is used as it is; everything else bound is replaced.
    bool Record(const RecorderProxy& cmdbuf, const Target& target, const View& view,
                std::span<const Draw> draws, std::span<const Bend> bends);

private:
    struct Built {
        vk::UniquePipeline rigid, skinned;
        [[nodiscard]] bool Good() const {
            return rigid && skinned;
        }
    };
    struct Entry {
        Target target{};
        Built built;
    };
    struct Slot {
        u64 tick{0};
        bool used{false};
    };
    Built Create(const Target& target) const;
    vk::UniquePipeline CreateOne(const Target& target, bool skinned) const;
    bool Fail(const char* what);

    const Instance& instance;
    Scheduler& scheduler;
    vk::Device device;
    bool failed{false};
    vk::UniqueDescriptorSetLayout set_layout;
    vk::UniquePipelineLayout pipeline_layout;
    std::vector<Entry> pipelines;
    Target pending_target{};
    std::future<Built> pending;

    static constexpr u32 Slots = 8; // frames in flight, and some
    static constexpr u32 PiecesBytes = sizeof(View) + MaxDraws * sizeof(Piece);
    static constexpr u32 BendsBytes = MaxBends * sizeof(Bend);
    vk::Buffer buffer{};
    VmaAllocation allocation{};
    std::byte* mapped{nullptr};
    u32 bends_at{0}; // in a slot
    u32 stride{0};
    std::array<Slot, Slots> slots{};
    u32 next_slot{0};
};

} // namespace Vulkan
