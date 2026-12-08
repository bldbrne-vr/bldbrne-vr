// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
    void DrawStatusCards(const char* xr_help) {
        constexpr double GB = double(1ull << 30);
        ImGui::PushStyleColor(ImGuiCol_TableBorderLight, {.56f,.49f,.40f,.32f});
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, {S(9), ImGui::GetStyle().CellPadding.y});
        const bool visible = ImGui::BeginTable("setup-status", 3,
            ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_BordersInnerV);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        if (!visible)
            return;
        ImGui::TableNextColumn();
        ImGui::TextColored(gold, "GAME FILES");
        Hint(setup_issue.empty() ? "Game, runtime and save paths are set."
             : game_folder_needed ? "Check the Game folder panel above."
                                  : setup_issue.c_str());
        ImGui::TableNextColumn();
        if (xr_runtime.empty()) {
            ImGui::TextColored(muted, "HEADSET SETUP");
            Hint(xr_help);
        } else {
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextColored(gold, "HEADSET  /  %s", xr_runtime.c_str());
            ImGui::PopTextWrapPos();
            Hint("Connect your headset. The game waits for it.");
        }
        ImGui::TableNextColumn();
        ImGui::TextColored(system.notes.empty() ? gold : muted, "GRAPHICS CARD");
        std::string card = system.gpu.empty() ? "Not found" : system.gpu;
        if (!system.gpu.empty()) {
            char memory[40];
            snprintf(memory, sizeof(memory), "%.0f GB VRAM", system.vram / GB);
            std::string specs = memory;
            if (!system.driver.empty()) {
                const std::string driver = "driver " + system.driver;
                const std::string combined = specs + "  /  " + driver;
                specs = ImGui::CalcTextSize(combined.c_str()).x <= ImGui::GetContentRegionAvail().x
                            ? combined : specs + "\n" + driver;
            }
            card += "\n" + specs;
        }
        for (const auto &note : system.notes)
            card += "\n" + note;
        if (profile.SelectedStereo(system) == StereoPreset::Dibr)
            card += "\nRuns in Simplified Rendering (the Play page's option).";
        Hint(card.c_str());
        ImGui::EndTable();
    }
