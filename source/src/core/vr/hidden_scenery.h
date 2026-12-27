// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <array>
#include <atomic>
#include "common/types.h"

// Skip hidden scenery (vr.ini skip_hidden, on by default: native stereo and the flat screen). The
// game tests each group of scenery by drawing an invisible box between two readings of the GPU's
// counter of drawn pixels, and leaves the group out of later frames while no pixel of the box was
// seen. The emulator's counter only ever grows, so every group counts as seen. With the setting on,
// the box draws carry a real Vulkan occlusion query and the game gets its answer.
//
// Three threads meet here: the recording thread issues the queries and notes the answers
// (video_core/renderer_vulkan/vk_hidden_scenery.h), the game's thread asks for them
// (core/vr/bloodborne_occlusion.cpp). Whatever is not known for sure is "seen". Which "hidden"
// still counts for a later frame's view: core/vr/hidden_view.h.
namespace VR::HiddenScenery {

// The emulator's counter (video_core/amdgpu/liverpool.cpp): each reading is `CounterStep` above the
// one before it, with bit 63 (valid) set, so a reading names its box.
inline constexpr u64 CounterValid = 1ull << 63;
inline constexpr u64 CounterStep = 0x2FFFFFFull;
inline constexpr u32 CounterPairs = 8; // the readings the game adds up for one answer

/// The answers by the box's closing reading. The recorder and game thread share each lock-free slot.
class Answers {
public:
    enum class Reply { Seen, Hidden, Wait };
    // How often (once a frame) the game is told "not ready yet" for one box before it counts as
    // seen. An answer takes two or three frames, more with several frames on their way to the GPU.
    static constexpr u32 MaxWaits = 6;

    /// The GPU is testing this box (before the game can read its closing counter).
    void Asked(u64 reading) {
        if (Plain(reading))
            Slot(reading).store(reading | WaitStep, std::memory_order_release);
    }
    /// The GPU's answer. Too late (the slot has another box, or the waits ran out): dropped.
    void Answered(u64 reading, bool seen) {
        auto& slot = Slot(reading);
        u64 old = slot.load(std::memory_order_relaxed);
        while (Plain(reading) && (old & WaitMask) && (old & ~WaitMask) == reading &&
               !slot.compare_exchange_weak(old, seen ? reading & ~CounterValid : reading,
                                           std::memory_order_release, std::memory_order_relaxed)) {
        }
    }
    /// The game asks (its own thread, any number of times).
    Reply Ask(u64 reading) {
        if (!Plain(reading))
            return Reply::Seen;
        auto& slot = Slot(reading);
        u64 old = slot.load(std::memory_order_acquire);
        while ((old & WaitMask) && (old & ~WaitMask) == reading) {
            // Commit the fallback exactly like a visible GPU answer. If the recorder won
            // the race, recheck its answer or the new occupant of this slot.
            const bool expired = ((old & WaitMask) >> WaitShift) > MaxWaits;
            const u64 next = expired ? (reading & ~CounterValid) : old + WaitStep;
            if (slot.compare_exchange_weak(old, next, std::memory_order_acquire))
                return expired ? Reply::Seen : Reply::Wait;
        }
        return old == reading ? Reply::Hidden : Reply::Seen;
    }

private:
    // A slot: 0 nothing; the reading itself = hidden; without its valid bit = seen; with a count
    // in bits 60-62 (which no reading has) = asked, answered "not ready" count - 1 times so far.
    static constexpr u32 WaitShift = 60;
    static constexpr u64 WaitStep = 1ull << WaitShift, WaitMask = 7ull << WaitShift;
    static_assert(MaxWaits + 1 <= WaitMask >> WaitShift);
    static constexpr size_t Slots = 8192; // about 4000 boxes, far more than are in flight
    static bool Plain(u64 reading) {
        return (reading & CounterValid) && !(reading & WaitMask);
    }
    std::atomic<u64>& Slot(u64 reading) {
        return slots[reading % Slots];
    }
    std::array<std::atomic<u64>, Slots> slots{};
};

inline Answers answers;
// Tests only: how many pixels of the box were in sight, by its closing reading.
inline std::array<std::atomic<u32>, 8192> pixel_counts{};
/// The game's own check asks us (the hook is in; core/vr/bloodborne_occlusion.cpp).
inline std::atomic<bool> hooked{false};
/// The setting is on, the renderer issues the queries. The hook's stub reads it.
inline std::atomic<bool> active{false};
// Re-enabling must not reuse visibility decisions from before the switch.
inline std::atomic<u32> activation{};

} // namespace VR::HiddenScenery
