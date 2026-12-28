// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <numbers>
#include <string_view>
#include <utility>

// The flat screen in first person (--flat-first-person): how the gamepad looks around. The user,
// 2026-12-24: "we want the right stick to move smoothly as an fps game (how we do it in vr + first
// person, except smooth turn is always the default, and holding down on the stick turns us
// around)". The stick's up and down look up and down, so the turnaround is the stick pressed in
// (R3) and held; a short press stays the game's lock-on.
namespace VR::FlatLook {

// What the flat screen sets over the player's own settings while it runs (never saved): one view,
// a head that cannot lean or roll, no headset presenter to warp the picture or draw a VR page.
// Locked on, the view keeps the target in its middle (lockon_follow 3), any target's.
inline constexpr std::array<std::pair<std::string_view, std::string_view>, 16> Forced{{
    {"stereo", "0"},
    {"snap_turn_deg", "0"},
    {"positional", "0"},
    {"camera_roll", "0"},
    {"canted_eyes", "0"},
    {"late_warp", "0"},
    {"native_turn_warp", "0"},
    {"ui_layer", "0"},
    {"ui_enemy_hp_bars", "1"}, // the game's own HUD, whole
    {"ui_boss_bar", "1"},
    {"vr_menu", "0"},
    {"render_pitch_bias_deg", "0"},
    {"lockon_follow", "3"},
    {"lockon_follow_bosses_only", "0"},
    // The view holds still only with the target all but inside you (a big boss overhead, whose
    // direction swings with every step). The headset's 0.8 m is a small enemy in your face, and
    // here there is no head to turn after it.
    {"lockon_follow_near_m", "0.4"},
    // The ladder skip's black screen is the headset's to draw: here the climb would only run fast.
    {"cinematic_ladder_skip", "0"},
}};

// Both flat cameras share the original gameplay rules. Leave the headset's
// configured assists in vr.ini untouched, regardless of the starting view.
inline constexpr std::array<std::pair<std::string_view, std::string_view>, 11> GameplayRules{{
    {"player_hp_bonus_pct", "0"},
    {"offhand_damage_pct", "0"},
    {"outgoing_damage_pct", "0"},
    {"gun_headshot_multiplier", "1"},
    {"dodge_iframes_extra", "0"},
    {"dodge_steer_deg", "0"},
    {"stagger_shorten_ms", "0"},
    {"status_drain_pct", "0"},
    {"pickup_reach", "1"},
    {"pickup_instant", "0"},
    {"vr_interactions", "0"},
}};

[[nodiscard]] inline bool IsForced(std::string_view key) {
    const auto matches = [key](const auto& forced) { return forced.first == key; };
    return std::ranges::any_of(Forced, matches) || std::ranges::any_of(GameplayRules, matches);
}

inline constexpr float DeadZone = 0.14f;  // of the stick's throw, round its middle
inline constexpr float Curve = 1.7f;      // the push to this power: fine aim near the middle
inline constexpr float PitchShare = 0.7f; // up and down, of the sideways speed
inline constexpr float MostPitch = 80.0f * std::numbers::pi_v<float> / 180.0f;

struct Turn {
    float yaw{}, pitch{}; // radians this frame; + = right, + = up
};

/// The right stick (-1..1 each, y + = down, as the pad reports it) in a frame of `dt` seconds.
/// The dead zone and the curve take the push as a whole, so a slanted push keeps its direction.
inline Turn Look(float x, float y, float radians_per_s, bool invert, float dt) {
    const float push = std::hypot(x, y);
    if (!(push > DeadZone) || !(dt > 0.0f)) {
        return {};
    }
    const float amount = std::pow(std::min((push - DeadZone) / (1.0f - DeadZone), 1.0f), Curve);
    const float step = amount / push * radians_per_s * std::min(dt, 0.1f);
    return {x * step, (invert ? y : -y) * step * PitchShare};
}

inline float Pitch(float now, float step) {
    return std::clamp(now + step, -MostPitch, MostPitch);
}

/// Locked on: how far up (+) or down the target is, `up` over the hunter's eyes at `distance` along
/// the ground (metres). Nearer than NearM it counts as that far: a hunter in your face has the
/// game's lock point at your chest, and the view stared at the ground between you.
inline constexpr float NearM = 1.5f;
inline float TargetPitch(float up, float distance) {
    return std::isfinite(up) ? std::atan2(up, std::max(distance, NearM)) : 0.0f;
}

/// Locked on: the view's pitch towards the target's, most of the way in FollowS. A target close
/// overhead or underfoot is met half way (a boss's lock point can sit right above you).
inline constexpr float FollowS = 0.2f;
inline float Follow(float now, float target, float dt) {
    constexpr float most = 40.0f * std::numbers::pi_v<float> / 180.0f;
    const float to = std::clamp(target, -most, most);
    return now + (to - now) * (1.0f - std::exp(-std::max(dt, 0.0f) / FollowS));
}

/// R3: a short press is the game's (its lock-on), given when it is let go; held, it turns the view
/// half round. The game's pad reads and the camera's tick run on two threads.
class Turnaround {
public:
    // TapReads: a tap is shown in at least this many of the game's pad reads (a hitch longer than
    // TapS must not lose it). PauseS: a turn held up longer than this (a menu, a scene) is dropped.
    // PauseS is also how long the camera may be silent (a cutscene, the Monocular: the game's own
    // camera) before R3 is the game's as it is.
    static constexpr float HoldS = 0.3f, TapS = 0.08f, TurnS = 0.22f, PauseS = 0.5f;
    static constexpr int TapReads = 2;

    // A quick round trip through third person must not resume a half-finished turn
    // or deliver a delayed lock-on tap. The next camera tick decides who owns R3.
    void ChangeView(bool first_person) {
        std::scoped_lock lock{mutex};
        in_first_person = first_person;
        // The current press stays hidden until release or a fresh edge. A menu's
        // capture (blocked) still requires a pad read with the button released.
        cancelled_press |= pressed_at != 0 || spent;
        CancelInput();
        spent = false;
        allowed = false;
        done = 1.0f;
        paused = 0.0f;
    }

    // Focus loss, mouse release or binding reload. Only a falling edge caused
    // by removing desktop inputs cancels a gesture. A held gamepad still owns R3.
    void DesktopRelease(bool was_down, bool still_down) {
        if (!was_down || still_down) return;
        std::scoped_lock lock{mutex};
        CancelInput();
        spent = false;
        // A pad poll may already have copied the old, down state.
        cancelled_press = true;
    }

    // A fresh R3 edge can arrive before the first poll after Tab or focus loss.
    void NewPress() {
        std::scoped_lock lock{mutex};
        cancelled_press = false;
    }

    /// The pad's side: whether the game sees R3 in this read.
    bool Filter(bool down, std::int64_t now_ns, bool captured = false) {
        std::scoped_lock lock{mutex};
        // A page can take and return the pad between camera ticks. Keep its press hidden
        // through release, even if the game owns the camera when the page closes.
        if (captured || blocked || cancelled_press) {
            CancelInput();
            blocked = (captured || blocked) && down;
            cancelled_press &= down;
            spent = false;
            return false;
        }
        if (!allowed || (stepped_at != 0 && Seconds(now_ns - stepped_at) > PauseS)) {
            CancelInput(); // a menu, a scene, a load: the game's button as it is
            spent = down;
            return down;
        }
        if (down) {
            if (spent) {
                return false;
            }
            if (pressed_at == 0) {
                pressed_at = now_ns;
            } else if (Seconds(now_ns - pressed_at) >= HoldS) {
                spent = asked = true;
                pressed_at = 0;
            }
            return false;
        }
        if (pressed_at != 0) {
            tap_until = now_ns + static_cast<std::int64_t>(TapS * 1e9f);
            tap_reads = TapReads;
            pressed_at = 0;
        }
        spent = false;
        if (tap_reads > 0) {
            --tap_reads;
            return true;
        }
        return now_ns < tap_until;
    }

    /// The camera's side, once a frame: how much of the turn this frame takes (radians).
    float Step(bool may_turn, float dt, std::int64_t now_ns = 0) {
        std::scoped_lock lock{mutex};
        // The camera may have sampled the old view just before Tab handed R3 back.
        if (!in_first_person) return 0.0f;
        if (stepped_at != 0 && Seconds(now_ns - stepped_at) > PauseS) {
            CancelInput(); // the game had the camera meanwhile
            done = 1.0f;
        }
        stepped_at = now_ns;
        allowed = may_turn;
        if (!may_turn) {
            // A turn under way waits (a menu opened mid-turn), and is dropped after PauseS.
            CancelInput();
            if (done < 1.0f && (paused += std::max(dt, 0.0f)) > PauseS) {
                done = 1.0f;
            }
            return 0.0f;
        }
        paused = 0.0f;
        if (std::exchange(asked, false) && done >= 1.0f) {
            done = 0.0f;
        }
        if (done >= 1.0f || !(dt > 0.0f)) {
            return 0.0f;
        }
        const float before = Eased(done);
        done = std::min(done + dt / TurnS, 1.0f);
        return (Eased(done) - before) * std::numbers::pi_v<float>;
    }

private:
    // Called under mutex. Neither half of a synthetic tap may cross a change of owner.
    // Leave an already started turn to Step's pause policy.
    void CancelInput() {
        spent |= pressed_at != 0;
        asked = false;
        pressed_at = tap_until = 0;
        tap_reads = 0;
    }
    static float Seconds(std::int64_t ns) {
        return static_cast<float>(ns) * 1e-9f;
    }
    static float Eased(float t) {
        return t * t * (3.0f - 2.0f * t);
    }
    std::mutex mutex;
    bool in_first_person{true};
    bool allowed{}, spent{}, asked{}, blocked{}, cancelled_press{};
    std::int64_t pressed_at{}, tap_until{}, stepped_at{};
    int tap_reads{};
    float done{1.0f}, paused{};
};
inline Turnaround turnaround;

/// The gamepad is somebody else's (our lamp page, the emulator's own windows): pad.cpp says so at
/// every read of the game's, and the stick, read here from the pad itself, looks nowhere.
inline std::atomic<bool> pad_elsewhere{false};

} // namespace VR::FlatLook
