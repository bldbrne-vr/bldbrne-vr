// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include "video_core/renderer_vulkan/vk_hidden_scenery.h"

#include <utility>
#include "video_core/native_stereo/native_stereo.h"
#include "common/logging/log.h"
#include "core/vr/hidden_scenery.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {
namespace Scenery = VR::HiddenScenery;

HiddenSceneryQueries::HiddenSceneryQueries(const Instance& instance_, Scheduler& scheduler_)
    : instance{instance_}, scheduler{scheduler_} {}

HiddenSceneryQueries::~HiddenSceneryQueries() {
    Scenery::active.store(false, std::memory_order_relaxed);
    if (pool) {
        scheduler.Finish(); // every command buffer that writes into it
        instance.GetDevice().destroyQueryPool(pool);
    }
}

void HiddenSceneryQueries::NoteCounter(VAddr at, u64 reading) {
    if (const u32 query = std::exchange(issued, None); query != None) {
        auto& block = blocks[query / views / Boxes];
        if (opening_at != 0 && at == opening_at + sizeof(u64) && draws == 1 &&
            reading - opening_reading == Scenery::CounterStep &&
            block.tick == scheduler.CurrentTick()) {
            block.readings[query / views % Boxes] = reading;
            Scenery::answers.Asked(reading); // before the game's memory has this reading
            ++asked;
        }
    }
    opening_at = at;
    opening_reading = reading;
    draws = 0;
}

u32 HiddenSceneryQueries::Take() {
    const u64 tick = scheduler.CurrentTick();
    Block* block = used ? &blocks[(first + used - 1) % Blocks] : nullptr;
    if (!block || block->tick != tick || block->count == Boxes) {
        if (!block || block->tick != tick)
            Collect(); // a new command buffer: blocks may have come free
        if (used == Blocks) {
            ++no_room;
            return None;
        }
        const u32 index = (first + used++) % Blocks;
        block = &blocks[index];
        block->tick = tick;
        block->count = 0;
        instance.GetDevice().resetQueryPool(pool, index * Boxes * views, Boxes * views);
    }
    block->readings[block->count] = 0;
    issued = (u32(block - blocks.data()) * Boxes + block->count++) * views;
    return issued;
}

void HiddenSceneryQueries::Collect() {
    if (!used)
        return;
    auto* const semaphore = scheduler.GetMasterSemaphore();
    if (blocks[first].tick != scheduler.CurrentTick() && !semaphore->IsFree(blocks[first].tick))
        semaphore->Refresh();
    while (used && blocks[first].tick != scheduler.CurrentTick() &&
           semaphore->IsFree(blocks[first].tick)) {
        const auto& block = blocks[first];
        std::array<u32, Boxes * 2> pixels{};
        // No wait and no partial results: a query without its answer fails the block (all seen).
        const auto result = instance.GetDevice().getQueryPoolResults(
            pool, first * Boxes * views, block.count * views, block.count * views * sizeof(u32),
            pixels.data(), sizeof(u32), vk::QueryResultFlags{});
        for (u32 i = 0; i < block.count; ++i) {
            if (!block.readings[i])
                continue;
            // Either eye. The driver may put a multiview draw's whole count into the first query.
            const bool in_sight = result != vk::Result::eSuccess || pixels[i * views] != 0 ||
                                  pixels[i * views + views - 1] != 0;
            if constexpr (Common::Log::Enabled)
                Scenery::pixel_counts[block.readings[i] % Scenery::pixel_counts.size()].store(
                    pixels[i * views] + (views > 1 ? pixels[i * views + 1] : 0),
                    std::memory_order_relaxed);
            Scenery::answers.Answered(block.readings[i], in_sight);
            ++(in_sight ? seen : hidden);
        }
        first = (first + 1) % Blocks;
        --used;
    }
}

void HiddenSceneryQueries::FrameEnd(bool wanted) {
    issued = None;
    wanted = wanted && capable && Scenery::hooked.load(std::memory_order_acquire);
    if (wanted && !pool) {
        const auto features =
            instance.GetPhysicalDevice()
                .getFeatures2<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceVulkan12Features>();
        views = NativeStereo::Enabled() && !NativeStereo::LayerDraws() ? 2 : 1;
        if (features.get<vk::PhysicalDeviceVulkan12Features>().hostQueryReset) {
            auto [result, made] = instance.GetDevice().createQueryPool({
                .queryType = vk::QueryType::eOcclusion,
                .queryCount = Blocks * Boxes * views,
            });
            if (result == vk::Result::eSuccess)
                pool = made;
        }
        capable = wanted = bool(pool);
    }
    if (pool)
        Collect();
    if (on != wanted) {
        on = wanted;
        if (on)
            Scenery::activation.fetch_add(1, std::memory_order_relaxed);
        Scenery::active.store(on, std::memory_order_relaxed);
        LOG_INFO(Render_Vulkan, "Skip hidden scenery: {}", on ? "on" : "off");
    }
    if constexpr (Common::Log::Enabled) {
        constexpr u64 Window = 300;
        if (pool && ++frames % Window == 0) {
            LOG_INFO(Render_Vulkan,
                     "Skip hidden scenery: {}, {} draws a frame; in {} frames {} boxes asked, {} "
                     "hidden, {} in sight, {} without room",
                     on ? "on" : "off", std::exchange(all_draws, 0) / Window, Window,
                     std::exchange(asked, 0), std::exchange(hidden, 0), std::exchange(seen, 0),
                     std::exchange(no_room, 0));
        }
    }
}

} // namespace Vulkan
