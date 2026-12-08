// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>

#include "core/vr/ebrietas_effect.h"

// The Living Failures' night sky (the add-on's Lumenflower Gardens, effect 640324 of the area's
// effect archive): the game darkens the sky and fills it with stars by drawing one flat sheet
// fixed in front of its camera, 15 wide and 12.5 high, 8 ahead and 2 up. That holds the flat
// game's 43 degree view with room to spare; a headset's eyes see past all four of its edges (a
// player's report, 2026-12-06: bright bands around a dark rectangle).
//
// The fix is data only: the sheet's width, height and height above the camera's axis are worked
// out from the headset's own eye angles (as the runtime reports them, whatever the headset) and
// written into the effect when the area's archive is opened. Nothing is drawn or timed by us, and
// the game's file on disk is untouched. Only the retail effect qualifies (its size and its
// fingerprint); a changed one is left alone.
//
// Header-only (tests/test_star_sheet.cpp).
namespace VR::StarSheet {
using EbrietasEffect::Bytes;
using EbrietasEffect::View;

constexpr const char* ArchivePath = "/app0/dvdroot_ps4/sfx/frpg_sfxbnd_m35.ffxbnd.dcx";
constexpr std::u16string_view EffectName = u"f000640324.fxr";
constexpr std::size_t EffectSize = 52032;
constexpr std::uint64_t EffectFingerprint = 0xfb08b87e18c77d13ULL;
// Where the sheet's numbers are in the effect (floats), and what the game ships there.
constexpr std::size_t CentreAt = 0x59c4;   // its middle above the camera's axis
constexpr std::size_t DistanceAt = 0x59c8; // its distance ahead of the camera
constexpr std::size_t WidthAt = 0x5e0c;
constexpr std::size_t HeightAt = 0x5e14;
constexpr float Centre = 2.0f;
constexpr float Distance = 8.0f;
constexpr float Width = 15.0f;
constexpr float Height = 12.5f;

constexpr float Deg = 3.14159265358979f / 180.0f;
// Room beyond each eye's edge at the least (a canted eye's cover is a bounding box, the game's own
// frustum is the eyes plus one degree), and at the most (a setting's wild value).
constexpr float Margin = 1.5f * Deg;
constexpr float MaxBeyond = 15.0f * Deg;
// An eye angle outside this is not a headset's (a runtime's bad frame): clamped.
constexpr float MinAngle = 10.0f * Deg;
constexpr float MaxAngle = 80.0f * Deg;
// The game itself fades a sprite that is large against its distance from the camera. Measured in
// the mock, 2026-12-06 (the sky's brightness under the sheet at 8 ahead; 207 without it): half
// diagonal over distance 1.22 (the game's own) 48, 1.82 42, 1.95 46, 1.99 51, 2.26 68, 2.43 73,
// 2.92 110; the same at half the distance with half the size, and the same whatever the camera's
// field of view. Up to DarkReach the sheet is as dark as the game's own. A headset whose view
// needs more gets a sheet that covers it all the same: a paler night sky reads as the effect,
// bright bands around it do not.
constexpr float DarkReach = 1.95f;

// One eye's view seen from the head (radians, OpenXR's signs: left and down are negative) and how
// far right of the head's middle the eye sits (the game's units, metres).
struct Eye {
    float left, right, up, down;
    float x;
};

struct Fit {
    float width, height, centre;
    bool operator==(const Fit&) const = default;
};

// The sheet that fills `eyes` as the game's camera sees them (at the head's middle): each edge at
// the eye angle that needs it most plus the margin.
//  - `beyond` (radians): how far past an eye's own angles the picture can be shown. Nothing when
//    each eye is drawn with its own angles; the render's margin when one wider picture is turned
//    to the head afterwards (the late warp: a head turn shows that much more).
//  - `bias` (radians, + = down): the most the render camera may look below the head (the render
//    pitch bias while it applies; it comes and goes with the menus, so the file made at a load
//    holds the view with and without it).
// Never inside the game's own sheet, so the game's own cameras (a flat scene on the virtual
// screen) are covered as before. While the game's fade leaves room (DarkReach) the shorter side
// grows to the game's 6 : 5, so the stars keep their shape. Sixteenths of a unit: the same head
// gives the same file. Nothing without a usable eye.
inline std::optional<Fit> FitFor(std::span<const Eye> eyes, float beyond = 0.0f,
                                 float bias = 0.0f) {
    if (eyes.empty() || !std::isfinite(beyond) || !std::isfinite(bias)) {
        return {};
    }
    const float margin = std::clamp(beyond, Margin, MaxBeyond);
    const float lower = std::clamp(bias, 0.0f, MaxBeyond);   // the camera below the head
    const float higher = std::clamp(-bias, 0.0f, MaxBeyond); // (a negative setting: above it)
    const auto reach = [margin](float angle) {
        return Distance * std::tan(std::clamp(angle + margin, MinAngle, MaxAngle));
    };
    float half = 0.5f * Width;
    float top = Centre + 0.5f * Height;
    float bottom = 0.5f * Height - Centre;
    for (const Eye& eye : eyes) {
        if (!std::isfinite(eye.left) || !std::isfinite(eye.right) || !std::isfinite(eye.up) ||
            !std::isfinite(eye.down) || !std::isfinite(eye.x)) {
            return {};
        }
        const float x = std::clamp(eye.x, -0.1f, 0.1f);
        half = std::max({half, reach(eye.right) + x, reach(-eye.left) - x});
        top = std::max(top, reach(eye.up + lower));
        bottom = std::max(bottom, reach(-eye.down + higher));
    }
    float width = 2.0f * half;
    float height = top + bottom;
    const float limit = DarkReach * Distance;
    const float room = limit * limit - 0.25f * (width * width + height * height);
    constexpr float Shape = Width / Height;
    if (room > 0.0f) {
        if (width < Shape * height) {
            width = std::min(Shape * height,
                             2.0f * std::sqrt(limit * limit - 0.25f * height * height));
        } else {
            const float taller = std::min(
                width / Shape, 2.0f * std::sqrt(limit * limit - 0.25f * width * width));
            // (Taller about its middle: both edges only move outward.)
            const float grow = 0.5f * (taller - height);
            top += grow;
            bottom += grow;
            height = taller;
        }
    }
    // (Rounded up, but for float dust: a view the game's own sheet fills gives the game's own.)
    const auto sixteenths = [](float v) { return std::ceil(v * 16.0f - 1e-3f) / 16.0f; };
    const float centre = std::round(0.5f * (top - bottom) * 16.0f) / 16.0f;
    // (The middle moved by up to a thirty-second: the height from the edge further from it.)
    height = 2.0f * std::max(top - centre, bottom + centre);
    return Fit{sixteenths(width), sixteenths(height), centre};
}

// Writes `fit` into the effect inside the unpacked archive `d`. False, with nothing changed, when
// the archive is not one it reads or the effect is not the retail one.
inline bool Patch(Bytes& d, const Fit& fit) {
    if (!std::isfinite(fit.width) || !std::isfinite(fit.height) || !std::isfinite(fit.centre)) {
        return false;
    }
    const auto entry = EbrietasEffect::Find(d, EffectName);
    if (!entry || entry->size != EffectSize ||
        EbrietasEffect::Fingerprint(View{d}.subspan(entry->offset, entry->size)) !=
            EffectFingerprint) {
        return false;
    }
    const auto put = [&](std::size_t at, float value) {
        std::memcpy(d.data() + entry->offset + at, &value, sizeof(value));
    };
    put(CentreAt, fit.centre);
    put(WidthAt, fit.width);
    put(HeightAt, fit.height);
    return true;
}
} // namespace VR::StarSheet
