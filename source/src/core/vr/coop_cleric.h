// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "core/vr/coop_pickup_trial.h"

// CUSA03173 1.09, m24_01 event 12411700. No host snapshots or network
// messages authorize a reward. The guest must enter the fog, see a fight,
// run BlockClear2_1 and see this specific event complete in the same visit.
namespace VR::CoopPickup::Cleric {
constexpr u32 Dead = 12411700, Started = 12414700, Entered = 12414701;

constexpr u32 Badge = 4114, BadgeItem = 0x40000000u | Badge;

// Explicit exceptions to host-only boss loot. A one-item cap does not prove
// safety: the Oedon Tomb Key, for example, would bypass a personal boss.
// Never use a lot or item supplied by a peer.
struct KeyReward {
    u32 event, lot, goods;
    constexpr u32 Item() const { return 0x40000000u | goods; }
    constexpr u32 Map() const {
        return (((event / 100000) % 100) << 24) | (((event / 10000) % 10) << 16);
    }
    u32 started, entered;
};
inline constexpr KeyReward Keys[] = {
    {Dead, 50000010, Badge, Started, Entered},
};
constexpr const KeyReward* KeyFor(u32 event) {
    for (const auto& key : Keys)
        if (key.event == event)
            return &key;
    return nullptr;
}
static_assert(KeyFor(Dead)->Map() == Central && KeyFor(Dead)->started == Started &&
              KeyFor(Dead)->entered == Entered && Started / 1000 == Entered / 1000);

// A guest already inside when the fight starts need not have crossed the fog.
constexpr bool OnBridge(float x, float y, float z) {
    const float dx = x + 137.f, dz = z - 53.f;
    return y > -30.f && y < -24.f && dx * dx + dz * dz < 36.f;
}

struct Visit {
    Character who{};
    u64 room{};
    s64 joined{};
    u16 host{}, guest{};
    u32 event{Dead};
    bool operator==(const Visit&) const = default;
};

class Witness {
    Visit visit{};
    s64 last{};
    u64 initial_clear{};
    bool earned{};

public:
    u32 Watching(s64 now) const { return Fighting(visit, now) ? visit.event : 0; }
    bool Earned(const Visit& current, s64 now) const {
        return earned && Fighting(current, now);
    }
    bool Fighting(const Visit& current, s64 now) const {
        return last && current == visit && now >= last && now - last <= 8 * Second;
    }
    void Leave() {
        *this = {};
    }
    // Consume this witnessed clear before entering the native award function.
    // A new visit must witness a new fight and check the actual inventory.
    bool Consume(const Visit& current, s64 now) {
        if (!Earned(current, now))
            return false;
        Leave();
        return true;
    }
    bool Observe(Visit current, s64 now, u64 clears, bool fighting, bool dead) {
        if (Earned(current, now))
            return false;
        if (!Fighting(current, now))
            *this = {};
        if (!current.who.Valid() || !current.room || current.joined <= 0 || !current.host ||
            !current.guest || current.guest == current.host)
            return false;
        if (!dead && fighting && (!last || clears == initial_clear)) {
            visit = current;
            initial_clear = clears;
            last = now;
        }
        if (last && dead && clears == initial_clear + 1) {
            earned = true;
            return true;
        }
        return false;
    }
};

// Read both key sections, including the one hidden from native inventory
// lookup. Require the own view, a consistent entry count and no summoned
// leftovers. Each entry is {handle, category|goods, quantity, sort}.
constexpr size_t KeyBytes = 64 * 16;
inline std::optional<int> Badges(std::span<const u8> own, std::span<const u8> summoned,
                                 u32 expected, u32 item = BadgeItem) {
    if (own.size() != KeyBytes || summoned.size() != KeyBytes || expected > 64)
        return {};
    u32 used = 0;
    int badges = 0;
    for (size_t offset = 0; offset < KeyBytes; offset += 16) {
        std::array<u32, 3> entry{};
        std::memcpy(entry.data(), summoned.data() + offset, sizeof(entry));
        if (entry[0])
            return {};
        std::memcpy(entry.data(), own.data() + offset, sizeof(entry));
        if (!entry[0])
            continue;
        ++used;
        if (entry[1] == item && (entry[2] != 1 || ++badges > 1))
            return {};
    }
    if (used != expected || (!badges && used == 64))
        return {};
    return badges;
}

// Once reserved, never grant again on ambiguity. A marker alone cannot
// authorize a badge, including after a process restart.
enum class Result { Waiting, Quarantined, Applied };
template <class Ready, class Reserve, class Give, class Verify>
Result Finish(Ready ready, Reserve reserve, Give give, Verify verify) {
    if (!ready())
        return Result::Waiting;
    if (!reserve() || !ready() || !give() || !verify())
        return Result::Quarantined;
    return Result::Applied;
}
} // namespace VR::CoopPickup::Cleric
