// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
    bool WideMirrorOption(bool& enabled) {
        const bool changed = Checkbox("Full FPS wide desktop mirror", &enabled);
        HelpMarker("The mirror combines both eyes when possible. The default single-eye window "
                   "updates at up to 30 fps and uses fewer resources.");
        ImGui::PushFont(sidebar_tag_font);
        Hint("Shows a wide, fullscreen view at the game's frame rate for streaming or recording. "
             "On a 16:9 display, the picture fills the frame.");
        ImGui::PopFont();
        return changed;
    }
    bool MirrorStabilizationOption(bool& enabled, bool wide_mirror) {
        ImGui::BeginDisabled(!wide_mirror);
        const bool changed = Checkbox("Head stabilization (desktop mirror only)", &enabled);
        ImGui::EndDisabled();
        HelpMarker("Smooths small head movements with a slight crop. Requires the full FPS wide "
                   "desktop mirror. Applies on the next launch.");
        return changed;
    }
    // No desktop mirror (vr.ini desktop_mirror=0; the user, 2026-12-28): the headset's frames never
    // go to the window. The wide mirror writes that line itself (LaunchIni), so it and this box
    // take each other off. True: the wide mirror was taken off here.
    bool NoMirrorTicked(bool wide_mirror) {
        const auto value = Value("desktop_mirror");
        return !wide_mirror && value && MirrorOff(*value);
    }
    bool NoMirrorOption(bool& wide_mirror) {
        bool none = NoMirrorTicked(wide_mirror), took_wide = false;
        if (Checkbox("No desktop mirror", &none))
            Try([&] {
                RequireStopped();
                // (Off again: the line as the file has it, unless that is the 0 itself.)
                const auto file = VR::Ini::ValueOf(ini, "desktop_mirror");
                Edit("desktop_mirror", none                        ? std::optional<std::string>("0")
                                       : file && !MirrorOff(*file) ? file
                                                                   : std::nullopt);
                took_wide = none && std::exchange(wide_mirror, false);
            });
        HelpMarker("The game window stays on its last picture while you play, so your PC does a "
                   "little less work. Loading screens and menus can still show there. Applies on "
                   "the next launch.");
        return took_wide;
    }
    void SimplifiedRenderingOption() {
        const auto& gpu = GraphicsSystem();
        constexpr const char* help =
            "Builds both eyes from one view to reduce GPU load. At 90 Hz, it aims for 90 FPS "
            "and can drop to 45 FPS in demanding areas, then try 90 again. "
            "Small artifacts can appear near object edges. Applies on the next launch.";
        const bool auto_dibr = StartupStereo(gpu) == StereoPreset::Dibr;
        bool dibr = profile.SelectedStereo(gpu) == StereoPreset::Dibr;
        if (Checkbox(StereoLabel(StereoPreset::Dibr), &dibr))
            Try([&] {
                RequireStopped();
                auto updated = profile;
                updated.stereo = dibr        ? StereoChoice::Dibr
                                 : auto_dibr ? StereoChoice::Native
                                             : StereoChoice::Auto;
                SaveUiProfile(updated);
                profile.stereo = updated.stereo;
                status = std::string(StereoLabel(profile.SelectedStereo(gpu))) +
                         " applies on the next launch.";
            });
        Details(help);
        HelpMarker(help);
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(gold, "8 GB card or very poor performance? Try it.");
        Hint(gpu.multiview_limited && profile.stereo == StereoChoice::Auto
                 ? "Auto uses Simplified Rendering because this driver lacks multiview."
             : auto_dibr && profile.stereo == StereoChoice::Auto
                 ? "Simplified Rendering is the default on this AMD card. Untick it for native stereo."
                 : "Builds the second eye from depth to reduce GPU load. Small edge artifacts are possible.");
    }
    // Play style (core/vr/play_style.h, vr.ini play_style): motion controls, or a gamepad in
    // first or third person. A gamepad style sets the motion settings it cannot use while it
    // plays (their rows show locked) and never writes them: back on Motion they are yours again.
    void PlayStyleOption() {
        using VR::PlayStyle::Style;
        // Short names in the box; the line under it says what the chosen one is.
        static constexpr std::array<std::pair<const char *, Style>, 3> styles{{
            {"First Person / Motion", Style::Motion},
            {"First Person / Gamepad", Style::PadFirst},
            {"Third Person / Gamepad", Style::PadThird},
        }};
        const Style current = PlayStyleNow();
        // Flat Screen (no headset: the user, 2026-12-09, "an option in the main, under third
        // person/gamepad"): not a VR play style but the launch's own choice (profile.flat_screen),
        // shown as the box's fourth entry; its two settings appear under the box while it is picked.
        static constexpr const char *FlatLabel = "Flat / Third Person";
        // ... and in first person (the user, 2026-12-24: "under flat / gamepad").
        static constexpr const char *FlatFirstLabel = "Flat / First Person";
#ifdef _WIN32
        const bool flat = profile.flat_screen, flat_first = flat && profile.flat_first_person;
#else
        const bool flat = false, flat_first = false; // (the Linux launcher prepares its own start:
                                                     // no flat start yet)
#endif
        std::vector<Pick> picks;
        for (const auto &[label, style] : styles)
            picks.push_back({label, !flat && style == current, true, ""});
#ifdef _WIN32
        picks.push_back({FlatLabel, flat && !flat_first, true, ""});
        picks.push_back({FlatFirstLabel, flat_first, true, ""});
#endif
        // A little room above and below sets the row apart from its neighbours.
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(4));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {S(12), S(7)});
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored({.91f, .82f, .67f, 1.f}, "Play style");
        constexpr const char *help =
            "Use motion controllers in first person or a gamepad in first or third person. "
            "Your motion settings return when you switch back. "
#ifdef _WIN32
            "Both flat views let you switch freely between a gamepad and mouse and keyboard. "
#endif
            "Applies on the next launch.";
        HelpMarker(help);
        ImGui::SameLine(0.f, S(12));
        ImGui::SetNextItemWidth(S(ValueWidth + 40));
        ImGui::PushID("play_style");
        const int pick = Combo(flat_first ? FlatFirstLabel
                               : flat     ? FlatLabel
                                          : styles[size_t(current)].first,
                               picks);
        ImGui::PopID();
        const float row_height = ImGui::GetFrameHeight(); // the box's, with its padding
        ImGui::PopStyleVar();
        // Left-handed right beside it (the user, 2026-11-25), centred on the box's height.
        ImGui::SameLine(0.f, S(18));
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (row_height - ImGui::GetFrameHeight()) * .5f);
        ImGui::BeginDisabled(flat); // Flat play has no tracked hands to swap.
        LeftHandedOption(current);
        ImGui::EndDisabled();
#ifdef _WIN32
        const bool picked_flat = pick >= int(styles.size());
        const bool picked_first = pick == int(styles.size()) + 1;
        if (pick >= 0 && (picked_flat != flat || picked_first != flat_first))
            Try([&] {
                RequireStopped();
                auto updated = profile;
                updated.flat_screen = picked_flat;
                updated.flat_first_person = picked_first;
                SaveUiProfile(updated);
                profile = std::move(updated);
                status = picked_flat ? "Flat screen on the next launch (no headset)."
                                     : "Headset on the next launch.";
            });
#else
        const bool picked_flat = false;
#endif
        if (pick >= 0 && !picked_flat && styles[size_t(pick)].second != current)
            Try([&] {
                RequireStopped();
                SetPlayStyle(styles[size_t(pick)].second);
            });
        // (Third person as the game reads first_person: VR::Mirror::ThirdPersonWord, "0" or "0.0".)
        const auto first_person = Value("first_person");
        if (flat) {
            Hint("Press Tab to switch between first and third person. "
                 "Click the mouse wheel or press R3 to lock on. "
                 "In first person, hold either to turn around.");
            FlatScreenOptions();
            FlatLookOptions(true);
            Hint("First-person camera");
            FlatLookOptions(false);
            Hint("Use a gamepad or keyboard and mouse. F1 releases or captures the mouse. "
                 "WASD moves, Space dodges or sprints, E interacts, R uses an item and C heals. "
                 "Left click attacks, Shift + left click charges, right click fires and F transforms.");
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(4));
            return;
        }
        Hint(current == Style::Motion && LeftHandedTicked() && first_person &&
                     VR::Mirror::ThirdPersonWord(*first_person)
                 ? "Left-handed needs the first-person camera (Settings > Extras > Camera). "
                   "In third person you play right-handed."
             : current == Style::Motion && LeftHandedTicked()
                 ? "Swing, shoot and heal with the VR controllers. Left-handed: the weapon in "
                   "your left hand, the gun in your right."
             : current == Style::Motion
                 ? "Swing, shoot and heal with the VR controllers."
             : current == Style::PadFirst
                 ? "First person with a gamepad and the game's own buttons. Motion-only settings "
                   "are locked."
                 : "Third person with a gamepad: the hunter in view, the game's own buttons. "
                   "Motion-only settings are locked.");
        TruthfulSoulslikeOption(current, first_person);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(4));
    }
    // Soulslike Experience (vr.ini truthful_soulslike; the user, 2026-12-21): under Play style while
    // First Person / Motion is picked. Ticked (the default) is Bloodborne as it is; unticked is
    // Arcade mode (core/vr/assist_settings.h). The launcher's only: the VR page has no row for it.
    static bool OffWord(const std::optional<std::string> &value) {
        return value && (*value == "0" || *value == "false");
    }
    void TruthfulSoulslikeOption(VR::PlayStyle::Style style,
                                 const std::optional<std::string> &first_person) {
        const auto controls = Value("controls");
        if (style != VR::PlayStyle::Style::Motion ||
            (first_person && VR::Mirror::ThirdPersonWord(*first_person)) ||
            (controls && *controls == "classic"))
            return; // (Arcade mode is first person with motion controls only)
        bool truthful = !OffWord(Value("truthful_soulslike"));
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(6));
        if (Checkbox("Soulslike Experience", &truthful))
            Try([&] {
                RequireStopped();
                Edit("truthful_soulslike", std::optional<std::string>(truthful ? "1" : "0"));
            });
        HelpMarker("On: Bloodborne as it is, in VR. Off: Arcade mode, easier and made for VR. "
                   "Stamina comes back sooner after a swing, every weapon gets one more swing "
                   "before it slows, attacking never cuts a dodge or a lean short, dodges protect "
                   "a frame longer, you have 10% more health, and pushes and ragdolls hit 10% "
                   "harder. In co-op, the host's choice counts for everyone. Applies on the next "
                   "launch.");
        Hint(truthful ? "Bloodborne as it is. Untick for Arcade mode: easier, made for VR."
                      : "Arcade mode: easier, made for VR. In co-op, the host's choice counts.");
    }
    // Flat first person's own settings, under the flat screen's (vr.ini flat_fp_fov,
    // flat_fp_turn_deg_per_s, flat_fp_invert: vr_session.h).
    void FlatLookOptions(bool mouse) {
        struct Row {
            const char *label, *key, *help, *otherwise;
            std::vector<std::pair<const char *, const char *>> choices;
            float width;
        };
        static const std::array<Row, 3> stick_rows{{
            {"Field of view", "flat_fp_fov",
             "Horizontal field of view in first person, in degrees. Applies on the next launch.", "90",
             {{"80", "80"}, {"90", "90"}, {"100", "100"}, {"110", "110"}}, 100.f},
            {"Look speed", "flat_fp_turn_deg_per_s",
             "How fast the right stick turns you in first person. Applies on the next launch.", "200",
             {{"Slow", "130"}, {"Normal", "200"}, {"Fast", "290"}, {"Very fast", "400"}}, 130.f},
            {"Up and down", "flat_fp_invert",
             "Inverted: push the right stick up to look down. Applies on the next launch.", "0",
             {{"Normal", "0"}, {"Inverted", "1"}}, 120.f},
        }};
        static const std::array<Row, 2> mouse_rows{{
            {"Mouse speed", "flat_mouse_speed",
             "Applies to both flat views on the next launch. Edit input_config/flat_keyboard.ini "
             "to rebind keys after the first flat launch. Press F8 in the game to reload.", "1",
             {{"50%", "0.5"}, {"75%", "0.75"}, {"100%", "1"}, {"125%", "1.25"},
              {"150%", "1.5"}, {"200%", "2"}}, 110.f},
            {"Mouse Y", "flat_mouse_invert",
             "Inverted moves the view down when you move the mouse forward.", "0",
             {{"Normal", "0"}, {"Inverted", "1"}}, 120.f},
        }};
        const auto rows = mouse ? std::span<const Row>(mouse_rows) : std::span<const Row>(stick_rows);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {S(12), S(7)});
        for (size_t i = 0; i < rows.size(); ++i) {
            const Row &row = rows[i];
            const std::string now = Value(row.key).value_or(row.otherwise);
            if (i != 0) ImGui::SameLine(0.f, S(18));
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored({.91f, .82f, .67f, 1.f}, "%s", row.label);
            HelpMarker(row.help);
            ImGui::SameLine(0.f, S(12));
            ImGui::SetNextItemWidth(S(row.width));
            ImGui::PushID(row.key);
            std::vector<Pick> picks;
            const char *shown = now.c_str(); // (a value typed into vr.ini shows as it is)
            for (const auto &[label, value] : row.choices) {
                picks.push_back({label, now == value, true, ""});
                if (now == value) shown = label;
            }
            if (const int pick = Combo(shown, picks); pick >= 0 && now != row.choices[size_t(pick)].second)
                Try([&] {
                    RequireStopped();
                    Edit(row.key, std::string(row.choices[size_t(pick)].second), std::string(row.otherwise));
                });
            ImGui::PopID();
        }
        ImGui::PopStyleVar();
    }
    // Flat Screen's own two settings, under the play style box while it is picked (vr.ini
    // flat_res, flat_fps: the game reads them with --flat-graphics).
    void FlatScreenOptions() {
        static constexpr std::array<std::pair<const char *, const char *>, 4> sizes{{
            {"1280 x 720", "1280x720"}, {"1920 x 1080", "1920x1080"}, {"2560 x 1440", "2560x1440"}, {"3840 x 2160", "3840x2160"}}};
        // (480: the game's own pacer's limit, no cap that a player would meet.)
        static constexpr std::array<std::pair<const char *, const char *>, 5> caps{{
            {"60", "60"}, {"120", "120"}, {"144", "144"}, {"240", "240"}, {"Uncapped", "480"}}};
        const std::string size_now = Value("flat_res").value_or("1920x1080");
        const std::string cap_now = Value("flat_fps").value_or("120");
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {S(12), S(7)});
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored({.91f, .82f, .67f, 1.f}, "Render size");
        HelpMarker("The size the game renders at on the flat screen. Larger is sharper and "
                   "costs frame rate. Applies on the next launch.");
        ImGui::SameLine(0.f, S(12));
        ImGui::SetNextItemWidth(S(ValueWidth - 40)); // (the FPS box at the end of the row fits)
        ImGui::PushID("flat_res");
        {
            std::vector<Pick> picks;
            const char *shown = size_now.c_str();
            for (const auto &[label, value] : sizes) {
                picks.push_back({label, size_now == value, true, ""});
                if (size_now == value)
                    shown = label;
            }
            if (const int pick = Combo(shown, picks); pick >= 0 && size_now != sizes[size_t(pick)].second)
                Try([&] {
                    RequireStopped();
                    Edit("flat_res", std::string(sizes[size_t(pick)].second), std::string("1920x1080"));
                });
        }
        ImGui::PopID();
        ImGui::SameLine(0.f, S(18));
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored({.91f, .82f, .67f, 1.f}, "Frame rate cap");
        HelpMarker("The most frames a second on the flat screen. Uncapped: as fast as your PC "
                   "runs it. Applies on the next launch.");
        ImGui::SameLine(0.f, S(12));
        ImGui::SetNextItemWidth(S(ValueWidth - 40));
        ImGui::PushID("flat_fps");
        {
            std::vector<Pick> picks;
            const char *shown = cap_now.c_str();
            for (const auto &[label, value] : caps) {
                picks.push_back({label, cap_now == value, true, ""});
                if (cap_now == value)
                    shown = label;
            }
            if (const int pick = Combo(shown, picks); pick >= 0 && cap_now != caps[size_t(pick)].second)
                Try([&] {
                    RequireStopped();
                    Edit("flat_fps", std::string(caps[size_t(pick)].second), std::string("120"));
                });
        }
        ImGui::PopID();
        // The small FPS counter (vr.ini flat_fps_counter; the user, 2026-12-13).
        const bool counter = Value("flat_fps_counter").value_or("0") == "1";
        ImGui::SameLine(0.f, S(18));
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored({.91f, .82f, .67f, 1.f}, "FPS");
        HelpMarker("A small frame rate counter in the top right corner. F10 in the game shows or "
                   "hides it. Applies on the next launch.");
        ImGui::SameLine(0.f, S(12));
        ImGui::SetNextItemWidth(S(ValueWidth - 110));
        ImGui::PushID("flat_fps_counter");
        if (const int pick = Combo(counter ? "On" : "Off", {{"Off", !counter, true, ""}, {"On", counter, true, ""}});
            pick >= 0 && (pick == 1) != counter)
            Try([&] {
                RequireStopped();
                Edit("flat_fps_counter", pick == 1 ? std::optional<std::string>("1") : std::nullopt);
            });
        ImGui::PopID();
        ImGui::PopStyleVar();
    }
    void SetPlayStyle(VR::PlayStyle::Style chosen) {
        const auto saved = VR::Ini::ValueOf(ini, "play_style");
        // Returning to the saved style also restores its spelling (or absent default).
        if (VR::PlayStyle::Parse(saved.value_or("motion")) == chosen)
            Edit("play_style", saved);
        else
            Edit("play_style", VR::PlayStyle::Name(chosen));
    }
    // The play style the next launch uses (pending edits included).
    VR::PlayStyle::Style PlayStyleNow() {
        return VR::PlayStyle::Parse(Value("play_style").value_or("motion"))
            .value_or(VR::PlayStyle::Style::Motion);
    }
    // The play style sets the row's keys: the row is locked (core/vr/play_style.h). A choice of
    // two settings of which it sets one is only partly its own (PartlyByPlayStyle): Turning in
    // gamepad third person, always smooth, the speed the player's.
    bool LockedByPlayStyle(const Setting &row) {
        const auto style = PlayStyleNow();
        size_t forced = 0;
        for (const auto &key : row.keys)
            forced += VR::PlayStyle::IsForced(style, key) ? 1 : 0;
        return forced != 0 && (forced == row.keys.size() || row.options.empty());
    }
    bool PartlyByPlayStyle(const Setting &row) {
        const auto style = PlayStyleNow();
        size_t forced = 0;
        for (const auto &key : row.keys)
            forced += VR::PlayStyle::IsForced(style, key) ? 1 : 0;
        return forced != 0 && forced < row.keys.size() && !row.options.empty();
    }
    static constexpr const char *PlayStyleLockedText = "Set by Play style";
    // Left-handed is ticked for the next launch (pending edits included); only First Person /
    // Motion plays it (a gamepad style sets it off: core/vr/play_style.h).
    bool LeftHandedTicked() {
        const auto value = Value("left_handed");
        return PlayStyleNow() == VR::PlayStyle::Style::Motion && value && VR::Mirror::OnWord(*value);
    }
    // Left-handed beside Play style (the user, 2026-11-25: "right next to the Play style
    // selection"): the Controls tab's launcher-only row (vr.ini left_handed), same switch.
    // Unticked is the game's default (Off): the key leaves vr.ini, unless the file already holds an
    // off value (the Controls tab's Off writes "0"), which is kept; ticked keeps the file's own on
    // word ("true") the same way: no edit for the same thing (VR::Mirror::OnWord, as the game reads).
    void LeftHandedOption(VR::PlayStyle::Style style) {
        static const Setting *row = [] {
            for (const auto &s : Settings())
                if (s.keys.front() == "left_handed")
                    return &s;
            return static_cast<const Setting *>(nullptr);
        }();
        const bool motion = style == VR::PlayStyle::Style::Motion;
        bool on = LeftHandedTicked();
        ImGui::BeginDisabled(!motion);
        if (Checkbox("Left-handed", &on))
            Try([&] {
                RequireStopped();
                const auto file = VR::Ini::ValueOf(ini, "left_handed");
                const bool file_on = file && VR::Mirror::OnWord(*file);
                Edit("left_handed", on        ? (file_on ? file : std::optional<std::string>("1"))
                                    : file && !file_on ? file
                                                       : std::nullopt);
            });
        ImGui::EndDisabled();
        Details(!motion ? "Gamepad play styles are right-handed. Pick First Person / Motion to "
                          "play left-handed."
                : row   ? row->details
                        : nullptr);
    }
