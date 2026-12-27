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
#include <cstdint>

// The optional quickstep requires sustained speed and sends a stick direction and Circle.
// In-place protection starts with a short lean and can grow into a full or long lean.
// A duck has its own detector and shares the protection cooldown.
//
// Pure (no OpenXR or emulator dependencies) so unit tests can drive it
// (tests/test_lean_dodge.cpp). Conventions: OpenXR LOCAL space (+x right, +y up, +z back),
// meters, radians, seconds; the stick is +x right, +y forward.
namespace VR::Lean {

inline constexpr float DefaultSpeed = 0.875f;
inline constexpr float DefaultDistance = 0.095f; // 0.10 until 2026-12-21 (lean_095_seen)
inline constexpr float EarlyHoldS = 0.030f;
inline constexpr float EarlyDistM = 0.050f;
// Within 30 degrees of straight back, allow a slightly slower start while keeping
// a 0.70 m/s recoil below the ordinary early threshold (0.715 m/s by default).
inline constexpr float BackEarlySpeedLess = 0.035f;
// A body leans back slower and less far than to a side, so a full lean back takes less (the user,
// 2026-12-21: "improve a bit the backwards dodge"; it took 0.04 m/s more than a side lean's until
// then, and 5 of the 9 leans back in two logged sessions never got past the early part). Never
// under the early lean's own sideways speed. Its early part lasts longer: it takes longer to grow
// into the full lean.
inline constexpr float BackFullSpeedLess = 0.065f;
inline constexpr float BackFullDistLess = 0.010f;
// A big lean that is a little slow is still a full lean (the user, 2026-12-21, after a 16 cm lean
// back at 0.75 m/s only got the early part and was hit just after it ended): once the head has gone
// as far as a long lean (ExtraDistM past the direction's full distance: 13.5 cm sideways, 12.5 cm
// back by default), the last 80 ms need only average this share of the full lean's speed (0.65 m/s
// by default). A lean of an ordinary size still takes the full speed ("big leans only").
inline constexpr float BigLeanSpeedScale = 0.65f / DefaultSpeed;
inline constexpr unsigned EarlyMs = 95;
inline constexpr unsigned BackEarlyMs = 125;
// The long lean stays at 13.5 cm by default (0.035 past a 10 cm full lean until 2026-12-21).
inline constexpr float ExtraDistM = 0.040f;
// 80 until 2026-12-21 (the user: "10ms more free invincibility for max lean").
inline constexpr unsigned ExtraMs = 90;
inline constexpr float ProtectionYawRate = 2.18166156f; // 125 degrees/s

// A committed strike during a lean or a duck (dodge_attack_iframes=0) ends its protection early,
// not at once: at CounterMinS from the gesture's start or CounterAfterS after the strike, the later
// (the user, 2026-12-21: "make it so that they don't lose it fully"; 80 ms from the start until
// then). Never past the gesture's own end.
inline constexpr float CounterMinS = 0.160f;
inline constexpr float CounterAfterS = 0.060f;
// Both in seconds from the gesture's start.
[[nodiscard]] constexpr float CounterEndS(float strike) {
    return std::max(CounterMinS, strike + CounterAfterS);
}

[[nodiscard]] constexpr float EarlySpeedOf(float speed) {
    return std::max(0.3f, speed - 0.125f);
}

struct Config {
    float early_hold_s{0.0f};    // the early lean (0: none)
    float early_dist_m{EarlyDistM};
    float early_speed{0.0f};     // ... its own speed, under `speed` (0: the full lean's)
    float extra_dist_m{0.0f};    // the long lean: this much more travel than dist_m (0: none)
    float speed{DefaultSpeed};   // m/s, headset horizontal speed ...
    float hold_s{0.080f};        // ... averaged for protection, sustained for a quickstep
    float dist_m{0.15f};         // horizontal travel ...
    float window_s{0.250f};      // ... within this window
    float max_yaw_rate{1.5708f}; // rad/s (90 deg/s): a turning head is not a lean
    float cooldown_s{0.6f};
    float forward_deg{50.0f}; // leans within this angle of the view's forward are ignored
    float stick_dead{0.3f};   // the right stick counts as centred below this
};

// How long after a strike's window no new lean or duck protects (0.2 s until 2026-12-21: leaning
// away right after a hit gave nothing; the swing's own sway is over by 0.1 s in recorded play).
inline constexpr double StrikeBlockS = 0.10;

// Both hands feed the same guard. Only an ordinary grant arms cancellation.
// A committed window renews the guard while open, but cuts a given lean or duck only once.
struct Counterattack {
    double blocked_until{-1.0};
    double struck{-1.0}; // the strike that cut the running gesture (-1: none)
    bool ordinary{};
    std::int64_t begun_ns{}; // same steady clock as the game's melee events, zero when not watching
    std::uint32_t left_before{}, right_before{};
    // `promotion`: a later stage of the same gesture. Its strike still counts.
    void OnGrant(bool granted, bool blade_equipped, bool promotion = false) {
        if (!promotion) {
            struck = -1.0;
            begun_ns = 0;
        }
        ordinary = granted && !blade_equipped && struck < 0.0;
    }
    // Each hand numbers its own swing windows. Remember the boundary through
    // early -> full -> long, even if another window replaces the one that hit.
    void BeginLean(bool granted, bool blade_equipped, std::uint32_t left, std::uint32_t right,
                   std::int64_t now_ns) {
        OnGrant(granted, blade_equipped);
        begun_ns = ordinary ? now_ns : 0;
        left_before = left;
        right_before = right;
    }
    // A duck can turn into a sideways lean. It keeps the duck's normal
    // strike rules throughout, since it never started watching swing IDs.
    bool WatchingLean() const { return ordinary && begun_ns != 0; }
    bool DamageDuringLean(bool left, std::uint32_t serial, std::uint32_t latest, float damage,
                          std::int64_t hit_ns) const {
        if (!WatchingLean() || hit_ns < begun_ns || !serial ||
            !(damage > 0.f) || !std::isfinite(damage)) {
            return false;
        }
        const auto before = left ? left_before : right_before;
        // Unsigned distances also work across a serial wrap.
        return serial != before && serial - before <= latest - before;
    }
    // Late damage can only shorten this gesture. Only a live strike renews
    // the guard against starting a new one.
    bool Cut(double now, bool keep_iframes) {
        const bool cut = ordinary && !keep_iframes;
        ordinary = false;
        begun_ns = 0;
        if (cut) struck = now;
        return cut;
    }
    bool Commit(double now, bool keep_iframes) {
        blocked_until = now + StrikeBlockS;
        return Cut(now, keep_iframes);
    }
    bool Blocks(double now) const { return now < blocked_until; }
    // What a later stage's `ms` may still give at `now` to the gesture begun at `start`: all of it,
    // or up to the strike's end (CounterEndS).
    int Rest(double start, double now, int ms) const {
        if (struck < 0.0) return ms;
        const double end = start + CounterEndS(static_cast<float>(struck - start));
        return std::min(ms, static_cast<int>(std::lround((end - now) * 1000.0)));
    }
};

// One well-timed dodge is worth its whole time, rocking from side to side is no shield (the user,
// 2026-12-21: "better without making it TOO easy ... if we lean within 1s"): a lean begun within
// RepeatS of the start of the last full lean or duck protects half as long. An early part alone (a
// sway) is no last dodge.
inline constexpr double RepeatS = 1.0;
struct Repeat {
    double last{-1e9};
    bool Soon(double start) const { return start - last < RepeatS; }
};
// `early_ms`: what the lean's early part already gave (never taken back); `keep_pct`: the share
// it keeps (the split blades keep more: dual_blade_lean.h SplitRepeatPct).
[[nodiscard]] constexpr int RepeatMs(int full_ms, int early_ms, int keep_pct = 50) {
    return std::max(full_ms * keep_pct / 100, std::min(full_ms, early_ms));
}
// What such a lean's full stage still gives, `elapsed_ms` after its start: at least RepeatMinMs (a
// slow one gave nothing, no glow and no whoosh), never more than a whole lean's.
inline constexpr int RepeatMinMs = 60;
[[nodiscard]] constexpr int RepeatRestMs(int full_ms, int early_ms, int elapsed_ms,
                                        int keep_pct = 50) {
    return std::min(full_ms - elapsed_ms,
                    std::max(RepeatMs(full_ms, early_ms, keep_pct) - elapsed_ms, RepeatMinMs));
}

// The full lean's own speed and travel, by its direction (`early_speed`: Config's).
[[nodiscard]] constexpr float FullSpeedOf(float speed, float early_speed, bool back) {
    return back ? std::max(std::min(early_speed, speed), speed - BackFullSpeedLess) : speed;
}
[[nodiscard]] constexpr float FullDistOf(float dist, float early_dist, bool back) {
    return back ? std::min(dist, std::max(early_dist, dist - BackFullDistLess)) : dist;
}
// The full lean's speed once its travel is `travel` (BigLeanSpeedScale from ExtraDistM past
// `full_dist`, the direction's full distance).
[[nodiscard]] constexpr float FullSpeedAt(float speed, float early_speed, bool back, float travel,
                                          float full_dist) {
    const float need = FullSpeedOf(speed, early_speed, back);
    return travel >= full_dist + ExtraDistM ? std::min(need, speed * BigLeanSpeedScale) : need;
}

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
    bool back{false};  // early, fire, extra: within 30 degrees of straight back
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

    Output Update(const Input& in, const Config& cfg) {
        Output out{};
        if (!in.enabled || !in.head_ok || !std::isfinite(in.t) ||
            !std::isfinite(in.x) || !std::isfinite(in.z) ||
            !std::isfinite(in.fwd_x) || !std::isfinite(in.fwd_z)) {
            EndLean(out);
            count = 0;
            have_yaw = false;
            yaw_rate = 0.f;
            return out;
        }
        if (have_yaw && in.t == last_t) return out;
        if (have_yaw && (in.t < last_t || in.t - last_t > 0.080)) {
            // Never interpolate across a stalled or restarted tracking stream.
            EndLean(out);
            count = 0;
            have_yaw = false;
            yaw_rate = 0.f;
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
        if (in.velocity_ok && std::isfinite(in.vx) && std::isfinite(in.vz)) {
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
        // A lean already under way may slow towards its end. Full and long still
        // require forward progress along the original lean and their own average.
        const bool finishing = cfg.early_hold_s > 0.f && (early_fired || fired) && speed >= 0.45f;
        const float lean_speed = cfg.early_hold_s > 0.0f && cfg.early_speed > 0.0f
                                     ? std::min(cfg.early_speed, cfg.speed)
                                     : cfg.speed;
        if (finishing && motion_x * lean_x + motion_z * lean_z <= 0.f) {
            EndLean(out);
            return out;
        }
        if (speed < lean_speed && !finishing) {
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
        const bool full_time = in.t - lean_since >= cfg.hold_s;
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
            const float d = ex * ex + ez * ez;
            if (d > dist) {
                dist = d;
                dx = ex;
                dz = ez;
            }
        }
        dist = std::sqrt(dist);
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
        const bool back = ClearlyBack(-sy, sx);
        out.back = back;
        if (cfg.early_hold_s > 0.f && motion_x * dx + motion_z * dz <= 0.f) return out;
        if (extra_time) {
            // The long lean: fired, still going, that much further (the fire's gates but its hold
            // and its cooldown: it is the same lean).
            if (dist >= cfg.dist_m + cfg.extra_dist_m && yaw_rate < cfg.max_yaw_rate &&
                std::abs(in.look_x) < cfg.stick_dead && std::abs(in.look_y) < cfg.stick_dead &&
                !in.swing && !in.circle_held && std::abs(angle) >= cfg.forward_deg &&
                DirectionalSpeed(in, cfg.hold_s, dx, dz, dist) >= lean_speed) {
                extra_fired = true;
                out.extra = true;
                out.stick_x = sx;
                out.stick_y = sy;
            }
            return out;
        }

        // The early lean: everything but the full lean's hold and distance (its own, shorter).
        if (early_time && !early_fired && dist >= cfg.early_dist_m && yaw_rate < cfg.max_yaw_rate &&
            (last_eased_back < 0.0 || in.t - last_eased_back >= cfg.early_hold_s ||
             back) &&
            std::abs(in.look_x) < cfg.stick_dead && std::abs(in.look_y) < cfg.stick_dead &&
            !in.swing && !in.circle_held && in.t - last_fire >= cfg.cooldown_s &&
            std::abs(angle) >= cfg.forward_deg) {
            lean_x = dx;
            lean_z = dz;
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
        float full_dist = cfg.dist_m;
        if (cfg.early_hold_s > 0.f) {
            // Measure progress along the lean. Side-to-side jitter must not add up to
            // a full dodge, and a return to centre must not upgrade the outgoing lean.
            out.speed = DirectionalSpeed(in, cfg.hold_s, dx, dz, dist);
            full_dist = FullDistOf(cfg.dist_m, cfg.early_dist_m, back);
            if (out.speed < FullSpeedAt(cfg.speed, lean_speed, back, dist, full_dist)) {
                return out;
            }
        }
        const char* refused = nullptr;
        if (dist < full_dist) {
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
            candidate = out;
            rejected = refused; // still leaning: a later frame may pass
            return out;
        }
        lean_x = dx;
        lean_z = dz;
        fired = true;
        rejected = nullptr;
        last_fire = in.t;
        out.fire = true;
        out.stick_x = sx;
        out.stick_y = sy;
        return out;
    }

    // Melee runs before Update. Check this frame's motion too, so the first
    // frame back toward centre cannot borrow the previous frame's lean.
    bool Continuing(float vx, float vz) const {
        return (early_fired || fired) && vx * lean_x + vz * lean_z > 0.f;
    }

    // A lean under way that has had its early part and may still become a full one.
    bool Growing() const {
        return early_fired && !fired;
    }

    // A full lean under way that may still turn into the long one (Config::extra_dist_m).
    bool Lengthening() const {
        return fired && !extra_fired;
    }

    void Reset() {
        *this = Detector{};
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

    // Interpolate the edge of the window so every refresh rate uses the same duration.
    float DirectionalSpeed(const Input& in, float window, float dx, float dz, float dist) const {
        if (count < 2 || dist <= 0.f || window <= 0.f) return 0.f;
        const double start = in.t - window;
        for (size_t i = count - 1; i > 0; --i) {
            const Sample& a = samples[i - 1];
            if (a.t > start) continue;
            const Sample& b = samples[i];
            const float f = static_cast<float>((start - a.t) / (b.t - a.t));
            const float x = in.x - (a.x + f * (b.x - a.x));
            const float z = in.z - (a.z + f * (b.z - a.z));
            return (x * dx + z * dz) / (dist * window);
        }
        return 0.f;
    }

    // The speed fell: a lean that was refused on every frame reports its last refusal.
    void EndLean(Output& out) {
        if (lean_since >= 0.0 && !fired && rejected != nullptr) {
            out = candidate;
            out.fire = false;
            out.rejected = rejected;
        }
        lean_since = -1.0;
        last_eased_back = -1.0;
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
    float lean_x{}, lean_z{}; // last recognized stage, in LOCAL space
    double lean_since{-1.0}; // this lean's start: at the early lean's speed or more
    double last_eased_back{-1.0}; // a sideways lean must earn its own unassisted hold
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
inline constexpr float DefaultDuckSpeed = 1.24f;
inline constexpr unsigned DefaultDuckMs = 170; // 160 until 2026-12-21
struct DuckConfig {
    float speed{DefaultDuckSpeed}; // m/s down, averaged over hold_s
    float hold_s{0.060f};   // ... this long
    float dist_m{0.17f};    // below the highest point ... (15 cm until 2026-10-26, 18 until 12-21)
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
        if (!in.enabled || !in.neck_ok || !std::isfinite(in.t) || !std::isfinite(in.neck_y)) {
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
