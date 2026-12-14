// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    bool ModPreviewActive() const {
        return mod_selection && mod_report.priority_changed;
    }
    void DiscardModPreview() {
        mod_selection.reset();
        mod_note.clear();
        mod_refresh = true;
        confirm_mod_removal = false;
    }
    void OpenModLibrary() {
        if (page != 4 && !Working() && !ModPreviewActive()) {
            mod_refresh = true;
            mod_selection.reset();
        }
        page = 4;
    }
    // Reorder the view only when a worker returns a preview. The folders and
    // persisted order stay unchanged until Enable or Apply.
    void PreviewModOrder() {
        const int position = mod_report.options.position;
        if (!mod_selection || position < 0 || size_t(position) >= mod_report.positions) return;
        const auto it = std::find_if(mods.begin(), mods.end(), [&](const auto& item) {
            return item.path == mod_selection->path;
        });
        if (it == mods.end()) return;
        mods.erase(it);
        auto dest = mods.begin();
        for (int remaining = position; dest != mods.end() && remaining > 0; ++dest)
            if (!dest->Interrupted()) --remaining;
        mods.insert(dest, *mod_selection);
    }
    Mods::ZipPreview mod_zip;
    size_t zip_choice{};
    bool confirm_without_mods{};
    void BbhostWarning() {
        ImGui::TextColored(ImVec4{.96f,.70f,.50f,1}, "Possible bbhost package");
        ImGui::TextWrapped("This launcher skips the plugin DLLs and TOML patches. If the mod requires them, "
                           "leave it disabled and look for a shadPS4 version.");
    }
    void ZipChoice() {
        ImGui::TextWrapped("%s", PathText(mod_zip.zip.filename()).c_str());
        Hint(mod_zip.folders.size() > 1
            ? "Choose one game folder. Import this archive again to add another option separately."
            : "Review the game files before importing.");
        ImGui::BeginDisabled(Working() || running || bool(pending_game_launch));
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##zip-folder", mod_zip.folders[zip_choice].c_str())) {
            for (size_t i = 0; i < mod_zip.folders.size(); ++i) {
                ImGui::PushID(int(i));
                if (ImGui::Selectable(mod_zip.folders[i].c_str(), zip_choice == i)) zip_choice = i;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (mod_zip.skipped) {
            ImGui::TextWrapped("%zu %s. Only supported game assets are imported.", mod_zip.skipped,
                mod_zip.skipped == 1 ? "other file will be skipped" : "other files will be skipped");
            if (mod_zip.HasBbhostExtras(zip_choice)) BbhostWarning();
            else Hint("Installers, DLLs and external patches are never run. Mods that depend on them may be incomplete.");
        }
        if (Button("Import game files", {}, HunterTheme::ButtonFace::Gilt))
            Try([&] { ImportMod(mod_zip.zip, mod_zip.token, zip_choice); });
        ImGui::SameLine();
        if (Button("Cancel")) mod_zip = {};
        ImGui::EndDisabled();
        if (!mod_note.empty()) ImGui::TextWrapped("%s", mod_note.c_str());
    }
    void ModsPage() {
        Title(nullptr, "Mod library");
        if (game_folder_needed) {
            Hint("Choose your Bloodborne game folder on Play to see its installed mods.");
            if (Button("Open Play", {}, HunterTheme::ButtonFace::Gilt)) page = 0;
            return;
        }
        RefreshMods();
        if (!mod_zip.folders.empty()) { ZipChoice(); return; }
        const bool compact = ImGui::GetIO().DisplaySize.y < S(700);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {S(10), S(compact ? 6 : 8)});
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {S(12), S(5)});
        const float action_height = std::max(S(36), ImGui::GetFrameHeight());
        const float review_height = std::max(S(30), ImGui::GetFrameHeight());
        const float cell_pad_y = S(4);
        const float row_content = std::max(review_height, 2 * ImGui::GetTextLineHeight());
        const float row_height = row_content + 2 * cell_pad_y;
        const bool previewing = ModPreviewActive();
        if (previewing) {
            ImGui::TextColored(gold, "Unsaved mod changes");
            Hint(mod_selection->enabled
                ? "Apply changes below or discard this preview before switching mods. Closing the launcher discards it."
                : "Enable this mod below to save changes. Closing the launcher discards this preview.");
        } else Hint(mod_import_hint);
        ImGui::BeginDisabled(Working() || bool(pending_game_launch));
        ImGui::BeginDisabled(running || previewing);
        // Lift the label about 1.5 logical pixels to center it inside the gilt rim.
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, {0.5f, 0.35f});
        const bool import_zip = Button("Import mod", {S(132), action_height}, HunterTheme::ButtonFace::Gilt);
        ImGui::PopStyleVar();
        if (import_zip)
            Try([&] { PickModZip(); });
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (Button(previewing ? "Discard preview" : "Rescan", {0, action_height},
                   HunterTheme::ButtonFace::Utility)) {
            DiscardModPreview();
            ImGui::EndDisabled();
            ImGui::PopStyleVar(2);
            return;
        }
        if (!previewing && (!mod_list_ok || std::any_of(mods.begin(), mods.end(), [](const auto& m) { return m.enabled; }))) {
            ImGui::BeginDisabled(running || !setup_issue.empty());
            if (!confirm_without_mods) {
                ImGui::SameLine();
                if (Button("Play without mods", {0, action_height}, HunterTheme::ButtonFace::Utility))
                    confirm_without_mods = true;
            } else {
                Hint("Skip imported mods for one session. Manual mods stay active. Avoid saves that require missing mods.");
                if (Button("Play once", {}, HunterTheme::ButtonFace::Gilt)) {
                    confirm_without_mods = false;
                    Try([&] { StartGame(true); });
                }
                ImGui::SameLine();
                if (Button("Cancel")) confirm_without_mods = false;
            }
            ImGui::EndDisabled();
        } else confirm_without_mods = false;
        ImGui::EndDisabled();
        if (running) Hint("You can review files now. Close the game to import, switch or remove mods.");
        if (!mod_note.empty()) ImGui::TextWrapped("%s", mod_note.c_str());
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(compact ? 4 : 8));
        ImGui::PushFont(brand_font);
        ImGui::TextColored(gold, previewing ?
            "Imported mods  /  Preview" : "Imported mods");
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
            int rank = 0;
            for (const auto& pkg : mods) {
                const auto name = (pkg.Interrupted() ? std::string{} : std::to_string(++rank) + ". ") +
                                  PathText(pkg.path.stem());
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
                ImGui::BeginDisabled(previewing || Working() || bool(pending_game_launch));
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
                ImGui::TextWrapped("This unfinished copy is inactive. Remove it before importing the archive again.");
            else {
                if (mod_report.positions > 1) {
                    auto proposed = mod_report.options;
                    const int pos = proposed.position;
                    ImGui::BeginDisabled(running || Working() || bool(pending_game_launch));
                    ImGui::SetNextItemWidth(S(145));
                    const char* mode = proposed.mode == "strict" ? "Strict" :
                                       proposed.mode == "priority" ? "Priority" : "Smart";
                    if (ImGui::BeginCombo("##mod-compatibility", mode)) {
                        if (ImGui::Selectable("Smart (recommended)", proposed.mode == "smart")) proposed.mode = "smart";
                        if (ImGui::Selectable("Priority", proposed.mode == "priority")) proposed.mode = "priority";
                        if (ImGui::Selectable("Strict", proposed.mode == "strict")) proposed.mode = "strict";
                        ImGui::EndCombo();
                    }
                    ImGui::SameLine();
                    ImGui::Text("Priority %d of %zu", pos + 1, mod_report.positions);
                    ImGui::SameLine();
                    ImGui::BeginDisabled(pos == 0);
                    if (Button("Up", {}, HunterTheme::ButtonFace::Utility)) --proposed.position;
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::BeginDisabled(size_t(pos + 1) >= mod_report.positions);
                    if (Button("Down", {}, HunterTheme::ButtonFace::Utility)) ++proposed.position;
                    ImGui::EndDisabled();
                    ImGui::EndDisabled();
                    if (proposed.mode != mod_report.options.mode || proposed.position != pos)
                        Try([&] { CheckMod(pkg, proposed); });
                    Hint(mod_report.options.mode == "smart"
                        ? "Recommended for all mods. Smart combines compatible edits. If two mods change the same thing, the higher one wins."
                        : mod_report.options.mode == "priority"
                        ? "For each shared file, only the highest mod's copy is used. Applies to all mods."
                        : "Two mods cannot replace the same file. Choose Smart to try combining them.");
                }
                if (!previewing && !pkg.enabled && mod_report.positions > 1)
                    Hint("Preview with this mod enabled. Changes are saved when you enable it.");
                if (mod_report.files) {
                    if (!mod_report.has_file_list)
                        Hint("No original file list is available. Reimport the archive to check for missing or incomplete files.");
                    ImGui::Text("%zu files in this mod  /  %zu automatic resolutions  /  %zu overrides",
                        mod_report.files, mod_report.resolved.size(),
                        mod_report.overrides.size() + mod_report.warnings.size());
                }
                if (mod_report.bbhost_extras) BbhostWarning();
                if (!mod_report.cautions.empty() && ImGui::TreeNode("VR compatibility notes")) {
                    for (const auto& text : mod_report.cautions) ImGui::TextWrapped("%s", text.c_str());
                    ImGui::TreePop();
                }
                if (!mod_report.conflicts.empty()) {
                    ImGui::TextColored(ImVec4{.96f,.70f,.50f,1}, "Cannot apply this combination");
                    Hint(previewing
                        ? "Check the files below. To switch mods, select Discard preview at the top."
                        : "Check the files below. You can keep your current setup or disable a conflicting mod.");
                } else if (!mod_report.warnings.empty())
                    ImGui::TextWrapped("Some changes overlap. Review which mod wins below. Move a mod up to give it priority.");
                if (!mod_report.overrides.empty())
                    ImGui::TextWrapped("Imported mods take priority over the existing shadPS4 files listed below.");
                if (!mod_report.overrides.empty() && !mod_report.shared.empty())
                    Hint("Archives from the existing shadPS4 installation are replaced whole.");
                const size_t count = mod_report.conflicts.size() + mod_report.warnings.size() +
                                     mod_report.overrides.size() + mod_report.resolved.size();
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
                        size_t n = i;
                        for (const auto* list : {&mod_report.conflicts, &mod_report.warnings,
                                                 &mod_report.overrides, &mod_report.resolved}) {
                            if (n < list->size()) {
                                ImGui::TextWrapped("%s", (*list)[n].c_str());
                                break;
                            }
                            n -= list->size();
                        }
                    }
                    EndInsetList();
                }
            }
            ImGui::BeginDisabled(running || Working() || bool(pending_game_launch));
            if (!pkg.Interrupted()) {
                if (pkg.enabled && mod_report.conflicts.empty() && mod_report.positions > 1) {
                    if (Button(previewing ? "Apply changes" : "Rebuild compatibility", {0, action_height},
                               HunterTheme::ButtonFace::Gilt)) Try([&] { ApplyMod(pkg); });
                    ImGui::SameLine();
                }
                ImGui::BeginDisabled(pkg.enabled ? previewing : !mod_report.conflicts.empty());
                const char* action = pkg.enabled ? "Disable" :
                    !mod_report.warnings.empty() || !mod_report.overrides.empty() ? "Enable with overrides" :
                    mod_report.pending ? "Apply and enable" : "Enable";
                if (Button(action, {0, action_height}, HunterTheme::ButtonFace::Gilt))
                    Try([&] {
                        ToggleMod(pkg);
                    });
                ImGui::EndDisabled();
            }
            if (pkg.enabled && !previewing) Hint("Disable the mod to remove its imported files.");
            if (!pkg.enabled && !previewing) {
                if (!confirm_mod_removal) {
                    if (!pkg.Interrupted()) ImGui::SameLine();
                    if (Button(pkg.path.extension() == ".removing" ? "Retry removal" : "Remove mod",
                               {S(120), action_height}, HunterTheme::ButtonFace::Standard))
                        confirm_mod_removal = true;
                } else {
                    ImGui::TextWrapped("Delete the imported copy of %s? You can import the archive again.", title.c_str());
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
