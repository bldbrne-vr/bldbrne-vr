// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    // Keep first-run guidance beside the game folder. A resolution warning takes precedence.
    void NewPlayerGraphicsNote() {
        if (game_folder_needed || profile.flat_screen || running || Working() ||
            (new_player_upscaler.empty() && !new_player_shadows_reduced) ||
            (benchmark_report && benchmark_report->error.empty() && !benchmark_report->cancelled))
            return;
        BeginBanner("new-player-graphics", gold, "TUNE PERFORMANCE");
        if (!new_player_upscaler.empty())
            ImGui::TextWrapped("Initial setup selected %s for your %s.",
                               new_player_upscaler.c_str(), system.gpu.c_str());
        if (new_player_shadows_reduced)
            ImGui::TextWrapped("Initial setup reduced distant shadows.");
        ImGui::TextWrapped("Test settings for your headset in 3-6 minutes. Review the results before applying.");
        ImGui::Dummy({0, S(4)});
        if (AccentButton("RUN PERF SCAN"))
            open_perf_scan = true;
        ImGui::SameLine();
        if (Button("Later", {0, S(36)})) {
            new_player_upscaler.clear();
            new_player_shadows_reduced = false;
        }
        EndBanner();
    }
    void GameFolderPanel() {
        const auto top = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        const float inset = S(20);
        const float field_width = width - 2.f*inset;
        auto* draw = ImGui::GetWindowDrawList();
        ImDrawListSplitter layers;
        layers.Split(draw, 2);
        layers.SetCurrentChannel(draw, 1);
        ImGui::Indent(inset);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(13));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {S(10), S(6)});
        ImGui::PushFont(brand_font);
        ImGui::TextColored({.91f,.82f,.67f,1.f}, "Game folder");
        if (!game_folder_needed) {
            constexpr const char* verified = "Bloodborne 1.09 verified";
            const float right = ImGui::GetCursorPosX() + field_width;
            ImGui::SameLine(right - ImGui::CalcTextSize(verified).x);
            ImGui::TextColored({.70f,.77f,.58f,1.f}, "%s", verified);
        }
        const bool previewing = ModPreviewActive();
        ImGui::BeginDisabled(running || Busy() || previewing);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,{S(12),S(7)});
        ImGui::SetNextItemWidth(field_width-S(98));
        const bool game_typed =
            TextField("##game-folder", profile.game, "Path to your Bloodborne folder");
        const bool game_done = ImGui::IsItemDeactivatedAfterEdit(); // typed, then left
        if (game_typed)
            ValidatePlaySetup();
        if (game_done)
            SaveChange();
        else if (game_typed)
            profile_pending = true;
        ImGui::SameLine();
        if (Button("Browse",{S(88),0}))
            ChooseGameFolder();
        ImGui::PopStyleVar();
        ImGui::EndDisabled();
        ImGui::PopFont();
        RefreshPlayDlc();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + field_width);
        if (game_folder_needed && !profile.game.empty()) {
            ImGui::TextColored(gold, "%s", setup_issue.c_str());
            if (!running && !Busy() && SmallButton("Copy error details"))
                CopyGameError();
        } else if (game_folder_needed)
            Hint("Choose the extracted Bloodborne 1.09 folder containing eboot.bin.");
        else {
            // No imported mods: no mods part at all (the user, 2026-12-13: "0 imported mods enabled"
            // should not show).
            const int count = PlayModCount();
            std::string line = PlayDlcFound() ? "The Old Hunters found" : "DLC not detected";
            if (const auto& source = GameSource(); !source.empty())
                line += "   /   Using " + source;
            if (count < 0)
                line += "   /   Check Mods";
            else if (count > 0)
                line += "   /   " + std::to_string(count) +
                        (count == 1 ? " imported mod enabled" : " imported mods enabled");
            line += std::string("   /   ") +
                    (profile.flat_screen ? profile.flat_first_person ? "Flat screen, first person" : "Flat screen" : StereoLabel(profile.SelectedStereo(GraphicsSystem())));
            ImGui::TextUnformatted(line.c_str());
        }
        if (previewing) {
            ImGui::TextColored(gold, "Launch uses saved mods. Apply or discard the preview to change game folders.");
            if (game_folder_needed) {
                if (SmallButton("Discard mod preview")) DiscardModPreview();
            } else if (SmallButton("Review mod changes")) OpenModLibrary();
        }
        ImGui::PopTextWrapPos();
        ImGui::PopStyleVar();
        const float bottom = ImGui::GetItemRectMax().y + S(14);
        ImGui::Unindent(inset);
        layers.SetCurrentChannel(draw, 0);
        HunterTheme::InsetPanel(draw, top, {top.x+width, bottom}, theme_art, S(1));
        if (theme_art.hardware.view) {
            const float center = top.x + width*.5f;
            HunterTheme::HardwarePiece(draw, theme_art, {center-S(32),top.y-S(6)},
                {center+S(32),top.y+S(12)}, {20,100}, {212,154}, IM_COL32(207,188,163,255));
        }
        layers.Merge(draw);
        ImGui::SetCursorScreenPos(top);
        ImGui::Dummy({width, bottom-top.y});
    }
    void PlayPage(float side_inset) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {S(10),S(8)});
        const auto content_start = ImGui::GetCursorScreenPos();
        const auto viewport = ImGui::GetWindowPos(), viewport_size = ImGui::GetWindowSize();
        const ImVec2 hero_pos{viewport.x-side_inset,content_start.y-S(24)};
        const float hero_width = viewport_size.x+2*side_inset;
        const float window_height = ImGui::GetIO().DisplaySize.y/S(1);
        const float section_gap = S(7.f + std::clamp((window_height-650.f)*.08f,0.f,10.f));
        const float extra_height = std::clamp((window_height-675.f)*.20f,0.f,64.f);
        const float hero_height = S(145 + extra_height);
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 hero_end{hero_pos.x + hero_width, hero_pos.y + hero_height};
        const float fade_height = hero_height*.30f;
        const float fade_top = hero_end.y-fade_height;
        const ImVec2 fade_end{hero_end.x,fade_top};
        draw->PushClipRect({hero_pos.x,viewport.y-S(20)},
                          {hero_end.x-S(12),viewport.y+viewport_size.y},false);
        if (theme_art.hero.view) {
            // Crop to cover the banner without stretching its architecture. Keep the sky visible.
            const float source_aspect = float(theme_art.hero.width) / theme_art.hero.height;
            const float target_aspect = hero_width / hero_height;
            ImVec2 uv0{0,0}, uv1{1,1};
            if (target_aspect > source_aspect) uv1.y = source_aspect / target_aspect;
            else {
                const float span = target_aspect / source_aspect;
                uv0.x = (1-span)*.5f;
                uv1.x = 1-uv0.x;
            }
            const float fade_v = uv1.y*(fade_top-hero_pos.y)/hero_height;
            const auto texture = theme_art.hero.Texture();
            draw->AddImage(texture,hero_pos,fade_end,uv0,{uv1.x,fade_v});
            draw->AddRectFilledMultiColor(hero_pos,fade_end,
                IM_COL32(0,0,0,95),IM_COL32(0,0,0,0),IM_COL32(0,0,0,24),IM_COL32(0,0,0,113));
            const int fade_vertex = draw->VtxBuffer.Size;
            draw->AddImage(texture,{hero_pos.x,fade_top},hero_end,{uv0.x,fade_v},uv1);
            // Match the shading at the join and let the leather show through at the bottom.
            draw->VtxBuffer[fade_vertex].col = IM_COL32(142,142,142,255);
            draw->VtxBuffer[fade_vertex+1].col = IM_COL32(231,231,231,255);
            draw->VtxBuffer[fade_vertex+2].col = IM_COL32(231,231,231,0);
            draw->VtxBuffer[fade_vertex+3].col = IM_COL32(142,142,142,0);
        } else {
            constexpr ImU32 sky = IM_COL32(17,24,29,255);
            draw->AddRectFilled(hero_pos,fade_end,sky);
            draw->AddRectFilledMultiColor({hero_pos.x,fade_top},hero_end,sky,sky,0,0);
        }
        draw->PopClipRect();
        const float title_x = content_start.x+S(2);
        const float title_y = hero_pos.y+S(34+extra_height*.4f);
        constexpr const char* title = "The hunt awaits.";
        constexpr const char* subtitle = "Return to Yharnam. See it with your own eyes.";
        ImGui::SetCursorScreenPos({title_x,title_y});
        ImGui::PushFont(display_font);
        const float title_width = ImGui::CalcTextSize(title).x;
        const float divider_y = title_y+ImGui::GetFontSize()+S(8);
        HunterTheme::WeatheredTitle(title,title_width,S(1));
        ImGui::PopFont();
        const float divider_width = title_width*.76f;
        HunterTheme::Divider(draw,{title_x,divider_y},divider_width,S(1));
        ImGui::PushFont(italic_font);
        ImGui::SetCursorScreenPos({title_x,divider_y+S(10)});
        ImGui::TextUnformatted(subtitle);
        ImGui::PopFont();
        ImGui::SetCursorScreenPos({content_start.x, hero_end.y - S(4)});
        ValidatePlaySetup();
        HuntStatus();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + section_gap);
        GameFolderPanel();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + section_gap);
#if BBVR_BRIDGE
        BridgeNotice();
#endif
        const bool resolution_warning = !profile.flat_screen && HighResolutionWarning();
        if (resolution_warning)
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + section_gap);
        else
            NewPlayerGraphicsNote();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(7));
        ImGui::BeginDisabled(running || Busy());
        if (!profile.flat_screen) SimplifiedRenderingOption();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(7));
        PlayStyleOption();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + section_gap);
        if (reveal_play_setup)
            ImGui::SetNextItemOpen(true);
        const bool setup_open = Header("Optional Setup: Desktop Mirror, DLC, Saves");
        if (reveal_play_setup) {
            ImGui::SetScrollHereY(0.0f);
            reveal_play_setup = false;
        }
        if (setup_open) OptionalSetup();
        ImGui::EndDisabled();
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {S(10), S(5)});
        // `line`: the rule above the title. `more`: extra space above it.
        const auto section_heading = [section_gap](const char* title, bool line = true,
                                                   float more = 0.f) {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + section_gap + more);
            if (line)
                ImGui::Separator();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(4));
            ImGui::PushFont(brand_font);
            ImGui::TextUnformatted(title);
            ImGui::PopFont();
        };
        section_heading("System & headset");
        StatusCards();
        section_heading("Texture upgrades");
        TextureUpgrades();
#ifdef _WIN32 // (the Linux launcher keeps its data through its own helper: no button there yet)
        // (No rule here: the last texture row closes with its own. 5 px more space.)
        section_heading("Shader cache", false, S(5));
        ShaderCacheSection();
#endif
        ImGui::PopStyleVar();
        ImGui::PopStyleVar();
    }
    void PlayButton(float height) {
        if (!setup_issue.empty() && !running && !Working()) {
            ImGui::PushStyleColor(ImGuiCol_Button, {.30f,.195f,.105f,1.f});
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, {.43f,.28f,.14f,1.f});
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, {.24f,.15f,.085f,1.f});
            ImGui::PushFont(logo_font);
            const char* action = game_folder_needed ? "CHOOSE GAME FOLDER" : "REVIEW SETUP";
            if (Button(action, {-1, height}, HunterTheme::ButtonFace::Gilt)) {
                if (game_folder_needed)
                    ChooseGameFolder();
                else {
                    reveal_play_setup = true;
                    repaint = 3; // open the section next frame, then apply its scroll target
                }
            }
            ImGui::PopFont();
            ImGui::PopStyleColor(3);
            return;
        }
        ImGui::BeginDisabled(running || Working() || !setup_issue.empty());
        ImGui::PushStyleColor(ImGuiCol_Button, {0.23f, 0.035f, 0.032f, 1});
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, {0.47f, 0.105f, 0.09f, 1});
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, {0.28f, 0.06f, 0.06f, 1});
        ImGui::PushFont(launch_font);
        const float letter_spacing = setup_issue.empty() ? (running ? 6.f : 5.f) : .3f;
        if (HunterTheme::LetteredButton(running               ? "HUNT IN PROGRESS"
                          : setup_issue.empty() ? "BEGIN THE HUNT"
                                                : "COMPLETE SETUP TO PLAY",
                          {-1, height}, theme_art, S(1), S(letter_spacing)))
            Try([&] { StartGame(); });
        ImGui::PopFont();
        ImGui::PopStyleColor(3);
        ImGui::EndDisabled();
        Details(setup_issue.c_str());
        if(pending_game_launch) {
            Hint("Detecting headset refresh rate before launch (90 FPS fallback)...");
            if(Button("Cancel launch")) benchmark_cancel=true;
        }
    }

    void PlayFooter(const std::string& footer, float content_inset, float content_width) {
        ImGui::PushFont(italic_font);
        const float text_width = ImGui::CalcTextSize(footer.c_str()).x;
        ImGui::SetCursorPosX(content_inset+std::max(0.f,(content_width-text_width)*.5f));
        if (text_width+S(172) < content_width) {
            const auto pos = ImGui::GetCursorScreenPos();
            const float center_y = pos.y+ImGui::GetFontSize()*.55f;
            auto* draw = ImGui::GetWindowDrawList();
            constexpr ImU32 ornament = IM_COL32(128,113,89,160);
            draw->AddLine({pos.x-S(86),center_y},{pos.x-S(13),center_y},ornament);
            draw->AddLine({pos.x+text_width+S(13),center_y},
                          {pos.x+text_width+S(86),center_y},ornament);
        }
        ImGui::PushTextWrapPos(content_inset+content_width);
        ImGui::TextColored({.76f,.71f,.62f,1},"%s",footer.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
    }
