// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <string>
#include <string_view>
#include <SDL3/SDL_hints.h>

namespace Linux {
// The PS VR2 Sense controllers are the VR runtime's. Linux shows each one as a plain gamepad as well,
// with a made-up layout, and it goes quiet for good once the runtime talks to the controller: whatever it
// said last stays. One that connected while the game was starting left its "right stick" pushed all the
// way, and the view turned in circles with nobody touching it. Before the gamepads are opened; every
// other gamepad is as before. An ignore list that is already there (Steam sets one) is kept.
inline void LeaveSenseToVr() {
    std::string ignored = "0x054c/0x0e45,0x054c/0x0e46"; // left, right
    if (const char* const others = SDL_GetHint(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES);
        others != nullptr && *others != '\0') {
        // Keep a file-based SDL list intact. Appending IDs would change its filename.
        if (*others == '@' || std::string_view(others).find(ignored) != std::string_view::npos) return;
        ignored = std::string{others} + "," + ignored;
    }
    // (Override: the list may be in the environment, which a plain hint does not replace.)
    SDL_SetHintWithPriority(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES, ignored.c_str(),
                            SDL_HINT_OVERRIDE);
}
} // namespace Linux
