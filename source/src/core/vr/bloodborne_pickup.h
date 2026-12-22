// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <cstddef>
#include <optional>

#include "common/types.h"

// Bloodborne (v1.09 eboot) instant item pickups in VR (vr.ini pickup_instant, default 1; env
// VR_PICKUP_INSTANT overrides it): picking up an item (Cross / B on "Pick Up Item", "Search
// Corpse", "Search Body") in first-person VR grants it at once, with the game's own "picked up X"
// pop-up and sound, and without the pickup animation (so no crouch, no cinematic flat period, and
// the hunter keeps his arms and his movement).
//
// The item checker (0x12FD880, once per frame) asks ActionButtonMan::Check for each of its three
// prompt kinds; when Cross is accepted it calls ItemDropMan::PickUp (0x17D8570: the glow removed,
// its event flag set, the whole lot added through the inventory or sent to storage when full, the
// pop-up and the sound) and THEN pushes the event (0x0C, 4010, n) through 0x132E960 (0x132EAD0
// with the treasure's own animation) whose handlers OnEvent_4010_1 / _2 / _1001_PlayAnim /
// _1002_ForcePlayAnim play the crouch (101140). The three call sites (PickUp + the event push) are
// patched: the stub calls PickUp exactly as before and leaves the event out while the gate
// (core/vr/pickup_gate.h) says so; otherwise it pushes it as the game does. Every pickup is
// logged ("VR pickup: ..."): the lot, the inventory counts before and after, the glow removed, and
// instant or why the animation played. Signature-checked; a mismatch leaves the game's own pickup.
//
// vr.ini pickup_reach (default 1.1, the tester's 2026-10-26 "+10%"): the prompt reaches that much
// further from an item on the ground. At the checker's entry, twice a second, the radius of the
// ActionButtonParam rows items use (4000 world items, 4100 / 4110 enemy drops, 4200 / 4300 the
// treasure without a row of its own, each treasure's own) is scaled once in place (cylinder rows
// only; logged "VR pickup: reach row ...").
//
// VR_PICKUP_SCAN=1 (tests only): also logs the active item glows near the hunter (the checker's
// own lists, read on its thread) when they change, to find items to test with.
namespace VR::Bloodborne {

// OnEbootLoaded (VR, or opt-in shared items on flat): checks and patches.
void InstallPickup(VAddr base, u64 size);

// Receive thread queues a bounded notice. Only the native item checker can act on it.
bool SharedPickupPacket(u32 addr, u16 port, const u8* data, std::size_t size);

// Private copied-save trial. Initialize after native/soft-save recovery.
bool PickupTrialActive();

// Read-only seamless state for the item checker and the main-thread boss trial.
enum class PickupWorld { Unknown, Host, Guest, Home };
PickupWorld SharedPickupWorld(u64 room, bool personal_treasure = false);
struct KeyFight {
    u64 clears{};
    bool fighting{}, defeated{};
    u32 event{};
};
std::optional<KeyFight> GuestKeyFight(u64 room, u32 watching);
u8* GuestTreasureBlock(u32 flag);
bool ReturningToTitle();
std::optional<bool> SharedPickupFlag(u32 flag);
std::optional<bool> EquipmentPickupFlag(u32 map, u32 flag);
const u8* SharedPickupBlock(u32 flag);

// Pickups granted without the animation this session (logs, tests).
[[nodiscard]] u32 InstantPickups();

} // namespace VR::Bloodborne
