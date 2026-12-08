// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    void ScanOptions(bool unavailable) {
        if(benchmark_headset) {
            ImGui::BeginDisabled(Busy());
            Checkbox("Use headset refresh rate (90 FPS fallback)",&benchmark_auto_hz);
            if(!benchmark_auto_hz) { ImGui::SetNextItemWidth(S(180)); ImGui::SliderInt("Target FPS",&benchmark_hz,60,144); }
            if(Header("Advanced scan options"))
                Checkbox("Thorough scan (30 minutes maximum)",&benchmark_thorough);
            ImGui::EndDisabled();
        }
        if(benchmark_headset) {
            ImGui::BeginDisabled(unavailable);
            HunterTheme::PushAccent();
            if(Button(benchmark_report ? "Re-run PERF SCAN" : "RUN PERF SCAN",{S(176),S(38)})) StartScan();
            ImGui::PopStyleColor(4);
            ImGui::EndDisabled();
        }
    }
