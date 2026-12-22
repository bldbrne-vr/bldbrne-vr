// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>

#include "core/vr/ebrietas_effect.h"

// Sheets the game draws fixed in front of its camera to darken the sky, sized for the flat
// game's 43 degree view; a headset's eyes see past all four of their edges (bright bands around
// a dark rectangle):
//  - the Living Failures' night sky (the add-on's Lumenflower Gardens, effect 640324 of the area's
//    effect archive): the sky darkened and filled with stars (a player's report, 2026-12-06);
//  - Mergo's Wet Nurse's darkness (the Nightmare of Mensis, effect 655103 of the area's effect
//    archive; the Wet Nurse's effects are numbered after her, c5510): the sky gone dark (the
//    user's report, 2026-12-20: "the same issue as the Living Failures sky effect").
// Both are one flat sheet 15 wide and 12.5 high, 8 ahead and 2 up, in the same record layout.
//
// The fix is data only: a sheet's width, height and height above the camera's axis are worked
// out from the headset's own eye angles (as the runtime reports them, whatever the headset) and
// written into the effect when the area's archive is opened. Nothing is drawn or timed by us, and
// the game's file on disk is untouched. Only the retail effect qualifies (its size and its
// fingerprint); a changed one is left alone.
//
// Header-only (tests/test_star_sheet.cpp).
namespace VR::StarSheet {
using EbrietasEffect::Bytes;
using EbrietasEffect::View;

// One camera-fixed sheet as the game ships it: where it is (the archive, the effect in it, its
// size and fingerprint), where its numbers are in the effect (floats) and what the game ships
// there (properties of the game's file, which the fingerprint holds; tests/test_star_sheet.cpp
// reads them from the retail files).
struct Sheet {
    const char* what; // (for the log)
    const char* archive;
    std::u16string_view effect;
    std::size_t size;
    std::uint64_t fingerprint;
    std::size_t centre_at;   // its middle above the camera's axis
    std::size_t distance_at; // its distance ahead of the camera
    std::size_t width_at, height_at;
    float centre, distance, width, height;
};

inline constexpr std::array<Sheet, 2> Sheets{{
    {"the Living Failures' star sheet", "/app0/dvdroot_ps4/sfx/frpg_sfxbnd_m35.ffxbnd.dcx",
     u"f000640324.fxr", 52032, 0xfb08b87e18c77d13ULL, 0x59c4, 0x59c8, 0x5e0c, 0x5e14, 2.0f, 8.0f,
     15.0f, 12.5f},
    {"Mergo's Wet Nurse's darkness", "/app0/dvdroot_ps4/sfx/frpg_sfxbnd_m26.ffxbnd.dcx",
     u"f000655103.fxr", 27176, 0x3c35f5c9f410490cULL, 0x3524, 0x3528, 0x3690, 0x3698, 2.0f, 8.0f,
     15.0f, 12.5f},
}};
inline constexpr const Sheet& LivingFailures = Sheets[0];
inline constexpr const Sheet& WetNurse = Sheets[1];

constexpr float Deg = 3.14159265358979f / 180.0f;
// Room beyond each eye's edge at the least (a canted eye's cover is a bounding box, the game's own
// frustum is the eyes plus one degree), and at the most (a setting's wild value).
constexpr float Margin = 1.5f * Deg;
constexpr float MaxBeyond = 15.0f * Deg;
// An eye angle outside this is not a headset's (a runtime's bad frame): clamped.
constexpr float MinAngle = 10.0f * Deg;
constexpr float MaxAngle = 80.0f * Deg;
// The game itself fades a sprite that is large against its distance from the camera. Measured in
// the mock, 2026-12-06 (the sky's brightness under the Living Failures' sheet at 8 ahead; 207
// without it): half diagonal over distance 1.22 (the game's own) 48, 1.82 42, 1.95 46, 1.99 51,
// 2.26 68, 2.43 73, 2.92 110; the same at half the distance with half the size, and the same
// whatever the camera's field of view. Up to DarkReach a sheet is as dark as the game's own. A
// headset whose view needs more gets a sheet that covers it all the same: a paler dark sky reads
// as the effect, bright bands around it do not.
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

// The size of `sheet` that fills `eyes` as the game's camera sees them (at the head's middle):
// each edge at the eye angle that needs it most plus the margin.
//  - `beyond` (radians): how far past an eye's own angles the picture can be shown. Nothing when
//    each eye is drawn with its own angles; the render's margin when one wider picture is turned
//    to the head afterwards (the late warp: a head turn shows that much more).
//  - `bias` (radians, + = down): the most the render camera may look below the head (the render
//    pitch bias while it applies; it comes and goes with the menus, so the file made at a load
//    holds the view with and without it).
// Never inside the game's own sheet, so the game's own cameras (a flat scene on the virtual
// screen) are covered as before. While the game's fade leaves room (DarkReach) the shorter side
// grows to the game's shape (6 : 5), so the stars keep theirs. Sixteenths of a unit: the same head
// gives the same file. Nothing without a usable eye.
inline std::optional<Fit> FitFor(const Sheet& sheet, std::span<const Eye> eyes, float beyond = 0.0f,
                                 float bias = 0.0f) {
    if (eyes.empty() || !std::isfinite(beyond) || !std::isfinite(bias)) {
        return {};
    }
    const float margin = std::clamp(beyond, Margin, MaxBeyond);
    const float lower = std::clamp(bias, 0.0f, MaxBeyond);   // the camera below the head
    const float higher = std::clamp(-bias, 0.0f, MaxBeyond); // (a negative setting: above it)
    const float distance = sheet.distance;
    const auto reach = [margin, distance](float angle) {
        return distance * std::tan(std::clamp(angle + margin, MinAngle, MaxAngle));
    };
    float half = 0.5f * sheet.width;
    float top = sheet.centre + 0.5f * sheet.height;
    float bottom = 0.5f * sheet.height - sheet.centre;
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
    const float limit = DarkReach * distance;
    const float room = limit * limit - 0.25f * (width * width + height * height);
    const float shape = sheet.width / sheet.height;
    if (room > 0.0f) {
        if (width < shape * height) {
            width =
                std::min(shape * height, 2.0f * std::sqrt(limit * limit - 0.25f * height * height));
        } else {
            const float taller =
                std::min(width / shape, 2.0f * std::sqrt(limit * limit - 0.25f * width * width));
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

// Writes `fit` into `sheet`'s effect inside the unpacked archive `d`. False, with nothing changed,
// when the archive is not one it reads or the effect is not the retail one.
inline bool Patch(Bytes& d, const Sheet& sheet, const Fit& fit) {
    if (!std::isfinite(fit.width) || !std::isfinite(fit.height) || !std::isfinite(fit.centre)) {
        return false;
    }
    const auto entry = EbrietasEffect::Find(d, sheet.effect);
    if (!entry || entry->size != sheet.size ||
        EbrietasEffect::Fingerprint(View{d}.subspan(entry->offset, entry->size)) !=
            sheet.fingerprint) {
        return false;
    }
    const auto put = [&](std::size_t at, float value) {
        std::memcpy(d.data() + entry->offset + at, &value, sizeof(value));
    };
    put(sheet.centre_at, fit.centre);
    put(sheet.width_at, fit.width);
    put(sheet.height_at, fit.height);
    return true;
}
} // namespace VR::StarSheet
