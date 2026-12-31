// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <array>
#include <cstddef>
#include "common/types.h"
#include "core/vr/anim_classes.h"
#include "core/vr/body_frame.h"
#include "core/vr/visceral_clearance.h"
#include "core/vr/weapon_fit.h"

namespace VR::Bow { struct NativeGeometry; }
namespace VR::DualBlades { struct LeanHit; struct Lines; }
namespace VR::Solid { struct Shape; }

// Bloodborne (v1.09 eboot): physical melee, the swing IS the attack (vr.ini melee=physical;
// core/vr/melee_window.h has the pure logic).
//
// The presenter publishes a "window" for every real swing (core/vr/combat_channel.h): open while
// the blade moves fast, no R1 / R2. The body's pose-copy wrapper (PlayerIns vt+0xE0, the loop
// thread, where the game's own TAE events call InvokeAttack) then does exactly what the attack
// clip's InvokeAttackBehavior event does, without the clip: GetBehaviorId (the weapon's row for
// light 0 / heavy 150 / charged 170, form B 400 / 550-910-500 / 570-930) and InvokeAttack
// 0x1A293B0 on a slot of our own (6 or 7), every game frame while the window is open. The game
// creates the attack once (stamina once, one hit list per swing) and sweeps its capsule between
// the weapon's dummy polys, which follow the IK blade, every frame; everything else is the game's.
// The hunter never leaves his idle or locomotion state: no attack animation, no lunge, the arm
// stays on the controller.
//
// Around it:
//  - the visceral, riposte or backstab: each new window first calls the game's own R1 throw check
//    (TryThrowAll 0x1A60620, pad type 3) in the main player's update, where vanilla R1 does;
//  - damage: the final-damage detour (core/vr/bloodborne_tuning.cpp) hands every hit of the
//    hunter's to MeleeDamage, which scales a physical swing's hit by the blade's speed and the
//    swing cadence (melee_speed_damage) and reports it (haptic thump, the blade's bite);
//  - walls: a 16-byte detour on the player's map-hit function 0x1A332B0 (attacker module
//    vt+0xB0) reports the clank and suppresses the game's canned wall bounce for our attacks (the
//    sparks and sound stay the game's);
//  - the capsule radius x melee_radius_scale, the weapon's own swing sound (PlaySound) at the
//    commit, its blade trail (the TAE's SpawnFFX_Blade 0x1898E60) while the window is open (both
//    from the weapon's attack clip, core/vr/melee_moves.h), and the regen pause;
//  - the telegraph (melee_telegraph): a swing the presenter judged readable (a wind-up, a heavy,
//    charged, long or wide swing) gets the two notices a vanilla attack's start sends the AIs, in
//    the main player's update: "the target attacks" (PlayerIns vt+0x440, the AIs' FindAttack
//    interrupt) and the parry timing (vt+0x448). No animation, no state of the hunter's changes.
// Weapons and forms without physical moves (core/vr/melee_moves.h) keep R1 / R2: the status
// (core/vr/combat_channel.h MeleeStatus) tells the presenter.
//
// Every site is signature-checked at install; a mismatch keeps melee vanilla and is logged.
namespace VR::Bloodborne {

void SeverGunHeadshot(const u8* result, u8* target, float damage, const std::array<char, 64>& head);

// OnEbootLoaded (VR enabled): checks the sites, installs the map-hit detour. Logs one line.
void InstallMelee(VAddr base, u64 size);

// True when physical melee is installed and on (the final-damage detour must be in for it).
[[nodiscard]] bool MeleePhysicalWanted();

// Game loop only: a small physical item against live enemy hurtboxes. No pointer escapes.
// Called only during a deliberate Shaman Bone Blade stroke, never at idle.
bool ItemBladeContact(Body::Vec3 a0, Body::Vec3 b0, Body::Vec3 a1, Body::Vec3 b1,
                      float scale, Body::Vec3& contact, u32& target);
// Recheck only the original native handle; reused/deleted actors and unavailable map casts deny.
bool ItemBladeContactStillValid(u32 target, Body::Vec3 base, Body::Vec3 point, float scale);
// Game:Main only. Resolves the current generation before inspecting the controller.
bool EnemyControllerMatches(u32 handle, const u8* chr, const u8* ctrl);
// Game loop only: a thrown item (a sphere of `radius`, world units, from `from` to `to`: one step
// of its flight; `from` == `to`: held still, a touch) against live enemy hurtboxes, the hunter
// never. True: the first it touches, `fraction` of the way, `away` from that enemy toward the item
// (flat, not normalized) and its handle in `target`.
bool ItemSphereEnemyHit(Body::Vec3 from, Body::Vec3 to, float radius, float scale, float& fraction,
                        Body::Vec3& away, u32* target = nullptr);
// The same, for many tests against one place (a thrown item's whole flight): live enemies'
// hurtbox capsules read once (Game loop only), their roots within `reach` (+6 m for a tall one's
// upper body) of `centre`, nearest first, at most Max; then pure tests against that store. Fixed
// storage (keep it static: 16 KB), no pointer escapes.
struct EnemyCapsules {
    static constexpr size_t Max = 512;
    std::array<GrabCamera::CollisionCapsule, Max> capsules{};
    std::array<u32, Max> handle{};
    size_t count{0};
};
size_t GatherEnemyCapsules(Body::Vec3 centre, float reach, float scale, EnemyCapsules& out);
// A live enemy's hurt capsule within `within_m` of the hunter, level, within 60 degrees of his
// facing (Game loop only).
bool EnemyCloseAhead(const u8* player, float within_m);
// The Chikage draw's dash (chikage.h DashM): asked by the pull's lunge (any thread), played each
// player update (MeleeSiteA).
void RequestChikageDash(s64 now);
// The Church Pick's anchor (core/vr/pick_hook.h). Any thread asks; the player's next update takes
// it (the dash's own request slot: nothing more runs per update until one is asked).
// A DRIVE: the hunter follows the level world way the presenter keeps adding to (PushPickDrive,
// every frame: metres since the drive began), by the Chikage dash's warp, as far as the map (a
// wall, a low wall, an overhang, a drop), the enemies (he stops `PickHook::LatchStopM` from a body
// when `latch`, 70 cm otherwise) and his stamina (`stamina_per_m`, taken by the metre) allow; what
// cannot be made is given up. It ends by itself 250 ms after the last push. No dodge clip, so no
// i-frames. Returns the ask's serial.
u32 StartPickDrive(float stamina_per_m, bool latch);
// (`walk_x`, `walk_z`: his own walking now, world, m/s: made along with each stretch, free.)
void PushPickDrive(u32 serial, float x, float z, float walk_x = 0.0f, float walk_z = 0.0f);
// A HOP (the vault): `up_m` up and `forward_m` the way he faces as it starts (his own walk or
// run) over `seconds`, for `stamina` taken as it starts (without that much: no hop). A ceiling
// stops the rise, something ahead the way forward; the ground under him, or its time, ends it and
// the game's own fall has him. Returns the ask's serial.
// `dir_x`, `dir_z`: the way he goes in the game's world (the stick's); none (0, 0): the way he faces.
u32 RequestPickHop(float forward_m, float up_m, float seconds, int stamina, float dir_x = 0.0f,
                   float dir_z = 0.0f);
// The newest ask's state: (serial << 4) | one of these.
namespace PickMove {
enum : u32 {
    Pending = 0,   // not taken yet
    Moving = 1,    // taken; the last stretch was made
    Wall = 2,      // the map is in the way
    Drop = 3,      // no ground ahead
    Enemy = 4,     // an enemy is in the way
    NoStamina = 5, // not the stamina for it
    Over = 6,      // ended, or could not be taken
};
}
u32 PickMoveState();
// A vault carries him now (from its start to its end; any thread).
bool PickHopFlying();
// A drive or a vault moved him within the last 100 ms (steady ns; any thread).
bool PickCarrying(s64 now_ns);
bool SphereHitsCapsules(Body::Vec3 from, Body::Vec3 to, float radius, float scale,
                        const EnemyCapsules& caps, float& fraction, Body::Vec3& away,
                        u32* target = nullptr);

// What the body knows about the right arm this update (core/vr/bloodborne_body.cpp).
struct MeleeBody {
    bool body{false};     // the VR body runs (not disabled)
    bool driven{false};   // the first-person view: our arms are in the pose
    bool right_ik{false}; // the gate gives the right arm to you
    float right_weight{0.0f};
    VR::Body::GateReason reason{VR::Body::GateReason::None};
    bool held{false}; // an animation holds the arms (owner_id below)
    s32 owner_id{-1};
    // The right arm is yours through a kept hit or dodge (arm_keep_on_hit / arm_keep_on_dodge),
    // but the game takes no attack yet (its cancel window has not opened): right_ik is false.
    bool attack_wait{false};
    // A kept dodge with vr.ini dodge_attack: a swing goes now anyway (the dodge plays on; its
    // attack ends the dodge's i-frames, dodge_attack_iframes=0). The transform still waits.
    bool dodge_attack{false};
    // The left arm (melee_left): the gate gives it to you and the game takes its attack.
    bool left_ik{false};
    float left_weight{0.0f};
    // The hands this update (core/vr/body_frame.h): the last sample again (arm pair sync, a stereo
    // pair's second eye), and the play space's heading (radians; a snap turn jumps it).
    bool hands_reused{false};
    float base_yaw{0.0f};
    // Borrowed only during this synchronous pose tick; consumers copy what they need.
    // The part-animation hook otherwise sees last frame's already-synchronized dummy matrix.
    const VR::Body::QsTransform* pose_locals{nullptr};
    const VR::Body::ChrFrame* pose_frame{nullptr};
    s64 pose_ns{0};
    s64 scabbard_burst_ns{};
};

// The body's pose-copy wrapper, main player only (loop thread), every update, after the gun:
// opens, keeps alive and ends the swing's attack, publishes the status. It first runs the
// weapon-only transform's tick (core/vr/bloodborne_transform.h) with the same right-arm state.
void MeleePoseTick(u8* chr, const MeleeBody& body);
// Game update only. A held shot must match the same squeeze, hunter and living target.
bool SpearShotAim(u8* player, s64 charge, s64 released, s64 now, Body::Vec3& origin, Body::Vec3& dir);
void SpearPrepareVolley(s32 bid, s64 now);
void SpearCancelVolley();
void SpearShotRefused(s64 charge);
void SpearShotFired(u8* player, s64 charge, s64 now);
// True for the shot's pellet that struck the pinned enemy (its damage tripled here): a kill by it
// goes limp and is blasted away (bloodborne_ragdoll.h RagdollOnPlayerHit).
bool SpearShotDamage(u8* target, s32 bid, float& damage);
// A Saw Spear pin's enemy hit by the hunter (anything but a kill): its flinch and knock-back off,
// so it stays on the point. The final-damage detour, Game:Main.
void SteadyPinnedHit(u8* res, u8* target, float damage);

// The main player's update (core/vr/bloodborne_heal.cpp site A): a new telegraph's AI notices,
// and the visceral try for a new window (VR_MELEE_AI_LOG: the AIs' side, also with
// melee=vanilla).
void MeleeSiteA(u8* player);

// The final-damage detour (DamageStep), for every hit the main player deals (`damage` = the final
// float damage, writable): true when it was a physical swing's hit (scaled and reported).
// Co-op: the steel of another player's Moonlight blade (form B), for the runes drawn on it. Empty until
// it has settled and its model is made, and without VR. `chr` null: he put it away. Game:Main.
DualBlades::Lines PartnerMoonSteel(u8* chr, std::size_t slot, s64 now);
bool MeleeDamage(u8* res, u8* target, float* damage, DualBlades::LeanHit& blade_hit, s64& saif_swing_ns);

// A right-hand hit (the final-damage detour's damage result), for the kill ragdoll's push
// (core/vr/bloodborne_ragdoll.h): the physical swing it came from (its window, the move, the
// presenter's tip speed) and the right weapon's blade in the world at the last pose tick, swing or
// not (with melee_kill_ragdoll; R1 / R2's canned swings too): its hit capsule's two ends
// (MeleeBladeSegment, the grip side first) and their velocities from that tick and the one before.
struct MeleeHitInfo {
    s32 weapon_variation{-1}; // captured when the killing swing opened
    bool form_b{false};
    bool two_handed{false};
    bool swing{false};      // a physical swing's hit (else swing's fields below are not set)
    u32 serial{0};          // its window
    float knockdown_scale{1.f}; // hammer odds only, never shove distance or launch velocity
    const char* kind{""};   // "light", "heavy", "charged" ...
    bool transform{false};  // a flick's transform attack
    bool charged{false};    // a charged attack (the trigger held to full; not a transform's, nor
                            // one the classifier judged light)
    bool heavy{false};        // its row a heavy or a charged one (whatever the verdict) ...
    bool judged_light{false}; // ... a wind-up the classifier judged light: the light's damage
    bool chikage_draw{false}; // the Chikage's quick draw (sever_policy.h ChikageDrawChance)
    bool ludwig_scrape{false}; // Ludwig's scrape heavy, either form
    bool grind{false};        // Logarius' Wheel's grinding hit while it spins (no stroke of the hand)
    float tip_speed{0.0f};  // the presenter's tip speed for that window (m/s; 0 unknown)
    float tip_peak{0.0f};   // ... its peak while the window was open (m/s; 0 unknown)
    float arc_deg{0.0f};    // how far its stroke swept the blade (the swing classifier's; 0 unknown)
    bool blade{false};      // the blade below is known (two pose ticks within 0.1 s)
    VR::Body::Vec3 base{}, tip{};
    VR::Body::Vec3 base_vel{}, tip_vel{};
    s64 blade_ns{0}; // steady clock of the pose tick
    // The left hand's (MeleeLeftHitInfoOf): the right weapon's left part (the transformed Beast
    // Claw's left claw), a light swing with no blade above.
    bool left{false};
};

// The final-damage detour (DamageStep): what MeleeDamage matched for this hit; false when the hit
// is not a physical swing's (the blade may still be filled in for any right-hand hit).
bool MeleeHitInfoOf(u8* res, MeleeHitInfo& out);

// The damage step's left-hand hit (MeleeDamage, before HitPush on the same thread): a shield
// bash's (core/vr/shield_bash.h): whether it was charged, and its hand's peak speed (m/s; 0 not
// known). False for any other hit. Read once: the mark is cleared.
struct ShieldBashHit {
    bool charged{false};
    float hand_mps{0.0f};
};
bool ShieldBashHitOf(const u8* res, ShieldBashHit& out);

// As MeleeHitInfoOf, for a hit it does not match: a row with several hit parts (the Kirkhammer's
// shaft, head and pommel: AtkParam hit0..hit2) makes one attack per part, and a hit by another
// part than the first carries that one's handle. Matched here by its row to the newest swing still
// live (or within its grace). For the hit push (core/vr/bloodborne_push.h) and a hammer row's
// kill (the kill ragdoll's Arm: its swing's charge and speed). MeleeDamage and MeleeHitInfoOf take
// the row too for the hammer's own rows (push_policy.h HammerAttackRow) since 2026-12-13; any
// other row keeps the exact match.
bool MeleeHitInfoByRowOf(u8* res, MeleeHitInfo& out);

// The final-damage detour: a hit by the right weapon's own left part (melee_left: the transformed
// Beast Claw's left claw, a split blade's second blade), its swing's tip speeds and sweep from the
// left hand's window; false for any other hit (a left-hand weapon's, a gun punch's).
bool MeleeLeftHitInfoOf(u8* res, MeleeHitInfo& out);

// The final-damage detour, after the hit: the drawn blade stays in the flesh at least this long
// (its bite hold; a Beast Claw's cut holds a beat longer than a hit: core/vr/sever_feel.h Hitstop).
void MeleeBiteAtLeast(float seconds);

// SolveBody (loop thread): the blade's bite on the right arm's target, model space (melee_bite;
// none without a recent hit).
void MeleeBite(VR::Body::ModelTarget& right_target, s64 now_ns);

// quick_use_wipe: the right weapon's blade (its hit capsule's axis, base -> tip, world) for the
// paper wiped along it; false (`how`: why) when not known. `grip`: the weapon's grip (dummy 300)
// it was measured from. `strike_near`: how far from the grip the striking part begins (the hit
// capsule's near end before any haft extension, a hit sphere's head), game units. Game:Main.
bool MeleeBladeSegment(u8* chr, VR::Body::Vec3& base, VR::Body::Vec3& tip, const char*& how,
                       VR::Body::Vec3* grip = nullptr, float* strike_near = nullptr);

// weapon_wall (core/vr/solid_weapon.h): the right weapon's blade as far from its grip as its base
// and its tip (world units), at the last pose tick; false when not known (no blade: a fist, the
// bow). Game:Main (the body's pose copy, the same thread).
bool MeleeBladeReach(float& base, float& tip);

// weapon_wall_shape (bloodborne_weapon_shape.h): fitted capsules in the requested hand's grip
// frame (dummy 300 or 340, game units) for the weapon, form and parts held now, what the other
// weapon meets (bloodborne_body.cpp SolidWeapons); false while
// none is fitted (the line above then: the whips, the first seconds of a new weapon or form, the
// setting off). Any thread.
bool MeleeFittedShape(VR::WeaponFit::Fit& out, bool left = false);

s32 MeleePartLine(int hand, VR::Body::Vec3& base, VR::Body::Vec3& tip, bool& seen);

// Game:Main, live right slot and style, including the frame of a weapon switch.
[[nodiscard]] bool TransformedBeastClaw(const u8* chr);
[[nodiscard]] float BeastClawStride(const u8* chr);
[[nodiscard]] bool TransformedBurialBlade(const u8* chr);

// Game:Main, owned left hand only: current transformed Beast Claw finger pose,
// in dummy 340's frame. Fixed storage; false keeps the existing single line.
bool MeleeLeftClawShape(u8* chr, float scale, VR::Solid::Shape& out);

// Current native bow/arrow animation roots, for weapon-only nock placement.
// Requires the bow skeleton; the arrow skeleton only while an arrow is present.
// Never fabricates geometry.
bool MeleeBowGeometry(const u8* chr, VR::Bow::NativeGeometry& out, bool arrow_present);
// Pose-copy publishes a string centre in the bow part's frame; ns=0 cancels.
void MeleeBowString(VR::Body::Vec3 target, s64 ns);
// Shared native weapon-animation tail, immediately before model-space sync.
void MeleeBowPartPose(u8* node);


// quick_use_wipe's measurement: the light move's blade trail dummies (`id_a`, `id_b`: the game's
// swing trail is drawn between them, along the blade you see), world; false when not known.
bool MeleeBladeTrail(u8* chr, VR::Body::Vec3& a, VR::Body::Vec3& b, s32& id_a, s32& id_b);

// VR_VISCERAL_TEST (tests): the enemy it put in front of the hunter, or nullptr. The gun's parry
// probe (VR_GUN_PARRY_PROBE) follows it, so a real stagger opens the visceral.
u8* VisceralTestTarget();

} // namespace VR::Bloodborne
