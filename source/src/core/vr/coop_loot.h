// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <cmath>
#include "core/vr/bb_weapons.h"
#include "core/vr/coop_pickup_trial.h"

namespace VR::CoopPickup::Loot {

constexpr bool OrdinaryMap(u32 map) {
    if (map & 0xffff)
        return false;
    const u32 group = (map >> 24) * 10 + ((map >> 16) & 255);
    return ((map >> 16) & 255) < 10 && group >= 220 && group <= 360 && group != 290 &&
           PoolOffset(50'000'000 + group * 10'000) < PoolBytes;
}

constexpr bool EquipmentFlag(u32 map, u32 flag) {
    return OrdinaryMap(map) && !Find(flag) &&
           flag / 10'000 == 5000 + (map >> 24) * 10 + ((map >> 16) & 255) && flag % 10 == 0;
}
inline bool ValidPosition(const Position& pos) {
    for (float x : pos)
        if (!std::isfinite(x) || std::abs(x) > 100'000.f)
            return false;
    return true;
}
inline bool Near(const Position& a, const Position& b, float radius) {
    if (!ValidPosition(a) || !ValidPosition(b))
        return false;
    float distance = 0;
    for (size_t i = 0; i < a.size(); ++i)
        distance += (a[i] - b[i]) * (a[i] - b[i]);
    return distance <= radius * radius;
}

using Pieces = std::array<u32, 6>;
inline bool ValidPieces(const Pieces& items) {
    if (!items.front())
        return false;
    for (size_t i = 0; i < items.size(); ++i) {
        if (!items[i])
            return std::all_of(items.begin() + i, items.end(), [](u32 item) { return !item; });
        const auto id = items[i] & 0x0fffffffu;
        if (!id || id == 0x0fffffffu || items[i] >> 28 > 1)
            return false;
        for (size_t j = 0; j < i; ++j)
            if (items[j] == items[i])
                return false;
    }
    return true;
}

// Only the plain weapon and protector categories. No mixed rewards, runes,
// gems, currency, scripted events or duplicate pieces. The local native
// pickup creates the equipment instances, including every piece in a set.
template <class Lot>
bool Equipment(const Lot& lot, s32 raw_count, s32 handle, u16 flags, u32 event) {
    if (raw_count < 1 || raw_count != lot.count ||
        static_cast<size_t>(raw_count) > lot.item.size() || (handle & 15) != 3 ||
        (flags & 0xc0) != 0x40 || (event && event != UINT32_MAX))
        return false;
    return ValidPieces(lot.item) && lot.item[raw_count - 1] &&
           (static_cast<size_t>(raw_count) == lot.item.size() || !lot.item[raw_count]) &&
           std::all_of(lot.qty.begin(), lot.qty.begin() + raw_count, [](s32 n) { return n == 1; });
}

constexpr size_t NormalSlots = 1984;
// 1.09 constructor 0x1ac5356 stores total, total minus keys, and keys
// separately. Only the second value sizes the normal item allocation.
constexpr bool ValidSection(u32 total, u32 normal, u32 keys) {
    return total <= 65536 && keys < total && normal == total - keys;
}
// Placed Blood Gems occupy one normal slot each. Never let a personal
// pickup overflow into storage, where carried-inventory confirmation cannot see it.
constexpr bool GemLayout(u32 total, u32 normal, u32 keys) {
    return keys == 64 && normal == NormalSlots && ValidSection(total, normal, keys);
}
constexpr bool GemFits(u32 total, u32 normal, u32 keys, u32 used, s32 quantity) {
    return quantity == 1 && GemLayout(total, normal, keys) && used < normal;
}

// Identical gems occupy distinct slots. A single native Find only sees one.
inline s32 CountGems(std::span<const u8> entries, u32 used, u32 gem) {
    if (entries.size() != NormalSlots * 16 || used > NormalSlots || (gem >> 28) != 8)
        return -1;
    u32 occupied = 0;
    s32 matches = 0;
    for (size_t i = 0; i < entries.size(); i += 16) {
        u32 handle{}, item{};
        std::memcpy(&handle, entries.data() + i, 4);
        if (!handle)
            continue;
        ++occupied;
        std::memcpy(&item, entries.data() + i + 4, 4);
        matches += item == gem;
    }
    return occupied == used ? matches : -1;
}

template <class Lot>
bool MissingSet(std::span<const u8> entries, u32 capacity, u32 used, const Lot& lot) {
    if (!capacity || capacity > 65536 || entries.size() != capacity * 16 || lot.count <= 0 ||
        static_cast<size_t>(lot.count) > lot.item.size() || used > capacity)
        return false;
    u32 occupied = 0;
    for (size_t i = 0; i < entries.size(); i += 16) {
        u32 handle{}, item{};
        std::memcpy(&handle, entries.data() + i, 4);
        if (!handle)
            continue;
        ++occupied;
        std::memcpy(&item, entries.data() + i + 4, 4);
        for (s32 k = 0; k < lot.count; ++k) {
            const u32 gear = lot.item[k];
            if (item == gear || (!(gear >> 28) && !(item >> 28) &&
                                 Body::Weapons::FamilyOf(item) == Body::Weapons::FamilyOf(gear)))
                return false;
        }
    }
    return occupied == used;
}

template <class Lot>
bool RoomForSet(std::span<const u8> entries, u32 used, const Lot& lot) {
    return used <= NormalSlots && lot.count > 0 &&
           static_cast<size_t>(lot.count) <= NormalSlots - used &&
           MissingSet(entries, NormalSlots, used, lot);
}

// A client running independent rolls must never also receive a host roll.
// Check both known guest-filter sites. A different mod may bypass either.
constexpr std::array<u8, 23> ClientTest{
    0x83,0xb8,0x24,0x01,0,0,6, 0x0f,0x94,0xc0, 0x41,0x83,0xbf,0x98,0,0,0,0xff,
    0x0f,0x95,0xc1, 0x08,0xc1};
constexpr std::array<u8, 6> ClientBranch{0x0f, 0x84, 0x3a, 0x02, 0x00, 0x00};
constexpr size_t TestRva = 0x17dd17c, BranchRva = 0x17dd764;
inline bool VanillaFilter(const u8* module, u64 size) {
    return module && size >= BranchRva + ClientBranch.size() &&
           !std::memcmp(module + TestRva, ClientTest.data(), ClientTest.size()) &&
           !std::memcmp(module + BranchRva, ClientBranch.data(), ClientBranch.size());
}

// CUSA03173 1.09. The guest-filter input is stored at 0x17dd193.
// (client || restricted) becomes (!client && restricted). Only the visiting
// client bypasses the filter. The host and solo game keep their own rule.
constexpr size_t FilterRva = TestRva;
constexpr auto KeepRoll = [] {
    auto code = ClientTest;
    code[8] = 0x95;  // sete al -> setne al
    code[21] = 0x20; // or cl, al -> and cl, al
    return code;
}();

constexpr bool Repeatable(u32 flag, u32 event) {
    return (!flag || flag == UINT32_MAX) && (!event || event == UINT32_MAX);
}

// CUSA03173 1.09. An unflagged enemy roll can still be a key item
// (lot 50800000, Spark Hunter Badge). Check the resolved contents too.
// This is for native local rolls only, never a network grant.
template <class Lot>
constexpr bool GuestDrop(const Lot& lot, s32 count, u32 flag, u32 event) {
    if (!Repeatable(flag, event) || count <= 0 || count != lot.count ||
        static_cast<size_t>(count) > lot.item.size())
        return false;
    constexpr std::array<u32, 36> goods{
        900, 1000, 1100, 1101, 1110, 1120, 1200, 1210, 1220, 1230, 1240, 1260,
        1270, 1300, 1320, 1330, 1400, 1410, 1500, 1510, 1511, 1512, 1513, 1514,
        1515, 1517, 2030, 2090, 3000, 3010, 3020, 7014, 7050, 7100, 7140, 7150};
    for (s32 i = 0; i < count; ++i) {
        const u32 kind = lot.item[i] >> 28;
        const u32 id = lot.item[i] & 0x0fffffffu;
        if (kind == 8 && id && id != 0x0fffffffu && lot.qty[i] == 1)
            continue;
        if (kind != 4 || lot.qty[i] <= 0 || lot.qty[i] > 99 ||
            !std::binary_search(goods.begin(), goods.end(), id))
            return false;
    }
    return true;
}

// A repeatable enemy drop can only name a locally reviewed supply stack.
// Vials and bullets already roll for guests. Never mirror those or a unique.
constexpr const Treasure* Drop(u32 item, s32 quantity) {
    if (quantity < 1 || quantity > 99 || item == (0x40000000u | 900) ||
        item == (0x40000000u | 1000))
        return nullptr;
    for (const auto& t : Catalog)
        if (t.Item() == item && quantity <= t.quantity && t.capacity > 1)
            return &t;
    return nullptr;
}

// Separate opt-in and framing from BXI. No remotely supplied game addresses,
// object handles, inventory slots or flag writes. Pieces are compared only,
// never passed to native inventory functions or used to construct an item.
using Wire = std::array<u8, 52 + sizeof(Pieces)>;
struct Receipt {
    Message route{}; // flag = zero (hello), equipment flag or supply catalogue reference
    u32 map{}, sequence{};
    s32 quantity{}; // zero for equipment
    Position pos{};
    Pieces pieces{};

    bool Valid() const {
        if (!route.room || !route.sender || !route.recipient || route.sender == route.recipient ||
            route.admission <= 0)
            return false;
        if (!route.flag)
            return !map && !sequence && !quantity && pos == Position{} && pieces == Pieces{};
        if (!OrdinaryMap(map) || !ValidPosition(pos))
            return false;
        if (!sequence)
            return !quantity && EquipmentFlag(map, route.flag) && ValidPieces(pieces);
        const auto* supply = Find(route.flag);
        return pieces == Pieces{} && sequence <= INT32_MAX && supply &&
               Drop(supply->Item(), quantity) == supply;
    }
    Wire Encode() const {
        Wire out{};
        const auto header = route.Encode();
        std::copy(header.begin(), header.end(), out.begin());
        out[2] = 'L';
        std::memcpy(out.data() + 28, &map, 4);
        std::memcpy(out.data() + 32, &sequence, 4);
        std::memcpy(out.data() + 36, &quantity, 4);
        std::memcpy(out.data() + 40, pos.data(), 12);
        std::memcpy(out.data() + 52, pieces.data(), sizeof(pieces));
        return out;
    }
};

inline std::optional<Receipt> Decode(const u8* data, size_t size) {
    if (!data || size != Wire{}.size() || std::memcmp(data, "BXL\1", 4))
        return {};
    Receipt r{};
    std::memcpy(&r.route.room, data + 4, 8);
    std::memcpy(&r.route.sender, data + 12, 2);
    std::memcpy(&r.route.recipient, data + 14, 2);
    std::memcpy(&r.route.flag, data + 16, 4);
    std::memcpy(&r.route.admission, data + 20, 8);
    std::memcpy(&r.map, data + 28, 4);
    std::memcpy(&r.sequence, data + 32, 4);
    std::memcpy(&r.quantity, data + 36, 4);
    std::memcpy(r.pos.data(), data + 40, 12);
    std::memcpy(r.pieces.data(), data + 52, sizeof(r.pieces));
    return r.Valid() ? std::optional{r} : std::nullopt;
}

class Drops {
    CoopVial::Peer owner{};
    CoopVial::History history{};
    s64 window{};
    unsigned grants{};

public:
    // Consume a sequence before any native call. A port change doesn't reset
    // replay protection. Delay, congestion or uncertainty may lose a share.
    bool Take(const Receipt& r, const CoopVial::Peer& from, u16 host, u32 map,
              const Position& guest, s64 now, bool independent = false) {
        if (independent || !r.Valid() || !r.sequence || !r.route.ForUs(from, host) || r.map != map ||
            !Near(r.pos, guest, 24.f) || now <= 0)
            return false;
        // Local admission is monotonic. A reannounced host, port change
        // or migration cannot open a second replay window in the same visit.
        if (owner.joined != from.joined) {
            if (from.joined < owner.joined)
                return false;
            owner = from;
            history = {};
            grants = 0;
            window = now;
        }
        if (owner.room != from.room || owner.self != from.self || owner.member != from.member ||
            !history.Accept(r.sequence))
            return false;
        if (now - window >= Second) {
            window = now;
            grants = 0;
        }
        if (grants >= 6)
            return false;
        ++grants;
        return true;
    }
};

constexpr size_t MaxClaims = 64;
class EquipmentClaims {
    struct Claim {
        u32 flag{};
        Position guest{}, source{};
        Pieces pieces{};
        bool pending{};
    };
    std::array<Claim, MaxClaims> claims{};
    Character owner{};

public:
    void Check(const Character& who) {
        if (!owner.SameHunter(who))
            claims = {};
        owner = who;
    }
    bool Any() const {
        return std::any_of(claims.begin(), claims.end(), [](const auto& c) { return c.pending; });
    }
    size_t PendingIndex(u32 flag) const {
        for (size_t i = 0; i < claims.size() && claims[i].flag; ++i)
            if (claims[i].pending && claims[i].flag == flag)
                return i;
        return claims.size();
    }
    // A manual attempt may precede both the receipt and the next checker
    // tick after a load. Suppress automation, never the manual action.
    void Manual(const Character& who, u32 map, u32 flag) {
        if (!who.Valid() || !EquipmentFlag(map, flag))
            return;
        Check(who);
        for (auto& c : claims) {
            if (!c.flag || c.flag == flag) {
                c = {flag};
                return;
            }
        }
    }
    bool Remember(const Character& who, u32 map, const Receipt& r, const Position& guest) {
        if (!who.Valid() || who != owner || !r.Valid() || !r.route.flag || r.sequence ||
            r.map != map || !Near(r.pos, guest, 24.f))
            return false;
        for (auto& c : claims) {
            if (c.flag == r.route.flag)
                return false;
            if (!c.flag) {
                c = {r.route.flag, guest, r.pos, r.pieces, true};
                return true;
            }
        }
        return false; // never evict a spent claim to make room for a replay
    }
    template <class Lookup>
    bool Reconcile(u32 map, Lookup taken) {
        bool ready = false;
        for (auto& c : claims) {
            if (!c.pending || !EquipmentFlag(map, c.flag))
                continue;
            const auto state = taken(map, c.flag);
            if (state == true)
                c.pending = false;
            if (state == false)
                ready = true;
        }
        return ready;
    }
    bool Matches(const Character& who, u32 map, u32 flag, const Position& local,
                 const Pieces& pieces) const {
        if (owner != who || !who.Valid() || !EquipmentFlag(map, flag))
            return false;
        for (const auto& c : claims)
            if (c.pending && c.flag == flag)
                return c.pieces == pieces && Near(c.source, local, 2.5f) &&
                       Near(c.guest, local, 24.f);
        return false;
    }
    bool Retire(const Character& who, u32 flag) {
        if (!flag || !who.Valid() || owner != who)
            return false;
        for (auto& c : claims)
            if (c.pending && c.flag == flag) {
                c.pending = false;
                return true;
            }
        return false;
    }
};
} // namespace VR::CoopPickup::Loot
