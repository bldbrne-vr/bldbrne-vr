// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    template<class Select> float DrawSidebar(ImVec2 size, bool edited, bool available, Select select) {
        auto* sidebar_draw = ImGui::GetWindowDrawList();
        const auto sidebar_pos = ImGui::GetWindowPos();
        HunterTheme::Leather(sidebar_draw, sidebar_pos,
            {sidebar_pos.x + S(205), sidebar_pos.y + size.y}, theme_art, S(1),
            IM_COL32(145,172,192,255),IM_COL32(30,34,40,40));
        HunterTheme::Mullion(sidebar_draw,{sidebar_pos.x+S(200),sidebar_pos.y+S(12)},
                            size.y-S(24),theme_art,S(1));
        ImGui::PushFont(logo_font);
        const float brand_shift = size.y/S(1) < 700 ? 0.f : 16.f;
        // Center the artwork and controls between the outer rail and the inner mullion.
        const float sidebar_center = S(112);
        HunterTheme::Divider(sidebar_draw,{sidebar_pos.x+sidebar_center-S(39),sidebar_pos.y+S(26+brand_shift)},S(78),S(1));
        ImGui::SetCursorPos({sidebar_center-ImGui::CalcTextSize("Bldbrne-VR").x*.5f, S(33+brand_shift)});
        ImGui::TextColored(ImVec4{.85f,.80f,.68f,1}, "Bldbrne-VR");
        ImGui::PopFont();
        ImGui::PushFont(sidebar_tag_font);
        float brand_y=81+brand_shift;
        for (const char* line : {"BLOODBORNE IN", "VIRTUAL REALITY"}) {
            HunterTheme::TrackedText(sidebar_draw,
                {sidebar_pos.x+sidebar_center-HunterTheme::TrackedWidth(line,S(1.25f))*.5f,sidebar_pos.y+S(brand_y)},
                line,S(1.25f),ImGui::GetColorU32(ImVec4{.81f,.76f,.67f,1}));
            brand_y+=14;
        }
        ImGui::PopFont();
        HunterTheme::Divider(sidebar_draw,{sidebar_pos.x+sidebar_center-S(74),sidebar_pos.y+S(119+brand_shift)},S(148),S(1));
        ImGui::SetCursorPosY(S(146+brand_shift));
        // Controls is page 3 (Play 0, VR settings 1, Updates 2 keep their numbers), listed after
        // VR settings.
        const char *pages[]{"Play", !edited ? "Settings" : "Settings *",
                            available ? "Updates (NEW)" : "Updates", "Controls",
                            ModPreviewActive() ? "Mods *" : "Mods"};
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign,{0.f,.5f});
        const float padding_y = ImGui::GetStyle().FramePadding.y;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{S(21),padding_y});
        ImGui::PushFont(sidebar_nav_font);
        for (const int i : {0, 1, 3, 4, 2}) {
            ImGui::SetCursorPosX(S(33));
            const bool selected = page == i;
            if (selected) HunterTheme::PushAccent();
            const bool long_label = ImGui::CalcTextSize(pages[i]).x > S(125);
            if (long_label) ImGui::PushFont(brand_font);
            if (Button(pages[i], {S(158), S(size.y < S(700) ? 30 : 37)})) {
                select(i);
            }
            if (long_label) ImGui::PopFont();
            if (selected) ImGui::PopStyleColor(4);
        }
        ImGui::SetCursorPosX(S(33));
        BenchmarkPanel(true);
        ImGui::PopFont();
        ImGui::PopStyleVar(2);
        return sidebar_center;
    }
