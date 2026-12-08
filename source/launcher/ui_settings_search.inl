// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
// Shared by the Windows and Linux ImGui launchers.
    // A launcher-drawn row of the Graphics or Extras tab under `group`: whether the search (if
    // any) finds it by these words, its group and its tab.
    const char *tab_now{};
    bool Finds(const char *group, std::string words) {
        Group(group);
        return needle.empty() ||
               SearchFinds(needle, Lower(words + " " + (group ? group : "") + " " +
                                         (tab_now ? tab_now : "")));
    }
