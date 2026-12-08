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
#include <cstddef>

// Lean to dodge (experimental, standing play, off by default: vr.ini lean_dodge=1). A quick
// sideways or backward lean or step of the head is a dodge: the headset's horizontal speed at
// least `speed` for `hold_s`, at least `dist_m` of travel within `window_s`, while the head is
// not turning (yaw rate below `max_yaw_rate`), the right stick is centred, no swing is in progress
// and the dodge button is not held. Forward leans never count. The caller sends the left stick in
// the lean direction (relative to the current view) and one Circle press a game frame later.
// One dodge per lean; then `cooldown_s`.
//
// Pure (no OpenXR or emulator dependencies) so unit tests can drive it
// (tests/test_lean_dodge.cpp). Conventions: OpenXR LOCAL space (+x right, +y up, +z back),
// meters, radians, seconds; the stick is +x right, +y forward.
namespace VR::Lean {

inline constexpr float DefaultSpeed = 0.925f; // m/s of horizontal head motion for a full lean

// The early lean (Config::early_hold_s > 0; lean i-frames): the same speed held EarlyHoldS with
// EarlyDistM of travel, through the same gates, is Output::early, once per lean, before the full
// lean's fire: a short grant at once (EarlyMs), which the full lean extends (the user,
// 2026-11-20: "register sooner ... shorter invincibility and extend it if we lean more").
// Since 2026-11-29 it takes less than the full lean (the user: "trigger for 0.1m/s less speed and
// 0.5cm less distance (at least the first part of it that is shorter, and then if we keep leaning
// towards more direction with good speed to get the rest of the bonus?)"): its own speed, lower by
// EarlySpeedLess (Config::early_speed), and 4.5 cm (5 before). The full lean is as it was: its own
// speed, held its own time, its own distance.
inline constexpr float EarlyHoldS = 0.030f;
inline constexpr float EarlyDistM = 0.045f;
inline constexpr float EarlySpeedLess = 0.10f; // m/s under the full lean's speed
inline constexpr float BackEarlySpeedLess = 0.08f; // extra allowance for an early rearward lean
inline constexpr unsigned EarlyMs = 100; // (120 for one build; the user: "100ms")

// The early lean's speed for a full lean's `speed`.
[[nodiscard]] constexpr float EarlySpeedOf(float speed) {
    return speed - EarlySpeedLess > 0.3f ? speed - EarlySpeedLess : 0.3f;
}

// The long lean (Config::extra_dist_m > 0; lean i-frames): a lean that has fired and goes on, at
// the lean's own speed (the early lean's is enough), to ExtraDistM more travel than the full lean
// takes, through the same gates, is Output::extra, once per lean, after the fire: ExtraMs more
// (the user, 2026-11-29: "a third bonus, 80ms more, for +3cm of extra total travel (with lower
// speed is fine) after reaching the 280ms target").
inline constexpr float ExtraDistM = 0.033f; // (0.03 for one build; the user: "14.3cm")
inline constexpr unsigned ExtraMs = 80;

struct Config {
    float early_hold_s{0.0f};    // the early lean (0: none)
    float early_dist_m{EarlyDistM};
    float early_speed{0.0f};     // ... its own speed, under `speed` (0: the full lean's)
    float extra_dist_m{0.0f};    // the long lean: this much more travel than dist_m (0: none)
    float speed{DefaultSpeed};   // m/s, headset horizontal speed ...
    float hold_s{0.080f};        // ... held this long
    float dist_m{0.15f};         // horizontal travel ...
    float window_s{0.250f};      // ... within this window
    float max_yaw_rate{1.5708f}; // rad/s (90 deg/s): a turning head is not a lean
    float cooldown_s{0.6f};
    float forward_deg{50.0f}; // leans within this angle of the view's forward are ignored
    float stick_dead{0.3f};   // the right stick counts as centred below this
};

struct Input {
    double t{};          // seconds
    bool enabled{false}; // lean_dodge on, standing, gameplay shown in VR
    bool head_ok{false}; // headset position and orientation tracked
    float x{}, z{};      // headset position (LOCAL)
    bool velocity_ok{false};
    float vx{}, vz{};            // headset linear velocity (LOCAL)
    float fwd_x{}, fwd_z{-1.0f}; // headset forward (LOCAL, not normalized)
    float look_x{}, look_y{};    // right stick
    bool swing{false};           // a swing is in progress (weapon hand)
    bool circle_held{false};     // the dodge / sprint button is held by hand
};

struct Output {
    bool early{false}; // the early lean (Config::early_hold_s), once per lean, before `fire`
    bool fire{false};
    bool extra{false}; // the long lean (Config::extra_dist_m), once per lean, after `fire`
    float stick_x{}, stick_y{}; // fire: unit stick direction (+y = view forward)
    // A lean that reached the speed for `hold_s` but ended without a dodge: the last gate that
    // refused it ("distance", "yaw", "stick", "swing", "circle", "cooldown", "forward"; "" none).
    const char* rejected{""};
    // Measurements of the fire or the rejection (logs).
    float speed{};     // m/s
    float dist{};      // m
    float yaw_rate{};  // rad/s
    float angle_deg{}; // lean direction from the view's forward, + = right
};

class Detector {
public:
    static constexpr size_t Capacity = 128;
    static constexpr float YawTau = 0.030f; // yaw-rate smoothing

    Output Update(const Input& in, const Config& cfg, float ordinary_speed = 0.f) {
        Output out{};
        if (!in.enabled || !in.head_ok) {
            EndLean(out);
            count = 0;
            have_yaw = false;
            return out;
        }
        // Yaw rate (finite difference of the forward's heading, smoothed).
        const float yaw = std::atan2(-in.fwd_x, -in.fwd_z);
        if (have_yaw && in.t > last_t) {
            const float dt = static_cast<float>(in.t - last_t);
            float d = yaw - last_yaw;
            constexpr float Pi = 3.14159265358979f;
            while (d > Pi) {
                d -= 2.0f * Pi;
            }
            while (d < -Pi) {
                d += 2.0f * Pi;
            }
            yaw_rate += (std::abs(d) / dt - yaw_rate) * (1.0f - std::exp(-dt / YawTau));
        }
        have_yaw = true;
        last_yaw = yaw;
        last_t = in.t;

        // Position history for the travel window.
        if (count == Capacity) {
            std::move(samples.begin() + 1, samples.end(), samples.begin());
            --count;
        }
        samples[count++] = {in.t, in.x, in.z};
        size_t drop = 0;
        while (drop + 1 < count && in.t - samples[drop].t > cfg.window_s + 0.05) {
            ++drop;
        }
        if (drop > 0) {
            std::move(samples.begin() + drop, samples.begin() + count, samples.begin());
            count -= drop;
        }

        float motion_x = 0.0f, motion_z = 0.0f, speed = 0.0f;
        if (in.velocity_ok) {
            motion_x = in.vx;
            motion_z = in.vz;
            speed = std::hypot(motion_x, motion_z);
        } else if (count >= 2 && samples[count - 1].t > samples[count - 2].t) {
            const Sample& a = samples[count - 2];
            const Sample& b = samples[count - 1];
            motion_x = b.x - a.x;
            motion_z = b.z - a.z;
            speed = std::hypot(motion_x, motion_z) / static_cast<float>(b.t - a.t);
        }
        // A lean lasts while the head keeps the early lean's speed (with no early lean, or none
        // of its own: the full lean's). The full lean's hold counts only the time at its own speed:
        // dipping under it starts that hold again, the lean (and its early grant) goes on.
        const float lean_speed = cfg.early_hold_s > 0.0f && cfg.early_speed > 0.0f
                                     ? std::min(cfg.early_speed, cfg.speed)
                                     : cfg.speed;
        if (speed < lean_speed) {
            if (fired || cfg.early_hold_s <= 0.f || cfg.early_speed <= 0.f ||
                speed < std::max(0.3f, lean_speed - BackEarlySpeedLess) ||
                !ClearlyBack(-(motion_x * in.fwd_x + motion_z * in.fwd_z),
                             motion_z * in.fwd_x - motion_x * in.fwd_z)) {
                EndLean(out);
                return out;
            }
            last_eased_back = in.t;
        }
        if (lean_since < 0.0) {
            lean_since = in.t;
        }
        if (speed < cfg.speed) {
            fast_since = -1.0;
        } else if (fast_since < 0.0) {
            fast_since = in.t;
        }
        const bool full_time = fast_since >= 0.0 && in.t - fast_since >= cfg.hold_s;
        if (ordinary_speed <= 0.f || speed < ordinary_speed) ordinary_since = -1.0;
        else if (ordinary_since < 0.0) ordinary_since = in.t;
        const bool early_time = cfg.early_hold_s > 0.0f && !early_fired &&
                                in.t - lean_since >= cfg.early_hold_s;
        const bool extra_time = fired && !extra_fired && cfg.extra_dist_m > 0.0f;
        if (fired ? !extra_time : !full_time && !early_time) {
            return out;
        }

        // Travel: the largest displacement from a sample within the window, and its direction.
        float dist = 0.0f, dx = 0.0f, dz = 0.0f;
        for (size_t i = 0; i < count; ++i) {
            if (in.t - samples[i].t > cfg.window_s) {
                continue;
            }
            const float ex = in.x - samples[i].x;
            const float ez = in.z - samples[i].z;
            const float d = std::hypot(ex, ez);
            if (d > dist) {
                dist = d;
                dx = ex;
                dz = ez;
            }
        }
        // The lean direction in the view's frame: forward = the headset's flattened forward,
        // right = forward x up.
        const float fl = std::hypot(in.fwd_x, in.fwd_z);
        const float fx = fl > 1e-4f ? in.fwd_x / fl : 0.0f;
        const float fz = fl > 1e-4f ? in.fwd_z / fl : -1.0f;
        const float sx = dist > 0.0f ? (dx * -fz + dz * fx) / dist : 0.0f;
        const float sy = dist > 0.0f ? (dx * fx + dz * fz) / dist : 0.0f;
        const float angle = std::atan2(sx, sy) * 57.2957795f;
        out.speed = speed;
        out.dist = dist;
        out.yaw_rate = yaw_rate;
        out.angle_deg = angle;
        if (extra_time) {
            // The long lean: fired, still going, that much further (the fire's gates but its hold
            // and its cooldown: it is the same lean).
            if (dist >= cfg.dist_m + cfg.extra_dist_m && yaw_rate < cfg.max_yaw_rate &&
                std::abs(in.look_x) < cfg.stick_dead && std::abs(in.look_y) < cfg.stick_dead &&
                !in.swing && !in.circle_held && std::abs(angle) >= cfg.forward_deg) {
                extra_fired = true;
                out.extra = true;
                out.stick_x = sx;
                out.stick_y = sy;
            }
            return out;
        }
        candidate = out;

        // The early lean: everything but the full lean's hold and distance (its own, shorter).
        if (early_time && !early_fired && dist >= cfg.early_dist_m && yaw_rate < cfg.max_yaw_rate &&
            (last_eased_back < 0.0 || in.t - last_eased_back >= cfg.early_hold_s ||
             ClearlyBack(-sy, sx)) &&
            std::abs(in.look_x) < cfg.stick_dead && std::abs(in.look_y) < cfg.stick_dead &&
            !in.swing && !in.circle_held && in.t - last_fire >= cfg.cooldown_s &&
            std::abs(angle) >= cfg.forward_deg) {
            early_fired = true;
            last_fire = in.t; // (its cooldown; the full lean of the same lean still extends it)
            out.early = true;
            out.stick_x = sx;
            out.stick_y = sy;
            return out;
        }
        if (!full_time) {
            return out;
        }
        const char* refused = nullptr;
        if (dist < cfg.dist_m) {
            refused = "distance";
        } else if (yaw_rate >= cfg.max_yaw_rate) {
            refused = "yaw";
        } else if (std::abs(in.look_x) >= cfg.stick_dead || std::abs(in.look_y) >= cfg.stick_dead) {
            refused = "stick";
        } else if (in.swing) {
            refused = "swing";
        } else if (in.circle_held) {
            refused = "circle";
        } else if (in.t - last_fire < cfg.cooldown_s && !early_fired) {
            refused = "cooldown";
        } else if (std::abs(angle) < cfg.forward_deg) {
            refused = "forward";
        }
        if (refused != nullptr) {
            rejected = refused; // still leaning: a later frame may pass
            return out;
        }
        fired = true;
        rejected = nullptr;
        last_fire = in.t;
        out.fire = true;
        out.stick_x = sx;
        out.stick_y = sy;
        return out;
    }

    void Reset() {
        *this = Detector{};
    }
    bool MetOrdinaryHold(double now, float hold_s) const {
        return ordinary_since >= 0.0 && now - ordinary_since >= hold_s;
    }

private:
    // Within 30 degrees of straight back. Direction only, so a frame delta works
    // as well as a tracked velocity, even when the view is pitched.
    static bool ClearlyBack(float back, float side) {
        return back > 0.f && back * back >= 3.f * side * side;
    }

    struct Sample {
        double t;
        float x, z;
    };

    // The speed fell: a lean that was refused on every frame reports its last refusal.
    void EndLean(Output& out) {
        if (lean_since >= 0.0 && !fired && rejected != nullptr) {
            out = candidate;
            out.fire = false;
            out.rejected = rejected;
        }
        lean_since = -1.0;
        last_eased_back = -1.0;
        fast_since = -1.0;
        ordinary_since = -1.0;
        fired = false;
        early_fired = false;
        extra_fired = false;
        rejected = nullptr;
    }

    std::array<Sample, Capacity> samples{};
    size_t count{0};
    bool have_yaw{false};
    float last_yaw{0.0f};
    double last_t{0.0};
    float yaw_rate{0.0f};
    double lean_since{-1.0}; // this lean's start: at the early lean's speed or more
    double last_eased_back{-1.0}; // a sideways lean must earn its own unassisted hold
    double fast_since{-1.0}; // ... at the full lean's speed since then, without a dip (-1: not)
    double ordinary_since{-1.0};
    bool fired{false};
    bool early_fired{false}; // this lean's early one (Config::early_hold_s)
    bool extra_fired{false}; // this lean's long one (Config::extra_dist_m)
    const char* rejected{nullptr};
    Output candidate{};
    double last_fire{-1e9};
};

// A quick duck (vr.ini duck_iframes_ms, the tester 2026-10-26): the neck pivot (the eyes less the
// head's turn about the neck, core/vr/vial_zones.h NeckFromEye, so looking down at the belt or the
// floor moves nothing) comes down at least `speed` on average over the last `hold_s` and at least
// `dist_m` below its highest point within `window_s`, with no swing in progress. One per drop: the
// next waits until this one has ended (the average speed under half of `speed`). The caller's
// cooldown is the lean i-frames' own (lean_iframes_cooldown_ms), shared by both.
struct DuckConfig {
    // m/s down, on average over ... (1.0 until 2026-10-27: bending to look low fired it, the
    // user's "fires too easily"; then 1.3 until 2026-11-20, "a tiny tiny bit easier to trigger";
    // vr.ini duck_speed)
    float speed{1.27f};
    float hold_s{0.060f};   // ... this long
    float dist_m{0.18f};    // below the highest point ... (15 cm until 2026-10-26: the user's 18)
    float window_s{0.250f}; // ... within this window
    // A jump this big in one frame is a tracking glitch: start again (a fast duck moves the neck
    // about 2 cm a frame at 90 Hz, 7 cm in a 33 ms hitch).
    float glitch_m{0.12f};
};

struct DuckInput {
    double t{};          // seconds
    bool enabled{false}; // duck i-frames on, standing, gameplay shown in VR
    bool neck_ok{false}; // headset position and orientation tracked
    float neck_y{};      // the neck pivot's height (LOCAL, m)
    bool swing{false};   // a swing is in progress (weapon hand)
};

struct DuckOutput {
    bool fire{false};
    float speed{};             // m/s down, over hold_s (fire and rejections)
    float drop{};              // m below the window's highest point
    const char* rejected{""};  // a fast drop refused, once per drop ("swing"; "" none)
};

class DuckDetector {
public:
    static constexpr size_t Capacity = 128;

    DuckOutput Update(const DuckInput& in, const DuckConfig& cfg) {
        DuckOutput out{};
        if (!in.enabled || !in.neck_ok || !std::isfinite(in.neck_y)) {
            Reset();
            return out;
        }
        if (count > 0) {
            const Sample& last = samples[count - 1];
            if (in.t < last.t || std::abs(in.neck_y - last.y) > cfg.glitch_m) {
                Reset();
            } else if (in.t == last.t) {
                return out; // the same pose again
            }
        }
        if (count == Capacity) {
            std::move(samples.begin() + 1, samples.end(), samples.begin());
            --count;
        }
        samples[count++] = {in.t, in.neck_y};
        size_t old = 0;
        while (old + 1 < count && in.t - samples[old].t > cfg.window_s + 0.05) {
            ++old;
        }
        if (old > 0) {
            std::move(samples.begin() + old, samples.begin() + count, samples.begin());
            count -= old;
        }
        // The average speed down over hold_s: from the newest sample at least that old.
        const Sample* then = nullptr;
        for (size_t i = count; i-- > 0;) {
            if (in.t - samples[i].t >= cfg.hold_s) {
                then = &samples[i];
                break;
            }
        }
        if (then == nullptr) {
            return out; // not hold_s of history yet
        }
        const float speed = (then->y - in.neck_y) / static_cast<float>(in.t - then->t);
        float high = in.neck_y;
        for (size_t i = 0; i < count; ++i) {
            if (in.t - samples[i].t <= cfg.window_s) {
                high = std::max(high, samples[i].y);
            }
        }
        out.speed = speed;
        out.drop = high - in.neck_y;
        if (fired) {
            if (speed < 0.5f * cfg.speed) {
                fired = false; // the drop has ended
                refused = false;
            }
            return out;
        }
        if (speed < cfg.speed || out.drop < cfg.dist_m) {
            if (speed < 0.5f * cfg.speed) {
                refused = false;
            }
            return out;
        }
        if (in.swing) {
            if (!refused) {
                refused = true;
                out.rejected = "swing"; // still dropping: a later frame may pass
            }
            return out;
        }
        fired = true;
        refused = false;
        out.fire = true;
        return out;
    }

    void Reset() {
        count = 0;
        fired = false;
        refused = false;
    }

private:
    struct Sample {
        double t;
        float y;
    };
    std::array<Sample, Capacity> samples{};
    size_t count{0};
    bool fired{false};
    bool refused{false};
};

} // namespace VR::Lean
