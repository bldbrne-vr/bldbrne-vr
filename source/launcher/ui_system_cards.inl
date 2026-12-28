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
        if (profile.flat_screen) {
            ImGui::TextColored(gold, "FLAT SCREEN");
            Hint("Gamepad only. No headset required.");
        } else {
            const auto* scan = ScannedHeadset();
            const auto* last = scan ? nullptr : KnownHeadset();
            if (scan && *scan) {
                ImGui::TextColored(gold, "PERF SCAN HEADSET");
                ImGui::TextWrapped("%s", scan);
            } else if (last && !last->system.empty()) {
                ImGui::TextColored(gold, "LAST HEADSET");
                ImGui::TextWrapped("%s", last->system.c_str());
            } else {
                ImGui::TextColored(muted, "HEADSET SETUP");
            }
#ifdef _WIN32
            if (!xr_runtime.empty())
                ImGui::TextWrapped("OpenXR  /  %s", xr_runtime.c_str());
#endif
            Hint(xr_runtime.empty() ? xr_help : "Connect before launch. PERF SCAN can check again.");
        }
        ImGui::TableNextColumn();
#ifdef _WIN32
        const bool detected = Benchmark::HeadsetGpu(profile, benchmark_headset) != nullptr;
        if (detected && (benchmark_headset->adapter.gpu != system.gpu ||
                         (benchmark_headset->adapter.integrated && benchmark_headset->discrete_available))) {
            const auto& headset = *benchmark_headset;
            ImGui::TextColored(gold, "LAST OPENXR GPU");
            ImGui::TextWrapped("%s", headset.adapter.gpu.c_str());
            if (headset.adapter.integrated && headset.discrete_available)
                Hint("Integrated graphics selected. A dedicated GPU is available.");
            else if (headset.adapter.vram)
                ImGui::Text("%.0f GB VRAM", headset.adapter.vram / GB);
            ImGui::EndTable();
            return;
        }
        const char* gpu_label = detected ? "LAST OPENXR GPU" :
            (!profile.flat_screen && system.multiple_gpus ? "ESTIMATED GPU" : "GRAPHICS CARD");
#else
        const char* gpu_label = "GRAPHICS CARD";
#endif
        ImGui::TextColored(system.notes.empty() ? gold : muted, "%s", gpu_label);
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
        Hint(card.c_str());
        ImGui::EndTable();
    }
