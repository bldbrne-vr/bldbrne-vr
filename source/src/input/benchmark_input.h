// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once

#include <cstdlib>
#include <SDL3/SDL_events.h>

namespace Input {
// Set only on private PERF SCAN children. Never blocks MockXR's startup actions.
inline bool BenchmarkInputLocked() {
    static const bool locked = [] {
        const char* value = std::getenv("BBVR_BENCHMARK_INPUT_LOCK");
        return value && value[0] == '1' && value[1] == '\0';
    }();
    return locked;
}

inline bool IsBenchmarkPlayerEvent(Uint32 type) {
    // Retain device hotplug, window lifecycle and quit events.
    return (type >= SDL_EVENT_KEY_DOWN && type <= SDL_EVENT_KEYMAP_CHANGED) ||
           (type >= SDL_EVENT_MOUSE_MOTION && type <= SDL_EVENT_MOUSE_WHEEL) ||
           (type >= SDL_EVENT_JOYSTICK_AXIS_MOTION && type <= SDL_EVENT_JOYSTICK_BUTTON_UP) ||
           (type >= SDL_EVENT_GAMEPAD_AXIS_MOTION && type <= SDL_EVENT_GAMEPAD_BUTTON_UP) ||
           (type >= SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN && type <= SDL_EVENT_GAMEPAD_SENSOR_UPDATE) ||
           (type >= SDL_EVENT_FINGER_DOWN && type <= SDL_EVENT_FINGER_CANCELED);
}
} // namespace Input
