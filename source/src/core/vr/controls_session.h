// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <string>
#include <string_view>

#include "core/vr/controls_view.h"

// "Show VR controls" against the emulator's live state (vr_menu=1): the settings its words depend
// on, read when the view opens (the presenter's settings, the quick items', melee's, the body's).
namespace VR::ControlsView {

// The live settings (frame thread).
Config CurrentConfig();

// One line for the log: the layout and the controller the view was built for.
std::string Describe(const Config& c, Family family, std::string_view profile, bool dpad);

} // namespace VR::ControlsView
