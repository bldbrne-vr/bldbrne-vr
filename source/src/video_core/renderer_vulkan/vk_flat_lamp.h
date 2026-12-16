// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

struct ImVec2;

namespace Vulkan::FlatLamp {

// The lamp page on the flat screen (the user, 2026-12-16: "I want to have our own lamp menu also
// show up in flat"). The same page as the headset's (core/vr/lamp_page.h, drawn by
// core/vr/vr_page_render.h with the game's own art), answered the same way through the lamp
// mailbox (core/vr/lamp_channel.h): the lamp site (bloodborne_lamps.cpp, on the flat pose hook)
// offers it when the lantern's box opens, the page submits the choice, the site plays the box's
// buttons (core/libraries/pad/pad.cpp) and warps.
//
// The flat window's ImGui frame (vk_presenter.cpp), VR off: takes an offer, reads the gamepad
// (D-pad or left stick: move; Cross: OK; Circle: back; L1 / R1: destination pages), and draws the
// page over the picture (`origin`, `size`: the game's picture in the window). `dt` in seconds.
void Frame(const ImVec2& origin, const ImVec2& size, float dt);

} // namespace Vulkan::FlatLamp
