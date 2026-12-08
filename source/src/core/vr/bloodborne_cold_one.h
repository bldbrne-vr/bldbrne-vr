// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include "common/types.h"

namespace VR::Bloodborne {

// The Great Cold One's hiding place (core/vr/cold_one.h): its urn's place, read once from the
// player's own map file (with the game's data, at the eboot's load).
void ColdOneEbootLoaded();

// The main player's update (with the kit's, core/vr/bloodborne_givekit.cpp): in Cathedral Ward,
// near the chapel, ten times a second: is its urn whole or smashed (one sweep of the game's
// collision world), and so whether the bottle shows. Elsewhere: two compares.
void ColdOneTick(u8* module, u8* player);

} // namespace VR::Bloodborne
