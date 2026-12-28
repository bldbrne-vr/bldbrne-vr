// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    void GraphicsControls(bool dlss5_file) {
        const auto& gpu = GraphicsSystem();
        if (needle.empty() ||
            SearchFinds(needle, "perf scan benchmark test find smooth settings fps performance")) {
            Headings();
            BenchmarkPanel();
            ImGui::SameLine();
            Hint("Finds smooth settings for your PC in 3-6 minutes.");
#ifdef _WIN32
            if (system.multiple_gpus && !profile.flat_screen) {
                if (Benchmark::HeadsetGpu(profile, benchmark_headset))
                    ImGui::TextWrapped("Last OpenXR GPU: %s", gpu.gpu.c_str());
                else
                    Hint("Showing the estimated GPU. Open Perf Scan to detect the headset GPU.");
            }
#endif
        }
        const char *stereo_group = "Stereo & frame rate";
        if (Finds(stereo_group, "stereo rendering simplified rendering dibr native stereo weaker graphics cards one view "
                                "both eyes render"))
            Row("Stereo rendering", "Applies next launch.",
                "Native stereo renders each eye. Simplified Rendering builds both eyes from one view "
                "to reduce GPU load. Small edge artifacts are possible. At 90 Hz, it targets 90 FPS "
                "and can fall back to 45 FPS until performance improves. Auto uses Simplified Rendering on "
                "AMD RX 400, RX 500 and RX 5000 cards and when the driver lacks multiview.",
                [&] {
                    const char *labels[] = {StartupStereo(gpu) == StereoPreset::Dibr
                                                ? "Auto (Simplified Rendering)"
                                                : "Auto (native stereo)",
                                            StereoLabel(StereoPreset::Dibr), StereoLabel(StereoPreset::Native)};
                    const int selected = static_cast<int>(profile.stereo);
                    if (ImGui::BeginCombo("##stereo", labels[selected])) {
                        for (int i = 0; i < 3; ++i) {
                            if (ImGui::Selectable(labels[i], selected == i)) {
                                Try([&] {
                                    auto updated = profile;
                                    updated.stereo = static_cast<StereoChoice>(i);
                                    SaveUiProfile(updated);
                                    profile.stereo = updated.stereo;
                                    status = "Stereo saved. Applies next launch.";
                                });
                            }
                        }
                        ImGui::EndCombo();
                    }
                });
        if (Finds(stereo_group, "native stereo eyes multiview layers amd white right eye driver"))
            Row("Native stereo eyes", "Applies next launch.",
                "How native stereo draws the second eye. Multiview: the graphics driver repeats each draw. Layers: the game draws each eye itself; this fixes a white right eye on AMD RX 6000 cards. Auto uses layers on AMD RX 400 to RX 6000 cards and multiview on all other cards.",
                [&] {
                    const char *labels[] = {gpu.auto_layers ? "Auto (layers: this AMD card)"
                                                               : "Auto (multiview)",
                                            "Multiview", "Layers"};
                    const int selected = static_cast<int>(profile.native_views);
                    if (ImGui::BeginCombo("##native-views", labels[selected])) {
                        for (int i = 0; i < 3; ++i) {
                            if (ImGui::Selectable(labels[i], selected == i)) {
                                Try([&] {
                                    auto updated = profile;
                                    updated.native_views = static_cast<NativeViews>(i);
                                    SaveUiProfile(updated);
                                    profile.native_views = updated.native_views;
                                    status = "Native stereo eyes saved. Applies next launch.";
                                });
                            }
                        }
                        ImGui::EndCombo();
                    }
                    if (profile.SelectedStereo(gpu) == StereoPreset::Dibr)
                        Hint("Only used with native stereo.");
                });
        if (Finds(stereo_group, "game frame-rate cap frame rate fps hz refresh rate follow headset "
                                "72 80 90 120 144"))
            Row("Game frame-rate cap", "Applies next launch.",
                "This is the maximum game frame rate. Follow headset uses the headset's refresh rate "
                "(90 FPS if unknown). Manual and PERF SCAN set a target. Simplified Rendering can "
                "use a lower rate in demanding areas while head tracking continues at headset speed.", [&] {
                    bool follow=profile.follow_headset;
                    if(Checkbox("Follow headset",&follow)) Try([&] {
                        RequireStopped();
                        auto updated=profile; updated.follow_headset=follow;
                        SaveUiProfile(updated); profile=std::move(updated);
                        frame_rate_editing=false;
                        status=follow ? "Frame rate follows the headset next launch."
                                      : "Manual frame-rate mode saved.";
                    });
                    if(profile.follow_headset) {
                        Hint("Up to the headset's rate, or 90 FPS if unknown.");
                        return;
                    }
                    if(!frame_rate_editing) frame_rate_draft=profile.refresh_hz;
                    ImGui::SetNextItemWidth(-1);
                    ImGui::SliderInt("##game-fps", &frame_rate_draft, MinGameRefreshHz, MaxGameRefreshHz,
                                     "%d FPS", ImGuiSliderFlags_AlwaysClamp);
                    const bool commit=ImGui::IsItemDeactivatedAfterEdit();
                    frame_rate_editing=ImGui::IsItemActive();
                    const bool reset=Button("Reset to 90 FPS", {-1, 0});
                    const int chosen=reset ? 90 : frame_rate_draft;
                    if((commit || reset) && chosen!=profile.refresh_hz) Try([&] {
                        RequireStopped();
                        auto updated=profile; updated.refresh_hz=chosen;
                        SaveUiProfile(updated); profile=std::move(updated);
                        status="Frame-rate cap saved.";
                    });
                });
        const bool dibr = profile.SelectedStereo(gpu) == StereoPreset::Dibr;
        auto f = PendingGraphics();
        const auto& installed = Available();
        const bool dlss_ok = installed.dlss;
        const bool fsr4_ok = installed.fsr4;
        const bool neural = f[2] == 1 && f[5] == 1;
        const bool rtx50 = gpu.nvidia && VR::Graphics::Rtx50(0x10de, gpu.gpu);
        const bool dlss5_included = installed.dlss5;
        const char *upscale_group = "Resolution & upscaling";
        if (Finds(upscale_group, "scaling resolution supersampling render size sharp sharper per "
                                 "eye panel headset graphics memory vram percent"))
            Row("Scaling", "Output resolution per eye; based on the last VR launch.",
                "Higher is sharper and slower. Launch in VR again after changing headset or runtime resolution.",
                [&] {
                    std::string label = Signed(f[1], "%");
                    if (const auto *h = KnownHeadset()) {
                        const auto output = EyeSizes(*h, f).first;
                        label += " | " + std::to_string(output.width) + " x " +
                                 std::to_string(output.height);
                    }
                    if (StepSlider(f[1], -50, 50, 10, label)) {
                        SetGraphics(f);
                    }
                },
                [&] {
                    // The per-eye size (the headset's request from the game's last start), red
                    // when high; nothing before the first launch.
                    const auto *h = KnownHeadset();
                    if (!h) {
                        ImGui::TextDisabled("Launch in VR to see the per-eye resolution.");
                        return;
                    }
                    const auto [output, render] = EyeSizes(*h, f);
                    const bool high = output.width > HighEyeWidth;
                    ImGui::TextColored(high ? high_red : ImGui::GetStyleColorVec4(ImGuiCol_Text),
                                       "%u x %u per eye", output.width, output.height);
                    if (render.width != output.width) {
                        ImGui::SameLine();
                        ImGui::TextDisabled("(renders %u x %u)", render.width, render.height);
                    }
                    if (high)
                        ImGui::TextColored(high_red, "High: both eyes are drawn every frame. Scale "
                                                     "it down if it's too slow.");
                    // The headset's own panel, the suggested size: the runtime's request includes
                    // its supersampling.
                    HeadsetCombo(*h);
                    if (const auto *panel = PanelHeadset(*h)) {
                        ImGui::TextDisabled("Panel: %u x %u per eye", panel->width, panel->height);
                        if (const auto scale = PanelScale(*h); scale && *scale != f[1]) {
                            ImGui::SameLine();
                            const std::string label = "Use panel size (" + Signed(*scale, " %") + ")";
                            if (SmallButton(label.c_str())) {
                                f[1] = *scale;
                                SetGraphics(f);
                            }
                        }
                    }
                    if (const double vram = VramMb(*h, f); vram && gpu.vram) {
                        const bool fits = VramFits(vram);
                        ImGui::TextColored(fits ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled)
                                                : high_red,
                                           "Estimated graphics memory: %.1f of %.0f GB%s", vram / 1024,
                                           double(gpu.vram >> 20) / 1024,
                                           fits ? "" : ". May not fit.");
                        Details("Rough estimate from short RTX 5080 runs. Actual use varies by GPU, "
                                "area and session length.");
                    }
                });
        const char *no_dlss = !gpu.IsRtx() ? "DLSS needs an NVIDIA RTX graphics card."
                                             : "This package has no DLSS files.";
        // DLSS 5 (2026-10-27, the user: one setting, at full strength): NVIDIA's nvngx_dlssnr.dll
        // is never shipped, so the player adds a copy (found on the PC or picked) below.
        const bool dlss5_ok = rtx50 && dlss5_included && dlss5_file && !dibr;
        const char *no_dlss5 = dibr             ? "DLSS 5 needs native stereo."
                               : !rtx50          ? "DLSS 5 needs a GeForce RTX 50-series card."
                               : !dlss5_included ? "This package has no DLSS 5 bridge."
                                                 : "Add your DLSS 5 file first (below).";
        // FSR 4.1 (2026-10-31): AMD's own, on AMD cards only (Upscalers::fsr41).
        const char *no_fsr41 = !gpu.amd ? "FSR 4.1.2 is AMD's: Radeon cards only."
                                           : "FSR 4.1.2 runtime files are missing.";
        if (Finds(upscale_group, "upscaler upscaling dlss fsr fsr 4 fsr 4.1 fsr 4.1.2 fsr 3.1.5 dlss 5 neural "
                                 "nvidia amd radeon render smaller off"))
            Row("Upscaler", "Render smaller, then upscale.",
                "DLSS needs an NVIDIA RTX card. FSR works on AMD and NVIDIA. Newer isn't always "
                "faster. FSR 4.1.2 (AMD cards, experimental): AMD's own FSR Upscaling 4.1.2 on Radeon "
                "RX 6000 and newer; where AMD offers no 4.1.2 (an older Radeon), the game runs FSR "
                "3.1.5 instead. DLSS 5 (experimental): NVIDIA's neural lighting and detail at full "
                "strength, replacing DLSS and FSR; it needs a GeForce RTX 50-series card, native "
                "stereo and your own DLSS 5 file, and applies after a restart.",
                [&] {
                    const char *selected = neural    ? "DLSS 5"
                                           : f[2] == 1 ? "DLSS"
                                           : f[2] == 2 ? "FSR 4"
                                           : f[2] == 3 ? "FSR 3.1.5"
                                           : f[2] == 4 ? "FSR 4.1.2"
                                                       : "Off";
                    // The in-game Upscaler row's order (vr_page.h graphics_upscaler).
                    const int pick = Combo(
                        selected,
                        {{"Off", f[2] == 0, true, ""},
                         {"DLSS", f[2] == 1 && !neural, dlss_ok, no_dlss},
                         {"FSR 4", f[2] == 2, fsr4_ok, "FSR 4 runtime files are missing."},
                         {"FSR 4.1.2", f[2] == 4, installed.fsr41, no_fsr41},
                         {"FSR 3.1.5", f[2] == 3, installed.fsr31,
                          "FSR 3.1.5 runtime files are missing."},
                         {"DLSS 5", neural, dlss5_ok, no_dlss5}});
                    if (pick == 5) {
                        // graphics_settings.h: Balanced, every strength at 100 (vr_page.h Set).
                        f[2] = 1;
                        f[5] = 1;
                        f[6] = 1;
                        f[7] = f[8] = f[9] = 100;
                        SetGraphics(f);
                    } else if (pick >= 0) {
                        // The picks' providers: Off 0, DLSS 1, FSR 4 2, FSR 4.1 4, FSR 3.1.5 3.
                        constexpr int providers[]{0, 1, 2, 4, 3};
                        f[2] = providers[pick];
                        f[5] = 0;
                        SetGraphics(f);
                    }
                    // AMD (2026-10-25, GitHub #9): FSR 4 is its 8-bit model in compute shaders,
                    // which even an RTX 5080 spent more on than it saved (native 8.76 ms, FSR
                    // 3.1.5 Quality 7.38, FSR 4 Quality 10.1 per frame), and an RX 9070 XT showed
                    // the HUD doubled with FSR 4 but not with FSR 3.1.5. FSR 4.1, AMD's own, has
                    // not been tried on an AMD card here yet (2026-10-31).
                    if (gpu.amd)
                        Hint("AMD: FSR 3.1.5 Quality or Balanced is the tested choice. FSR 4.1.2 is "
                             "AMD's own (RX 6000 and newer, experimental). FSR 4 is heavier and can "
                             "show a doubled HUD. Simplified Rendering helps on weaker cards.");
                    if (dibr)
                        Hint("DLSS and FSR upscale the single view in Simplified Rendering. "
                             "DLSS 5 needs native stereo.");
                });
        // FSR 4.1 uses the FSR preset field, as FSR 4 and FSR 3.1.5 do (graphics_settings.h IsFsr).
        const bool dlss = f[2] == 1 && !f[5], fsr4 = f[2] == 2, fsr31 = f[2] == 3, fsr41 = f[2] == 4;
        if (Finds(upscale_group, "quality preset ultra performance balanced plus quality ultra "
                                 "quality render size dlss fsr"))
            Row("Quality preset", "Render size before upscaling.",
                "Ultra Performance 40%, Performance 50%, Balanced 58%, Balanced Plus 58% with DLSS's best model (62% with FSR), Quality 67%, Ultra Quality 67% with DLSS's best model (75% with FSR). DLSS 5 has its own: Balanced 58%.",
                [&] {
                    // Listed fastest first; the saved values keep their ids (3 = Ultra
                    // Performance, 5 = Balanced Plus).
                    constexpr int ids[]{3, 0, 1, 5, 2, 4};
                    const int current = (fsr4 || fsr31 || fsr41) ? f[4] : f[3];
                    const int shown = int(std::find(std::begin(ids), std::end(ids), current) - std::begin(ids)) % 6;
                    // DLSS 5 renders at its own profile (graphics_config field 6), never this one.
                    const char *now = neural ? (f[6] == 0 ? "DLSS 5: Performance 50%"
                                                          : "DLSS 5: Balanced 58%")
                                             : PresetName(ids[shown]);
                    ImGui::BeginDisabled(!dlss && !fsr4 && !fsr31 && !fsr41);
                    const int pick = Combo(now,
                                           {{PresetName(ids[0]), shown == 0, true, ""},
                                            {PresetName(ids[1]), shown == 1, true, ""},
                                            {PresetName(ids[2]), shown == 2, true, ""},
                                            {PresetName(ids[3]), shown == 3, true, ""},
                                            {PresetName(ids[4]), shown == 4, true, ""},
                                            {PresetName(ids[5]), shown == 5, true, ""}});
                    ImGui::EndDisabled();
                    if (pick >= 0) {
                        f[(fsr4 || fsr31 || fsr41) ? 4 : 3] = ids[pick];
                        SetGraphics(f);
                    }
                });
    }
