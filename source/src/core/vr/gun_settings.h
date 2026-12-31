// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iosfwd>
#include <string>

#include "core/vr/live_value.h"

// The left-hand gun in VR (core/vr/gun_aim.h, core/vr/bloodborne_gun.h): its vr.ini keys. Parsed
// by VR::LoadSettings, which hands every key it does not know to ParseGunSetting, and written with
// the other defaults when vr.ini is created. wrist_reload is also changed by the live Weapons
// page; shot observation stays installed for the vanilla path as well.
namespace VR::Gun {

enum class Busy : std::uint8_t {
    Buffer,  // a pull while the game has the left arm fires if it is back within gun_buffer_ms
    Vanilla, // ... and otherwise becomes one press of the game's own L2
    Drop,    // ... and otherwise is dropped (Buffer and Drop are the same)
};

struct GunSettings {
    // Shots leave along the gun's visible barrel, wherever the hunter faces (the game's own aim:
    // his facing, or the lock-on point). 0 = the game's direction.
    bool aim{true};
    bool controller_aligned{false}; // launcher only, sampled at startup
    float headshot_multiplier{1.8f}; // non-boss left-gun head collision; 1 disables the bonus
    bool wrist_reload{true}; // live: a wrist flick after each confirmed left-weapon shot
    // direct: the bang at the trigger pull (no draw animation; pistols, Blunderbuss, Ludwig's
    // Rifle); vanilla: the left trigger is the game's L2 (its 0.3-0.5 s draw), still aimed along
    // the barrel when gun_aim=1.
    bool fire_direct{true};
    // Locked on, the share of the aiming error removed near the target (at most about 1.2 degrees;
    // 0 = none), within gun_assist_deg of it. (The tester's 27%, 2026-10-07; 0.25 before 2026-10-06,
    // 0.30 on 10-06.)
    float assist{0.27f};
    float assist_deg{8.0f};
    bool assist_unlocked{false}; // also without lock-on (off: no pull toward anything)
    // The bullet starts on the barrel's line (moved sideways from the palm, at most a few cm, never
    // forward); 0 = from the palm as the game starts it.
    bool origin_barrel{true};
    // A pull while the game has the left arm (a dodge, a hit, a weapon switch: the VR body gives
    // it back when that clip ends or another starts) waits gun_buffer_ms for the arm, then becomes
    // one press of the game's own L2, which the game fires as soon as its clip allows (aimed along
    // the barrel of the pull). buffer / drop: then nothing (a dodge's arm is often longer away).
    Busy busy{Busy::Vanilla};
    float buffer_ms{250.0f};
    float rate_scale{1.0f};    // the gun's cadence (1 = the game's own, 0.6 .. 1)
    float recoil_visual{1.0f}; // the hunter's hand kicks up at the bang (0 = off .. 1.5)
    bool haptics{true};        // trigger break, recoil thump, empty click, not-ready tick
    float recoil_gain{1.0f};   // strength of the recoil thump (0 .. 1.5)
    bool regen_pause{true};    // no stamina regen just after a shot (as the game's own shot)
    // Live gun-only pitch relative to the grip. The hand, laser, shot and wrist
    // reload use the same adjustment. Zero leaves the chosen baseline alone.
    LiveValue<float> angle_deg{0.0f};
};

inline constexpr int GunAngleMaxDeg = 45;
// Both axes belong to one pose, including when a trigger pull is buffered.
struct GunAngles {
    float pitch{};
    float yaw{};
    bool operator==(const GunAngles&) const = default;
};
inline constexpr float MaxAlignmentDeg = 65.0f;
inline constexpr GunAngles NoGunAngles{-180.0f, 0.0f};
static_assert(NoGunAngles.pitch < -GunAngleMaxDeg - MaxAlignmentDeg);
// A draw or live adjustment takes this long. A different item never inherits gun pitch.
inline constexpr float GunAngleEaseS = 0.12f;

// The pitch trim of the gun's grip (core/vr/body_settings.h GripTrim::pitch_deg: + = the barrel
// up, about the grip's own X axis, the same for both hands, so left-handed play keeps it): the
// global weapon_grip_pitch_deg plus the gun angle. The body's left IK target (the drawn gun),
// gun_aim.h ShotInGrip (shots and laser) and BarrelInGrip (wrist reload) share this pitch.
[[nodiscard]] constexpr float GunPitchDeg(float trim_pitch_deg, float angle_deg) {
    return trim_pitch_deg + angle_deg;
}

// The behaviour is cached for up to four updates. When switching between
// guns, use the mount from the pose that was calibrated for the current gun.
[[nodiscard]] constexpr int PresentationMount(bool aligned, int pose, int behaviour) {
    return aligned && pose > 0 && behaviour > 0 ? pose : behaviour;
}

// A held item can step aside after the pose solve but before the gun fires. In that case
// the pose still describes the item. Only a pull with no visible gun uses the user's trim.
[[nodiscard]] inline GunAngles PullAngles(bool in_hand, bool hidden_gun, GunAngles angles,
                                           const GunSettings& settings) {
    if (in_hand) {
        return angles;
    }
    if (!hidden_gun) {
        return NoGunAngles;
    }
    // Hidden status carries just the calibration. Sample the live slider at the edge.
    angles.pitch += settings.angle_deg.Load();
    return angles;
}

[[nodiscard]] constexpr GunAngles ShotAngles(GunAngles pull, GunAngles pose) {
    return pull == NoGunAngles ? pose : pull;
}

// Owned by the pose solver. Keep a fixed starting angle through each transition so
// easing back to zero finishes just as reliably as raising the barrel.
struct GunAngle {
    float Degrees() const { return degrees; }
    bool Active() const { return degrees != 0.0f || target != 0.0f; }

    void Update(bool visible, float requested, float dt_s) {
        if (!visible) {
            *this = {};
            return;
        }
        if (requested != target) {
            start = degrees;
            target = requested;
            elapsed = 0.0f;
        }
        if (degrees == target || !(dt_s > 0.0f) || !std::isfinite(dt_s)) {
            return;
        }
        elapsed += dt_s;
        // Round the last microsecond away (e.g. twelve 10 ms ticks).
        degrees = elapsed >= GunAngleEaseS - 1e-6f
                      ? target
                      : start + (target - start) * (elapsed / GunAngleEaseS);
    }

private:
    float degrees{};
    float start{};
    float target{};
    float elapsed{};
};

GunSettings& GetGunSettings();

// VR::LoadSettings: true if `key` is one of ours (and it was applied).
bool ParseGunSetting(const std::string& key, const std::string& value);
// The defaults block written into a new vr.ini.
void WriteGunDefaults(std::ostream& out);
// "gun_aim=1 gun_fire=direct ..." for the install line.
std::string GunSettingsText();

} // namespace VR::Gun
