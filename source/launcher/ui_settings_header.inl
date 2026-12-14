// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
    void SettingsHeader() {
        Title("P R E F E R E N C E S", "Your way through the night.");
        Hint("Changes take effect next launch. Search across all tabs below.");
        PageStatus();
        ImGui::Dummy({0, S(2)});
        const auto &categories = Categories();
        category = std::clamp(category, 0, int(categories.size()) - 1);
        // Wrap at narrow widths so the plaques keep their padding.
        const float available = ImGui::GetContentRegionAvail().x;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {S(12), S(9)});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {S(6), S(7)});
        float x = 0;
        for (int i = 0; i < int(categories.size()); ++i) {
            if (SameText(categories[i], "Picture"))
                continue;
            const bool graphics = SameText(categories[i], "Graphics");
            const float width =
                ImGui::CalcTextSize(categories[i]).x + ImGui::GetStyle().FramePadding.x * 2;
            if (i && x + ImGui::GetStyle().ItemSpacing.x + width <= available) {
                ImGui::SameLine();
                x += ImGui::GetStyle().ItemSpacing.x + width;
            } else
                x = width;
            const bool picture = SameText(categories[category], "Picture");
            const bool active = (i == category || (graphics && picture)) && search.empty();
            if (Button(categories[i],{},HunterTheme::ButtonFace::Utility,active))
                OpenTab(graphics && picture ? "Picture" : categories[i]);
        }
        ImGui::PopStyleVar(2);
    }
