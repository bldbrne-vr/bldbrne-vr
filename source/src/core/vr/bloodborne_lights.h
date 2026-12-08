// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include "common/types.h"

// Bloodborne (v1.09 eboot): the light sets' camera-attached lights in VR.
//
// A light set (the 288-byte rows the light-set pass reads, FS 0xd920b17569d) has up to four
// directional lights. Light 0 (the moon or sun) is a world direction. Lights 1-3 may instead be
// fill and shine lights fixed to the camera: the set builders build their direction from the
// set's two angles and turn it with the camera's world matrix. On a flat screen the camera turns
// with the hunter; in VR the camera is your head, so every glance swung those highlights across
// the surfaces (2026-10-20, Bloodstarved Beast's entrance and elsewhere). With
// body_fill_lights=1 (not the default: it lost too much atmosphere) the builders get the camera's
// matrix without your head's look: levelled, and turned back by the head's yaw, so the hunter's
// heading (stick turns) still turns them as in the flat game while looking around leaves them in
// place. With body_fill_lights=2, the default, they follow a lazy camera (the tester 2026-10-29,
// as the flat game's trailing camera): a share of each head turn at once, the rest over a catch-up
// time, sideways and up/down each with their own (fill_light_yaw_* / fill_light_pitch_*), so a
// glance barely moves them and a held look settles to exactly the game's matrix. Nothing else
// reads that matrix there, so world lights, lamps and the moon are untouched.
namespace VR::Bloodborne {

// OnEbootLoaded (VR enabled): checks both builders' prologues and hooks them. Logs one line.
void InstallLights(VAddr base, u64 size);

} // namespace VR::Bloodborne
