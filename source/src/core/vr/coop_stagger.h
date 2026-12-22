// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>

#include "core/vr/coop_difficulty.h"

namespace VR::Coop::Stagger {
using Byte = std::uint8_t;
using Armor = std::int16_t;
using Address = std::uintptr_t;

// These event-mapped NPC_PARAM_ST rows do not consistently carry the reward bit.
constexpr bool LimbBoss(std::uint32_t row) {
    return row == 500241 || row == 502000 || row == 508000 || row == 450000;
}
constexpr bool MappedBoss(std::uint32_t row) {
    return LimbBoss(row) || row == 271000 || row == 272000;
}

constexpr Armor Scale(Armor base, bool boss, unsigned guests,
                      Difficulty preset = Difficulty::Custom) {
    if (base <= 0 || guests > 2)
        return base;
    const auto policy = PolicyFor(preset, guests);
    const int percent = 100 + static_cast<int>((boss ? policy.boss_stagger : policy.enemy_stagger) * guests);
    return static_cast<Armor>(std::min(32767, (base * percent + 50) / 100));
}

// Bloodborne 1.09 NPC_PARAM_ST. Only accept the known long-offset, packed
// layout. No pattern search, code patch, new effects or edits to game files.
constexpr size_t Header = 64, Entry = 24, Row = 388, Limit = 8192;
constexpr size_t Durability = 280, Team = 303, RewardFlags = 329;

template <class T>
T Read(std::span<const Byte> src, size_t at) {
    T v{};
    if (at <= src.size() && sizeof(T) <= src.size() - at)
        std::memcpy(&v, src.data() + at, sizeof(v));
    return v;
}

class Table {
    struct Change {
        std::uint32_t id{};
        Armor base{}, written{};
    };
    struct Snapshot {
        std::array<Change, Limit> original{};
        Address table{};
        size_t rows{};
        unsigned guests{};
        Difficulty preset{};
        size_t witness{}; // Set on the first validated pass, before publishing table.
    };
    // A load may park a modified table and later bring it back. Never follow an
    // old pointer or evict an unrestored baseline. Only the live repository selects
    // a table to write. If every slot is occupied, leave new tables untouched.
    std::array<Snapshot, 4> snapshots{};
    Address current{};

public:
    bool Active() const {
        return std::any_of(snapshots.begin(), snapshots.end(),
                           [](const auto& entry) { return entry.table != 0; });
    }

    // read/write return pinned spans for this call only. Retain identifiers
    // and numbers, never an address to dereference on a later tick.
    template <class ReadRange, class WriteRange>
    bool Tick(Address repo, unsigned count, ReadRange read, WriteRange write,
              Difficulty preset = Difficulty::Custom) {
        // Unsupported rosters must restore any previous party's scaling.
        if (count > 2)
            count = 0;
        if (!count && !Active())
            return false;
        const auto field = [&](Address p, size_t offset) -> Address {
            if (p < 0x10000 || p % 8 || p > UINTPTR_MAX - offset)
                return 0;
            return Read<Address>(read(p + offset, sizeof(Address)), 0);
        };
        const auto resource = field(repo, 0x228);
        if (!resource || !Read<std::uint32_t>(read(repo + 0x220, 4), 0))
            return false;
        const auto address = field(field(resource, 0x70), 0x70);
        if (address < 0x10000 || address % 4)
            return false;
        const auto h = read(address, Header);
        constexpr char type[] = "NPC_PARAM_ST";
        const size_t n = Read<std::uint16_t>(h, 10);
        const size_t start = Header + Entry * n, size = start + n * Row;
        if (h.size() != Header || !n || n > Limit || Read<std::uint16_t>(h, 8) != 5 ||
            std::memcmp(h.data() + 12, type, sizeof(type)) || Read<std::uint64_t>(h, 48) != start ||
            Read<std::uint32_t>(h, 0) != size)
            return false;
        Snapshot* slot = nullptr;
        for (auto& entry : snapshots) {
            if (entry.table == address && entry.rows == n) {
                slot = &entry;
                break;
            }
            if (!entry.table && !slot)
                slot = &entry;
        }
        const bool same = slot && slot->table == address;
        if (current != address)
            current = 0; // A returning table needs a full pass, even after a failed pin.
        if (!slot || (!count && !same))
            return false;
        const auto bytes = write(address, size);
        if (bytes.size() != size)
            return false;
        auto& original = slot->original;
        auto& witness = slot->witness;
        if (current == address && same && slot->guests == count && slot->preset == preset &&
            (witness == Limit ||
             Read<Armor>(bytes, start + witness * Row + Durability) == original[witness].written))
            return true;

        // Validate every offset before the first write, including on restoration.
        for (size_t i = 0; i < n; ++i)
            if (Read<std::uint64_t>(bytes, Header + i * Entry + 8) != start + i * Row)
                return false;
        witness = Limit;
        for (size_t i = 0; i < n; ++i) {
            const size_t row = start + i * Row;
            const auto id = Read<std::uint32_t>(bytes, Header + i * Entry);
            const Armor value = Read<Armor>(bytes, row + Durability);
            auto& change = original[i];
            // Hostile NPC hunters and friendlies may have the boss flag as well.
            if (bytes[row + Team] != 23 || value <= 0) {
                change = {};
                continue;
            }
            if (!same || change.id != id || !change.base)
                change = {id, value, value};
            // Never overwrite an unrelated live edit, even on disconnect.
            if (value != change.written && value != change.base)
                continue;
            const bool boss = (bytes[row + RewardFlags] & 0x10) != 0 ||
                              (preset != Difficulty::Custom && MappedBoss(id));
            const Armor want = Scale(change.base, boss, count, preset);
            if (value != want)
                std::memcpy(bytes.data() + row + Durability, &want, sizeof(want));
            change.written = want;
            if (want != change.base && witness == Limit)
                witness = i;
        }
        slot->guests = count;
        slot->preset = preset;
        slot->table = count ? address : 0;
        slot->rows = n;
        current = slot->table;
        return true;
    }
};
} // namespace VR::Coop::Stagger
