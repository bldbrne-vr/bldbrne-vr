// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <span>

#include "core/vr/coop_boss_table.h"

// Co-op: how fast ordinary enemies turn. The game reads an enemy's speed (NPC_PARAM_ST.turnVellocity,
// degrees a second) once, when it gives him his controller (0x151db9e), and turns him by the
// controller's own copy every frame (0x150e690). So the copy is what changes: it holds for enemies
// already here, and one that wakes later begins with the game's number. The parameter row is never
// written for them, so the game's number is always at hand. Bosses: coop_boss_table.h.
namespace VR::Coop::Turn {

// The Bloodborne 1.09 layout, read off a running game (2026-12-24).
constexpr std::size_t Controller = 0x58; // the enemy -> his controller, once he is awake
constexpr std::size_t NpcParam = 0x3C8;  // the enemy -> {row id, row}
constexpr std::size_t ParamRow = 0x08;
constexpr std::size_t ControllerParam = 0x2A0; // the controller -> the same {row id, row}
constexpr std::size_t ControllerTurn = 0x2B0;  // the controller -> its turning
constexpr std::size_t Speed = 0x40;            // degrees a second
constexpr std::size_t RowSpeed = 12;
constexpr std::uint64_t ControllerVtable = 0x536FE80, TurnVtable = 0x53260E0;
// mov rax,[r14+2a0] ... vmovss xmm0,[rcx+c]; mov rax,[r14+2b0]; vmovss [rax+40],xmm0
constexpr std::uint64_t CopyRva = 0x151DB89, UseRva = 0x150E7B8, ParamRva = 0x18E8DA0;
constexpr std::array<std::uint8_t, 38> CopySig = {
    0x49, 0x8B, 0x86, 0xA0, 0x02, 0x00, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x4D, 0x48, 0x8B, 0x48, 0x08, 0x48, 0x85, 0xC9,
    0x74, 0x23, 0xC5, 0xFA, 0x10, 0x41, 0x0C, 0x49, 0x8B, 0x86, 0xB0, 0x02, 0x00, 0x00, 0xC5, 0xFA, 0x11, 0x40, 0x40};
constexpr std::array<std::uint8_t, 7> UseSig = {0xC4, 0xC1, 0x7A, 0x10, 0x44, 0x24, 0x40}; // vmovss xmm0,[r12+40]
constexpr std::array<std::uint8_t, 8> ParamSig = {0x48, 0x8B, 0x87, 0xC8, 0x03, 0x00, 0x00, 0xC3};

inline bool Verified(const std::uint8_t* module, std::uint64_t size) {
    const auto matches = [&](std::uint64_t rva, const auto& sig) {
        return size > rva + sig.size() && !std::memcmp(module + rva, sig.data(), sig.size());
    };
    return module && matches(CopyRva, CopySig) && matches(UseRva, UseSig) && matches(ParamRva, ParamSig);
}

constexpr float At(float native, unsigned percent) {
    return percent == 100 ? native : native * static_cast<float>(percent) / 100.f;
}
/// The speed he should turn at. Nothing: he does not turn, or his speed is neither the game's nor one
/// of ours (another mod's, or an event's).
inline std::optional<float> Plan(float native, float live, unsigned percent) {
    if (!(native > 0.f && native < 10000.f))
        return std::nullopt;
    const auto ours = [&](const Tempo::Preset& preset) {
        return std::any_of(std::begin(preset.turn), std::end(preset.turn),
                           [&](unsigned p) { return live == At(native, p); });
    };
    if (live != native && std::none_of(std::begin(Tempo::presets), std::end(Tempo::presets), ours))
        return std::nullopt;
    return At(native, percent);
}

// Only spend the short cleanup window on scans of a loaded world. No guest
// addresses survive a scan. Like HP, allow a few seconds for late controllers.
struct Restoration {
    unsigned remaining{};
    bool Needed(unsigned percent) const { return percent != 100 || remaining; }
    void Finish(unsigned percent, bool scanned, int written) {
        if (percent != 100) {
            if (written || remaining)
                remaining = 6;
        } else if (scanned && remaining) {
            --remaining;
        }
    }
};

using Stagger::Address;
using Stagger::Read;
using Bytes = std::span<const std::uint8_t>;

// The caller holds a single nonblocking guest mapping pin. Each object must
// cover its last field, including the entire entry array before walking it.
template <class Reader>
Bytes Object(Reader& read, Address at, std::size_t size, unsigned alignment = 8) {
    if (at < 0x10000 || at % alignment || at > UINTPTR_MAX - size)
        return {};
    const auto bytes = read(at, size);
    return bytes.size() == size ? bytes : Bytes{};
}

struct Counts {
    int awake{}, written{}, other{};
};

template <class Reader, class Writer>
bool Scan(Address module, Address world_slot, Address enemy_vtable, unsigned percent,
          Counts& counts, Reader read, Writer write) {
    const auto root = Object(read, world_slot, sizeof(Address));
    const Address world = Read<Address>(root, 0);
    const auto mgr = Object(read, world, 0x850 + 64 * 8);
    const Address blocks = Read<Address>(mgr, 8);
    const auto info = Object(read, blocks, 0x1c);
    const auto n = Read<std::int32_t>(info, 0x18);
    if (info.empty() || n < 0 || n > 62)
        return false;
    bool populated = false;
    for (int block = 0; block < n + 2; ++block) {
        const auto offset = 0x850 + block * 8;
        const Address set = Read<Address>(mgr, offset);
        const auto list = Object(read, set, 16);
        const auto count = Read<std::int32_t>(list, 0);
        if (count <= 0 || count > 0x4000)
            continue;
        const Address entries = Read<Address>(list, 8);
        const auto slots = Object(read, entries, 0x38 * count);
        if (slots.empty())
            continue;
        populated = true;
        for (int slot = 0; slot < count; ++slot) {
            const Address actor = Read<Address>(slots, 0x38 * slot);
            const auto chr = Object(read, actor, NpcParam + 8);
            if (Read<Address>(chr, 0) != enemy_vtable)
                continue;
            const auto handle = Read<std::uint32_t>(chr, 8);
            const auto id = Read<std::int32_t>(chr, 0x70);
            if (Boss::Tuning::TurnsBoss(id))
                continue;
            const Address param = Read<Address>(chr, NpcParam);
            const Address controller = Read<Address>(chr, Controller);
            const auto ai = Object(read, controller, ControllerTurn + 8);
            if (!param || Read<Address>(ai, 0) != module + ControllerVtable ||
                Read<Address>(ai, ControllerParam) != param)
                continue;
            const Address turn = Read<Address>(ai, ControllerTurn);
            const auto steering = Object(read, turn, Speed + sizeof(float));
            if (Read<Address>(steering, 0) != module + TurnVtable)
                continue;
            const auto npc = Object(read, param, ParamRow + 8);
            const Address row = Read<Address>(npc, ParamRow);
            const auto data = Object(read, row, Stagger::Team + 1, 4);
            if (Read<std::uint8_t>(data, Stagger::Team) != 23)
                continue;
            ++counts.awake;
            const float native = Read<float>(data, RowSpeed);
            const auto field = write(turn + Speed, sizeof(float));
            if (field.size() != sizeof(float) ||
                reinterpret_cast<Address>(field.data()) % std::atomic_ref<float>::required_alignment)
                continue;
            const std::atomic_ref speed(*reinterpret_cast<float*>(field.data()));
            float live = speed.load(std::memory_order_relaxed);
            if (live == At(native, percent))
                continue;
            const auto want = Plan(native, live, percent);
            if (!want) {
                ++counts.other;
                continue;
            }
            // Recheck ownership after getting write access. A pin keeps memory
            // mapped, but the game can still replace an actor or its controller.
            if (Read<Address>(root, 0) != world || Read<Address>(mgr, 8) != blocks ||
                Read<Address>(mgr, offset) != set || Read<std::int32_t>(info, 0x18) != n ||
                Read<Address>(list, 8) != entries || Read<std::int32_t>(list, 0) != count ||
                Read<Address>(slots, 0x38 * slot) != actor || Read<Address>(chr, 0) != enemy_vtable ||
                Read<std::uint32_t>(chr, 8) != handle || Read<std::int32_t>(chr, 0x70) != id ||
                Read<Address>(chr, Controller) != controller || Read<Address>(chr, NpcParam) != param ||
                Read<Address>(ai, 0) != module + ControllerVtable || Read<Address>(ai, ControllerParam) != param ||
                Read<Address>(ai, ControllerTurn) != turn || Read<Address>(steering, 0) != module + TurnVtable ||
                Read<Address>(npc, ParamRow) != row || Read<float>(data, RowSpeed) != native ||
                Read<std::uint8_t>(data, Stagger::Team) != 23)
                continue;
            if (speed.compare_exchange_strong(live, *want, std::memory_order_relaxed))
                ++counts.written;
        }
    }
    return populated && Read<Address>(root, 0) == world && Read<Address>(mgr, 8) == blocks;
}

} // namespace VR::Coop::Turn
