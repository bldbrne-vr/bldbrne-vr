// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cstring>
#include <optional>

#include "core/vr/coop_vial.h"

namespace VR::CoopPickup {
using Position = std::array<float, 3>;
constexpr u32 Central = 0x18010000; // m24_01, all three map variants
constexpr s64 Second = 1'000'000'000;

struct Treasure {
    u32 lot, goods;
    s32 quantity, capacity;
    Position pos;
    u32 map; // high two bytes of the loaded map ID

    constexpr u32 Flag() const { return 50'000'000 + lot; }
    constexpr u32 Item() const { return 0x40000000 | goods; }
    bool Fits(s32 count) const { return count >= 0 && count <= capacity - quantity; }
    bool Near(const Position& p, float range) const {
        const float dx = p[0] - pos[0], dy = p[1] - pos[1], dz = p[2] - pos[2];
        return dx * dx + dy * dy + dz * dz <= range * range;
    }
    bool Matches(u32 current_map, s32 handle, u16 flags, u32 flag, s32 slots, u32 item,
                 s32 amount, const Position& at) const {
        return current_map == map && (handle & 15) == 3 && (flags & 0x40) && flag == Flag() &&
               slots == 1 && item == Item() && amount == quantity && Near(at, 2.5f);
    }
    bool Confirmed(s32 before, s32 after, bool removed, std::optional<bool> collected) const {
        return Fits(before) && after == before + quantity && removed && collected == true;
    }
    // The host's own pickup decides the partner's share, not the host's room for it: with a
    // nearly full stack the game sends the rest to storage, so the inventory may gain anything
    // from none to all of the lot. The removed entry and the newly set flag prove the pickup.
    bool HostConfirmed(s32 before, s32 after, bool removed, std::optional<bool> collected) const {
        if (Fits(before))
            return Confirmed(before, after, removed, collected);
        return before >= 0 && after >= before && after <= before + quantity && removed &&
               collected == true;
    }
};

} // namespace VR::CoopPickup

#include "core/vr/coop_pickup_catalog.h"

namespace VR::CoopPickup {
static_assert([] {
    u32 previous = 0;
    for (const auto& t : Catalog) {
        if (t.Flag() <= previous || !t.map || (t.map & 0xffff) || t.quantity <= 0 ||
            t.quantity > t.capacity || t.capacity > 99 || !t.goods || t.goods >= 0x40000000)
            return false;
        previous = t.Flag();
    }
    return true;
}(), "Only sorted, unique, map-bound goods with known stack sizes");

constexpr const Treasure* Find(u32 flag) {
    const auto i = std::lower_bound(Catalog.begin(), Catalog.end(), flag,
        [](const Treasure& item, u32 value) { return item.Flag() < value; });
    return i != Catalog.end() && i->Flag() == flag ? &*i : nullptr;
}

// No item ID, amount, handle or position comes from a peer. A guest announces
// its own admission stamp, which the host echoes in that guest's receipt.
using Wire = std::array<u8, 28>;
struct Message {
    u64 room{};
    u16 sender{}, recipient{};
    u32 flag{}; // zero is the guest's opt-in
    s64 admission{};

    Wire Encode() const {
        Wire b{'B', 'X', 'I', 1};
        std::memcpy(b.data() + 4, &room, 8);
        std::memcpy(b.data() + 12, &sender, 2);
        std::memcpy(b.data() + 14, &recipient, 2);
        std::memcpy(b.data() + 16, &flag, 4);
        std::memcpy(b.data() + 20, &admission, 8);
        return b;
    }

    bool ForUs(const CoopVial::Peer& p, u16 owner) const {
        return owner && p.room && room == p.room && sender == p.member && recipient == p.self &&
               (flag ? sender == owner && admission == p.joined : recipient == owner);
    }
};
inline std::optional<Message> Decode(const u8* data, size_t size) {
    if (!data || size != Wire{}.size() || std::memcmp(data, "BXI\1", 4))
        return {};
    Message m{};
    std::memcpy(&m.room, data + 4, 8);
    std::memcpy(&m.sender, data + 12, 2);
    std::memcpy(&m.recipient, data + 14, 2);
    std::memcpy(&m.flag, data + 16, 4);
    std::memcpy(&m.admission, data + 20, 8);
    if (!m.room || !m.sender || !m.recipient || m.sender == m.recipient || m.admission <= 0 ||
        (m.flag && !Find(m.flag)))
        return {};
    return m;
}

struct Character {
    const void* inventory{};
    s32 slot{-1};
    u32 login{};
    u64 mount{}; // zero outside a prepared trial
    bool SameHunter(const Character& other) const {
        return Valid() && other.Valid() && slot == other.slot && login == other.login &&
               mount == other.mount;
    }
    bool operator==(const Character&) const = default;
    bool Valid() const { return inventory && slot >= 0 && slot <= 9; }
};

// Only valid during one local list walk. Two entries for one flag
// disqualify that claim regardless of order, even if one is unpickable.
template <size_t N>
class LocalEntries {
    std::array<const u8*, N> entries{};
    std::bitset<N> seen{};

public:
    void Record(size_t i, const u8* entry) {
        if (i < N) {
            entries[i] = seen[i] ? nullptr : entry;
            seen.set(i);
        }
    }
    const u8* Unique(size_t i) const {
        return i < N ? entries[i] : nullptr;
    }
};

// Tied to one running character, never written to disk. Only the game's own
// pickup flag decides whether this treasure still exists in this playthrough.
class Claims {
public:
    bool Remember(const Character& who, u32 map, u32 flag, const Position& pos, std::optional<bool> taken) {
        const auto* t = Find(flag);
        if (!t || t->map != map || !who.Valid() || taken != false || !t->Near(pos, 24.f))
            return false;
        const size_t i = t - Catalog.data();
        if (attempted[who.slot][i] || pending[i] || (Any() && character != who))
            return false;
        character = who;
        pending[i] = true;
        return true;
    }
    // A load can replace the inventory allocation. Rebind only within
    // one login and save slot. Take still needs this exact live inventory.
    void Check(const Character& who) {
        if (character.SameHunter(who))
            character = who;
        else
            pending.reset();
    }
    bool Any() const {
        return pending.any();
    }
    // A manual request can precede the host's receipt. It owns this hunter's
    // attempt even when the online response is still in flight.
    void Retire(const Character& who, size_t i) {
        if (!who.Valid() || i >= Catalog.size())
            return;
        if (character.slot == who.slot)
            pending.reset(i);
        attempted[who.slot].set(i);
    }
    bool Waiting(size_t i) const { return i < pending.size() && pending[i]; }
    // An already collected treasure disappears from the live drop list.
    // Only resolve flags for the hunter's current map, never a neighbouring block.
    template <class Lookup>
    bool Reconcile(u32 map, Lookup read_flag) {
        bool ready = false;
        for (size_t i = 0; i < Catalog.size(); ++i) {
            if (!pending[i] || Catalog[i].map != map)
                continue;
            const auto taken = read_flag(Catalog[i].Flag());
            if (taken == true)
                pending.reset(i);
            else if (taken == false)
                ready = true;
        }
        return ready;
    }
    // Mark spent BEFORE the only native call. Ambiguous results are never retried.
    bool Take(const Character& who, u32 map, size_t i, bool home, bool local_entry, s32 count,
              std::optional<bool> taken) {
        if (!Waiting(i) || Catalog[i].map != map || who != character || !home)
            return false;
        if (taken == true)
            pending[i] = false;
        if (taken != false || !local_entry || !Catalog[i].Fits(count))
            return false;
        pending[i] = false;
        attempted[who.slot][i] = true;
        return true;
    }
    // After a verified native pickup the game's own flag guards duplicates.
    // Unlike a process-wide slot number, that flag resets with a new playthrough.
    // An uncertain native call stays blocked, even if another receipt arrives.
    void Confirm(const Character& who, size_t i) {
        if (who.Valid() && who == character && i < Catalog.size())
            attempted[who.slot].reset(i);
    }
private:
    Character character{};
    std::bitset<Catalog.size()> pending{};
    std::array<std::bitset<Catalog.size()>, 10> attempted{};
};
} // namespace VR::CoopPickup
