// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include "common/types.h"

// Bloodborne (v1.09 eboot) in-game menu detection (vr.ini menu_mode=1). The game's own "modal menu
// open" pointer (the one its menu-state reader 0x176B7E0 tests: NewMenuSystem +0xA88, non-zero
// from Open 0x1BB2A55 to Close 0x1BB2706) is sampled on the main player's update (Site A, the
// same function that calls the game's reader) and published to the presenter, which then uses
// the menu controls (both sticks step through the menu, A/X confirm, B/Y back) and shows the
// game image on the menu panel (VR::MenuPanelActive; menu_panel=0: on the HUD panel at
// menu_hud_scale). The inventory, notes, Yes/No boxes, shops, the Doll and the lamp all open
// through it; NPC subtitles, item pickup pop-ups and action prompts do not (they stay on the
// gameplay HUD; VR_UI_LOG=1 logs all of these signals). Nothing is patched; any failed check
// keeps gameplay controls.
namespace VR::Bloodborne {

// OnEbootLoaded (VR enabled): remembers the eboot.
void MenuEbootLoaded(VAddr base, u64 size);
// OnEbootLoaded (the flat screen): the menu Open hook alone, so MenuIsMessageBox knows the lamp's
// box there too (the lamp page on the flat screen). No VR tile, no MenuUpdate. Once.
void MenuFlatEbootLoaded(VAddr base, u64 size);

// Main player update (Site A): samples the flag and publishes it (VR::PublishGameMenu).
void MenuUpdate(u8* player);
// The game's modal menu pointer read now, on the calling thread (the pad read: scePadRead's
// PadHold, core/vr/menu_exit_input.h). False until MenuUpdate has found the menu system,
// whenever it refuses it, and whenever what it found is no longer the game's menu system (it
// only runs with a hunter; the pad is read at the title and through loading too).
bool MenuOpenNow();
// Flat gameplay has no player hook. Fail closed if the modal menu cannot be checked.
bool FlatGameplayMenuClosed();
// Mouse orbit/target polling also runs through scene changes. Fail closed on unreadable memory.
bool FlatMouseGameplay();
// Site A only: exact job identity, tied to the modal menu serial.
bool MenuIsMessageBox(u64 serial);

} // namespace VR::Bloodborne
