// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
static void Title(const char *eyebrow, const char *title) {
    if (eyebrow) {
        ImGui::TextColored(gold, "%s", eyebrow);
        ImGui::Dummy({0, S(3)});
    }
    ImGui::PushFont(heading_font);
    const auto pos = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddText({pos.x+S(1),pos.y+S(2)},IM_COL32(0,0,0,220),title);
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
}

static void InsetList(const char* id, float height, const HunterTheme::Art& art,
                      ImGuiWindowFlags flags = 0) {
    const auto pos = ImGui::GetCursorScreenPos();
    const auto available = ImGui::GetContentRegionAvail();
    height = height < 0 ? std::max(S(18),available.y+height) : height;
    HunterTheme::InsetPanel(ImGui::GetWindowDrawList(),pos,
                           {pos.x+available.x,pos.y+height},art,S(1));
    // Keep the scrolling viewport and scrollbar inside the metal rim.
    const float rim = S(5);
    ImGui::SetCursorScreenPos({pos.x+rim,pos.y+rim});
    ImGui::PushStyleColor(ImGuiCol_ChildBg,{0,0,0,0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{S(9),S(4)});
    ImGui::BeginChild(id,{available.x-2*rim,height-2*rim},ImGuiChildFlags_AlwaysUseWindowPadding,flags);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

static void EndInsetList() {
    ImGui::EndChild();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY()+S(5));
}
