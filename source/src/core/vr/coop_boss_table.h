// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <span>
#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#endif

#include "core/vr/coop_health.h"
#include "core/vr/coop_stagger.h"

namespace VR::Coop::Boss {
using Stagger::Address;
using Stagger::Byte;
using Stagger::Read;
using Int = std::int32_t;

// Return RVAs of the 1.09 part constructor, SetNPCPartHealth and adaptations
// (including their inlined copies). Let the game compute its own part product
// here. Applying the body bonus to it would stack two different HP policies.
constexpr bool IsPartCaller(Address rva) {
    switch (rva) {
    case 0x130e419: case 0x130ec1f: case 0x13338bc: case 0x1333acc:
    case 0x138be00: case 0x13da48c: case 0x13daa8c: case 0x13dab35:
    case 0x13dabad: case 0x17bb891: case 0x17bc8f5: case 0x18ca2d4:
        return true;
    default:
        return false;
    }
}

struct Encounter {
    Int entity, first_part;
    std::array<Int, 5> hp;
};

// CreateNPCPart arguments from events 12414710, 12404810, 12304715 and
// 13404870. Broken parts use a separate sentinel HP and are never candidates.
constexpr std::array<Encounter, 4> Encounters{{
    {2410800, 2410, {20, 120, 300, 200, 200}},
    {2400800, 2400, {80, 150, 150, 200, 200}},
    {2300810, 2300, {130, 150, 150, 200, 200}},
    {3400850, 3450, {60, 150, 150, 250, 250}},
}};

struct Part {
    Int base, maximum, hp, id;
};
static_assert(sizeof(Part) == 16);

// Never race a hit, recovery or part replacement with two separate stores.
// The guest allocates with 8-byte minimum alignment. Skip any record which
// cannot be compared and replaced as a single 16-byte unit.
#if defined(__clang__) && defined(_M_X64)
// Keep the intrinsic in its targeted function even with whole-program
// optimization. Plain x64 clang-cl otherwise emits a libatomic dependency.
[[gnu::target("cx16"), gnu::noinline]]
#endif
inline bool ReplacePart(Byte* address, Part before, Part after) {
    if (reinterpret_cast<Address>(address) % 16)
        return false;
#if defined(_MSC_VER) && defined(_M_X64)
    static const bool supported = [] {
        int cpu[4]{};
        __cpuid(cpu, 1);
        return (cpu[2] & (1 << 13)) != 0;
    }();
    if (!supported)
        return false;
    alignas(16) __int64 expected[2], desired[2];
    std::memcpy(expected, &before, 16);
    std::memcpy(desired, &after, 16);
    return _InterlockedCompareExchange128(reinterpret_cast<volatile __int64*>(address),
                                          desired[1], desired[0], expected) != 0;
#elif defined(__GCC_HAVE_SYNC_COMPARE_AND_SWAP_16)
    using Word = unsigned __int128;
    Word expected, desired;
    std::memcpy(&expected, &before, 16);
    std::memcpy(&desired, &after, 16);
    return __sync_bool_compare_and_swap(reinterpret_cast<Word*>(address), expected, desired);
#else
    return false;
#endif
}

// A part's event HP is multiplied by the owner's world/NG rate, even
// before anyone rings a bell. Only remove a verified native party effect.
// The body scan supplies these values on the same pose tick, never pointers.
struct PartRates {
    struct Entry {
        std::uint32_t handle{};
        float product{}, solo{};
    };
    std::array<Entry, Encounters.size()> entries{};
    size_t count{};

    void Add(std::uint32_t handle, float product, NativePartyHp native) {
        if (count == entries.size() || !handle || handle == UINT32_MAX ||
            native == NativePartyHp::Unknown || !(product > 0.f && product <= 32.f))
            return;
        const float factor = native == NativePartyHp::One ? 1.5f : native == NativePartyHp::Two ? 2.f : 1.f;
        entries[count++] = {handle, product, product / factor};
    }
    Entry Find(Int owner) const {
        for (size_t i = 0; i < count; ++i)
            if (entries[i].handle == static_cast<std::uint32_t>(owner))
                return entries[i];
        return {};
    }
};

struct SavedPart {
    Address address{};
    Int handle{}, native{}, written{};
    float verified_solo{};

    template <class Replace>
    bool Apply(Address at, Int owner, Int base, Part part, unsigned bonus, PartRates::Entry rate,
               Replace replace) {
        if (part.base != base || part.hp <= 0 || part.maximum < 1)
            return false;
        const bool mine = written && at == address && handle == owner;
        const bool ours = mine && part.maximum == written;
        // In battle the game periodically writes its own maximum again. It touches the health of an
        // undamaged part only: a damaged 31/49 returns as 31/44, and 47/49 as 47/44. That health is
        // still a share of our maximum, and stays one when the party changes at the same time.
        // (Health right at the game's maximum: whole, as in a fight begun again.)
        const bool refreshed = mine && !ours && part.hp <= written && part.hp != part.maximum;
        if (part.hp > part.maximum && !refreshed)
            return false;
        if (bonus && !rate.solo)
            return false;
        // The effect list and product can change between their two reads.
        // Until the game supplies a new native part, retain the rate which
        // actually matched this one. Never scale our own edit a second time.
        if (ours)
            rate.solo = verified_solo;
        // The game may update the part before or after the body. Accept
        // only maxima explained by this actor with the game's own co-op
        // rates (none, one guest's, two guests'; it has no more).
        // Test the original product first. Reconstructing it after division
        // can round to the other side of the game's integer truncation.
        const auto matches = [&](float scale) { return part.maximum == static_cast<Int>(base * scale); };
        // (Without a bonus there is no rate: a refreshed part has the game's maximum and only gets its
        // share of it.)
        const bool known = bonus ? matches(rate.product) || matches(rate.solo) || matches(rate.solo * 1.5f) ||
                                       matches(rate.solo * 2.f)
                                 : refreshed;
        if (!ours && !known) {
            *this = {}; // A different owner or native maximum superseded our write.
            return false;
        }
        const Int baseline = ours ? native : part.maximum;
        Part next = part;
        next.maximum = bonus ? static_cast<Int>(base * rate.solo * (100 + bonus) / 100.f) : baseline;
        if (next.maximum < 1)
            return false;
        const Int whole = refreshed ? written : part.maximum;
        // A valid 300 HP part can reach 77,376. Preserve the exact damage fraction
        // without overflowing the intermediate or widening the game's fields.
        if (whole != next.maximum) {
            const auto hp = (std::int64_t{part.hp} * next.maximum + whole / 2) / whole;
            next.hp = static_cast<Int>(std::clamp<std::int64_t>(hp, 1, next.maximum));
        }
        if ((next.maximum != part.maximum || next.hp != part.hp) && !replace(part, next))
            return false;
        *this = bonus ? SavedPart{at, owner, baseline, next.maximum, rate.solo} : SavedPart{};
        return true;
    }
};

class Tuning {
    struct Steering {
        Int npc{};
        std::uint16_t index{};
        std::uint8_t base{}, written{};
    };
    struct TurnTable {
        Address table{};
        size_t count{}, used{};
        bool owned{};
        std::array<Steering, 256> rows{}; // 244 boss rows in 1.09, including dungeon variants
        bool Owned() const { return owned; }
    };
    // Verified native turnVellocity in degrees/s. Dungeon variants share the last six
    // digits. Never infer a baseline from a field already changed by another mod.
    static constexpr unsigned NativeTurn(Int npc) {
        switch (npc % 1000000) {
        case 503110:
            return 10;
        case 251000:
        case 251090:
        case 251096:
        case 503000:
        case 507000:
            return 15;
        case 209090:
        case 501000:
        case 501005:
        case 501006:
        case 501200:
        case 508000:
        case 508006:
        case 508102:
        case 511000:
        case 511006:
        case 511010:
        case 511016:
        case 511102:
            return 30;
        case 450000:
        case 451000:
        case 451001:
        case 451002:
        case 451003:
        case 452000:
        case 452001:
        case 454000:
        case 454100:
        case 500000:
        case 500241:
        case 502000:
        case 504000:
        case 504005:
        case 504006:
        case 504010:
        case 504102:
        case 509000:
        case 509005:
        case 509006:
        case 509010:
        case 509011:
        case 509016:
        case 509102:
        case 510000:
        case 510090:
        case 510095:
        case 510096:
        case 510102:
        case 512000:
        case 512005:
        case 512010:
        case 512011:
        case 512090:
        case 512096:
        case 512102:
        case 514000:
        case 514010:
        case 514020:
        case 514030:
            return 60;
        case 101090:
        case 542000:
            return 90;
        case 232000:
        case 271000:
        case 271005:
        case 271050:
        case 272000:
        case 507100:
        case 507200:
        case 540000:
        case 540090:
        case 540096:
        case 540102:
            return 120;
        case 212700:
        case 212710:
        case 212720:
            return 180;
        default:
            return 0;
        }
    }
    std::array<TurnTable, 4> turns{};
    std::array<SavedPart, Encounters.size() * 5> limbs{};

    template <class Reader>
    static Address Ptr(Reader read, Address parent, size_t offset) {
        if (parent < 0x10000 || parent % 8 || parent > UINTPTR_MAX - offset)
            return 0;
        const auto ptr = Read<Address>(read(parent + offset, sizeof(Address)), 0);
        return ptr >= 0x10000 && !(ptr % 8) ? ptr : 0;
    }

    // NPC_PARAM_ST.turnVellocity (deg/s)
    // controls native steering. No animation, AI script or time-scale edits.
    template <class Reader, class Writer>
    void Turn(Address module, unsigned percent, Reader read, Writer write);

    template <class Reader, class Writer>
    void Parts(Address module, unsigned bonus, const PartRates& rates, Reader read, Writer write);

public:
    // The rows whose turning speed is ours to write (the other enemies': coop_turn.h).
    static constexpr bool TurnsBoss(Int npc) {
        return NativeTurn(npc) != 0;
    }
    bool Active() const {
        for (const auto& t : turns)
            if (t.Owned())
                return true;
        for (const auto& p : limbs)
            if (p.address)
                return true;
        return false;
    }

    template <class Reader, class Writer>
    bool Tick(Address module, DifficultyPolicy policy, const PartRates& rates, Reader read, Writer write) {
        if (module < 0x10000 || module > UINTPTR_MAX - 0x5540348)
            return false;
        const auto agreed = PolicyFor(policy.preset, policy.guests);
        Turn(module, agreed.turning, read, write);
        const unsigned bonus = agreed.limb_hp;
        if (bonus || std::any_of(limbs.begin(), limbs.end(),
                                 [](const auto& limb) { return limb.address; }))
            Parts(module, bonus, rates, read, write);
        return true;
    }
};

template <class Reader, class Writer>
void Tuning::Turn(Address module, unsigned percent, Reader read, Writer write) {
    using namespace Stagger;
    if (percent == 100 && std::none_of(turns.begin(), turns.end(), [](const auto& t) { return t.Owned(); }))
        return;
    const auto repo = Ptr(read, module, 0x5540340);
    const auto resource = Ptr(read, repo, 0x228);
    if (!resource || !Read<std::uint32_t>(read(repo + 0x220, 4), 0))
        return;
    const auto table = Ptr(read, Ptr(read, resource, 0x70), 0x70);
    if (!table)
        return;
    const auto header = read(table, Header);
    const auto n = Read<std::uint16_t>(header, 10);
    const auto start = Header + Entry * n, size = start + Row * n;
    constexpr char name[] = "NPC_PARAM_ST";
    if (header.size() != Header || !n || n > Limit || Read<std::uint16_t>(header, 8) != 5 ||
        std::memcmp(header.data() + 12, name, sizeof(name)) ||
        Read<Address>(header, 48) != start || Read<std::uint32_t>(header, 0) != size ||
        table > UINTPTR_MAX - size)
        return;
    TurnTable* slot = nullptr;
    for (auto& t : turns) {
        if (t.table == table && t.count == n) {
            slot = &t;
            break;
        }
        if (!t.Owned() && !slot)
            slot = &t;
    }
    if (!slot || (!slot->Owned() && percent == 100))
        return;
    // One borrowed span, no table copy or per-row address translation. Revalidate
    // cached identities on each pass. A load can refill the very same allocation.
    const auto bytes = read(table, size);
    if (bytes.size() != size)
        return;
    if (slot->table != table || slot->count != n) {
        TurnTable fresh{table, n};
        for (size_t i = 0; i < n; ++i) {
            const auto key = Header + i * Entry, off = start + i * Row;
            if (Read<Address>(bytes, key + 8) != off)
                return;
            if (bytes[off + 302] != 1 || bytes[off + Team] != 23)
                continue;
            const auto npc = Read<Int>(bytes, key);
            if (npc <= 0)
                continue;
            if (const auto base = NativeTurn(npc)) {
                if (fresh.used == fresh.rows.size())
                    return;
                fresh.rows[fresh.used++] = {npc, static_cast<std::uint16_t>(i),
                                            static_cast<std::uint8_t>(base)};
            }
        }
        *slot = fresh;
    }
    const auto rows = std::span(slot->rows).first(slot->used);
    for (const auto& r : rows) {
        const auto key = Header + r.index * Entry, off = start + r.index * Row;
        if (Read<Int>(bytes, key) != r.npc || Read<Address>(bytes, key + 8) != off ||
            bytes[off + 302] != 1 || bytes[off + Team] != 23 ||
            ((r.npc == 271000 || r.npc == 272000) &&
             (Read<Int>(bytes, off) != r.npc / 10 || Read<Int>(bytes, off + 4) != r.npc ||
              Read<Int>(bytes, off + 8) != r.npc))) {
            if (!slot->Owned())
                *slot = {};
            return;
        }
    }
    slot->owned = false;
    for (auto& r : rows) {
        const auto off = start + r.index * Row + 12;
        auto current = Read<float>(bytes, off);
        if (current != r.base && (!r.written || current != r.base * r.written / 100.f)) {
            r.written = 0;
            continue;
        }
        const float wanted = r.base * percent / 100.f;
        if (current != wanted) {
            const auto field = write(table + off, sizeof(float));
            if (field.size() != sizeof(float) ||
                !std::atomic_ref(*reinterpret_cast<float*>(field.data()))
                     .compare_exchange_strong(current, wanted)) {
                slot->owned |= r.written != 0;
                continue;
            }
        }
        r.written = percent == 100 ? 0 : static_cast<std::uint8_t>(percent);
        slot->owned |= r.written != 0;
    }
    if (percent == 100 && !slot->Owned())
        *slot = {};
}

template <class Reader, class Writer>
void Tuning::Parts(Address module, unsigned bonus, const PartRates& rates, Reader read, Writer write) {
    // 1.09 EMEVD 2004[53] at 17bc868..17bc927 walks the 40 slots. The
    // constructor at 130e31c stores base/max/current, part ID and owner.
    // Check both code sites independently of the existing body HP gate.
    constexpr Byte lookup[] = {0x48, 0x8d, 0x1d, 0x99, 0xe8, 0xd7, 0x03, 0x48, 0x8b, 0x03};
    constexpr Byte layout[] = {0x89, 0x33, 0x89, 0x73, 0x04, 0x89, 0x73, 0x08,
                               0x89, 0x53, 0x0c, 0x44, 0x89, 0x73, 0x10};
    const auto matches = [&](size_t rva, const auto& signature) {
        const auto bytes = read(module + rva, sizeof(signature));
        return bytes.size() == sizeof(signature) &&
               !std::memcmp(bytes.data(), signature, sizeof(signature));
    };
    if (!matches(0x17bc868, lookup) || !matches(0x130e31c, layout))
        return;
    const auto manager = Ptr(read, Ptr(read, module, 0x553b108), 0x20);
    if (!manager)
        return;
    constexpr size_t slots = 40, length = 0x124;
    const auto list = read(manager, (slots + 1) * sizeof(Address));
    if (list.size() != (slots + 1) * sizeof(Address))
        return;
    std::array<bool, Encounters.size() * 5> seen{};
    bool complete = true;
    for (size_t s = 1; s <= slots; ++s) {
        const Address ptr = Read<Address>(list, s * 8);
        if (!ptr)
            continue;
        if (ptr % 8 || ptr < 0x10000 || ptr > UINTPTR_MAX - length) {
            complete = false;
            continue;
        }
        const auto record = read(ptr, length);
        if (record.size() != length) {
            complete = false;
            continue;
        }
        const auto part = Read<Part>(record, 0);
        const auto owner = Read<Int>(record, 0x10), id = part.id;
        for (size_t b = 0; b < Encounters.size(); ++b) {
            const auto& boss = Encounters[b];
            if (owner != boss.entity || id < boss.first_part || id >= boss.first_part + 5)
                continue;
            const size_t i = id - boss.first_part, key = b * 5 + i;
            if (seen[key])
                break;
            seen[key] = true;
            auto& saved = limbs[key];
            const auto handle = Read<Int>(record, 0x14);
            if (part.base != boss.hp[i] || part.hp <= 0) {
                saved = {}; // Recovery creates a new part.
                break;
            }
            const auto eligible = [&] {
                return record[0x120] == i + 1 && !record[0x115] && !record[0x116] && !record[0x121];
            };
            if (!handle || handle == -1 || !eligible() || (!bonus && !saved.address))
                break;
            // Only ask for write access when the maximum actually changes.
            // The CAS compares the pre-pin ID, base, maximum and current HP.
            const auto rate = rates.Find(handle);
            saved.Apply(ptr, handle, boss.hp[i], part, bonus, rate, [&](Part before, Part after) {
                const auto bytes = write(ptr, sizeof(Part));
                return bytes.size() == sizeof(Part) && Read<Address>(list, s * 8) == ptr &&
                       Read<Int>(record, 0x10) == owner && Read<Int>(record, 0x14) == handle &&
                       eligible() && ReplacePart(bytes.data(), before, after);
            });
            break;
        }
    }
    if (complete)
        for (size_t i = 0; i < limbs.size(); ++i)
            if (!seen[i])
                limbs[i] = {};
}

} // namespace VR::Coop::Boss
