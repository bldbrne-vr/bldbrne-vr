// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include "core/vr/ui_conditions.h"

// The game's status build-up meter rows for the UI layer (vr.ini ui_conditions; the reader is
// core/vr/bloodborne_status.cpp, the piece VR::Ui::Conditions).
namespace VR::Conditions {

// Any thread: the rows the game's HUD filled last (its static row block, read now). {0, 0} when
// the block is unknown (a signature mismatch, not installed).
[[nodiscard]] VR::Ui::Conditions::Rows Latest();

} // namespace VR::Conditions
