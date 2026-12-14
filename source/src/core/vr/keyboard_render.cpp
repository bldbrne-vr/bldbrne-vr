// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include <algorithm>
#include <cmath>
#include <mutex>

#include "core/vr/game_font.h"
#include "core/vr/keyboard_view.h"
#include "core/vr/vr_page_art.h"
#include "core/vr/vr_page_draw.h"

// The headset keyboard (keyboard_view.h) drawn on the VR page's frame: the title in the title
// line, the text in a dark field under it, the keys as the game's dark buttons with pale letters,
// the selected one lit in the cursor's warm glow, the help line and the key guide.
namespace VR::Keyboard {

using namespace Page::Draw;
using Page::PageScale;

namespace {

constexpr Rgb FieldInk{22 / 255.0f, 21 / 255.0f, 19 / 255.0f};
constexpr Rgb FieldEdge{120 / 255.0f, 112 / 255.0f, 96 / 255.0f};
constexpr Rgb KeyFace{46 / 255.0f, 44 / 255.0f, 40 / 255.0f};
constexpr Rgb KeyFaceLit{96 / 255.0f, 78 / 255.0f, 44 / 255.0f};
constexpr Rgb KeyEdge{92 / 255.0f, 88 / 255.0f, 80 / 255.0f};
constexpr Rgb KeyEdgeLit{255 / 255.0f, 226 / 255.0f, 170 / 255.0f};
constexpr Rgb SlotInk{110 / 255.0f, 104 / 255.0f, 92 / 255.0f};
constexpr Rgb CaretInk{230 / 255.0f, 204 / 255.0f, 150 / 255.0f};
constexpr Rgb GlowWarm{255 / 255.0f, 196 / 255.0f, 110 / 255.0f};

// The frame's pieces without the settings page's rows (as Show VR controls: the open middle).
bool InFrame(const PageArt::Piece& p) {
    return !(p.y0 >= 250.0f && p.y1 <= 625.0f + Page::StripBandPx && p.y1 > 271.0f);
}

// A box in stage px: fill, a 2-px edge (image px), its rim's highlight.
void Box(Canvas& c, float sx0, float sy0, float sx1, float sy1, Rgb fill, float fill_a, Rgb edge,
         float edge_a, float radius) {
    const float cx = Canvas::ToX(0.5f * (sx0 + sx1)), cy = Canvas::ToY(0.5f * (sy0 + sy1));
    const float hw = 0.5f * (sx1 - sx0) * PageScale, hh = 0.5f * (sy1 - sy0) * PageScale;
    FillRoundRect(c, cx, cy, hw, hh, radius, edge, edge_a);
    FillRoundRect(c, cx, cy, hw - 2.0f, hh - 2.0f, std::max(radius - 2.0f, 1.0f), fill, fill_a);
    Rim(c, cx, cy, hw - 2.0f, hh - 2.0f, std::max(radius - 2.0f, 1.0f), edge, 0.5f * edge_a, 2.0f);
}

// A soft warm glow round a box (the glow layer: added light, pulsed by the presenter).
void BoxGlow(Canvas& g, float sx0, float sy0, float sx1, float sy1, float strength) {
    const float cx = Canvas::ToX(0.5f * (sx0 + sx1)), cy = Canvas::ToY(0.5f * (sy0 + sy1));
    const float hw = 0.5f * (sx1 - sx0) * PageScale, hh = 0.5f * (sy1 - sy0) * PageScale;
    constexpr float Sigma = 9.0f;
    const int X0 = static_cast<int>(cx - hw - 3 * Sigma), X1 = static_cast<int>(cx + hw + 3 * Sigma);
    const int Y0 = static_cast<int>(cy - hh - 3 * Sigma), Y1 = static_cast<int>(cy + hh + 3 * Sigma);
    for (int y = std::max(Y0, 0); y < std::min(Y1, g.h); ++y) {
        for (int x = std::max(X0, 0); x < std::min(X1, g.w); ++x) {
            const float d = RoundRectDistance(x + 0.5f, y + 0.5f, cx, cy, hw, hh, 10.0f);
            const float k = d <= 0.0f ? 0.55f : std::exp(-0.5f * (d / Sigma) * (d / Sigma));
            g.Add(x, y, GlowWarm.r, GlowWarm.g, GlowWarm.b, k * strength);
        }
    }
}

} // Anonymous namespace

bool Render(const Page::Assets& assets, const View& v, Page::Image& page_out,
            Page::Image& glow_out) {
    if (!assets.Ready()) {
        return false;
    }
    const GameText::GameFont* font = assets.font;
    Canvas page;
    Canvas glow;

    // 1. The frame (cached per atlas).
    {
        static std::mutex cache_mutex;
        static const u8* cache_atlas = nullptr;
        static std::vector<float> cache;
        std::scoped_lock lk{cache_mutex};
        if (cache_atlas != assets.common3.rgba || cache.size() != page.px.size()) {
            const auto& frame = TallFrameCached();
            for (int i = 0; i < PageArt::FrameBackdropCount; ++i) {
                DrawPiece(page, assets, frame[static_cast<size_t>(i)], 0.0f, 0.0f, false,
                          PageArt::ScreenDimAlpha, 1e9f, true, PanelOpaque());
            }
            for (const PageArt::Piece& p : frame) {
                if (InFrame(p)) {
                    DrawPiece(page, assets, p, 0.0f, 0.0f, false, 1.0f);
                }
            }
            cache = page.px;
            cache_atlas = assets.common3.rgba;
        } else {
            page.px = cache;
        }
    }

    // 2. The title.
    DrawText(page, font, v.title, TitleCentreX, TitleBaseline, Align::Centre, TitleGold);

    // 3. The field: a glyph's eight boxes, or the password's line with its caret.
    const float cx = Page::PanelCentreX;
    const float fy0 = FieldCy - 0.5f * FieldH, fy1 = FieldCy + 0.5f * FieldH;
    const float text_baseline = FieldCy + 11.0f;
    if (v.purpose == Purpose::Glyph) {
        constexpr float Cell = 52.0f, CellGap = 10.0f;
        const float total = Cell * static_cast<float>(v.limit) + CellGap * static_cast<float>(v.limit - 1);
        for (int i = 0; i < v.limit; ++i) {
            const float x0 = cx - 0.5f * total + (Cell + CellGap) * static_cast<float>(i);
            const bool next = i == static_cast<int>(v.text.size());
            Box(page, x0, fy0, x0 + Cell, fy1, FieldInk, 0.95f, next ? CaretInk : FieldEdge,
                next ? 0.9f : 0.7f, 6.0f);
            if (i < static_cast<int>(v.text.size())) {
                DrawText(page, font, std::string(1, v.text[static_cast<size_t>(i)]),
                         x0 + 0.5f * Cell, text_baseline, Align::Centre, LabelSelected, 1.0f, 30.0f);
            } else {
                DrawText(page, font, "_", x0 + 0.5f * Cell, text_baseline, Align::Centre, SlotInk,
                         0.6f, 30.0f);
            }
        }
    } else {
        constexpr float FieldW = 760.0f;
        Box(page, cx - 0.5f * FieldW, fy0, cx + 0.5f * FieldW, fy1, FieldInk, 0.95f, FieldEdge,
            0.8f, 8.0f);
        float size = 28.0f;
        const float room = FieldW - 40.0f;
        const float w = TextWidth(font, v.text, size);
        if (w > room && w > 0.0f) {
            size = std::max(18.0f, size * room / w);
        }
        const float drawn = TextWidth(font, v.text, size);
        if (v.text.empty()) {
            DrawText(page, font, "No password", cx, text_baseline, Align::Centre, SlotInk, 0.8f,
                     size);
        } else {
            DrawText(page, font, v.text, cx, text_baseline, Align::Centre, LabelSelected, 1.0f, size);
        }
        // The caret after the text.
        const float caret_x = Canvas::ToX(cx + 0.5f * drawn + (v.text.empty() ? 70.0f : 4.0f));
        const float cy0 = Canvas::ToY(FieldCy - 16.0f), cy1 = Canvas::ToY(FieldCy + 16.0f);
        for (int y = static_cast<int>(cy0); y < static_cast<int>(cy1); ++y) {
            page.Over(static_cast<int>(caret_x), y, CaretInk.r, CaretInk.g, CaretInk.b, 0.9f);
            page.Over(static_cast<int>(caret_x) + 1, y, CaretInk.r, CaretInk.g, CaretInk.b, 0.9f);
        }
    }

    // 4. The keys.
    for (int i = 0; i < static_cast<int>(v.keys.size()); ++i) {
        const Key& k = v.keys[static_cast<size_t>(i)];
        const bool lit = i == v.focus;
        const bool action = k.kind != KeyKind::Char;
        Box(page, k.x0, k.y0, k.x1, k.y1, lit ? KeyFaceLit : KeyFace, 0.92f,
            lit ? KeyEdgeLit : KeyEdge, lit ? 0.95f : 0.8f, 8.0f);
        const float size = action ? 24.0f : 30.0f;
        const float baseline = 0.5f * (k.y0 + k.y1) + (action ? 8.5f : 10.5f);
        DrawText(page, font, k.label, k.Cx(), baseline, Align::Centre,
                 lit ? LabelSelected : action ? HeaderTeal : LabelGrey, 1.0f, size);
        if (lit) {
            BoxGlow(glow, k.x0, k.y0, k.x1, k.y1, 0.5f);
            TextGlow(glow, font, k.label, k.Cx(), baseline, Align::Centre, GlowWarm, 0.45f, size,
                     6.0f);
        }
        if (i == v.hover) {
            Halo(page, k.x0 - 3.0f, k.y0 - 3.0f, k.x1 + 3.0f, k.y1 + 3.0f, false);
        }
    }

    // 5. The help line and the key guide.
    const auto lines = WrapHelp(font, v.help, 1000.0f);
    if (lines.size() == 1) {
        DrawText(page, font, lines[0], HelpCentreX, HelpBaseline, Align::Centre, HelpKhaki);
    } else {
        DrawText(page, font, lines[0], HelpCentreX, HelpBaseline - HelpLinePitch, Align::Centre,
                 HelpKhaki);
        DrawText(page, font, lines[1], HelpCentreX, HelpBaseline, Align::Centre, HelpKhaki);
    }
    DrawKeyGuide(page, assets, v.guide, v.glyphs);

    page.ToImage(page_out);
    glow.ToImage(glow_out);
    return true;
}

} // namespace VR::Keyboard
