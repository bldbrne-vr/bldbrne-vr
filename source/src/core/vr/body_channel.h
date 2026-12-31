// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <array>
#include <cstdint>

#include "common/types.h"
#include "core/vr/body_frame.h"
#include "core/vr/gun_settings.h"
#include "core/vr/grab_camera.h"
#include "core/vr/body_mounts.h"
#include "core/vr/vial_contact.h"

// VR body: data shared between threads (no guest code).
//  - Hands: every XR frame the OpenXR frame thread locates both grips for the head's target time
//    (display time + pose_prediction_ms, the time the head is located for) and publishes them; the
//    pose hook on the game's loop thread reads the newest. The runtime's own prediction thus puts
//    hands and head at one instant and the game side adds no extrapolation. Single-writer seqlock:
//    the frame thread never waits for the game.
//  - Anchor: the render-camera hook (loop thread) publishes the view anchor of every rendered
//    frame; the next frame's pose hook reads it. Also a seqlock, so readers on other threads (site
//    A, usually a job worker) are safe too.
//  - Pair lock: the other way, the pose hook publishes a stereo pair's second-eye lock as it
//    decided it (it places the hands for that eye); the comfort camera's second-eye tick follows
//    it (core/vr/bloodborne_motion.cpp).
//  - MARK: the presenter's MARK combo (Menu + left stick click); VR_BODY_LOG=2 logs every frame
//    for 2 s after one.
//  - Body status and events, the other way: the pose hook publishes what the presenter needs for
//    haptics, ghost hands and the grip adjust after every main-player pose copy (seqlock; the
//    copies are serialized by the hook's busy flag), and queues one-off events (a hand detached,
//    the body turned off) in a small mutex ring the presenter drains every XR frame.
namespace VR::Body {

// After every main-player pose copy (pose hook). A status older than about 250 ms means the hook
// is not running (loading, third person, the body off).
struct BodyStatus {
    GrabCamera::ThrowPlacement throw_placement{};
    GrabCamera::Sample grab_eye{}; // unmodified animation, before VR body/visibility edits
    VialContact::Anatomy injection_body{};
    BodyMounts::Pose mounts{};
    std::uint64_t seq{0};
    std::int64_t steady_ns{0};
    std::int64_t kos_ritual_start_ns{0}; // confirmed game animation, never a trigger prediction
    std::int64_t kos_ritual_sample_ns{0}; // last fresh animation-ring read
    bool driven{false}; // the body is written into the hunter's pose (first-person VR view)
    // The Chikage's blade in its scabbard (core/vr/chikage.h): no swing is an attack meanwhile.
    bool scabbard_form_b{};
    bool scabbard_in{false};
    std::int16_t gun_mount{-1}; // attachment used for gun_angles
    s64 scabbard_pose_ns{}; // last evaluated pose, unchanged on a skipped copy
    Gun::GunAngles gun_angles{}; // applied grip for shots using the latest hand
    std::int64_t scabbard_clip_release_ns{}; // a cutting draw can exit with its tip still at the rim
    bool scabbard_loaded{false}; // ... seated: ready for the quick draw
    float scabbard_build{0.0f};  // 0 .. 1 on the way to seated
    float scabbard_depth{0.0f};  // m of blade inside
    bool scabbard_near{false};   // the left hand is at the scabbard (a squeeze now takes it)
    bool scabbard_held{false};   // ... and holds it
    // C0000::Left, C0000::Right: 1 = your hand, 0 = the game's. For using the hand (items, the
    // crank, the grip adjust): 0 while a kept hit or dodge (arm_keep_on_hit / arm_keep_on_dodge)
    // has not opened that hand's attack window, as if the game had the arm.
    std::array<float, 2> arm_weight{};
    // How much of the drawn arm is yours (the IK weight; the ghost hands, the late body, the
    // hurtboxes): 1 through a kept hit or dodge.
    std::array<float, 2> drawn_weight{};
    // The game would take an item use now (core/vr/anim_classes.h GateOut::items_ok: its item
    // window): a hunter tool used with no animation waits for it (not mid-attack, mid-roll or in
    // a stagger).
    bool items_ok{true};
    bool transform_interrupted{false}; // the pose gate holds a hit, get-up or forced action
    std::array<bool, 2> detached{};    // the hand is off the controller (out of the arm's reach)
    std::array<bool, 2> tracked{};     // tracked or held (not lost)
    std::int32_t weapon_id{-1};        // right hand's EquipParamWeapon id, -1 unknown
    std::int32_t weapon_slot{-1};      // selected right-hand equipment slot, -1 unknown
    std::int32_t left_weapon_slot{-1}; // selected left-hand equipment slot, -1 unknown
    std::int32_t weapon_family{-1};    // core/vr/bb_weapons.h
    std::int32_t left_weapon_family{-1}; // the left hand's, -1 unknown
    // The guard reactions the hunter played (a blow on his shield), +1 each: vr.ini shield_raise;
    // and the newest one's clip (its size: core/vr/trick_weapons.h GuardBlowSize).
    std::uint32_t guard_serial{0};
    std::int32_t guard_clip{-1};
    // Physical evasion (core/vr/bloodborne_evasion.cpp): the hurtboxes may follow your lean (no
    // dodge, grab, damage, death, event animation, ladder or throw), else what blocks it (a
    // static string). `upper_shift`: the UpperPos shift in this pose (world axes, game units),
    // which already moves the spine, head and arm hurtboxes; `upper_lean`: how far the trunk lean
    // (body_posture=lean) moved the eye in this pose (world axes, game units), which moves them by
    // their share of it (core/vr/evasion.h LeanReach).
    bool roomscale_ok{false}; // idle/locomotion only, with verified game movement permission
    const char* roomscale_why{""}; // why not (a string literal: the room-scale walk's log)
    float roomscale_yaw{0.0f}; // hunter heading for the directional lean allowance
    bool evade_ok{false};
    const char* evade_block{"body not driven"};
    std::array<float, 3> upper_shift{};
    std::array<float, 3> upper_lean{};
    // The bent knees (body_solver.h knee_share): the hips' move (the pelvis, the thighs' hip ends
    // and the whole upper body with them) and each knee's (the calves), world axes, game units.
    std::array<float, 3> hips_move{};
    std::array<std::array<float, 3>, 2> knee_move{};
    // ... and the part of the upper body's slide they took back (up; `upper_shift` is the slide the
    // body would have without them, so its cancel stays the duck's own; world, game units).
    std::array<float, 3> knee_lift{};
    // ... and each thigh's and calf's turn back to the animation's angle (world, x y z w; L thigh,
    // L calf, R thigh, R calf; all zero without the knees).
    std::array<std::array<float, 4>, 4> knee_turn{};
    // The hunter's model-to-world frame this pose (rows of R, then t; tests' hurtbox dumps).
    std::array<float, 12> chr_frame{};
    // Tests (VR_EVADE_LOG=4 only, else zero): 24 joints of the drawn pose, model space (x, y, z
    // each; the order of bloodborne_body.cpp TestJoints), for the hurtbox pictures.
    std::array<float, 72> test_joints{};
    // A kept hit or dodge: upper_shift / upper_lean are the arms' look only (the torso alignment
    // under the game's clip); the hurtboxes cancel them fully (core/vr/evasion.h Input::look_only).
    bool look_only{false};
    // The stagger vignette's level (core/vr/daze.h Level): a blow's stagger or a knockdown holds
    // the hunter before its attack window.
    std::uint8_t daze{0};
    // The hit-stun vignette's clip (core/vr/hit_stun.h StunClip): a blow's on-feet hit reaction
    // before the game takes R1 again (a swing now is refused), -1 = none.
    std::int32_t stun_clip{-1};
    // The camera against his eye after the body's alignment (metres; body_solver.h BodyOutput
    // cam_ahead / cam_above): ahead (+) / behind (-) along his torso's facing, above (+) / below
    // (-). The body cutaway's boost (core/vr/body_cut_boost.h). 0 while not driven.
    float cam_ahead_m{0.0f};
    float cam_above_m{0.0f};
    float cam_side_m{0.0f};
    // The VR heading (core/vr/bloodborne_facing.cpp) leaves his facing to the game while an
    // animation places him itself (an event animation, a ladder, a visceral or grab, death): what
    // (a static string), nullptr = the heading may drive him.
    const char* facing_block{nullptr};
};

enum class BodyEventKind : std::uint8_t {
    Detached, // `side`'s hand just left the arm's reach (at most one per 0.5 s per hand)
    Disabled, // the body turned itself off (the log says why)
    // The Chikage's scabbard (core/vr/chikage.h; the pose copy runs it on the drawn models):
    ScabbardIn,     // the tip went into the mouth
    ScabbardSeated, // deep enough (it takes blood): `side` 1 = the clean blade, 0 = the blooded form
    ScabbardHome,   // pushed all the way in
    ScabbardOut,    // drawn: `a` m/s; `side` 1 = it had been seated (it comes out bloodied)
    ScabbardDraw,   // the quick draw (seated, and out fast): `a` m/s, `b` its power 0..1
    ScabbardSlip,   // pulled off the blade's line
    ScabbardTaken,  // the left hand took the scabbard
    ScabbardLunge,  // a seated blade pulled out fast (chikage.h LungeShare): `side` 1 = an enemy
                    // close ahead (no step)
};

struct BodyEvent {
    BodyEventKind kind{BodyEventKind::Detached};
    std::int32_t side{-1}; // C0000::Left / Right, -1 = both
    float a{0.0f};
    float b{0.0f};
    s64 pose_ns{}; // originating scabbard pose
    s32 weapon_id{-1};
};

[[nodiscard]] s64 SteadyNowNs();

// OpenXR frame thread only (one writer).
void PublishHands(const HandsSample& sample);
// Any thread: the newest sample. In --vr-sim with VR_BODY_SIM_HANDS=<presets> a scripted sample
// (core/vr/body_presets.h) relative to the synthetic head. False when there is none.
bool LatestHands(HandsSample& out);

// Render-camera hook only (one writer).
void PublishAnchor(const Anchor& anchor);
// Any thread. False before the first anchor.
bool LatestAnchor(Anchor& out);

// Pose hook only (one writer): a second eye's pair lock, decided at its pose copy.
void PublishPairLock(const PairLock& lock);
// Any thread. False before the first decision.
bool LatestPairLock(PairLock& out);

// Presenter input thread.
void NoteMark();
[[nodiscard]] u32 MarkCount();

// Pose hook (main-player copies, one at a time).
void PublishBodyStatus(const BodyStatus& status);
// Any thread. False before the first status.
bool LatestBodyStatus(BodyStatus& out);

inline std::int64_t ConfirmedKosRitualStart(const BodyStatus& s, std::int64_t now) {
    return s.driven && s.kos_ritual_start_ns > 0 &&
                   s.kos_ritual_sample_ns >= s.kos_ritual_start_ns &&
                   now >= s.kos_ritual_sample_ns &&
                   now - s.kos_ritual_sample_ns < 250'000'000
               ? s.kos_ritual_start_ns : 0;
}
inline std::int64_t LatestKosRitualStart(std::int64_t now) {
    BodyStatus s{};
    return LatestBodyStatus(s) ? ConfirmedKosRitualStart(s, now) : 0;
}

// Any thread. A full queue (64 events) drops the new one.
void PushBodyEvent(const BodyEvent& event);
// Presenter: up to `max` queued events, oldest first; returns how many.
u32 PollBodyEvents(BodyEvent* out, u32 max);

} // namespace VR::Body
