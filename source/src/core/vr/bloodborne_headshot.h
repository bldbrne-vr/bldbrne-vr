// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include <array>
#include "common/types.h"
namespace VR::Bloodborne {
// Checks retail hit-part layout; piggybacks on the existing final-damage hook.
bool HeadshotsWanted();
void InitHeadshots(VAddr base, u64 size);
// Called once for a confirmed player hit AFTER the existing offhand multiplier.
// Resolves the target's collision bone; only left-hand firearm head hits get the bonus.
// bullet_head is empty unless a direct bullet hit a verified head. Reuse the bone lookup.
float GunHeadshotDamage(const u8* result, const u8* target, float damage,
                        std::array<char, 64>& bullet_head);
// The struck collision body's ragdoll name of a damage result (+0x1B0, fault-safe reads; the
// same verified layout as the headshots'), NUL-terminated into `name`; false when the layout is
// unverified or it cannot be read (Beast Claw dismemberment: core/vr/sever_policy.h SiteOf).
bool HitBodyName(const u8* result, const u8* target, std::array<char, 64>& name);
} // namespace VR::Bloodborne
