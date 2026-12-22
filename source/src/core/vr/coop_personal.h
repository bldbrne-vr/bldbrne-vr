// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "core/vr/coop_pickup_trial.h"
#include "core/vr/coop_personal_catalog.h"

namespace VR::CoopPickup::Personal {
// Approval is for the entire stack. The carried-only verifier must never
// authorize a partial transfer to the box, even if native capacity is higher.
constexpr bool Fits(s32 held, s32 quantity, s32 cap, s32 native_room) {
    return held >= 0 && quantity > 0 && cap > 0 && held <= cap &&
           quantity <= cap - held && quantity <= native_room;
}

struct SaveRequest {
    Character owner{};
    bool Take(Character current, u32 login, u64 mount, bool title) {
        if (title || login != owner.login || mount != owner.mount) {
            owner = {};
            return false;
        }
        if (!current.Valid())
            return false; // Loading may temporarily remove the player.
        const bool same = owner.SameHunter(current);
        owner = {};
        return same;
    }
};
constexpr const Placement* Lookup(u32 lot) {
    const auto p = std::lower_bound(std::begin(Placements), std::end(Placements), lot,
        [](const Placement& row, u32 id) { return row.lot < id; });
    return p != std::end(Placements) && p->lot == lot ? p : nullptr;
}

constexpr u32 FlagForLot(u32 lot) {
    const auto* p = Lookup(lot);
    return p ? p->flag : 0;
}

static_assert([] {
    u32 previous{};
    for (const auto& row : Placements) {
        if (row.lot <= previous || PoolOffset(row.flag) >= PoolBytes)
            return false;
        previous = row.lot;
    }
    return true;
}());

// The MSB insert payload is copied to entry+0x20. Check that same record
// before insertion and pickup. Chest entities have their own event IDs.
// The game alone decides when to open a lid and activate its contents.
enum class Phase { Insert, Pickup };

struct Record {
    s32 handle;
    u32 event, flag;
    u16 flags;
    s32 param, count;
    u32 source;

    template <class Lot>
    u32 MatchingFlag(const Lot& lot, Phase phase) const {
        const auto* p = Lookup(source);
        // 0x17dcaad sets 0x40 before insertion, even for a chest. The game
        // may clear it afterwards until the lid and selected reward are ready.
        // The guest roll skips the host's flag lookup. 1.09 consequently
        // leaves the native removal flag unset. Never populate it, or native
        // removal could write into the visiting hunter's host overlay.
        if (!p || flag != UINT32_MAX || (handle & 15) != 3 || (flags & 0xc0) != 0x40 ||
            (phase == Phase::Insert && handle != 3) ||
            count <= 0 || count != lot.count || static_cast<size_t>(count) > lot.item.size() ||
            lot.item != p->items || !lot.item[count - 1] ||
            (static_cast<size_t>(count) < lot.item.size() && lot.item[count]))
            return 0;
        if (flags & 0x100) {
            if (param != 7201 && param != 7211 && param != 7221)
                return 0;
        } else if (event && event != UINT32_MAX) {
            return 0;
        }
        return std::all_of(lot.qty.begin(), lot.qty.begin() + count,
                           [&](s32 n) { return n == p->quantity; }) ? p->flag : 0;
    }
};

enum class Action { Check, Collect };

// The read-only host overlay proves separation. Its bits are never consulted
// or changed. Only a confirmed pickup may touch the hunter's own saved pool.
inline bool Apply(std::span<u8> pool, std::span<const u8> overlay, u32 flag, Action action) {
    const auto offset = PoolOffset(flag);
    if (pool.size() != PoolBytes || overlay.size() != 125 || offset >= PoolBytes)
        return false;
    const auto home = reinterpret_cast<uintptr_t>(pool.data());
    const auto away = reinterpret_cast<uintptr_t>(overlay.data());
    if (away >= home ? away - home < pool.size() : home - away < overlay.size())
        return false;
    const auto bit = flag % 1000;
    const u8 mask = static_cast<u8>(0x80u >> (bit % 8));
    std::atomic_ref<u8> saved(pool[offset + bit / 8]);
    if (action == Action::Check)
        return !(saved.load(std::memory_order_relaxed) & mask);
    return action == Action::Collect && !(saved.fetch_or(mask) & mask);
}

// 1.09: request[8] gates only the per-row flag query (0x17cefd4).
// A verified placement has no slot flags, shifted flags or cumulative rows.
// Skip the host lookup solely in this private MSB request, then restore it.
template <class Check, class RollFn>
void RollGuest(u8* request, Check available, RollFn roll) {
    u32 lot;
    std::memcpy(&lot, request, sizeof(lot));
    const auto flag = FlagForLot(lot);
    if (!flag || request[8] != 1 || request[9] || !available(flag))
        return; // empty result initialized by the MSB caller
    const auto original = request[8];
    request[8] = 0;
    roll(request);
    request[8] = original;
}

constexpr size_t SpawnSite = 0x17dc3cf, SpawnSkip = 0x17dd081;
constexpr std::array<u8, 26> SpawnBytes{
    0x83,0xb8,0x24,0x01,0,0,6,0x0f,0x84,0xa5,0x0c,0,0,
    0x83,0xba,0x98,0,0,0,0xff,0x0f,0x85,0x98,0x0c,0,0};
constexpr size_t InsertSite = 0x17dcfee, Insert = 0x17d4fb0;
constexpr std::array<u8, 19> InsertBytes{
    0x48,0x8b,0xbd,0xc0,0xfd,0xff,0xff,0x48,0x8d,0xb5,0x90,0xfe,0xff,0xff,0xe8,0xaf,0x7f,0xff,0xff};
constexpr size_t HandleSite = 0x17d52d2, HandleSkip = 0x17d5301;
// Native enemy list, separate from MSB treasures. The two insert routines
// have identical numbering gates, but different counters and call sites.
constexpr size_t DropSite = 0x17d5642, DropSkip = 0x17d5671;
constexpr size_t DropCall = 0x17ddb8c;
constexpr std::array<u8, 5> DropCallBytes{0xe8,0x8f,0x77,0xff,0xff};
constexpr std::array<u8, 4> DropFrame{0x55,0x48,0x89,0xe5};
constexpr size_t DropInsert = 0x17d5320;
constexpr std::array<u8, 22> HandleBytes{
    0x83,0xb8,0x24,0x01,0,0,6,0x74,0x26,0x41,0x83,0xbf,0x98,0,0,0,0xff,0x48,0x89,0xd8,0x75,0x1c};
constexpr size_t ClearSite = 0x17d5b40;
constexpr std::array<u8, 14> ClearBytes{
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x50};
constexpr size_t FirstSync = 0x17d34a0, NextSync = 0x17d40ab;
constexpr size_t RollSite = 0x17dc7c0, Roll = 0x1a8b080;
constexpr std::array<u8, 15> RollBytes{0x48,0x8d,0xbd,0x40,0xff,0xff,0xff,0xe8,0xb4,0xe8,0x2a,0,0x8b,0x45,0xc0};
constexpr size_t KeySite = 0x1937a8b, Select = 0x1ac5600;
constexpr std::array<u8, 17> KeyBytes{0x48,0x8d,0xbb,0x38,0x03,0,0,0xbe,1,0,0,0,0xe8,0x64,0xdb,0x18,0};
constexpr std::array<u8, 17> SelectBytes{0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x18};
inline bool Compatible(std::span<const u8> code) {
    auto match = [&](size_t at, std::span<const u8> sig) {
        return at <= code.size() && sig.size() <= code.size() - at &&
               std::memcmp(code.data() + at, sig.data(), sig.size()) == 0;
    };
    return match(SpawnSite, SpawnBytes) && match(HandleSite, HandleBytes) &&
           match(InsertSite, InsertBytes) && match(ClearSite, ClearBytes) &&
           match(FirstSync, std::array<u8, 5>{0xe8,0x9b,0x26,0,0}) &&
           match(NextSync, std::array<u8, 5>{0xe8,0x90,0x1a,0,0}) &&
           match(0x17cefd4, std::array<u8, 11>{0x41,0x80,0x7d,8,0,0x0f,0x84,0x31,1,0,0}) &&
           match(0x17dcf58, std::array<u8, 12>{0x8b,0x8d,0x9c,0xfd,0xff,0xff,0x89,0x8d,0x2c,0xff,0xff,0xff}) &&
           match(RollSite, RollBytes) && match(KeySite, KeyBytes) && match(Select, SelectBytes);
}
} // namespace VR::CoopPickup::Personal
