// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

namespace VR::Bloodborne {
// The game's camera-fixed dark sheets (the Living Failures' night sky, Mergo's Wet Nurse's
// darkness) sized to the headset's view (core/vr/star_sheet.h). Called once, VR on, with the
// game's mounts ready and before the game opens the areas' effects.
void StarSheetEbootLoaded();
} // namespace VR::Bloodborne
