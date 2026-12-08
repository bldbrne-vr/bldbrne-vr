// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    // A row's label and help as the game words them: the buttons of the Controls page's headset
    // and of these settings ("Grip adjust (A+B)").
    ControlsGuide::RowText Words(const Setting &row) {
        if (!row.id)
            return {row.label, row.help};
        const ControlsGuide::Lookup value = [this](const std::string &key) { return Value(key); };
        auto words = ControlsGuide::RowWords(
            row.id, static_cast<ControlsGuide::Platform>(controls_platform), value);
        if (words.label.empty())
            return {row.label, row.help};
        return words;
    }
