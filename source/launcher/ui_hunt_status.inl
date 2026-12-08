// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
    void DrawHuntStatus(bool ready, const char* message, const char* version) {
        const auto p = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        auto* d = ImGui::GetWindowDrawList();
        ImGui::PushFont(brand_font);
        const float version_width = ImGui::CalcTextSize(version).x;
        const float text_width = std::max(S(1), width-version_width-S(78));
        const float height = std::max(S(30),
            ImGui::CalcTextSize(message,nullptr,false,text_width).y + S(10));
        const ImVec2 bottom{p.x+width,p.y+height};
        d->AddRectFilled({p.x+S(4),p.y}, {bottom.x-S(4),bottom.y}, IM_COL32(12,15,16,255),S(4));
        HunterTheme::PlaqueFrame(d,p,bottom,theme_art,S(1));
        const auto color = ready ? IM_COL32(141,160,114,255) : IM_COL32(179,147,91,255);
        d->AddCircleFilled({p.x+S(22),p.y+S(15)}, S(4), color, 12);
        d->AddCircle({p.x+S(22),p.y+S(15)}, S(6), IM_COL32(95,91,77,255), 12);
        d->AddCircleFilled({p.x+S(21),p.y+S(14)}, S(1.5f), IM_COL32(225,222,189,190), 8);
        ImGui::SetCursorScreenPos({p.x+S(39),p.y+S(5)});
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+text_width);
        ImGui::TextUnformatted(message);
        ImGui::PopTextWrapPos();
        d->AddText({p.x+width-version_width-S(23),p.y+S(5)}, ImGui::GetColorU32(ImGuiCol_Text), version);
        ImGui::PopFont();
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy({width,height});
    }
