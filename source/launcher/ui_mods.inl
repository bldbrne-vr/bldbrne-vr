// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    void ModsPage() {
        Title(nullptr, "Mod library");
        if (game_folder_needed) {
            Hint("Choose your Bloodborne game folder on Play to see its installed mods.");
            if (Button("Open Play", {}, HunterTheme::ButtonFace::Gilt)) page = 0;
            return;
        }
        RefreshMods();
        const bool compact = ImGui::GetIO().DisplaySize.y < S(700);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {S(10), S(compact ? 6 : 8)});
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {S(12), S(5)});
        const float action_height = std::max(S(36), ImGui::GetFrameHeight());
        const float review_height = std::max(S(30), ImGui::GetFrameHeight());
        const float cell_pad_y = S(4);
        const float row_content = std::max(review_height, 2 * ImGui::GetTextLineHeight());
        const float row_height = row_content + 2 * cell_pad_y;
        Hint(mod_import_hint);
        ImGui::BeginDisabled(Working() || bool(pending_game_launch));
        ImGui::BeginDisabled(running);
        // Lift the label about 1.5 logical pixels to center it inside the gilt rim.
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, {0.5f, 0.35f});
        const bool import_zip = Button("Import ZIP", {S(132), action_height}, HunterTheme::ButtonFace::Gilt);
        ImGui::PopStyleVar();
        if (import_zip)
            Try([&] { PickModZip(); });
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (Button("Rescan", {S(96), action_height}, HunterTheme::ButtonFace::Utility)) {
            mod_selection.reset();
            mod_note.clear();
            mod_refresh = true;
        }
        ImGui::EndDisabled();
        if (running) Hint("You can review files now. Close the game to import, switch or remove mods.");
        if (!mod_note.empty()) ImGui::TextWrapped("%s", mod_note.c_str());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(compact ? 4 : 8));
        ImGui::PushFont(brand_font);
        ImGui::TextColored(gold, "Imported mods");
        ImGui::PopFont();
        const auto rows = std::clamp<size_t>(mods.size(), 1, 4);
        // InsetList has a 5 px rim and 4 px of inner padding on each end.
        const float list_padding = 2 * (S(5) + S(4));
        InsetList("mod-library", list_padding + rows * row_height, theme_art);
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, {ImGui::GetStyle().CellPadding.x, cell_pad_y});
        if (mods.empty())
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + std::floor((row_height - ImGui::GetTextLineHeight()) * .5f));
        if (!mod_list_ok) Hint("The list could not be read. Check your game folder and select Rescan.");
        else if (mods.empty()) Hint("No mods imported for this game folder yet.");
        else if (ImGui::BeginTable("packages", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH)) {
            ImGui::TableSetupColumn("Mod", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, S(132));
            ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, S(88));
            for (const auto& pkg : mods) {
                const auto name = PathText(pkg.path.stem());
                const bool selected = mod_selection && mod_selection->path == pkg.path;
                const char* state = pkg.Interrupted() ? (pkg.path.extension() == ".importing" ? "Import unfinished" : "Removal unfinished")
                                                     : pkg.enabled ? "Enabled" : "Disabled";
                ImGui::TableNextRow(0, row_height);
                if (selected) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(118,88,50,44));
                ImGui::TableSetColumnIndex(0);
                // A long filename can wrap. Center all three cells against that actual height.
                const float text_height = ImGui::CalcTextSize(name.c_str(), nullptr, false,
                    std::max(1.f, ImGui::GetContentRegionAvail().x)).y;
                const float content_height = std::max(row_content, text_height);
                const auto center_cell = [content_height](float height) {
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + std::floor((content_height - height) * .5f));
                };
                center_cell(text_height);
                ImGui::TextWrapped("%s", name.c_str());
                ImGui::TableSetColumnIndex(1);
                center_cell(ImGui::GetTextLineHeight());
                ImGui::TextColored(pkg.Interrupted() ? ImVec4{.96f,.70f,.50f,1} : pkg.enabled ? gold : muted, "%s", state);
                ImGui::TableSetColumnIndex(2);
                center_cell(review_height);
                ImGui::PushID(PathText(pkg.path).c_str());
                ImGui::BeginDisabled(Working() || bool(pending_game_launch));
                if (Button("Review", {S(82), review_height}, HunterTheme::ButtonFace::Utility, selected)) Try([&] {
                    CheckMod(pkg);
                    mod_selection.reset();
                });
                ImGui::EndDisabled();
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::PopStyleVar();
        EndInsetList();
        if (mod_selection) {
            const auto pkg = *mod_selection;
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(compact ? 4 : 8));
            const auto title = PathText(pkg.path.stem());
            ImGui::PushFont(brand_font);
            ImGui::PushStyleColor(ImGuiCol_Text, gold);
            ImGui::TextWrapped("%s", title.c_str());
            ImGui::PopStyleColor();
            ImGui::PopFont();
            if (pkg.Interrupted())
                ImGui::TextWrapped("This unfinished copy is inactive. Remove it before importing the ZIP again.");
            else {
                if (mod_report.files) {
                    if (!mod_report.has_file_list)
                        Hint("No original file list is available. Reimport the ZIP to check for missing or incomplete files.");
                    const auto overlaps = mod_report.overrides.size();
                    if (overlaps)
                        ImGui::Text("%zu game file%s  /  %zu overlap%s with existing installation files",
                                    mod_report.files, mod_report.files == 1 ? "" : "s",
                                    overlaps, overlaps == 1 ? "" : "s");
                    else if (mod_report.conflicts.empty())
                        ImGui::Text("%zu game file%s  /  No overlaps with enabled mods", mod_report.files, mod_report.files == 1 ? "" : "s");
                    else ImGui::Text("%zu game file%s", mod_report.files, mod_report.files == 1 ? "" : "s");
                }
                if (!mod_report.conflicts.empty())
                    ImGui::TextColored(ImVec4{.96f,.70f,.50f,1}, "Needs attention");
                if (!mod_report.overrides.empty())
                    ImGui::TextWrapped("This mod's files take priority while enabled. Disabling it restores the existing copies.");
                if (!mod_report.shared.empty())
                    Hint("Gameplay or item-text archives are replaced whole. Changes inside them may conflict.");
                const size_t count = mod_report.conflicts.size() + mod_report.overrides.size();
                constexpr size_t per_page = 12;
                if (count > per_page) {
                    ImGui::Text("File checks %zu-%zu of %zu", mod_file_page + 1,
                                std::min(count, mod_file_page + per_page), count);
                    ImGui::BeginDisabled(mod_file_page == 0);
                    if (Button("Previous files")) mod_file_page -= per_page;
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::BeginDisabled(mod_file_page + per_page >= count);
                    if (Button("Next files")) mod_file_page += per_page;
                    ImGui::EndDisabled();
                }
                if (mod_file_page < count) {
                    const auto visible = std::min<size_t>(count - mod_file_page, 5);
                    InsetList("mod-file-checks", list_padding + ImGui::GetTextLineHeight() +
                        (visible - 1) * ImGui::GetTextLineHeightWithSpacing(), theme_art);
                    for (size_t i = mod_file_page; i < std::min(count, mod_file_page + per_page); ++i) {
                        if (i < mod_report.conflicts.size()) ImGui::TextWrapped("%s", mod_report.conflicts[i].c_str());
                        else ImGui::TextWrapped("%s", mod_report.overrides[i - mod_report.conflicts.size()].c_str());
                    }
                    EndInsetList();
                }
            }
            ImGui::BeginDisabled(running || Working() || bool(pending_game_launch));
            if (!pkg.Interrupted()) {
                ImGui::BeginDisabled(!pkg.enabled && !mod_report.conflicts.empty());
                const char* action = pkg.enabled ? "Disable" : mod_report.overrides.empty() ? "Enable" : "Enable with these overrides";
                if (Button(action, {0, action_height}, HunterTheme::ButtonFace::Gilt))
                    Try([&] {
                        ToggleMod(pkg);
                    });
                ImGui::EndDisabled();
            }
            if (pkg.enabled) Hint("Disable the mod to remove its imported files.");
            if (!pkg.enabled) {
                if (!confirm_mod_removal) {
                    if (!pkg.Interrupted()) ImGui::SameLine();
                    if (Button(pkg.path.extension() == ".removing" ? "Retry removal" : "Remove mod",
                               {S(120), action_height}, HunterTheme::ButtonFace::Standard))
                        confirm_mod_removal = true;
                } else {
                    ImGui::TextWrapped("Delete the imported copy of %s? You can import the ZIP again.", title.c_str());
                    if (Button("Delete imported copy", {0, action_height})) {
                        Try([&] { RemoveMod(pkg); });
                    }
                    ImGui::SameLine();
                    if (Button("Cancel removal", {0, action_height}, HunterTheme::ButtonFace::Utility))
                        confirm_mod_removal = false;
                }
            }
            ImGui::EndDisabled();
        }
        ImGui::PopStyleVar(2);
    }
