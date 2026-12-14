// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    // Search results beyond the settings list: where the launcher's other things are.
    void ElsewhereResults() {
        struct Place {
            const char *label, *where, *words;
            int page; // the page to open; -1: the save backups window
        };
        static constexpr Place places[]{
            {"Sharper skies", "On the Play page, at the bottom.",
             "sharper skies sky moon clouds upscale ai real-esrgan textures", 0},
            {"Sharper weapons", "On the Play page, at the bottom.",
             "sharper weapons weapon textures upscale ai real-esrgan 2x", 0},
            {"Save backups", "Back up or restore your saves (the sidebar's Save backups).",
             "save saves backup backups restore savedata", -1},
            {"Controls", "Every control for Quest, PSVR and Frame, and how to play.",
             "controls buttons bindings quest psvr ps vr2 frame how to play gestures", 3},
            {"Mod library", "Import a ZIP or 7z, resolve conflicts or change mod priority.",
             "mods mod library install import zip 7z 7zip conflict priority order smart strict enable disable remove", 4},
            {"Updates", "New versions of Bldbrne-VR.", "updates update version download release",
             2}};
        pending_tab = nullptr;
        pending_group = shown_group = nullptr;
        for (const auto &place : places) {
            if (!SearchFinds(needle, Lower(std::string(place.label) + " " + place.words)))
                continue;
            Group("Elsewhere in the launcher");
            Row(place.label, place.where, "", [&] {
                if (Button(place.page < 0 ? "Open" : "Go there", {-1, 0})) {
                    OpenSearchPlace(place.page);
                    search.clear();
                }
            });
        }
    }
