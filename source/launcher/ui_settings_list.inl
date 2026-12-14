// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    void SettingsList() {
        SettingsHeader();
        const auto& categories=Categories();
        const bool show_search_tools = !search.empty();
        ImGui::SetNextItemWidth(show_search_tools ? -S(150) : -1);
        if (TextField("##search", search,
                "Search all settings: a name, a choice, or a word like boss, fps, vial, turn...")) {
            linked_setting = nullptr;
            scroll_to_linked_setting = false;
            reset_settings_scroll = true;
        }
        if (show_search_tools) {
            ImGui::SameLine();
            const std::string count = found_last == 1 ? "1 found" : std::to_string(found_last) + " found";
            ImGui::TextDisabled("%s", count.c_str());
            ImGui::SameLine();
            if (Button("Clear", {}, HunterTheme::ButtonFace::Utility)) {
                search.clear();
                reset_settings_scroll = true;
            }
        }
        needle = Lower(search);
        if (needle.find_first_not_of(' ') == std::string::npos)
            needle.clear();
        const auto* selected_tab = categories[category];
        if (needle.empty() && (SameText(selected_tab, "Graphics") || SameText(selected_tab, "Picture"))) {
            const bool picture = SameText(selected_tab, "Picture");
            if (Button("Resolution & FPS", {}, HunterTheme::ButtonFace::Utility, !picture))
                OpenTab("Graphics");
            ImGui::SameLine();
            if (Button("Picture & effects", {}, HunterTheme::ButtonFace::Utility, picture))
                OpenTab("Picture");
        }
        const bool settings_locked = running || Busy();
        InsetList("settings-list",-S(100),theme_art);
        // The child creates its scrollbar on entry. Disable the controls inside it.
        ImGui::BeginDisabled(settings_locked);
        if (reset_settings_scroll) {
            if (!scroll_to_linked_setting) ImGui::SetScrollY(0.f);
            reset_settings_scroll = false;
        }
        if (preview_scroll >= 0)
            ImGui::SetScrollY(preview_scroll);
        found = 0;
        for (const auto *name : categories) {
            if (needle.empty() && name != categories[category])
                continue;
            ImGui::PushID(name);
            tab_now = name;
            pending_group = shown_group = nullptr;
            pending_tab = needle.empty() ? nullptr : name;
            const std::string_view tab = name;
            if (tab == "Graphics")
                GraphicsTab();
            else if (tab == "Extras")
                ExtrasTab();
            else if (tab == "Online")
                OnlineTab();
            for (const auto &row : Settings()) {
                if (tab != row.category)
                    continue;
                Group(row.group);
                const auto words = Words(row);
                if (!needle.empty() && !SearchFinds(needle, SearchText(row, words)))
                    continue;
                const bool linked = &row == linked_setting;
                if (linked && scroll_to_linked_setting) {
                    const float row_y = ImGui::GetCursorScreenPos().y - ImGui::GetWindowPos().y;
                    ImGui::SetScrollFromPosY(row_y, .16f);
                    scroll_to_linked_setting = false;
                }
                if (linked) ImGui::PushStyleColor(ImGuiCol_Text, gold);
                SettingRow(row, words);
                if (linked) ImGui::PopStyleColor();
            }
            ImGui::PopID();
        }
        if (!needle.empty())
            ElsewhereResults();
        pending_tab = pending_group = shown_group = tab_now = nullptr;
        found_last = needle.empty() ? 0 : found;
        if (!needle.empty() && !found)
            Hint("No matches. Try one word, such as boss, fps, vial, turn or shadow.");
        settings_scroll_max = ImGui::GetScrollMaxY();
        ImGui::EndDisabled();
        EndInsetList();
    }
