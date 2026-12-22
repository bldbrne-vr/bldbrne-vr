// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include "common/types.h"

namespace VR::FlatAssist {
enum class Result;
}

// Bloodborne (v1.09 eboot) instant Blood Vial injection.
//
// Hooks PlayerIns::Update once per character update. For the main player it takes a pending
// VR::RequestInject() and calls the game's own PlayerIns::UseGoods(1000), the function the
// vial animation's event runs, so the heal (rune modifiers, rally trimming), the consume and
// the HUD update are exactly vanilla, just without the animation. Every site and called
// function is signature-checked; on any mismatch nothing is patched and a stab is refused
// (never the game's animated vial in its place; inject=0 makes X the game's vial button).
//
// The same hook drives the cinematic flat mode (core/vr/bloodborne_cinematic.h), the dodge
// signals and the in-game menu detection (core/vr/bloodborne_menu.h), so it is installed when any
// of them is on (vr.ini inject, cinematic, dodge_camera, menu_mode) and its own checks pass.
namespace VR::Bloodborne {

// Called from OnEbootLoaded (VR enabled only).
void InstallPlayerHook(VAddr base, u64 size);

// Both donation paths require the native vial count, use and consumption sites.
[[nodiscard]] bool RefundPartnerVial(u8* base, u8* player);
[[nodiscard]] bool VialGiftSupported(const u8* base, u64 size);
// Flat co-op calls the same checked gift path on the game thread without a VR player hook.
[[nodiscard]] FlatAssist::Result GiveFlatVial(u8* base, u8* player, u64 token);

// The game's own item use for `goods` on the main player, now (PlayerIns::UseGoods: the item's
// effect if it has one, then one taken out of the inventory if its row says it is consumed).
// False: not called (the function not matched, not the player's own, an item use under way), or
// the game refused. The main player's update only.
[[nodiscard]] bool UseGoodsNow(u8* player, s32 goods);

// The instant injection is installed (it may still disable itself later).
[[nodiscard]] bool IsHealInstalled();

// The game takes no items from `player` now (its state info 154, the Blood Vial's own refusal);
// the main player's update (site A) only.
[[nodiscard]] bool ItemUseForbidden(const u8* player);

// The player update hook is installed (the menu detection samples in it).
[[nodiscard]] bool IsPlayerHookInstalled();

// The Blood Vials carried, as the last main-player update read them (vial_inject_drain only); -1
// when unknown (the drain off, no instant injection).
[[nodiscard]] s32 CarriedBloodVials();

} // namespace VR::Bloodborne
