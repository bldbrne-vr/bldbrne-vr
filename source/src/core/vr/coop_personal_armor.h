// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <bit>
#include <optional>
#include "core/vr/coop_loot.h"
#include "core/vr/coop_personal_catalog.h"

namespace VR::CoopPickup::Personal::Armor {
struct Section {
    std::span<const u8> entries;
    u32 capacity, used;
};

// Some one-at-a-time tools (e.g. Empty Phantasm Shell) can still go into
// storage. The carried stack limit alone cannot prove personal ownership.
constexpr bool SingleGood(u32 item) {
    return (item >> 28) == 4 &&
           std::binary_search(std::begin(SingleGoods), std::end(SingleGoods), item);
}

// A plan contains no inventory pointers or handles to game-managed items.
struct Plan {
    Loot::Pieces original{};
    u32 keep{};
    s32 count{};

    bool Partial() const { return keep && std::popcount(keep) < count; }
};

// A transient read failure or a full bag is not proof of ownership.
// Reuse this check at native creation without filtering the stored record.
template <class Lot>
std::optional<u32> Missing(const Lot& lot, Section carried, Section storage) {
    if (lot.count <= 0 || static_cast<size_t>(lot.count) > lot.item.size() ||
        (!(lot.count == 1 && lot.qty[0] == 1 && SingleGood(lot.item[0])) &&
         !Loot::ValidPieces(lot.item)))
        return {};
    u32 keep = (1u << lot.count) - 1;
    for (const auto& section : {carried, storage}) {
        if (!section.capacity || section.capacity > 65536 || section.used > section.capacity ||
            section.entries.size() != section.capacity * 16)
            return {};
        u32 occupied = 0;
        for (size_t at = 0; at < section.entries.size(); at += 16) {
            u32 handle, item;
            std::memcpy(&handle, section.entries.data() + at, 4);
            if (!handle)
                continue;
            ++occupied;
            std::memcpy(&item, section.entries.data() + at + 4, 4);
            for (s32 i = 0; i < lot.count; ++i) {
                const u32 gear = lot.item[i];
                if (gear == item || (!(gear >> 28) && !(item >> 28) &&
                        Body::Weapons::FamilyOf(item) == Body::Weapons::FamilyOf(gear)))
                    keep &= ~(1u << i);
            }
        }
        if (occupied != section.used)
            return {};
    }
    return keep;
}

template <class Lot>
bool Prepare(Lot& lot, Section carried, Section storage, Plan& plan) {
    plan = {};
    const auto missing = Missing(lot, carried, storage);
    if (!missing || !*missing)
        return false;
    for (s32 i = 0; i < lot.count; ++i)
        if ((lot.item[i] >> 28) != 1 || lot.qty[i] != 1)
            return false;
    const auto keep = *missing;
    if (static_cast<u32>(std::popcount(keep)) > carried.capacity - carried.used)
        return false;
    plan = {lot.item, keep, lot.count};
    if (plan.Partial()) {
        lot.item = {};
        lot.qty = {};
        lot.count = 0;
        for (s32 i = 0; i < plan.count; ++i) {
            if (keep & (1u << i)) {
                lot.item[lot.count] = plan.original[i];
                lot.qty[lot.count++] = 1;
            }
        }
    }
    return true;
}

// The native pickup already made a private copy of all six slots. Swap
// whole slots, including the lot references. The fixed cleanup destroys
// each of the six references once, independently of the award count.
constexpr size_t CopyBytes = 4 + 6 * 16;
inline bool Filter(std::span<u8> copy, const Plan& plan) {
    if (copy.size() != CopyBytes || plan.count < 2 || plan.count > 6 ||
        !plan.Partial() || (plan.keep >> plan.count))
        return false;
    auto word = [&](size_t at) {
        u32 value;
        std::memcpy(&value, copy.data() + at, 4);
        return value;
    };
    if (word(0) != static_cast<u32>(plan.count))
        return false;
    for (s32 i = 0; i < plan.count; ++i)
        if (word(8 + 16 * i) != plan.original[i] || word(12 + 16 * i) != 1)
            return false;
    u32 out = 0;
    for (s32 i = 0; i < plan.count; ++i) {
        if (plan.keep & (1u << i)) {
            auto* src = copy.data() + 4 + 16 * i;
            if (out != static_cast<u32>(i))
                std::swap_ranges(src, src + 16, copy.data() + 4 + 16 * out);
            ++out;
        }
    }
    std::memcpy(copy.data(), &out, sizeof(out));
    return true;
}
} // namespace VR::CoopPickup::Personal::Armor
