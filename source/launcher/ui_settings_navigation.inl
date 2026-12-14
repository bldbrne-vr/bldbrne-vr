// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    // The VR settings page's headings, drawn above the first row shown under them (a search shows
    // only the tabs and groups it finds): a search result's tab, which opens it, and a group.
    const char *pending_tab{}, *pending_group{}, *shown_group{};
    const Setting *linked_setting{};
    bool scroll_to_linked_setting{};
    std::string needle; // the search, lower case
    int found{};        // rows shown this frame
    bool reset_settings_scroll{};
    // One launcher tab, two independent groups. Preserve the game's category names
    // for linked controls, saved keys and the scope of each Defaults button.
    static const char* SectionTitle(const char* name) {
        if (SameText(name, "Graphics")) return "Graphics / Resolution & FPS";
        if (SameText(name, "Picture")) return "Graphics / Picture & effects";
        return name;
    }
    static std::string DefaultsLabel(const char* name) {
        return std::string(SameText(name, "Graphics") ? "Output" : name) + " defaults";
    }
    static bool SameText(const char *a, const char *b) {
        return a == b || (a && b && std::string_view(a) == b);
    }
    static std::string Lower(std::string t) {
        std::transform(t.begin(), t.end(), t.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
        return t;
    }
    // A row's group from here on: its heading waits for the first row shown.
    void Group(const char *group) {
        if (!SameText(group, shown_group))
            pending_group = shown_group = group;
    }
    void Headings() {
        if (pending_tab) {
            ImGui::Dummy({0, S(found ? 10 : 2)});
            ImGui::PushFont(brand_font);
            ImGui::PushStyleColor(ImGuiCol_Text, gold);
            const std::string open = std::string(SectionTitle(pending_tab)) + "  >";
            if (ImGui::Selectable(open.c_str(), false, 0, ImGui::CalcTextSize(open.c_str())))
                OpenTab(pending_tab);
            ImGui::PopStyleColor();
            ImGui::PopFont();
            if (HunterTheme::TooltipHovered()) {
                const std::string tip = std::string("Open ") + SectionTitle(pending_tab);
                HunterTheme::Tooltip(S(1),tip.c_str());
            }
            pending_tab = nullptr;
        }
        if (pending_group) {
            ImGui::Dummy({0, S(6)});
            ImGui::PushFont(brand_font);
            ImGui::TextColored(gold, "%s", pending_group);
            ImGui::PopFont();
            ImGui::Separator();
            pending_group = nullptr;
        }
        ++found;
    }
    void OpenTab(std::string_view name) {
        const auto &categories = Categories();
        for (int i = 0; i < int(categories.size()); ++i)
            if (name == categories[i])
                category = i;
        search.clear();
        reset_settings_scroll = true;
        linked_setting = nullptr;
        scroll_to_linked_setting = false;
    }
