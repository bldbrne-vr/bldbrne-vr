// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include "common/types.h"

namespace VR::Bloodborne::Occlusion {

/// Bloodborne 1.09: the game's check of its hidden scenery asks HiddenScenery::answers
/// (core/vr/hidden_scenery.h). Another version of the game: nothing is changed.
void Install(VAddr base, u64 size);

} // namespace VR::Bloodborne::Occlusion
