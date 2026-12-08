// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
static void Theme() {
    ImGui::StyleColorsDark();
    auto &s = ImGui::GetStyle();
    s.WindowPadding = {0, 0};
    s.FramePadding = {12, 9};
    s.ButtonTextAlign = {0.5f, 0.5f};
    s.SelectableTextAlign = {0.0f, 0.5f};
    s.ItemSpacing = {10, 12};
    s.FrameRounding = s.ChildRounding = s.PopupRounding = 3;
    s.ScrollbarSize = 16.f + HunterTheme::ScrollbarGutter;
    // The launcher paints these after the native scrollbar has handled input.
    s.Colors[ImGuiCol_ScrollbarBg] = s.Colors[ImGuiCol_ScrollbarGrab] =
        s.Colors[ImGuiCol_ScrollbarGrabHovered] = s.Colors[ImGuiCol_ScrollbarGrabActive] =
        {0, 0, 0, 0};
    s.FrameBorderSize = 1;
    s.Colors[ImGuiCol_WindowBg] = s.Colors[ImGuiCol_ChildBg] = {0.033f, 0.040f, 0.046f, 1};
    s.Colors[ImGuiCol_Text] = {0.88f, 0.84f, 0.77f, 1};
    s.Colors[ImGuiCol_TextDisabled] = muted;
    s.Colors[ImGuiCol_Border] = s.Colors[ImGuiCol_Separator] = {0.26f, 0.26f, 0.24f, 1};
    s.Colors[ImGuiCol_FrameBg] = {0.09f, 0.09f, 0.09f, 1};
    s.Colors[ImGuiCol_FrameBgHovered] = {0.18f, 0.21f, 0.23f, 1};
    s.Colors[ImGuiCol_FrameBgActive] = {0.12f, 0.15f, 0.17f, 1};
    s.Colors[ImGuiCol_Button] = {0.075f, 0.085f, 0.095f, 1};
    s.Colors[ImGuiCol_ButtonHovered] = {0.18f, 0.20f, 0.21f, 1};
    s.Colors[ImGuiCol_ButtonActive] = {0.09f, 0.11f, 0.12f, 1};
    s.Colors[ImGuiCol_Header] = {0.09f, 0.105f, 0.115f, 1};
    s.Colors[ImGuiCol_HeaderHovered] = {0.18f, 0.20f, 0.21f, 1};
    s.Colors[ImGuiCol_HeaderActive] = {0.25f, 0.09f, 0.09f, 1};
    // The Controls page's controller tabs as the settings' tab buttons (not ImGui's blue).
    s.Colors[ImGuiCol_Tab] = s.Colors[ImGuiCol_TabDimmed] = s.Colors[ImGuiCol_Button];
    s.Colors[ImGuiCol_TabHovered] = s.Colors[ImGuiCol_ButtonHovered];
    s.Colors[ImGuiCol_TabSelected] = s.Colors[ImGuiCol_TabDimmedSelected] = HunterTheme::Crimson;
    s.Colors[ImGuiCol_TabSelectedOverline] = s.Colors[ImGuiCol_TabDimmedSelectedOverline] = gold;
    s.Colors[ImGuiCol_CheckMark] = s.Colors[ImGuiCol_SliderGrab] = gold;
    s.Colors[ImGuiCol_TitleBg] = s.Colors[ImGuiCol_TitleBgActive] = {0.20f, 0.065f, 0.065f, 1};
    s.Colors[ImGuiCol_PopupBg] = {0.07f, 0.072f, 0.075f, 1};
    s.Colors[ImGuiCol_ModalWindowDimBg] = {0, 0, 0, 0.55f};
    s.Colors[ImGuiCol_NavCursor] = {0.85f, 0.78f, 0.61f, 1};
    s.Colors[ImGuiCol_SliderGrabActive] = {.86f,.79f,.64f,1};
    s.Colors[ImGuiCol_TextSelectedBg] = {.40f,.34f,.25f,.65f};
    s.Colors[ImGuiCol_TableHeaderBg] = {.11f,.12f,.13f,1};
    s.Colors[ImGuiCol_TableBorderStrong] = {.28f,.28f,.26f,1};
    s.Colors[ImGuiCol_TableBorderLight] = {.17f,.18f,.18f,1};
    s.Colors[ImGuiCol_TableRowBgAlt] = {.55f,.58f,.60f,.045f};
    s.Colors[ImGuiCol_PlotHistogram] = {.44f,.19f,.17f,1};
    s.ScaleAllSizes(scale);
}
static void Hint(const char *text) {
    ImGui::PushStyleColor(ImGuiCol_Text, muted);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}
