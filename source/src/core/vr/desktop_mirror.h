// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

#include "common/types.h"

// The desktop window while the headset shows the game (vr.ini desktop_mirror,
// desktop_mirror_view; Presenter::Present). The window stays open and live, but costs as little
// as possible: it shows one eye the headset is given (the RIGHT one by default; the frame's DIBR
// eye, already made), centre-cropped to the window and scaled with one blit, and is presented only
// every Nth frame
// that went to the headset. Frames that did not go to the headset (mono, cinematics, held menu
// frames, a pause) present exactly as before. Pure helpers here (unit-tested).
namespace VR::DesktopMirror {

// vr.ini desktop_mirror_view (game | left | right | wide).
enum class View : u8 {
    Game = 0,  // the flat game frame with its HUD (the window before 2026-10-09)
    Left = 1,  // the left eye as the headset gets it (without the HUD and menus: their own layers)
    Right = 2, // the right eye, the same way (the default)
    // For recording (the user, 2026-11-28: one eye is "too narrow" for a video): the right eye
    // untouched plus the left eye's outer strip beyond it, centred on straight ahead (Wide()).
    // A frame it cannot be made for shows the right eye instead.
    Wide = 3,
};

// The eye a view shows (0 left, 1 right); Game shows none. Wide: the right eye is its main one.
[[nodiscard]] constexpr u32 EyeOf(View view) {
    return view == View::Left ? 0u : 1u;
}

// vr.ini's word (or VR_TUNE mirror.view's number) for a view: game / 0, left / 1, right / 2,
// wide / 3 (and anything else: the default, right).
[[nodiscard]] constexpr View ParseView(std::string_view v) {
    if (v == "game" || v == "0") {
        return View::Game;
    }
    if (v == "left" || v == "1") {
        return View::Left;
    }
    if (v == "wide" || v == "3") {
        return View::Wide;
    }
    return View::Right;
}
[[nodiscard]] constexpr std::string_view ViewName(View v) {
    return v == View::Game ? "game" : v == View::Left ? "left" : v == View::Wide ? "wide" : "right";
}
[[nodiscard]] constexpr View ViewFromNumber(float v) {
    return v < 0.5f ? View::Game : v < 1.5f ? View::Left : v < 2.5f ? View::Right : View::Wide;
}

// vr.ini desktop_mirror: is the n-th frame published to the headset (n counted from 1) also
// presented on the desktop? 1 = every frame, N > 1 = every Nth (2 = 30 Hz at the game's 60),
// 0 (or less) = never while the headset shows the game.
[[nodiscard]] constexpr bool Presents(s32 every, u64 n) {
    if (every == 1) {
        return true;
    }
    if (every <= 0) {
        return false;
    }
    return n % static_cast<u64>(every) == 0;
}

// The same by time (2026-11-06; Presenter::Present): with N >= 2 the window shows at most 60 / N
// images a second (2 = 30 Hz), whatever the game's frame rate. Counting frames, every 2nd frame of
// a game running 110 fps in VR was 55 window presents a second, and the window's blit, present
// and compositing cost ~0.24 ms of GPU per frame (2.9% fps in the mock, 2026-11-06). A frame is
// shown once 90% of the interval has passed since the last one shown (frame-time jitter must not
// skip a whole interval at exactly 60 fps). 1 = every frame, 0 (or less) = none, as Presents.
[[nodiscard]] constexpr bool PresentsAt(s32 every, s64 now_ns, s64 last_shown_ns) {
    if (every == 1) {
        return true;
    }
    if (every <= 0) {
        return false;
    }
    if (last_shown_ns <= 0 || now_ns < last_shown_ns) {
        return true; // the first, or a clock that went back: show it and start counting again
    }
    const s64 interval_ns = static_cast<s64>(every) * 1'000'000'000LL / 60;
    return now_ns - last_shown_ns >= interval_ns * 9 / 10;
}

// The present queue's priority hint (Instance: {graphics, present}). Anything but the window of
// before 2026-10-09 (every frame, the game view) gives the desktop present the lowest priority.
[[nodiscard]] constexpr bool LowPresentPriority(s32 every, View view) {
    return every != 1 || view != View::Game;
}

struct Rect {
    s32 x{0};
    s32 y{0};
    u32 width{0};
    u32 height{0};
    constexpr bool operator==(const Rect&) const = default;
};

// The largest rectangle of a src_w x src_h image with the aspect ratio of dst_w x dst_h, centred
// (what the window shows of the eye: no bars, no stretch). The whole image when a size is zero.
[[nodiscard]] constexpr Rect CentreCrop(u32 src_w, u32 src_h, u32 dst_w, u32 dst_h) {
    if (src_w == 0 || src_h == 0 || dst_w == 0 || dst_h == 0) {
        return {0, 0, src_w, src_h};
    }
    const u64 sw = src_w;
    const u64 sh = src_h;
    const u64 dw = dst_w;
    const u64 dh = dst_h;
    if (sw * dh > dw * sh) {
        // The image is wider than the window: its full height, the middle of its width.
        const u32 w = static_cast<u32>(std::clamp<u64>((sh * dw + dh / 2) / dh, 1, sw));
        return {static_cast<s32>((src_w - w) / 2), 0, w, src_h};
    }
    // Taller (or the same shape): its full width, the middle of its height.
    const u32 h = static_cast<u32>(std::clamp<u64>((sw * dh + dw / 2) / dw, 1, sh));
    return {0, static_cast<s32>((src_h - h) / 2), src_w, h};
}

// The wide view (View::Wide): one flat picture of the window's shape, centred on straight ahead,
// as wide as both eyes reach on both sides (a Quest 3's right eye sees 40 degrees left and 54
// right, its left eye 54 left: 108 degrees across instead of 94, with where you look in the
// window's middle instead of 7 degrees left of it). The right eye gives the picture from a little
// inside its left edge (its very edge is its softest part), the left eye the strip beyond. With
// the eyes looking the same way (parallel), each eye's picture is one rectangle of the same flat
// picture plane, measured in tangents of the angles. The join (2026-11-28 headset run: "a sharp
// vertical line") is a soft band, JoinMarginDeg to JoinMarginDeg + JoinBandDeg inside the right
// eye's left edge, where the two eyes are mixed (vr_mirror_wide.comp); something within about a
// metre is seen from 6.4 cm further left in the left eye, so there it shows faintly twice instead
// of stepping. The blits (no compute pass) join hard in the band's middle. Up and down: the
// window's shape about the horizon, within both eyes.
inline constexpr double JoinMarginDeg = 2.0;
inline constexpr double JoinBandDeg = 6.0;
struct EyeTan {
    float left{}, right{}, up{}, down{}; // tan of the eye's FOV angles (OpenXR: left, down < 0)
};
[[nodiscard]] inline EyeTan TanOf(float angle_left, float angle_right, float angle_up,
                                  float angle_down) {
    return {std::tan(angle_left), std::tan(angle_right), std::tan(angle_up), std::tan(angle_down)};
}
struct Blit {
    Rect src; // in the eye image
    Rect dst; // in the window
    constexpr bool operator==(const Blit&) const = default;
};
struct WideLayout {
    bool ok{false};    // false: show the right eye alone (CentreCrop)
    Blit main;         // from the right eye
    bool strip{false}; // the left eye's strip is there (none when the right eye reaches the edge)
    Blit side;         // from the left eye
    float half_x{};    // the picture's half width and half height (tangents)
    float half_y{};
    // The soft join (tangents across): left eye only left of band_lo, right eye only right of
    // band_hi, mixed between. Both -half_x when the right eye reaches the left edge (no strip).
    float band_lo{};
    float band_hi{};
    // desktop_mirror_join_m (AlignLeftEye): how far the left eye's tangents were moved to line
    // the eyes up at that distance (the blend pass samples the left eye with them too).
    float l_shift{};
};
[[nodiscard]] inline WideLayout Wide(const EyeTan& l, u32 lw, u32 lh, const EyeTan& r, u32 rw,
                                     u32 rh, u32 dst_w, u32 dst_h) {
    WideLayout out{};
    if (lw == 0 || lh == 0 || rw == 0 || rh == 0 || dst_w == 0 || dst_h == 0 ||
        !(l.right > l.left) || !(r.right > r.left) || !(l.up > l.down) || !(r.up > r.down)) {
        return out;
    }
    // Half width: as far as both sides reach (the left eye on the left, the right eye on the
    // right); the height from the window's shape, within both eyes up and down.
    double h = std::min<double>(-l.left, r.right);
    const double v_room =
        std::min({double(l.up), double(r.up), -double(l.down), -double(r.down)});
    if (!(h > 0.0) || !(v_room > 0.0)) {
        return out;
    }
    double v = h * dst_h / dst_w;
    if (v > v_room) {
        v = v_room;
        h = v * dst_w / dst_h;
    }
    // The join: a band just inside the right eye's left edge (none when the right eye reaches
    // past the picture's left edge). The left eye must reach the band's end.
    const bool joined = r.left > -h;
    double band_lo = -h, band_hi = -h;
    if (joined) {
        constexpr double Rad = 3.14159265358979323846 / 180.0;
        const double edge = std::atan(double(r.left));
        band_lo = std::tan(edge + JoinMarginDeg * Rad);
        band_hi = std::min(std::tan(edge + (JoinMarginDeg + JoinBandDeg) * Rad), double(l.right));
        if (!(band_hi > band_lo) || !(band_hi < h)) {
            return out;
        }
    }
    // The blits' hard join: the band's middle.
    const double join = joined ? 0.5 * (band_lo + band_hi) : -h;
    // In whole window pixels, and the eyes cut exactly there.
    const s32 seam = joined ? static_cast<s32>(std::lround((join + h) / (2.0 * h) * dst_w)) : 0;
    const double x_seam = joined ? (double(seam) / dst_w * 2.0 - 1.0) * h : -h;
    // (Clamped to the image: the seam's rounding may land half a pixel past an eye's edge.)
    const auto px = [](const EyeTan& e, u32 w, double x) {
        return static_cast<s32>(
            std::clamp<long>(std::lround((x - e.left) / (e.right - e.left) * w), 0, long(w)));
    };
    const auto py = [](const EyeTan& e, u32 eh, double y) {
        return static_cast<s32>(
            std::clamp<long>(std::lround((e.up - y) / (e.up - e.down) * eh), 0, long(eh)));
    };
    const auto span = [](s32 a, s32 b, s32 limit) { return a >= 0 && b <= limit && b > a; };
    // The right eye: from the join to the picture's right edge.
    const s32 rx0 = px(r, rw, x_seam), rx1 = px(r, rw, h);
    const s32 ry0 = py(r, rh, v), ry1 = py(r, rh, -v);
    if (!span(rx0, rx1, s32(rw)) || !span(ry0, ry1, s32(rh)) || seam >= s32(dst_w)) {
        return out;
    }
    out.main = {{rx0, ry0, u32(rx1 - rx0), u32(ry1 - ry0)},
                {seam, 0, u32(s32(dst_w) - seam), dst_h}};
    if (seam > 0) {
        // The left eye: from the picture's left edge to the join.
        const s32 lx0 = px(l, lw, -h), lx1 = px(l, lw, x_seam);
        const s32 ly0 = py(l, lh, v), ly1 = py(l, lh, -v);
        if (!span(lx0, lx1, s32(lw)) || !span(ly0, ly1, s32(lh))) {
            return out;
        }
        out.side = {{lx0, ly0, u32(lx1 - lx0), u32(ly1 - ly0)}, {0, 0, u32(seam), dst_h}};
        out.strip = true;
    }
    out.half_x = static_cast<float>(h);
    out.half_y = static_cast<float>(v);
    out.band_lo = static_cast<float>(band_lo);
    out.band_hi = static_cast<float>(band_hi);
    out.ok = true;
    return out;
}

// desktop_mirror_join_m: the eyes stand `separation_m` apart, so a point at depth z straight
// ahead of them is seen at tangent t by the right eye and t + separation / z by the left (the
// 2026-11-29 headset footage: near things repeated at the join, "as if the left eye needs to be
// 3-4 cm to the left"). The wide view is the right eye's; moving the left eye's tangents by
// -separation / join_m lines both up at join_m. Nearer and farther things stay off by the
// difference (0.064 m apart, 2 m: the sky 0.032 in tangents, about 30 px across a 2560 px
// window), softened by the join's blend. join_m 0: no move (they line up at infinity).
[[nodiscard]] inline float LeftEyeShift(float separation_m, float join_m) {
    return join_m > 0.0f && separation_m > 0.0f ? separation_m / join_m : 0.0f;
}
[[nodiscard]] inline EyeTan AlignLeftEye(EyeTan l, float shift) {
    l.left -= shift;
    l.right -= shift;
    return l;
}

// Stabilize the wide mirror by sliding a fixed crop in projection space. Large or
// discontinuous turns re-anchor the filter, and the clamp keeps both axes inside the stock crop.
class Stabilizer {
public:
    static constexpr float Crop = 0.96f;

    struct Pose {
        s64 time_ns{};
        u32 turn_serial{};
        u32 space_serial{};
        float yaw{};   // left is positive
        float pitch{}; // up is positive
    };

    void Reset() {
        previous = {};
        lag = {};
    }

    [[nodiscard]] std::array<float, 2> Shift(const Pose& pose, float half_x, float half_y) {
        if (pose.time_ns <= 0 || !std::isfinite(pose.yaw) || !std::isfinite(pose.pitch)) {
            Reset();
            return {};
        }
        const s64 dt = pose.time_ns - previous.time_ns;
        constexpr float Pi = 3.14159265358979323846f;
        auto yaw = pose.yaw - previous.yaw;
        if (yaw > Pi) {
            yaw -= 2.0f * Pi;
        } else if (yaw < -Pi) {
            yaw += 2.0f * Pi;
        }
        const float pitch = pose.pitch - previous.pitch;
        if (previous.time_ns == 0 || dt < 0 || dt > 125'000'000 ||
            previous.turn_serial != pose.turn_serial || previous.space_serial != pose.space_serial ||
            std::abs(yaw) > 0.12f || std::abs(pitch) > 0.12f) {
            previous = pose;
            lag = {};
            return {};
        }

        // Retain this fraction of the error. The same frame sampled twice has dt=0.
        const float retained = 55'000'000.0f / (static_cast<float>(dt) + 55'000'000.0f);
        // Detect jumps between raw samples. A steady pan can build up a larger
        // filtering lag even though each individual head movement is small.
        lag[0] = (lag[0] + yaw) * retained;
        lag[1] = (lag[1] - pitch) * retained;
        previous = pose;
        // Leave a small margin for rounding near an image edge.
        const auto bound = [](float half) { return std::min(0.025f, half * 0.038f); };
        const float max_x = bound(half_x);
        const float max_y = bound(half_y);
        return {std::clamp(lag[0], -max_x, max_x), std::clamp(lag[1], -max_y, max_y)};
    }

private:
    Pose previous{};
    std::array<float, 2> lag{};
};

// The byte-order trick of the eye blit. The eye images are R8G8B8A8_UNORM images holding the
// headset swapchain's bytes (BGRA when it is B8G8R8A8_SRGB). A blit converts by channel name, a
// copy keeps the bytes. So the eye is blitted (scaled) into an intermediate image and that is
// copied into the window's swapchain image: declare the intermediate RGBA when the eye's bytes
// and the window's format have the same order (the bytes go through unchanged), BGRA when they
// differ (the blit swaps R and B once). True: the intermediate is B8G8R8A8.
[[nodiscard]] constexpr bool IntermediateBgra(bool eye_bytes_bgra, bool window_bgra) {
    return eye_bytes_bgra != window_bgra;
}

// The wide view's blend pass (vr_mirror_wide.comp) stores what it read in R, G, B, A order for a
// raw copy into the window: swap R and B when that is not the window's byte order. DIBR's eyes
// are read as raw bytes through R8G8B8A8 views (their own byte order: BGRA when the headset's
// is); native stereo's eyes through views of their own format (B8G8R8A8_SRGB or R8G8B8A8_SRGB),
// which give R, G, B whatever the bytes' order.
[[nodiscard]] constexpr bool WideSwapsRB(bool typed_eyes, bool eye_bytes_bgra, bool window_bgra) {
    return typed_eyes ? window_bgra : eye_bytes_bgra != window_bgra;
}

} // namespace VR::DesktopMirror
