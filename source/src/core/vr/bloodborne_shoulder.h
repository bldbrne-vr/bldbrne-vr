// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include "common/types.h"
namespace VR::Bloodborne {
void InstallShoulderEquipment(VAddr address, u64 size);
bool RequestShoulderEquipment(unsigned side, bool unarmed);
// The shoulder tap: the hand's other weapon slot selected in the equipment update (as the
// equipment menu does: no switch clip, the hunter stays yours). False when it cannot (the other
// slot holds no weapon, the hook is not in, VR_SHOULDER_NATIVE_CYCLE=0): press the D-pad then.
bool RequestShoulderCycle(unsigned side);
bool ShoulderUnarmed(unsigned side);
int ShoulderRestoreSlot(unsigned side);
void CancelShoulderEquipmentRequests();
// (Tests: VR_UNARMED_TEST's bits 2 and 3.) The shoulder forgets the weapon it put away, which
// leaves that hand on the game's own empty slot: bare fists with nothing remembered, what a tap to
// a slot with nothing in it gives. The weapon stays in the inventory, unequipped. False when the
// hand is not unarmed by the shoulder.
bool ForgetShoulderEquipment(unsigned side);
} // namespace VR::Bloodborne
