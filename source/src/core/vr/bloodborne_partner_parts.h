// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include "common/types.h"

// Bloodborne (v1.09 eboot): co-op partners in their regular parts, not the low-detail ones.
//
// What the game does: a character made of player parts (PlayerIns, both vtables 0x538F310 and
// 0x538FA80) picks its part files when it is set up or its equipment changes (0x18F3AF0,
// 0x18F4DB0, 0x18F84F0, all the same inline code): the low-detail files (dvdroot_ps4/parts/
// *_l.partsbnd.dcx: the same armour and weapons with every texture at half size, renamed *_l) when
// vfunc +0x6C8 says so or its character type's row (PlayerIns +0x78, the 14 rows of 12 bytes at
// 0x47348A0) has byte 6 set, then hands the choice to the parts loader (0x1CA9790, its 6th
// argument), which keeps it per character and reloads all of its parts when it changes. Byte 6 is
// set for type 1, a cooperator: a guest in the host's world (on every PC, the guest's own as well:
// a visitor saw his own weapons and armour at half resolution) and the host's guests. The host
// (type 0) gets the regular files. The launcher's sharper weapons are made from the regular files
// (launcher/sky_upscale.cpp), so a cooperator's weapons never matched them either.
//
// Here: a 14-byte detour at each site's merge point (0x18F3B8D, 0x18F4E4D, 0x18F866C: three loads
// replayed in the stub) clears the choice for a type 1 character, so a cooperator loads the regular
// files like the host, everything else as the game does it. A partner holding a weapon you hold
// shares its files and its sharper copy; other parts cost their regular size (the Hunter set's
// textures: 31 MB instead of 8; three partners in other sets about 70 MB more, in graphics heaps
// the resolution patch raises to 4080 + 2304 MiB). The row itself is not changed (two other readers of byte 6,
// 0x14CCD40 and 0x18DC8D0, and a getter, keep the game's values), nor other types (invaders,
// NPCs, ghosts). Only this PC's drawing changes: nothing is sent, so a partner on another build
// is unaffected. VR_COOP_LOW_PARTS=1 leaves the game's choice (not installed). A signature
// mismatch leaves it too, logged.
namespace VR::Bloodborne {

// OnEbootLoaded. Logs one line.
void InstallPartnerParts(VAddr base, u64 size);

// The player update thread: logs the first part load turned to the regular files, then any newer
// ones (at most every 30 s).
void PartnerPartsUpdate();

} // namespace VR::Bloodborne
