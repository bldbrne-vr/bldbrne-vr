// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
    void Tick(ImFont* font) {
        const float h=font->FontSize;
        const auto p=ImGui::GetCursorScreenPos();
        const ImVec2 points[]{{p.x+h*.12f,p.y+h*.54f},{p.x+h*.38f,p.y+h*.78f},{p.x+h*.86f,p.y+h*.24f}};
        ImGui::GetWindowDrawList()->AddPolyline(points,3,ImGui::GetColorU32(ready_green),ImDrawFlags_None,S(2.2f));
        ImGui::Dummy({h,h});
        ImGui::SameLine(0,S(8));
    }
    // What a scan suggestion set, one setting a row: its name, what it was where that changed, and
    // its value now, the changed ones in the tick's green. Nothing changed (already in use): the
    // names and values alone.
    void AppliedSettingsTable(const std::vector<Benchmark::AppliedSetting>& rows) {
        constexpr const char* arrow="\xE2\x86\x92"; // from Segoe UI Symbol, merged into the text font
        bool changed=false;
        float name_width=0,before_width=0;
        ImGui::PushFont(sidebar_tag_font);
        const float heading_width=ImGui::CalcTextSize("BEFORE").x;
        ImGui::PopFont();
        for(const auto& r:rows) {
            changed|=!r.before.empty();
            name_width=std::max(name_width,ImGui::CalcTextSize(r.name.c_str()).x);
            before_width=std::max(before_width,ImGui::CalcTextSize(r.before.c_str()).x);
        }
        const auto heading=[&](const char* text) {
            ImGui::PushFont(sidebar_tag_font);
            ImGui::TextColored(muted,"%s",text);
            ImGui::PopFont();
        };
        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding,{S(6),S(4)});
        if(ImGui::BeginTable("scan-applied",changed?4:2,ImGuiTableFlags_BordersInnerH|ImGuiTableFlags_NoPadOuterX)) {
            ImGui::TableSetupColumn("Setting",ImGuiTableColumnFlags_WidthFixed,name_width+S(28));
            if(changed) {
                ImGui::TableSetupColumn("Before",ImGuiTableColumnFlags_WidthFixed,std::max(before_width,heading_width)+S(10));
                ImGui::TableSetupColumn("Arrow",ImGuiTableColumnFlags_WidthFixed,ImGui::CalcTextSize(arrow).x+S(10));
            }
            ImGui::TableSetupColumn("Now",ImGuiTableColumnFlags_WidthStretch);
            if(changed) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(1);
                heading("BEFORE");
                ImGui::TableSetColumnIndex(3);
                heading("NOW");
            }
            for(const auto& r:rows) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextColored(muted,"%s",r.name.c_str());
                if(changed) {
                    ImGui::TableNextColumn();
                    if(!r.before.empty()) ImGui::TextColored(muted,"%s",r.before.c_str());
                    ImGui::TableNextColumn();
                    if(!r.before.empty()) ImGui::TextColored(muted,"%s",arrow);
                }
                ImGui::TableNextColumn();
                if(r.before.empty()) ImGui::TextUnformatted(r.value.c_str());
                else ImGui::TextColored(ready_green,"%s",r.value.c_str());
            }
            ImGui::EndTable();
        }
        ImGui::PopStyleVar();
    }
    void BenchmarkRecommendationDetails(const Benchmark::Result& winner, int target_hz) {
        const auto& candidate = winner.candidate;
        const int upscaler = candidate.graphics[2];
        ImGui::Text("Stereo: %s | Output scale: %d%% of headset request",
                    StereoLabel(candidate.stereo),
                    100 + candidate.graphics[1]);
        ImGui::Text("Upscaler: %s", upscaler == 1 ? "DLSS" : upscaler == 2 ? "FSR 4" :
                                  upscaler == 3 ? "FSR 3.1.5" : "Off");
        if (upscaler) {
            const int preset = candidate.graphics[upscaler == 1 ? 3 : 4];
            ImGui::Text("Preset: %s", PresetName(preset));
            if (upscaler == 1)
                ImGui::Text("DLSS model: %s", PresetDlssModel(preset));
            if (candidate.upscale_focus == Benchmark::ScanFoveatedUpscale)
                ImGui::TextUnformatted("Foveated upscale: Medium");
        }
        if (candidate.light_foveation)
            ImGui::TextUnformatted("Foveated rendering: Light");
        for (const auto& sample : winner.repeats) {
            if (!sample.valid || !sample.input_width)
                continue;
            ImGui::Text("Output per eye: %u x %u", sample.output_width, sample.output_height);
            ImGui::Text("Internal render per eye: %u x %u", sample.input_width, sample.input_height);
            if (upscaler && sample.output_width && sample.output_height) {
                ImGui::Text("Internal size: %.1f%% width / %.1f%% height of output",
                            100.0*sample.input_width/sample.output_width,
                            100.0*sample.input_height/sample.output_height);
                Hint("Rendered smaller, then upscaled.");
            } else {
                Hint("No upscaling: rendered at full size.");
            }
            Hint("Percentages are per side, not total pixels.");
            break;
        }
        ImGui::Text("Target cap: %d FPS | AA: %s", target_hz,
                    upscaler ? "temporal upscaler (yours is bypassed)" : "yours, from Graphics / Picture & effects");
        if (candidate.stereo == StereoPreset::Dibr)
            Hint("The scan measures uncapped FPS. During play, Simplified Rendering can switch to a lower rate.");
        const auto peaks=Benchmark::Peaks(winner);
        ImGui::Text("GPU time %.2f ms  |  Frame budget %.2f ms",winner.gpu_ms,1000.0/target_hz);
        if(peaks.frame_p99>0) ImGui::Text("Frame p99 %.1f ms",peaks.frame_p99);
        Hint("The scan checks frame pacing, free video memory and a 13.8% performance margin.");
    }
    void ScanWarning(const Benchmark::Result& result) {
        for(const auto& sample:result.repeats) {
            if(sample.valid && !sample.warning.empty()) {
                Hint(sample.warning.c_str());
                break;
            }
        }
    }
    bool ScanRateHint(const Benchmark::Result& result, bool offer_rerun) {
        if(!result.reliable || result.meets_target || result.suggested_hz<=0 ||
           result.suggested_hz>=result.target_hz) return false;
        ImGui::TextWrapped("Try %d Hz on your headset if available.", result.suggested_hz);
        if(!benchmark_auto_hz) {
            Hint("Your FPS target is manual. Select Use headset refresh rate under Headset and scan setup to test the new rate.");
            return false;
        }
        Hint("Re-run Perf Scan to check the new rate automatically.");
        if(!offer_rerun) return false;
        const auto* blocked=ScanBlocked();
        ImGui::BeginDisabled(blocked!=nullptr);
        const bool clicked=Button("Re-run PERF SCAN##rate",{S(190),S(38)});
        ImGui::EndDisabled();
        if(blocked) Hint(blocked);
        return clicked;
    }
    void BenchmarkResults() {
        if(!benchmark_report)return;
        auto& report=*benchmark_report;
        const auto suggestion=report.recommended ? report.recommended : report.provisional;
        const bool provisional=!report.recommended && report.provisional.has_value();
        bool apply=false; // the suggestion box's Apply button, pressed this frame
        // The applied box's Re-run, pressed this frame: the scan starts after this report is drawn
        // (StartScan frees the report that `report`, `winner` and `c` refer to).
        bool rerun=false;
        bool retry_reduced=false;
        const bool complete=!report.cancelled && report.error.empty();
        const char* changed=complete ? Benchmark::ScanMismatch(report,profile,ini) : nullptr;
        if(!report.error.empty())ImGui::TextWrapped("%s",report.error.c_str());
        if(report.cancelled)Hint("Cancelled. Nothing applied.");
        if(changed) {
            ImGui::TextColored(gold,"OUTDATED SCAN");
            ImGui::TextWrapped("%s Run a new scan before applying settings.",changed);
            const auto* blocked=ScanBlocked();
            ImGui::BeginDisabled(blocked!=nullptr);
            if(Button("Re-run PERF SCAN##outdated",{S(190),S(38)})) rerun=true;
            ImGui::EndDisabled();
            if(blocked) Hint(blocked);
        }
        if(suggestion && complete && !changed) {
            const auto& winner=report.results[*suggestion];
            const auto& c=winner.candidate;
            // Once the saved settings hold it, the box says so and lists them (2026-11-25, the user:
            // after Apply the window only asked to apply again). Applied from this report: what each
            // was before; a match without that (or after a later change) is already in use.
            const bool in_use=Benchmark::SettingsInUse(profile,ini,c,report.target_hz);
            if(!in_use) benchmark_applied.reset();
            const bool applied_here=in_use && benchmark_applied &&
                                    benchmark_applied->folder==report.folder && benchmark_applied->id==c.id;
            // The suggestion in a gold box, its summary in the heading font, so it is the first thing
            // seen (2026-10-25, the user: the results easier to see, the Apply button louder).
            ImGui::Dummy({0,S(6)});
            ImGui::PushStyleColor(ImGuiCol_ChildBg,{.084f,.073f,.058f,1});
            ImGui::PushStyleColor(ImGuiCol_Border,in_use?ImVec4{.36f,.42f,.29f,1}:ImVec4{.42f,.35f,.25f,1});
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{S(14),S(12)});
            ImGui::BeginChild("scan-suggestion",{0,0},ImGuiChildFlags_Borders|ImGuiChildFlags_AutoResizeY|ImGuiChildFlags_AlwaysUseWindowPadding);
            ImGui::PopStyleVar();
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {ImGui::GetStyle().ItemSpacing.x,S(9)});
            if(in_use) {
                ImGui::PushFont(brand_font);
                Tick(brand_font);
                ImGui::TextColored(ready_green,"%s",applied_here?"SETTINGS APPLIED":"ALREADY IN USE");
                ImGui::PopFont();
            } else
                ImGui::TextColored(gold,provisional?"PROVISIONAL SETTINGS":winner.meets_target?"RECOMMENDED SETTINGS":"LIMITED HEADROOM");
            {
                std::string summary = StereoLabel(c.stereo);
                if(c.graphics[2]) summary+=std::string(", ")+(c.graphics[2]==1?"DLSS":c.graphics[2]==2?"FSR 4":"FSR 3.1.5")+" "+PresetName(c.graphics[c.graphics[2]==1?3:4]);
                summary+=", "+std::to_string(100+c.graphics[1])+"% output";
                ImGui::PushFont(heading_font);
                ImGui::TextWrapped("%s",summary.c_str());
                ImGui::PopFont();
                ImGui::TextColored(winner.reliable && winner.meets_target ? ready_green : gold,
                                   "Estimated stability   %s", Benchmark::Stability(winner));
                ImGui::TextWrapped("%.1f FPS measured  |  %d FPS target  |  %+.1f%% headroom",
                                   winner.fps,report.target_hz,100.0*(winner.fps/report.target_hz-1.0));
                if(!winner.meets_target) {
                    ImGui::TextWrapped("%s",winner.reason.c_str());
                    rerun=ScanRateHint(winner,!in_use);
                    if(winner.suggested_hz && !in_use)
                        ImGui::TextWrapped("Apply keeps the tested %d FPS target.",report.target_hz);
                } else if(!provisional && !c.reduced_effects) {
                    Hint("Confirmed with your picture settings. Busy areas and headset streaming can be slower.");
                }
                if(c.reduced_effects && !in_use)
                    ImGui::TextWrapped("Applying these settings also turns off enhanced shadows, fog and ambient lighting.");
                ScanWarning(winner);
            }
            if(in_use) {
                AppliedSettingsTable(Benchmark::AppliedSettings(applied_here ? benchmark_applied->before : profile,
                                                                applied_here ? benchmark_applied->before_ini : ini,
                                                                c,report.target_hz));
                // What next: scan again, or see them among the launcher's settings. The preview
                // shows the look, never scans.
                const char* blocked=preview ? nullptr : ScanBlocked();
                ImGui::BeginDisabled(blocked!=nullptr);
                if(Button("Re-run PERF SCAN",{S(176),S(38)})) rerun=true;
                ImGui::EndDisabled();
                ImGui::SameLine(0,S(10));
                if(Button("Open Graphics settings",{S(210),S(38)})) {
                    page=1;
                    OpenTab("Graphics");
                    ImGui::CloseCurrentPopup();
                }
                if(blocked) Hint(blocked);
            } else {
                // Apply right under the summary, crimson and larger, as the other buttons that are the
                // one thing to press (the details follow). The preview shows the look, never applies.
                const bool can_apply=!(preview || Working() || running || HasUiEdits());
                const bool loud=can_apply || preview;
                ImGui::BeginDisabled(!can_apply);
                if(loud) {
                    HunterTheme::PushAccent();
                }
                apply=Button(provisional?"APPLY PROVISIONAL SETTINGS":winner.meets_target?"APPLY RECOMMENDATION":"APPLY FALLBACK SETTINGS",
                    loud?ImVec2{S(340),S(44)}:ImVec2{0,0});
                if(loud) ImGui::PopStyleColor(4);
                ImGui::EndDisabled();
                if(!can_apply && running) Hint("Close the game to apply.");
                else if(!can_apply && HasUiEdits()) Hint("Save or discard your setting changes to apply.");
            }
            if(provisional) Hint("Run the scan again to confirm these settings.");
            if (Header("Render and timing details")) {
                BenchmarkRecommendationDetails(winner,report.target_hz);
            }
            ImGui::PopStyleVar();
            ImGui::EndChild();
            ImGui::PopStyleColor(2);
        }
        if(!suggestion && complete && !changed) {
            ImGui::TextColored(gold,"NO CONFIRMED RECOMMENDATION");
            const bool reduced=!report.results.empty() && report.results.front().candidate.reduced_effects;
            if(reduced)
                Hint("Tested with fewer effects. Your settings haven't changed.");
            const Benchmark::Result* alternative=nullptr;
            for(const auto& r:report.results)
                if(r.reliable && r.suggested_hz>0 && (!alternative || r.suggested_hz>alternative->suggested_hz))
                    alternative=&r;
            if(Benchmark::OfferReducedEffects(report)) {
                ImGui::TextWrapped("Missed the %d FPS target. Try turning off enhanced shadows, fog and ambient lighting.",report.target_hz);
                const auto* blocked=ScanBlocked();
                ImGui::BeginDisabled(blocked!=nullptr);
                HunterTheme::PushAccent();
                retry_reduced=Button("Rescan with fewer effects",{S(280),S(44)});
                ImGui::PopStyleColor(4);
                ImGui::EndDisabled();
                Hint(blocked ? blocked : "Your settings stay the same until you click Apply.");
                if(alternative) ImGui::TextWrapped("You can also try %d Hz on your headset.",alternative->suggested_hz);
            } else if(alternative) {
                ImGui::TextWrapped("Best lower-rate option   %s",alternative->candidate.label.c_str());
                rerun=ScanRateHint(*alternative,true);
            } else if(!reduced)
                Hint("Nothing applied. Check the results below before scanning again.");
        }
        if(apply && !rerun && suggestion && !changed) ApplyScanReport(report,report.results[*suggestion].candidate);
        const bool show_table=!suggestion || changed || Header("All tested settings");
        if(show_table && !report.results.empty()) {
            ImGui::Text("Tested at %d FPS",report.target_hz);
            Hint("Frame p99 and video memory show the highest values from valid runs only.");
        }
        if(show_table && !report.results.empty() &&
           ImGui::BeginTable("benchmark_results",5,ImGuiTableFlags_Borders|ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn("Configuration",ImGuiTableColumnFlags_WidthStretch,2);
            ImGui::TableSetupColumn("Game FPS");
            ImGui::TableSetupColumn("Frame p99");
            ImGui::TableSetupColumn("Peak VRAM");
            ImGui::TableSetupColumn("Result",ImGuiTableColumnFlags_WidthStretch,2);
            ImGui::TableHeadersRow();
            for(auto& r:report.results) {
                ImGui::TableNextRow();ImGui::TableNextColumn();ImGui::TextWrapped("%s",r.candidate.label.c_str());
                ImGui::TextWrapped("%s | output %d%% | %s",StereoLabel(r.candidate.stereo),100+r.candidate.graphics[1],r.candidate.graphics[2]==1?"DLSS":r.candidate.graphics[2]==3?"FSR 3.1.5":r.candidate.graphics[2]==2?"FSR 4":"Upscaler off");
                if(r.candidate.graphics[2]) {
                    const int preset=r.candidate.graphics[r.candidate.graphics[2]==1?3:4];
                    ImGui::Text("%s",PresetName(preset));
                    if(r.candidate.graphics[2]==1) ImGui::Text("Model %s",PresetDlssModel(preset));
                }
                for(const auto& sample:r.repeats)if(sample.valid && sample.input_width) {
                    ImGui::TextWrapped("Internal: %u x %u",sample.input_width,sample.input_height);
                    ImGui::TextWrapped("Output: %u x %u per eye",sample.output_width,sample.output_height);break;
                }
                ImGui::TableNextColumn();
                if(r.reliable) ImGui::Text("%.1f FPS",r.fps);
                for(size_t i=0;i<r.repeats.size();++i) {
                    const auto& sample=r.repeats[i];
                    if(sample.fps>0) ImGui::TextWrapped("Run %u: %.1f%s",unsigned(i+1),sample.fps,sample.valid?"":" (excluded)");
                    else ImGui::Text("Run %u: no data",unsigned(i+1));
                }
                ImGui::TableNextColumn();
                const auto peaks=Benchmark::Peaks(r);
                if(peaks.frame_p99>0) ImGui::Text("%.1f ms",peaks.frame_p99);
                else ImGui::TextUnformatted("--");
                ImGui::TableNextColumn();
                if(peaks.memory_mib>0) ImGui::Text("%.0f MiB",peaks.memory_mib);
                else ImGui::TextUnformatted("--");
                ImGui::TableNextColumn();
                ImGui::TextColored(r.reliable && r.meets_target ? ready_green : gold,"%s",Benchmark::Stability(r));
                if(!r.reason.empty()) ImGui::TextWrapped("%s",r.reason.c_str());
                ScanWarning(r);
            }
            ImGui::EndTable();
        }
        if(report.time_limited) Hint("Time limit reached. Single-run results are unconfirmed.");
        if(!report.folder.empty() && Button("Open benchmark report"))OpenReportFolder(report.folder);
        if(rerun || retry_reduced) StartScan(retry_reduced); // last: nothing of the old report is read after this
    }
