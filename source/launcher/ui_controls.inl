// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    bool Button(const char* label, ImVec2 size = {},
                HunterTheme::ButtonFace face = HunterTheme::ButtonFace::Standard,
                bool selected = false) {
        return HunterTheme::Button(label,size,theme_art,S(1),face,selected);
    }
    bool SmallButton(const char* label) {
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            {std::max(ImGui::GetStyle().FramePadding.x,S(10)),S(3)});
        const bool clicked = Button(label,{},HunterTheme::ButtonFace::Utility);
        ImGui::PopStyleVar();
        return clicked;
    }
    bool UpdateButton(const char* label, ImVec2 size = {}) {
        HunterTheme::PushUpdateAccent();
        const bool clicked = Button(label, size, HunterTheme::ButtonFace::Gilt);
        ImGui::PopStyleColor(4);
        return clicked;
    }
    bool Header(const char* label) {
        return HunterTheme::Header(label,theme_art,S(1));
    }
    bool Checkbox(const char* label, bool* checked) {
        return HunterTheme::Checkbox(label,checked,theme_art,S(1));
    }
    static bool TextField(const char* id, std::string& value, const char* hint = nullptr) {
        ImGui::PushStyleColor(ImGuiCol_FrameBg, {.055f,.054f,.052f,1.f});
        ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
        const bool changed = ImGui::InputTextWithHint(id, hint, &value);
        ImGui::PopStyleColor(2);

        // Draw the border after InputText has resolved hover and editing focus.
        const auto& style = ImGui::GetStyle();
        if (ImGui::IsItemVisible() && style.FrameBorderSize > 0.f) {
            auto* draw = ImGui::GetWindowDrawList();
            const auto min = ImGui::GetItemRectMin();
            const auto max = ImGui::GetItemRectMax();
            ImVec4 border{.34f, .31f, .26f, 1.f};
            if (ImGui::IsItemActive()) {
                border = {.72f, .62f, .46f, 1.f};
            } else if (ImGui::IsItemHovered()) {
                border = {.66f, .55f, .40f, 1.f};
                const float spread = S(1.5f);
                for (int ring = 2; ring >= 1; --ring) {
                    const float outset = ring * spread;
                    const auto shadow = ImGui::GetColorU32(ImVec4{.46f, .30f, .17f, .30f / ring});
                    draw->AddRect({min.x - outset, min.y - outset},
                                  {max.x + outset, max.y + outset}, shadow,
                                  style.FrameRounding + outset, 0, spread);
                }
            }
            draw->AddRect(min, max, ImGui::GetColorU32(border), style.FrameRounding,
                          0, style.FrameBorderSize);
        }
        return changed;
    }
    static void Details(const char *text) {
        if (text && *text && HunterTheme::TooltipHovered())
            HunterTheme::Tooltip(S(1),text);
    }
    static void HelpMarker(const char *text) {
        ImGui::SameLine(0.f, S(8));
        ImGui::TextColored(gold, "(?)");
        Details(text);
    }
    static constexpr float ValueWidth = 205;
    template <class Control>
    void Row(const char *label, const char *help, const char *details, Control control) {
        Row(label, help, details, control, [] {});
    }
    // ... and `below` under the help: what is wider than the control (the Scaling row's sizes).
    template <class Control, class Below>
    void Row(const char *label, const char *help, const char *details, Control control,
             Below below, bool show_help_marker = false) {
        Headings();
        ImGui::PushID(label);
        if (ImGui::BeginTable("row", 2, ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthFixed, S(ValueWidth));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(label);
            Details(details);
            if (show_help_marker)
                HelpMarker(details);
            Hint(help);
            Details(details);
            below();
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-1);
            control();
            Details(details);
            ImGui::EndTable();
        }
        ImGui::Separator();
        ImGui::PopID();
    }
    struct Pick {
        const char *label;
        bool selected, enabled;
        const char *why; // tooltip when not enabled
    };
    // A list of choices; returns the index picked this frame, -1 for none.
    int Combo(const char *current, const std::vector<Pick> &picks) {
        int picked = -1;
        // The list's own padding (the main window has none): the last choice clear of its edge.
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {S(6), S(6)});
        const bool open = ImGui::BeginCombo("##value", current);
        ImGui::PopStyleVar();
        if (open) {
            for (size_t i = 0; i < picks.size(); ++i) {
                ImGui::BeginDisabled(!picks[i].enabled);
                if (ImGui::Selectable(picks[i].label, picks[i].selected))
                    picked = int(i);
                ImGui::EndDisabled();
                if (!picks[i].enabled)
                    Details(picks[i].why);
            }
            ImGui::EndCombo();
        }
        return picked;
    }
    // A slider in the page's steps. Shows `text`; returns true with `value` snapped when moved.
    static bool StepSlider(int &value, int min, int max, int step, std::string text) {
        std::string format;
        for (char c : text)
            format += c == '%' ? std::string("%%") : std::string(1, c);
        int v = value;
        if (!ImGui::SliderInt("##value", &v, min, max, format.c_str(),
                              ImGuiSliderFlags_AlwaysClamp))
            return false;
        v = std::min(max, min + (v - min + step / 2) / step * step);
        if (v == value)
            return false;
        value = v;
        return true;
    }
    std::pair<VR::Graphics::Extent, VR::Graphics::Extent> EyeSizes(const HeadsetRequest &h,
                                                                   const GraphicsFields &f) {
        const VR::Graphics::Extent eye{h.width, h.height};
        const auto output = VR::Graphics::OutputResolution(eye, eye, f[1],
                                                            {h.max_width, h.max_height});
        const auto config = VR::Graphics::Parse(GraphicsText(f));
        const bool upscaled = config && config->upscaler != VR::Graphics::Upscaler::Off &&
                              profile.SelectedStereo(GraphicsSystem()) == StereoPreset::Native;
        return {output, upscaled ? VR::Graphics::WholeFrameResolution(output, *config) : output};
    }
    // The headset's panel (core/vr/headset_panels.h): the player's pick, else the one the
    // runtime's name says; nullptr when neither.
    const VR::Headsets::Headset *PanelHeadset(const HeadsetRequest &h) const {
        if (!profile.headset.empty())
            if (const auto *picked = VR::Headsets::ById(profile.headset))
                return picked;
        return VR::Headsets::FromSystemName(h.system);
    }
    // The scaling (whole percent) whose output is the panel's own width: the suggested one, as
    // the runtime's request includes its supersampling (PS VR2 on SteamVR at 100%: 3400 wide).
    std::optional<int> PanelScale(const HeadsetRequest &h) const {
        const auto *panel = PanelHeadset(h);
        if (!panel || !h.width)
            return std::nullopt;
        return std::clamp(int(std::lround(panel->width * 100.0 / h.width)) - 100, -50, 50);
    }
    void HeadsetCombo(const HeadsetRequest &h) {
        const auto *detected = VR::Headsets::FromSystemName(h.system);
        const auto *picked = profile.headset.empty() ? nullptr : VR::Headsets::ById(profile.headset);
        const std::string automatic =
            detected ? "Auto (" + std::string(detected->model) + ")" : "Auto (not recognised)";
        const std::string preview = picked ? std::string(picked->model) : automatic;
        const auto choose = [&](std::string_view id) {
            Try([&] {
                auto updated = profile;
                updated.headset = std::string(id);
                SaveUiProfile(updated);
                profile.headset = updated.headset;
                status = "Headset saved.";
            });
        };
        ImGui::SetNextItemWidth(S(240));
        if (ImGui::BeginCombo("##headset", preview.c_str())) {
            if (ImGui::Selectable(automatic.c_str(), picked == nullptr))
                choose({});
            for (const auto &headset : VR::Headsets::All) {
                const std::string label = std::string(headset.model) + "  " +
                                          std::to_string(headset.width) + " x " +
                                          std::to_string(headset.height);
                if (ImGui::Selectable(label.c_str(), picked == &headset))
                    choose(headset.id);
            }
            ImGui::EndCombo();
        }
    }
    static constexpr ImVec4 high_red{0.93f, 0.33f, 0.28f, 1};
    static constexpr ImVec4 ready_green{141 / 255.f, 160 / 255.f, 114 / 255.f, 1}; // HuntStatus's light
    // The game's estimated graphics memory for these fields (EstimateVramMb), MB; 0 when it does
    // not apply (DIBR renders one view: the fit is for native stereo).
    double VramMb(const HeadsetRequest &h, const GraphicsFields &f) {
        if (profile.SelectedStereo(GraphicsSystem()) != StereoPreset::Native)
            return 0;
        const auto [output, render] = EyeSizes(h, f);
        return EstimateVramMb(render.width, render.height, output.width, output.height,
                              render.width != output.width);
    }
    // Whether that estimate leaves the headset software and Windows their share of the card.
    bool VramFits(double mb) const {
        return VramFitsCard(mb, GraphicsSystem().vram);
    }
    static std::string Signed(int value, const char *unit) {
        return (value > 0 ? "+" : "") + std::to_string(value) + unit;
    }
    void BenchmarkPanel(bool sidebar = false) {
        const bool clicked = sidebar
            ? Button("PERF SCAN", {S(158), S(37)})
            : Button("PERF SCAN");
        if(clicked) open_perf_scan=true;
        Details("Finds smooth settings for your PC in 3-6 minutes.");
    }
