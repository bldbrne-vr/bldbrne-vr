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
    void SimplifiedRenderingOption() {
        constexpr const char* help =
            "Renders the scene once and uses depth to reconstruct the other eye. "
            "This reduces GPU load and can help if native stereo stutters or crashes. "
            "Small artifacts can appear near object edges. Applies on the next launch.";
        const bool auto_dibr = StartupStereo(system) == StereoPreset::Dibr;
        bool dibr = profile.SelectedStereo(system) == StereoPreset::Dibr;
        if (Checkbox(StereoLabel(StereoPreset::Dibr), &dibr))
            Try([&] {
                RequireStopped();
                auto updated = profile;
                updated.stereo = dibr        ? StereoChoice::Dibr
                                 : auto_dibr ? StereoChoice::Native
                                             : StereoChoice::Auto;
                SaveUiProfile(updated);
                profile.stereo = updated.stereo;
                status = std::string(StereoLabel(profile.SelectedStereo(system))) +
                         " applies on the next launch.";
            });
        Details(help);
        HelpMarker(help);
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(gold, "8 GB card or very poor performance? Try it.");
        Hint(system.multiview_limited && profile.stereo == StereoChoice::Auto
                 ? "Auto uses Simplified Rendering because this driver lacks multiview."
             : auto_dibr && profile.stereo == StereoChoice::Auto
                 ? "Simplified Rendering is the default on this AMD card. Untick it for native stereo."
                 : "Renders one view for both eyes to reduce GPU load. Small edge artifacts are possible.");
    }
    // Play style (core/vr/play_style.h, vr.ini play_style): motion controls, or a gamepad in
    // first or third person. A gamepad style sets the motion settings it cannot use while it
    // plays (their rows show locked) and never writes them: back on Motion they are yours again.
    void PlayStyleOption() {
        using VR::PlayStyle::Style;
        // Short names in the box; the line under it says what the chosen one is.
        static constexpr std::array<std::pair<const char *, Style>, 3> styles{{
            {"First Person / Motion", Style::Motion},
            {"Gamepad", Style::PadFirst},
            {"Third Person / Gamepad", Style::PadThird},
        }};
        const Style current = PlayStyleNow();
        std::vector<Pick> picks;
        for (const auto &[label, style] : styles)
            picks.push_back({label, style == current, true, ""});
        // A little room above and below sets the row apart from its neighbours.
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(4));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {S(12), S(7)});
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored({.91f, .82f, .67f, 1.f}, "Play style");
        constexpr const char *help =
            "First Person / Motion: swing, shoot and heal with the VR controllers. Gamepad: play "
            "in first person with the game's own buttons on a controller, no motion controls. "
            "Third Person / Gamepad: the same, with the hunter in view. The motion settings a "
            "gamepad can't use are set for it and locked; yours come back when you switch to "
            "First Person / Motion. Applies on the next launch.";
        HelpMarker(help);
        ImGui::SameLine(0.f, S(12));
        ImGui::SetNextItemWidth(S(ValueWidth + 40));
        ImGui::PushID("play_style");
        const int pick = Combo(styles[size_t(current)].first, picks);
        ImGui::PopID();
        const float row_height = ImGui::GetFrameHeight(); // the box's, with its padding
        ImGui::PopStyleVar();
        // Left-handed right beside it (the user, 2026-11-25), centred on the box's height.
        ImGui::SameLine(0.f, S(18));
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (row_height - ImGui::GetFrameHeight()) * .5f);
        LeftHandedOption(current);
        if (pick >= 0 && styles[size_t(pick)].second != current)
            Try([&] {
                RequireStopped();
                SetPlayStyle(styles[size_t(pick)].second);
            });
        // (Third person as the game reads first_person: VR::Mirror::ThirdPersonWord, "0" or "0.0".)
        const auto first_person = Value("first_person");
        Hint(current == Style::Motion && LeftHandedTicked() && first_person &&
                     VR::Mirror::ThirdPersonWord(*first_person)
                 ? "Left-handed needs the first-person camera (VR settings > Extras > Camera). "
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
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(4));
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
