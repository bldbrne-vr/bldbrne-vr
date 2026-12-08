// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    void BenchmarkWindow() {
        if(open_perf_scan) {
            open_perf_scan=false;
            ImGui::OpenPopup("PERF SCAN");
            if(!preview && !benchmark_report && !benchmark_task.valid()) DetectBenchmarkHeadset();
        }
        const auto display=ImGui::GetIO().DisplaySize;
        const float width = std::min(S(benchmark_report ? 780 : 640),display.x-S(40));
        // Leave room for the launcher's frame and center clasp even on compact windows.
        const float max_height = display.y-S(88);
        ImGui::SetNextWindowPos({display.x*.5f,display.y*.5f},ImGuiCond_Always,{.5f,.5f});
        ImGui::SetNextWindowSize({width,0});
        ImGui::SetNextWindowSizeConstraints({width,0},{width,max_height});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {S(26), S(24)});
        const bool shown = ImGui::BeginPopupModal("PERF SCAN", nullptr,
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoBackground |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar(2);
        if (!shown)
            return;

        auto* window = ImGui::GetCurrentWindow();
        HunterTheme::ScanCabinet(window,theme_art,S(1));
        const auto header = ImGui::GetCursorScreenPos();
        const float header_width = ImGui::GetContentRegionAvail().x;
        const float header_height = S(43);
        const float title_size = S(29);
        constexpr const char* title = "Perf scan";
        const float title_width = heading_font->CalcTextSizeA(title_size,FLT_MAX,0,title).x;
        const float center = header.x+header_width*.5f;
        auto* draw = ImGui::GetWindowDrawList();
        draw->AddText(heading_font,title_size,{center-title_width*.5f,header.y},ImGui::GetColorU32(ImGuiCol_Text),title);
        HunterTheme::Divider(draw,{center-S(109),header.y+S(37)},S(218),S(1));
        ImGui::SetCursorScreenPos({header.x+header_width-S(33),header.y});
        if (Button("×##close-scan",{S(33),S(29)},HunterTheme::ButtonFace::Utility))
            ImGui::CloseCurrentPopup();
        Details("Close PERF SCAN");
        ImGui::SetCursorScreenPos(header);
        ImGui::Dummy({header_width,header_height});

        // Scroll the report inside the frame. The heading and Close stay in the outer window.
        const float footer = ImGui::GetFrameHeight() + 2.f*ImGui::GetStyle().ItemSpacing.y;
        const float body_max = max_height - header_height - ImGui::GetStyle().ItemSpacing.y
                             - 2.f*window->WindowPadding.y - footer;
        ImGui::SetNextWindowSizeConstraints({0,0}, {FLT_MAX,body_max});
        if (ImGui::BeginChild("scan-body", {-1,0},
                ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysAutoResize,
                ImGuiWindowFlags_NoBackground)) {
            Hint(ScanSuggestionInUse() ? "These settings are saved. The game uses them the next time you play."
                 : benchmark_report ? "Review the measured settings. Nothing changes until you press Apply."
                                    : "Finds smooth settings in 3-6 minutes. Nothing changes until you press Apply.");
            ImGui::Separator();
            ScanBody();
        }
        ImGui::EndChild();
        ImGui::Separator();
        if(Button(benchmark_task.valid() ? "Close (scan continues)" : "Close")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
