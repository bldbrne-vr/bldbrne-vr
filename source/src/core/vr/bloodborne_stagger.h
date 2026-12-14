// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include "common/types.h"

// Bloodborne (v1.09 eboot) shorter hit staggers (vr.ini stagger_shorten_ms, default 150; 0 = the
// game's): the hunter's hit staggers (a000_020000 .. 020399) play faster from their start until
// they have gained stagger_shorten_ms, so the game frees him that much sooner (every window of the
// clip and its end); core/vr/stagger_speed.h has the rule.
//
// How: ChrIns::Update (0x18BD6A0) takes the character's frame time from its time module (the hit
// stop's slow-down applied) and stores it at ChrIns+0xE0 and in its own frame (rbp-0x7C), the
// time the rest of the hunter's update runs on (his behaviour graph, the TAE, the root motion). A
// detour at that store (0x18BD716, only the main player reaches the host) scales it while a
// stagger is sped up. Every site is signature-checked; a mismatch installs nothing.
//
// Logs: one line per sped-up stagger (`VR stagger: ...`); VR_STAGGER_LOG=1 adds STATS every 10 s.
namespace VR::Bloodborne {

// OnEbootLoaded (VR enabled; before guest threads exist): checks the site and installs.
void InstallStaggerSpeed(VAddr base, u64 size);

[[nodiscard]] bool IsStaggerSpeedInstalled();
// TEST (co-op experiments): one character's time at `rate` on this copy (nullptr: none), sent to
// the other players as a feature's hold is.
void StaggerTestSlow(u8* chr, float rate);
// The detour runs a living ragdoll's enemy (its time stopped while limp): the Arm's and the
// hammer's on a VR copy, the other players' on a flat one.
[[nodiscard]] bool StaggerHoldsRagdolls();
// A flat copy (VR off): the same detour for the other players' holds alone.
void InstallStaggerForFlatCoop(VAddr base, u64 size);
// Co-op, the game thread: this character's time at `rate` for `hold_s` from now, as another
// player's game runs it (1: its own again). False: not installed, or four are held already.
bool StaggerRemoteRate(u8* chr, float rate, float hold_s);

} // namespace VR::Bloodborne
