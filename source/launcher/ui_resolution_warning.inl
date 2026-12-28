// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared Play page calculation, memory estimate and recovery actions.
    int FittingScale(const HeadsetRequest &h, GraphicsFields f) {
        const auto panel = PanelScale(h);
        if (panel)
            f[1] = std::min(f[1], *panel);
        for (f[1] = std::min(f[1], 50); f[1] > -50; f[1] -= 10)
            if ((panel || EyeSizes(h, f).first.width <= HighEyeWidth) && VramFits(VramMb(h, f)))
                break;
        return std::max(f[1], -50);
    }
    void BeginBanner(const char *id, ImVec4 ink, const char *title) {
        ImGui::Dummy({0, S(8)});
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4{ink.x, ink.y, ink.z, 0.055f});
        ImGui::PushStyleColor(ImGuiCol_Border, ink);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {S(14), S(12)});
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, S(1));
        ImGui::BeginChild(id, {ImGui::GetContentRegionAvail().x, 0},
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                              ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::PushFont(brand_font);
        ImGui::TextColored(ink, "%s", title);
        ImGui::PopFont();
    }
    void EndBanner() {
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);
    }
    // Primary actions share the dark crimson enamel treatment.
    bool AccentButton(const char *label) {
        HunterTheme::PushAccent();
        const bool clicked = Button(label,{0,S(36)});
        ImGui::PopStyleColor(4);
        return clicked;
    }
    // Play page, at the top: a framed red banner, hard to miss (2026-10-30, the user: the red line
    // was easy to overlook), when the saved scaling renders each eye wider than HighEyeWidth or
    // may not fit in video memory: the fitting scale, a PERF SCAN (it finds smooth settings for
    // this PC) and the Graphics settings. True when it is shown.
    bool HighResolutionWarning() {
        const auto *h = KnownHeadset();
        if (!h)
            return false;
        auto f = PendingGraphics();
        const auto [output, render] = EyeSizes(*h, f);
        const double vram = VramMb(*h, f);
        const bool high = output.width > HighEyeWidth;
        if (!high && VramFits(vram))
            return false;
        BeginBanner("resolution-warning", high_red,
                    high ? "RESOLUTION TOO HIGH" : "MAY NOT FIT IN GRAPHICS MEMORY");
        if (high) {
            // Why it is slow: both eyes every frame, against a 4K screen (3840 x 2160).
            const double times_4k = 2.0 * output.width * output.height / (3840.0 * 2160.0);
            if (render.width != output.width || render.height != output.height)
                ImGui::TextWrapped("Each eye: %u x %u, upscaled to %u x %u.", render.width,
                                   render.height, output.width, output.height);
            else
                ImGui::TextWrapped("Each eye: %u x %u.", output.width, output.height);
            ImGui::TextWrapped("The game draws both eyes every frame, about %.1fx the pixels of a "
                               "4K screen, 90+ times a second. If your card can't keep up, the "
                               "picture judders when you turn your head.",
                               times_4k);
            // SteamVR's 100% is the panel plus supersampling.
            const auto *panel = PanelHeadset(*h);
            if (panel && panel->width < output.width)
                ImGui::TextWrapped("Your headset's screen is %u x %u per eye, so scaling down "
                                   "costs little sharpness.",
                                   panel->width, panel->height);
            else if (!panel)
                ImGui::TextWrapped("SteamVR's 100%% often adds supersampling, so scaling down "
                                   "costs little sharpness.");
        }
        if (!VramFits(vram))
            ImGui::TextWrapped("These settings need about %.1f of your card's %.0f GB of video "
                               "memory: expect stutters and missing textures.",
                               vram / 1024, double(GraphicsSystem().vram >> 20) / 1024);
        ImGui::TextWrapped("Run a PERF SCAN: in 3-6 minutes it finds the smoothest settings for "
                           "your PC (nothing changes until you press Apply). Or scale it down.");
        ImGui::Dummy({0, S(4)});
        if (AccentButton("RUN PERF SCAN"))
            open_perf_scan = true;
        auto scaled = f;
        scaled[1] = FittingScale(*h, f);
        const auto fitted = EyeSizes(*h, scaled).first;
        const std::string label = "Scale to " + std::to_string(fitted.width) + " x " +
                                  std::to_string(fitted.height);
        if (scaled[1] != f[1]) {
            ImGui::SameLine();
            if (Button(label.c_str(), {0, S(36)}))
                ApplyFittingScale(scaled, fitted);
        }
        ImGui::SameLine();
        if (Button("Settings", {0, S(36)})) {
            page = 1;
            OpenTab("Graphics");
        }
        EndBanner();
        return true;
    }
