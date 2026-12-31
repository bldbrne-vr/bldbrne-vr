// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

namespace VR::Bloodborne {

// Called only after installing the launch hook (after relocation in flat mode),
// before guest execution. Without both game calls the original effects must stay.
void PrepareFlameEffects(bool can_send);

} // namespace VR::Bloodborne
