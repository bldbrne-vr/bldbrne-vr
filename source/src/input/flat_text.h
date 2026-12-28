// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <cstdint>

// The game's text boxes on the flat screen (a hunter's name, a Chalice glyph, the co-op password):
// the keyboard types into the box while it is open, and none of it reaches the game as gamepad
// buttons (E is Cross and Space is Circle in play: they pressed and cancelled the on-screen
// keyboard). The gamepad keeps the on-screen keyboard.
namespace Input::FlatText {

// A typed character the box takes. Digits and their signs only in a number box, as when typed in
// ImGui's own field (ImeDialogUi::InputTextCallback).
[[nodiscard]] constexpr bool Accepts(std::uint32_t c, bool numeric) {
    if (numeric) return (c >= '0' && c <= '9') || c == ',' || c == '-' || c == '.';
    return c >= 0x20 && c != 0x7f && !(c >= 0x80 && c < 0xa0) && !(c >= 0xd800 && c < 0xe000);
}

} // namespace Input::FlatText
