// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

// The dodge glow (vr.ini dodge_glow, the user 2026-12-01): "when we lean dodge we want to have a
// visual (and audio) confirmation". While a full lean or a duck protects the hunter (the
// game confirms it, update by update: core/vr/bloodborne_iframes.cpp IframesLeanGlow), a soft blue
// glow shows at the edge of the view ON THE SIDE THE HEAD WENT: the right edge for a lean to the
// right, the left edge for one to the left, the bottom edge for a duck and for a lean back ("it
// can show the blue vignette at bottom"), a lower corner for a lean back and to a side. Never the
// top. It is the hunter's own, whatever he holds (until then only the Blade of Mercy and Rakuyo
// showed it, around the whole view). The breath of air with it (core/vr/dodge_audio.h) has no
// setting. It plays once per full lean or duck. Early protection alone gives neither cue.
//
// dodge_glow=0 hides it, but for the Blade of Mercy and Rakuyo split in two (form B): their leans
// are part of how the weapon plays (core/vr/dual_blade_lean.h: a landed hit earns the next lean,
// easier and longer), so they always show theirs. An earned lean glows stronger and reaches a
// little further in, with any setting.
//
// Pure: tests/test_dodge_glow.cpp. The presenter keeps the side of the lean or duck it asked the
// protection for and draws the one vignette (openxr_presenter.cpp, DrawOverlay); nothing is drawn,
// and nothing more is computed, while no dodge protects.

#include <cmath>

namespace VR::DodgeGlow {

constexpr float Deg = 0.017453292519943295f;

// A subdued blue shared by the ordinary and earned dodge rims (linear RGB).
constexpr float ColorR = 0.099f, ColorG = 0.330f, ColorB = 0.6765f;
constexpr float Alpha = 0.24f;
constexpr float EarnedAlpha = 0.34f;
constexpr float FitInner = 0.67f;
constexpr float EarnedFitInner = 0.62f;
constexpr float ProfilePower = 1.6f;
// The glow's weight around the view axis: ((1 + cos d) / 2)^WedgePower, d the angle from its
// side's centre (core/vr/hit_direction.h RingWeight, the red flash's wedge): all of it on its own
// edge, half at 47 degrees round (into that side's corners), 6% at the two edges next to it,
// nothing across.
constexpr float WedgePower = 4.0f;
// The drawn glow rises at this rate (1/s): 29 ms to full, as the rim did.
constexpr float RisePerS = 35.0f;
// ... and falls no faster than this (1/s: 83 ms from full to nothing). The confirmed strength is
// read between the game's updates: one that comes a few ms late, or the one update the game takes
// to turn a lean's early part into the full lean (measured in the mock, 2026-12-01: 1 lean in 19),
// reads as nothing for a frame or two. The rim blinked off and on there; now it dips by a fifth at
// most. A dodge's own end is not held up: its last 60 ms fade by themselves, 23 ms faster.
constexpr float FallPerS = 12.0f;
// The drawn side follows a newer one at this rate (1/s) while the glow shows (a duck that goes on
// as a lean, a lean's full stage a few degrees off its early one): no jump. And an earned lean's
// look comes in over its early stage's at this rate.
constexpr float TurnPerS = 25.0f;

// Where around the view axis the glow sits: x right, y up, unit length. Zero: no side known, every
// edge alike (the plain ring).
struct Side {
    float x{0.0f};
    float y{0.0f};
    constexpr bool Known() const {
        return x != 0.0f || y != 0.0f;
    }
};

// A duck: the bottom edge.
inline constexpr Side Duck{0.0f, -1.0f};

// A lean `angle_deg` from the view's forward, + = to the right (core/vr/lean_dodge.h
// Output::angle_deg): to the right the right edge, to the left the left edge, back the bottom edge
// (as a duck), back and to a side that side's lower corner. Never the top: a lean a little forward
// of straight sideways (the detector takes them from 50 degrees off forward) is its side's edge.
// Straight forward (never a dodge): no side.
inline Side OfLean(float angle_deg) {
    if (!std::isfinite(angle_deg)) {
        return {};
    }
    const float a = angle_deg * Deg;
    const float x = std::sin(a);
    const float behind = std::cos(a);
    const float y = behind < 0.0f ? behind : 0.0f;
    const float len = std::sqrt(x * x + y * y);
    return len > 1e-3f ? Side{x / len, y / len} : Side{};
}

// Two at once (a duck to the side trips the duck and then the lean): between them, the lower
// corner. Opposite ones (nothing between): the newer, `b`.
inline Side Join(Side a, Side b) {
    if (!a.Known()) {
        return b;
    }
    if (!b.Known()) {
        return a;
    }
    const float x = a.x + b.x;
    const float y = a.y + b.y;
    const float len = std::sqrt(x * x + y * y);
    return len > 1e-3f ? Side{x / len, y / len} : b;
}

// The drawn side a step `t` (0 .. 1) from `from` toward `to`, kept at unit length. From or to no
// side, or straight across: `to` at once.
inline Side Toward(Side from, Side to, float t) {
    if (!from.Known() || !to.Known() || !(t < 1.0f)) {
        return to;
    }
    const float k = t > 0.0f ? t : 0.0f;
    const float x = from.x + (to.x - from.x) * k;
    const float y = from.y + (to.y - from.y) * k;
    const float len = std::sqrt(x * x + y * y);
    return len > 1e-3f ? Side{x / len, y / len} : to;
}

// The drawn strength a frame of `dt` seconds on, following the confirmed one.
constexpr float Follow(float drawn, float confirmed, float dt) {
    const float step = dt > 0.0f ? dt : 0.0f;
    if (confirmed >= drawn) {
        const float up = drawn + step * RisePerS;
        return up < confirmed ? up : confirmed;
    }
    const float down = drawn - step * FallPerS;
    return down > confirmed ? down : confirmed;
}

// Shown at all: the setting, or the split blades (theirs always shows).
constexpr bool Shown(bool setting, bool split_blades) {
    return setting || split_blades;
}

// The glow's opacity at the very edge and where it starts (fractions of the displayed field), for
// `strength` (0 .. 1: the confirmed protection, risen and fading) and `earned` (0 .. 1: an earned
// lean's look come in).
constexpr float AlphaOf(float strength, float earned) {
    return strength * (Alpha + (EarnedAlpha - Alpha) * earned);
}
constexpr float FitInnerOf(float earned) {
    return FitInner + (EarnedFitInner - FitInner) * earned;
}

// The glow's weight toward (px, py) around the view axis (any length), 0 .. 1, as the overlay's
// shader computes it per pixel (vr_overlay.frag; HitDir::RingWeight with a focus of 1). No side:
// 1 everywhere.
inline float Weight(Side side, float px, float py) {
    if (!side.Known()) {
        return 1.0f;
    }
    const float len = std::sqrt(px * px + py * py);
    const float c = len > 1e-6f ? (px * side.x + py * side.y) / len : 0.0f;
    const float half = 0.5f + 0.5f * c;
    return std::pow(half > 0.0f ? half : 0.0f, WedgePower);
}

} // namespace VR::DodgeGlow
