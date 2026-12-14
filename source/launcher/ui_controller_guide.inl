// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    // Controls (controls_guide.h, 2026-10-30, the user): every control of the chosen headset as
    // the game's Show VR controls page words it, with the player's VR settings (unsaved edits
    // included); the last tab, VR interactions, the guide to using things with the hands (in the
    // names of the controller tab picked last); one search over the tab shown.
    int controls_platform = 0;
    bool controls_guide = false; // the VR interactions tab is shown
    bool controls_diagram_menus = false;
    ControlsGuide::ControllerArtCache controller_art;
    ControlsGuide::DiagramSelection controls_selection;
    int controls_select = -1; // a tab to select on the next frame (PlatformCount: the guide)
    std::string controls_search;
    int controls_found = 0, controls_found_last = 0;
    // The launcher's row for a VR page row id (its tab and words), nullptr when it has none.
    const Setting *SettingOf(const char *row) {
        if (!row)
            return nullptr;
        for (const auto &s : Settings())
            if (s.id && std::string_view(s.id) == row)
                return &s;
        return nullptr;
    }
    // A section's lines that have the search's words (all of them without a search); how many.
    int ControlsSection(const ControlsGuide::Section &section, bool controls,
                        const std::string &needle) {
        std::vector<const ControlsGuide::Line *> shown;
        for (const auto &line : section.lines)
            if (needle.empty() || ControlsGuide::Finds(line, needle))
                shown.push_back(&line);
        if (shown.empty())
            return 0;
        ImGui::Dummy({0, S(10)});
        ImGui::TextColored(gold, "%s", section.title.c_str());
        ImGui::Separator();
        if (!section.note.empty() && needle.empty())
            Hint(section.note.c_str());
        if (!ImGui::BeginTable(section.title.c_str(), 2, ImGuiTableFlags_SizingFixedFit))
            return int(shown.size());
        ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthFixed, S(190));
        ImGui::TableSetupColumn("does", ImGuiTableColumnFlags_WidthStretch);
        for (const auto *shown_line : shown) {
            const auto &line = *shown_line;
            // The guide is rebuilt every frame, so its row addresses aren't stable IDs.
            ImGui::PushID(int(shown_line - section.lines.data()));
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            // A control's name; a gesture or a how-to: its title in the name's place.
            const std::string &left = controls && !line.control.empty() ? line.control : line.title;
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + S(180));
            ImGui::TextColored(gold, "%s", left.c_str());
            ImGui::PopTextWrapPos();
            ImGui::TableSetColumnIndex(1);
            ImGui::PushTextWrapPos(0);
            if (controls && !line.control.empty()) {
                if (line.sub.empty())
                    ImGui::TextUnformatted(line.title.c_str());
                else
                    ImGui::Text("%s  (%s)", line.title.c_str(), line.sub.c_str());
            } else if (!line.sub.empty()) {
                ImGui::TextUnformatted(line.sub.c_str());
            }
            if (!line.help.empty())
                ImGui::TextColored(muted, "%s", line.help.c_str());
            ImGui::PopTextWrapPos();
            // The setting that changes it: its tab and name, a click away.
            if (const Setting *setting = SettingOf(line.row)) {
                const std::string where = std::string("Setting: ") + SectionTitle(setting->category) + " > " +
                                          Words(*setting).label;
                if (SmallButton(where.c_str())) {
                    page = 1;
                    OpenTab(setting->category);
                    linked_setting = setting;
                    scroll_to_linked_setting = true;
                    repaint = 3;
                }
            }
            ImGui::Dummy({0, S(2)});
            ImGui::PopID();
        }
        ImGui::EndTable();
        return int(shown.size());
    }
    void ControlsPage() {
        Title("C O N T R O L S", "Your hands in Yharnam.");
        PageStatus();
        ImGui::Dummy({0, S(6)});
        constexpr const char* guide_tab = "VR interactions";
        const float gap = S(6);
        float tab_width = ImGui::CalcTextSize(guide_tab).x + gap*ControlsGuide::PlatformCount;
        for (const char* name : ControlsGuide::PlatformNames)
            tab_width += ImGui::CalcTextSize(name).x;
        // Compress horizontal padding before hiding any controller name.
        const float pad = std::clamp((ImGui::GetContentRegionAvail().x-tab_width-S(4)) /
                                     (2.f*(ControlsGuide::PlatformCount+1)), S(10), S(16));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {std::floor(pad), S(11)});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, {gap, ImGui::GetStyle().ItemInnerSpacing.y});
        if (ImGui::BeginTabBar("controls-platform", ImGuiTabBarFlags_FittingPolicyScroll)) {
            for (int p = 0; p <= ControlsGuide::PlatformCount; ++p) {
                const bool guide = p == ControlsGuide::PlatformCount;
                const ImGuiTabItemFlags flags =
                    controls_select == p ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
                if (HunterTheme::Tab(guide ? guide_tab : ControlsGuide::PlatformNames[p],
                                     flags,theme_art,S(1))) {
                    controls_guide = guide;
                    if (!guide)
                        controls_platform = p;
                    ImGui::EndTabItem();
                }
            }
            controls_select = -1;
            ImGui::EndTabBar();
        }
        ImGui::PopStyleVar(2);
        std::string needle = Lower(controls_search);
        if (needle.find_first_not_of(' ') == std::string::npos)
            needle.clear();
        ImGui::SetNextItemWidth(needle.empty() ? -1 : -S(150));
        TextField("##controls-search", controls_search,
                  controls_guide
                      ? "Search the guide: an item, a weapon, or a word like visceral, "
                        "lantern, corpse, unarmed..."
                      : "Search the controls: a button, or a word like dodge, menu, vial, sprint...");
        if (!needle.empty()) {
            ImGui::SameLine();
            const std::string count = controls_found_last == 1
                                          ? "1 found"
                                          : std::to_string(controls_found_last) + " found";
            ImGui::TextDisabled("%s", count.c_str());
            ImGui::SameLine();
            if (Button("Clear", {}, HunterTheme::ButtonFace::Utility))
                controls_search.clear();
        }
        const auto platform = static_cast<ControlsGuide::Platform>(controls_platform);
        const ControlsGuide::Lookup value = [this](const std::string &key) { return Value(key); };
        ImGui::BeginChild("controls-list", {0, 0});
        controls_found = 0;
        ImGui::PushTextWrapPos(0);
        if (needle.empty()) {
            if (controls_guide)
                Hint(("Buttons named for the " + std::string(ControlsGuide::PlatformNames[controls_platform]) +
                      " controllers: pick another controller's tab to rename them.").c_str());
        }
        ImGui::PopTextWrapPos();
        if (!controls_guide && needle.empty() && controls_platform < 4) {
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {S(16), S(8)});
            for (int mode = 0; mode < 2; ++mode) {
                if (mode) ImGui::SameLine();
                const bool active = controls_diagram_menus == (mode == 1);
                if (Button(mode ? "In menus##diagram" : "While playing##diagram",{},
                           HunterTheme::ButtonFace::Utility,active))
                    controls_diagram_menus = mode == 1;
            }
            ImGui::PopStyleVar();
            Hint("Select a control to highlight it and read its full mapping.");
            ControlsGuide::DrawDiagram(platform,
                ControlsGuide::Diagram(platform, value, controls_diagram_menus, xr_runtime),
                S(1), gold, controller_art.Get(ArtDevice(), controls_platform), controls_selection, theme_art);
        }
        if (!controls_guide && needle.empty() && Header("Controller and runtime notes")) {
            ImGui::PushTextWrapPos(0);
            Hint(ControlsGuide::PlatformNote(platform, LeftHandedNow()).c_str());
            ImGui::PopTextWrapPos();
        }
        for (const auto &section : controls_guide ? ControlsGuide::Interactions(platform, value, xr_runtime)
                                                  : ControlsGuide::Controls(platform, value, xr_runtime))
            controls_found += ControlsSection(section, !controls_guide, needle);
        if (!needle.empty() && controls_found == 0) {
            ImGui::Dummy({0, S(10)});
            Hint("No matches on this tab.");
        }
        // A search on a controller's tab that the guide answers: one click to it.
        if (!needle.empty() && !controls_guide) {
            int in_guide = 0;
            for (const auto &section : ControlsGuide::Interactions(platform, value, xr_runtime))
                for (const auto &line : section.lines)
                    in_guide += ControlsGuide::Finds(line, needle) ? 1 : 0;
            if (in_guide > 0) {
                ImGui::Dummy({0, S(6)});
                const std::string more = std::to_string(in_guide) + " found in VR interactions";
                if (Button(more.c_str()))
                    controls_select = ControlsGuide::PlatformCount;
            }
        }
        controls_found_last = controls_found;
        ImGui::Dummy({0, S(12)});
        ImGui::EndChild();
    }
