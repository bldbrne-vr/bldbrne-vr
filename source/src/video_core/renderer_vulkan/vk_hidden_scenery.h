// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <array>
#include "common/logging/log.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;
class Scheduler;

/// Skip hidden scenery (core/vr/hidden_scenery.h), the renderer's half: an occlusion query round
/// each box the game draws to see whether a group of its scenery is in sight, for both eyes. The
/// answers are read once the GPU is done with them, never waited for. The recording thread only
/// (Stage B when the draw pipe runs), in the order of the game's draws.
class HiddenSceneryQueries {
public:
    static constexpr u32 None = ~0u;

    HiddenSceneryQueries(const Instance& instance, Scheduler& scheduler);
    ~HiddenSceneryQueries();
    HiddenSceneryQueries(const HiddenSceneryQueries&) = delete;
    HiddenSceneryQueries& operator=(const HiddenSceneryQueries&) = delete;

    /// The game reads the GPU's counter: the opening reading of a box at some address, the closing
    /// one 8 bytes after it, with the box's draw alone between them.
    void NoteCounter(VAddr at, u64 reading);
    /// Every draw recorded.
    void NoteDraw() {
        ++draws;
        if constexpr (Common::Log::Enabled)
            ++all_draws;
    }
    /// The draw just noted may be a box: the setting is on and it is the first after a reading.
    [[nodiscard]] bool Expecting() const {
        return on && opening_at != 0 && draws == 1 && issued == None;
    }
    /// Room for one box's query in the open command buffer (None: no room, the group is drawn).
    /// The caller records beginQuery(Pool(), it) and endQuery round the draw.
    [[nodiscard]] u32 Take();
    [[nodiscard]] vk::QueryPool Pool() const {
        return pool;
    }
    /// The frame's end: what the GPU has finished is answered, the setting taken for the next one.
    void FrameEnd(bool wanted);

private:
    // A block of queries belongs to one command buffer (a scheduler tick) and is read back whole.
    static constexpr u32 Blocks = 32, Boxes = 128;
    struct Block {
        u64 tick{};
        u32 count{};
        std::array<u64, Boxes> readings{}; // the box's closing reading, 0 = not one after all
    };
    void Collect();

    const Instance& instance;
    Scheduler& scheduler;
    vk::QueryPool pool{};
    // A multiview draw writes one query per eye; layer draws (AMD RX 6000) both eyes into one, and
    // without native stereo there is one view.
    u32 views{2};
    bool capable{true}, on{};
    std::array<Block, Blocks> blocks{};
    u32 first{}, used{}; // the blocks in flight, oldest first
    VAddr opening_at{};
    u64 opening_reading{};
    u32 draws{};       // since the last reading
    u32 issued{None};  // the box drawn since then
    u64 frames{}, asked{}, hidden{}, seen{}, no_room{}, all_draws{}; // the log's
};

} // namespace Vulkan
