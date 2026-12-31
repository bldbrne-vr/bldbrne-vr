// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
    static std::string SearchText(const Setting &row, const ControlsGuide::RowText &words) {
        std::string t = std::string(SectionTitle(row.category)) + " " + (row.group ? row.group : "") + " " +
                        words.label + " " + words.help + " " + row.details + " " + row.words;
        for (const auto &o : row.options)
            t += std::string(" ") + o.label;
        for (const auto &key : row.keys) {
            auto spaced = key;
            std::replace(spaced.begin(), spaced.end(), '_', ' ');
            t += " " + key + " " + spaced;
        }
        return Lower(t);
    }
    void NumberRow(const Setting &row, const ControlsGuide::RowText &words) {
        const auto &key = row.keys[0];
        const auto value = Value(key);
        const auto parsed = value ? NumberShown(row, *value) : std::nullopt;
        const int shown = parsed.value_or(row.fallback);
        const bool zero = row.zero && shown == 0;
        std::string text = zero ? row.zero : row.sign ? Signed(shown, row.unit)
                                                      : std::to_string(shown) + row.unit;
        if (!value)
            text += "  (default)";
        else if (!parsed)
            text = "Custom: " + *value;
        const bool style_locked = LockedByPlayStyle(row);
        if (style_locked)
            text = PlayStyleLockedText;
        const std::string sided = LeftHandedNow() ? LeftHandedDetails(row) : std::string{};
        Row(words.label.c_str(), words.help.c_str(), sided.empty() ? row.details : sided.c_str(), [&] {
            ImGui::BeginDisabled(style_locked);
            const int min = row.zero ? row.min - 1 : row.min;
            int slider = zero ? min : shown;
            if (StepSlider(slider, min, row.max, row.zero && slider < row.min ? 1 : row.step, text))
                Edit(key, row.zero && slider < row.min ? "0" : NumberValue(row, slider),
                     NumberValue(row, row.fallback));
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
                Edit(key, std::nullopt);
            ImGui::EndDisabled();
            Details(style_locked ? "The gamepad play style sets this while it plays."
                                 : "Right-click to restore the game default.");
        });
    }
    // Smooth stick turning works with smooth turning only: with a snap turn chosen its row is
    // locked, as on the game's own page (vr_page.h). What the game will turn by: the play
    // style's value, else the file's (or the pending edit), else the game default.
    static constexpr const char *NeedsSmoothTurningText = "Needs smooth turning";
    bool SnapTurningChosen() {
        std::optional<std::string> snap;
        if (const auto forced = VR::PlayStyle::ForcedValue(PlayStyleNow(), "snap_turn_deg"))
            snap = std::string(*forced);
        else if (snap = Value("snap_turn_deg"); !snap)
            snap = CodeDefault("snap_turn_deg");
        return snap && !SameValue(*snap, "0");
    }
    void SettingRow(const Setting &row, const ControlsGuide::RowText &words) {
        if (row.keys.front() == "dynamic_resolution") {
            const auto& key = row.keys.front();
            const auto& on = row.options[0];
            const auto& off = row.options[1];
            const bool enabled = !SameValue(Value(key).value_or("1"), off.values[0]);
            Row(words.label.c_str(), words.help.c_str(), row.details, [&] {
                const int pick = Combo(enabled ? on.label : off.label,
                                       {{on.label, enabled, true, ""}, {off.label, !enabled, true, ""}});
                if (pick >= 0)
                    Edit(key, row.options[size_t(pick)].values[0]);
            });
            return;
        }
        if (row.Number()) {
            NumberRow(row, words);
            return;
        }
        std::vector<std::optional<std::string>> values, effective, defaults;
        // Use the same lighting defaults as the runtime. Never change the reported VRAM.
        const auto vram = !profile.flat_screen && BaseVrLighting(GraphicsSystem()) ? 0 : CardBytes();
        bool any = false, defaults_known = true, by_card = false;
        for (const auto &key : row.keys) {
            values.push_back(ChoiceOverride(key, Value(key)));
            // Light attack stamina as the game reads the lines (StaminaPctAsRead): an old
            // melee_stamina=1 without a melee_stamina_pct line it reads is the full cost; a line it
            // refuses is not a value.
            if (key == "melee_stamina_pct")
                values.back() = StaminaPctAsRead(LinesOf(key), LinesOf("melee_stamina"));
            any |= bool(values.back());
            // A key the file lacks counts as its game default where that is known (a row that
            // sets two keys, one of them set by an older launcher's separate row).
            const auto card_default = CardDefault(key, vram);
            by_card |= card_default.has_value();
            defaults.push_back(card_default ? card_default : CodeDefault(key));
            defaults_known &= bool(defaults.back());
            effective.push_back(values.back() ? values.back() : defaults.back());
        }
        // What the play style sets of a row it only partly sets plays whatever the file holds.
        const bool style_partly = PartlyByPlayStyle(row);
        std::vector<std::optional<std::string>> style_sets(row.keys.size());
        if (style_partly)
            for (size_t j = 0; j < row.keys.size(); ++j)
                if (const auto forced = VR::PlayStyle::ForcedValue(PlayStyleNow(), row.keys[j])) {
                    style_sets[j] = std::string(*forced);
                    effective[j] = style_sets[j];
                    any = true;
                }
        // A choice that sets one of those otherwise is not offered.
        const auto against_style = [&](size_t i) {
            for (size_t j = 0; j < row.keys.size(); ++j)
                if (style_sets[j] && (row.options[i].values[j] == Keep ||
                                      !SameValue(*style_sets[j], row.options[i].values[j])))
                    return true;
            return false;
        };
        // The first option these values pick, -1 for none. Keep matches any value: the page's
        // snap turns leave the smooth speed as it is.
        const auto match = [&](const std::vector<std::optional<std::string>> &now) {
            for (size_t i = 0; i < row.options.size(); ++i) {
                bool same = true;
                for (size_t j = 0; j < now.size(); ++j)
                    same &= row.options[i].values[j] == Keep ||
                            (now[j] && SameValue(*now[j], row.options[i].values[j]));
                if (same)
                    return int(i);
            }
            return -1;
        };
        // 0: the game default (nothing in the file), i + 1: option i, -1: Custom.
        const int picked = any ? match(effective) : -1;
        const int selected = !any ? 0 : picked >= 0 ? picked + 1 : -1;
        const int default_option = defaults_known ? match(defaults) : -1;
        // Left-handed play: Move with names your thumb (the controllers trade hands); every other
        // row (and right-handed play) shows its own words, nothing made per frame.
        const bool sided_names = row.id && std::string_view(row.id) == "move_with" && LeftHandedNow();
        std::vector<std::string> sided_labels;
        if (sided_names)
            for (const auto &o : row.options)
                sided_labels.push_back(VR::Mirror::SideWords(o.label));
        const auto shown = [&](size_t i) {
            return sided_names ? sided_labels[i].c_str() : row.options[i].label;
        };
        std::string game_default = by_card ? "Auto" : "Game default";
        if (default_option >= 0)
            game_default += std::string(" (") + shown(size_t(default_option)) + ")";
        std::string custom = "Custom";
        for (const auto &v : values)
            custom += " / " + v.value_or("default");
        const auto& key = row.keys[0];
        const bool style_locked = LockedByPlayStyle(row);
        const bool fog_locked = key == "moon_shafts" && FogEnabled(Value("fog_banks"), vram);
        const bool turn_locked = key == "native_turn_warp" && SnapTurningChosen();
        const bool stone_locked = key == "stone_detail" && !ParallaxEnabled(Value("raised_bricks"));
        bool locked = style_locked || fog_locked || turn_locked || stone_locked;
        if (!locked && (key == "aa_mode" || key == "upscale_focus")) {
            const auto graphics = PendingGraphics();
            const auto stereo = profile.SelectedStereo(GraphicsSystem());
            locked = key == "aa_mode"
                ? UpscalerBypassesAa(graphics, stereo)
                : !FoveatedUpscaleAvailable(graphics, stereo);
        }
        const std::string sided = LeftHandedNow() ? LeftHandedDetails(row) : std::string{};
        Row(words.label.c_str(), words.help.c_str(), sided.empty() ? row.details : sided.c_str(), [&] {
            // An ini-only choice shows when the file holds it but is not offered (vr_page.h).
            std::vector<Pick> picks{{game_default.c_str(), selected == 0, true, ""}};
            std::vector<size_t> offered;
            for (size_t i = 0; i < row.options.size(); ++i)
                if (!row.options[i].ini_only && !against_style(i)) {
                    picks.push_back({shown(i), selected == int(i) + 1, true, ""});
                    offered.push_back(i);
                }
            ImGui::BeginDisabled(locked);
            const int pick = Combo(fog_locked     ? VR::CardTier::MoonGlowRequired
                                   : style_locked ? PlayStyleLockedText
                                   : turn_locked  ? NeedsSmoothTurningText
                                   : stone_locked ? "Needs Parallax"
                                   : selected < 0 ? custom.c_str()
                                   : selected == 0
                                       ? game_default.c_str()
                                       : shown(size_t(selected - 1)),
                                   picks);
            ImGui::EndDisabled();
            if (style_locked)
                Details("The gamepad play style sets this while it plays.");
            else if (turn_locked)
                Details("Choose a Smooth speed under Turning to use it. Your choice here is kept.");
            else if (stone_locked)
                Details("Enable Parallax under Film look to use Stone detail. Your choice here is kept.");
            else if (style_partly)
                Details("Third person with a gamepad always turns smoothly. The speed is still yours "
                        "to set.");
            // (Never what the play style sets: that stays the player's own value in the file.)
            if (pick == 0) {
                for (size_t j = 0; j < row.keys.size(); ++j)
                    if (!style_sets[j])
                        Edit(row.keys[j], std::nullopt);
            } else if (pick > 0) {
                const auto &option = row.options[offered[size_t(pick - 1)]];
                for (size_t j = 0; j < row.keys.size(); ++j)
                    if (option.values[j] != Keep && !style_sets[j])
                        Edit(row.keys[j], option.values[j]);
            }
        });
    }
    void CategoryDefaults(const std::string &name) {
        // Anti-aliasing is left alone while an upscaler bypasses it, as the page does (DIBR
        // runs every upscaler but DLSS 5).
        const auto pending = PendingGraphics();
        const bool aa_locked = UpscalerBypassesAa(pending, profile.SelectedStereo(GraphicsSystem()));
        // Rows a gamepad play style sets are left alone too: they hold the player's motion values,
        // which come back as they were on Motion.
        for (const auto &row : Settings())
            if (name == row.category && !(aa_locked && row.keys[0] == "aa_mode") &&
                !LockedByPlayStyle(row))
                for (const auto &key : row.keys)
                    if (!VR::PlayStyle::IsForced(PlayStyleNow(), key))
                        Edit(key, std::nullopt);
        if (name == "Online") { // (its rows are the tab's own: ui_online.inl)
            Edit("coop_boss_hp_pct", std::nullopt);
            Edit("coop_enemy_hp_pct", std::nullopt);
            Edit("coop_difficulty", std::nullopt);
            Edit("coop_shared_items", std::nullopt);
            Edit("coop_independent_drops", std::nullopt);
            Edit("coop_personal_treasures", std::nullopt);
            Edit("coop_shared_boss_progression", std::nullopt);
            Edit("coop_seamless", std::nullopt);
            Edit("friends_glyphs", std::nullopt);
            Edit("friends_port_mapping", std::nullopt);
            Edit("ui_partner_tags", std::nullopt); // (shown)
            Edit("friends_coop", std::nullopt); // (on; the password stays)
        }
        if (name == "Graphics") {
            // Output scale back to the headset's panel (0 when it is not known), the upscaler off
            // and DLSS 5's own fields at their defaults.
            auto f = PendingGraphics();
            const auto *h = KnownHeadset();
            f[1] = (h ? PanelScale(*h) : std::nullopt).value_or(0);
            f[2] = 0;
            f[3] = f[4] = 1;
            f[5] = 0;
            for (const int i : {6, 7, 8, 9})
                f[i] = DefaultGraphics[i];
            SetGraphics(f);
        }
        status = !HasUiEdits() ? "Already at the game defaults."
                               : PendingStatus;
    }
