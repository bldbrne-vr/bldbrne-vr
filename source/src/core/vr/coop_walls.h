// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <span>

#include "core/vr/coop_difficulty.h"

namespace VR::Coop::Walls {

// The native event can run before the first seamless side packet. Negotiate
// during Friends admission instead. Only a successful hook advertises support.
inline std::atomic<bool> installed{};
inline std::atomic<std::uint64_t> room{};
inline std::atomic<std::uint64_t> opened{};

// Called under the Friends room mutex. Bit zero belongs to the owner.
// Keep the decision tied to the current occupants, even on seat reuse.
// The owner alone counts as agreed: the game raises the owner's walls when
// the bell rings, before any guest is admitted, and a raised wall stays up
// until its event restarts at the session's end.
struct Guests {
    std::uint32_t supported{};

    bool Update(std::uint32_t member, bool enabled, std::uint32_t occupied) {
        if (member < 2 || member > 32)
            return false;
        const auto bit = 1u << (member - 1);
        supported = ((supported & ~bit) | (enabled ? bit : 0u)) & occupied;
        // (By how many, not by which seats: the room has five, and a guest who
        // comes back can get any free one.)
        return static_cast<unsigned>(std::popcount(occupied)) <= MaxGuests + 1 &&
               occupied == (supported | 1u);
    }
};

// Only parameterized calls to the common wall event. The map is the
// hunter's area and block (high 16 bits). Effect IDs are object ID + 2000.
constexpr std::uint32_t Event = 7600;
struct Area {
    std::uint32_t map, first, last;
};
constexpr Area Areas[]{
    {22 << 8, 2201999, 2201999},       {23 << 8, 2301999, 2301999},
    {24 << 8, 2401995, 2401999},       {(24 << 8) | 1, 2411997, 2411999},
    {(24 << 8) | 2, 2421998, 2421999}, {27 << 8, 2701998, 2701999},
    {28 << 8, 2801998, 2801999},       {32 << 8, 3201999, 3201999},
    {35 << 8, 3501990, 3501990},
};

// Tag each pending effect with its room. A late agreement must never
// hide fog over a still-solid object, even if events are interleaved.
constexpr auto Objects = [] {
    std::array<std::uint32_t, 18> ids{};
    std::size_t i = 0;
    for (const auto& area : Areas)
        for (auto id = area.first; id <= area.last; ++id)
            ids[i++] = id;
    return ids;
}();
static_assert(Objects.back() != 0);
inline std::array<std::atomic<std::uint64_t>, Objects.size()> pending{};

// The Friends mutex serializes Publish and Leave. Keep membership separate from agreement:
// an incompatible guest suspends crossing but does not restart the host's wall event.
inline std::uint64_t joined_room{};
inline void Publish(std::uint64_t id, bool agreed) {
    const auto next = agreed && installed.load() ? id : 0;
    if (joined_room == id && room.load() == next)
        return;
    room.store(0);
    for (auto& effect : pending)
        effect.store(0, std::memory_order_relaxed);
    if (joined_room != id) {
        opened.store(0);
        joined_room = id;
    }
    room.store(next);
}

inline void Leave(std::uint64_t id) {
    if (id && joined_room == id)
        Publish(0, false);
}

// Extend only the stage-update rule, in a listed block of a room where
// a recognized boundary actually opened.
inline bool Crossing(std::uint64_t current, std::uint32_t map) {
    if (!current || room.load() != current || opened.load() != current)
        return false;
    for (const auto& area : Areas)
        if (area.map == (map >> 16))
            return true;
    return false;
}

inline bool Suppress(std::uint32_t event, std::uint32_t index, std::uint32_t bank,
                     std::uint32_t opcode, std::uint32_t bytes, std::uint32_t entity,
                     std::uint8_t enable) {
    const auto current = room.load();
    if (!current || event != Event)
        return false;
    const bool object = index == 6 && bank == 2005 && opcode == 3 && bytes == 8 && enable == 1;
    const bool effect = index == 7 && bank == 2006 && opcode == 2 && bytes == 4 && entity >= 2000;
    if (!object && !effect)
        return false;
    const auto id = object ? entity : entity - 2000;
    for (std::size_t i = 0; i < Objects.size(); ++i) {
        if (Objects[i] != id)
            continue;
        if (object) {
            pending[i].store(current);
            opened.store(current);
            return true;
        }
        auto expected = current;
        return pending[i].compare_exchange_strong(expected, 0);
    }
    return false;
}

// Redirect only the unique call in SprjEmkEventIns::Update. A six-byte
// prologue is too common to identify the dispatcher on its own.
constexpr std::size_t Dispatcher = 0x17B93A0;
constexpr std::size_t Update = 0x12ECDC0;
inline std::size_t FindCall(std::span<const std::uint8_t> module) {
    constexpr std::uint8_t prologue[]{0x55, 0x48, 0x89, 0xe5, 0x53, 0x50};
    if (module.size() < Dispatcher + sizeof(prologue) ||
        std::memcmp(module.data() + Dispatcher, prologue, sizeof(prologue)) != 0)
        return 0;
    std::size_t found = 0;
    for (auto i = Update; i < Update + 0x1000; ++i) {
        if (module[i] != 0xe8)
            continue;
        std::int32_t rel{};
        std::memcpy(&rel, module.data() + i + 1, sizeof(rel));
        if (rel == static_cast<std::int32_t>(Dispatcher - i - 5)) {
            if (found)
                return 0;
            found = i;
        }
    }
    return found;
}

} // namespace VR::Coop::Walls
