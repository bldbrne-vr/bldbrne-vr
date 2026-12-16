// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include "core/vr/lamp_travel.h"
#include "core/vr/vr_page_render.h"

namespace VR::Lamps {
inline Page::View MakePage(const Model& m, const Page::Glyphs& glyphs = {},
                           Page::Hover hover = {}) {
    using namespace Page;
    View v;
    v.glyphs = glyphs;
    v.hover = hover;
    v.single_column = true; // centred rows: no column divider through them
    v.tabs = {m.travel ? "Travel" : "Lamp"};
    if (const auto* current = ByReturnPoint(m.offer.current))
        v.headers[0] = current->name;
    if (m.travel) {
        v.tabs = {m.offer.pages.empty() ? "Travel" : m.offer.pages[m.page].Title()};
        for (int i = 0; i < m.Count(); ++i) {
            const auto* dest = ByReturnPoint(m.offer.pages[m.page].destinations[i]);
            v.rows[i] = {true,        dest ? dest->name : "Unavailable", "", Widget::Action, 0, 0.f,
                         m.focus == i};
        }
        // (The grips in VR; a gamepad's own tab buttons, L1 / R1 or LB / RB, on the flat screen.)
        const bool grips = glyphs.prev == "LG" || glyphs.prev == "RG";
        v.help = !m.Count() ? "No available destinations."
                 : grips    ? "Travel and refill. Grips change destination pages."
                            : "Travel and refill. " + glyphs.prev + " / " + glyphs.next +
                                  " change destination pages.";
        if (m.Count() && m.offer.partner)
            v.help = "Travel and refill. Your partner comes too.";
    } else {
        constexpr std::array<const char*, 4> labels{"Rest", "Travel", "Hunter's Dream", "Leave"};
        constexpr std::array<const char*, 4> help{
            "Refill vials and bullets, restore health and respawn enemies.",
            "Travel to a lit lamp. Blocked destinations are hidden.",
            "Return to the Hunter's Dream.", "Leave the lamp."};
        for (int i = 0; i < 4; ++i)
            v.rows[i] = {true, labels[i], "", Widget::Action, 0, 0.f, m.focus == i, m.Enabled(i)};
        v.help = help[m.focus];
        // (The host of a co-op with friends: the partner follows a Rest and a Travel; after the
        // Dream he is brought back in when the host comes out.)
        if (m.offer.partner && m.focus == 0)
            v.help = "Refill, restore health and respawn enemies. Your partner comes too.";
        else if (m.offer.partner && m.focus == 1)
            v.help = "Travel to a lit lamp. Your partner comes too.";
        else if (m.offer.partner && m.offer.dream && m.focus == 2)
            v.help = "Each goes to their own Dream. Leave by a lamp to meet again.";
        else if (!m.offer.rest && m.focus == 1)
            v.help = "Travel to a lit lamp. No Rest here.";
        else if (!m.offer.dream && m.focus == 3)
            v.help = "Leave the lamp. The Hunter's Dream is closed here.";
    }
    v.keys = {{KeyGlyph::DpadUD, "Select"}, {KeyGlyph::Confirm, "OK"}, {KeyGlyph::Back, "Return"}};
    return v;
}
} // namespace VR::Lamps
