// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once

#include "common/types.h"

namespace VR::Bloodborne {
// Installs the 1.09 physical lever adapter (core/vr/lever_models.h) before guest threads start.
// The live physical_levers setting replaces the normal prompt per lever instance: only where
// that object's measured rig binds and a hand can pull it now (core/vr/lever_prompt.h); every
// other action, a listed row on a model without a rig, and every lever while no hand can pull
// (the virtual screen, third person, untracked) keeps its prompt and button.
// VR_LEVER_PROBE=1 adds diagnostics; VR_LEVER_PHYSICAL_TEST=0 disables the adapter.
// VR_LEVER_MOTION_TEST=1 explicitly enables permission-bypassing rehearsal without
// gameplay dispatch. Ordinary launches respect native permissions and dispatch once.
void InstallLeverProbe(VAddr base, u64 size);
} // namespace VR::Bloodborne
