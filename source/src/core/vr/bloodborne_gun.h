// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include "common/types.h"
#include "core/vr/anim_classes.h"
#include "core/vr/body_frame.h"
#include "core/vr/gun_settings.h"

// Bloodborne (v1.09 eboot): the left-hand gun as a VR gun (core/vr/gun_aim.h has the math).
//
// Aim (vr.ini gun_aim): every bullet the game launches passes the emitter builder 0x19F2440,
// which asks 0x18C7800 for the emitter matrix (the hunter's facing, or the lock-on point). A
// 21-byte detour right after that call (0x19F263A) rewrites the matrix of the hunter's own gun
// shots (BehaviorParam category 2 of a known gun) to a look-at of the gun's visible barrel: the
// left grip at launch for both cannons and the Piercing Rifle when freshly tracked, otherwise
// the trigger pull (the presenter's pull, core/vr/combat_channel.h), times the
// barrel's angle in the hand, mapped to the world with the camera's base yaw. Locked on, the ray
// turns at most about 1 degree toward the target; the start moves sideways onto the barrel's line.
// No barrel (third person, the virtual screen, the game owning the arm, an unknown gun): the
// game's own direction, logged with the reason.
//
// Fire (vr.ini gun_fire=direct): the presenter no longer presses L2 for the gun. Each pull goes
// to the body's pose-copy wrapper (PlayerIns vt+0xE0, the loop thread, where the game's own gun
// clip fires: TAE event 318) and is fired there through the game's own functions, exactly as the
// event does: CanFireGun (bullets), GetBehaviorId (judge 800, 810 under Bone Marrow Ash),
// InvokeGun 0x18C7530 (the BehaviorParam -> bullet path: damage, parry, AI sound, bloodtinge
// scaling are the game's) and ConsumeBullets. The muzzle flash (FFX on the part's muzzle dummy,
// a private effect slot), the bang (PlaySound at the muzzle), the regen pause and the gun's
// cadence follow the gun clip's TAE. The bullet launches in the same game frame, along the barrel
// ray of the pull. No gun clip plays: the arm stays yours; the recoil is a kick of the IK target
// (GunKick) and a thump on the controller (the presenter).
//
// Every site is signature-checked at install; a mismatch keeps that part vanilla and is logged.
namespace VR::Bloodborne {

// OnEbootLoaded (VR enabled): checks the sites, installs the aim detour. Logs one line each.
void InstallGun(VAddr base, u64 size);
// With VR off and our graphics on: a read-only emitter hook so the hunter's gunshots part the fog.
void InstallFlatGunFog(VAddr base, u64 size);

// What the body knows about the left arm this update (core/vr/bloodborne_body.cpp).
struct GunBody {
    bool body{false};    // the VR body runs (not disabled)
    bool driven{false};  // the first-person view: our arms are in the pose
    bool left_ik{false}; // the gate gives the left arm to you
    float left_weight{0.0f};
    VR::Body::GateReason reason{VR::Body::GateReason::None};
    // A kept dodge with vr.ini dodge_attack: left_ik is true before the dodge's attack window; a
    // shot fired now ends the dodge's i-frames (dodge_attack_iframes=0).
    bool dodge_attack{false};
    // A kept hit reaction with vr.ini hit_shoot, before the stagger's own attack window (left_ik
    // is true only because of it): a shot fired now is a shot out of a stagger (logged as one).
    // Unlike dodge_attack, false once the window is open.
    bool hit_shoot{false};
    Gun::GunAngles gun_angles{}; // applied by the pose solver
    Gun::GunAngles alignment{};  // calibration for pulls while a held item hides the gun
    int gun_mount{-1};
};

// The body's pose-copy wrapper, main player only (loop thread), every update, after the held
// item's tick: the gun status, a pending pull's shot, the muzzle flash and the regen pause.
void GunPoseTick(u8* chr, const GunBody& body);
// The player's update (site A; the flat screen's pose hook): the flamethrowers' lights where the
// pose has no tick of ours (third person); one compare while nobody sprays.
void FlameLightsWithoutPose(u8* chr);

// What the body knows about the right arm this update (core/vr/bloodborne_body.cpp).
struct BladeBody {
    bool driven{false};   // the first-person view: our arms are in the pose
    bool arm_free{false}; // the gate gives the right arm to you and the game takes its attack
    VR::Body::GateReason reason{VR::Body::GateReason::None};
};

// The right hand's shots (core/vr/trick_weapons.h Shot: gun_blade, moon_wave, stake_blast), the
// body's pose-copy wrapper after the melee tick (its status names the weapon and form): the
// presenter's newest BladeShot fired as the weapon's own shot clip would (InvokeGun on the right
// hand's behaviour row; a gun-blade's bullets, flash and bang), with no animation; the emitter hook
// starts it on the weapon's own line and flies it there, or along the presenter's (the wave out
// through the blade, the punch). Its fate: Combat::MeleeEventKind::Shot.
void BladeShotTick(u8* chr, const BladeBody& body);

// A BehaviorParam_PC row's refType (0 an attack, 1 a bullet), -1 without one (read only; the
// melee's Stake Driver blast, core/vr/bloodborne_melee.cpp).
[[nodiscard]] s32 GunBehaviorRefType(s32 bid);

// bow_direct (core/vr/bow.h): the fire hook is ready and arrow rows were not missing.
[[nodiscard]] bool GunBowDirectOk();
// Read at launch, before the launch tail consumes the pending overdraw or volley.
enum class BowLaunchKind : u8 { Ordinary, Pierce, Volley };
[[nodiscard]] BowLaunchKind GunBowLaunchKind(s64 now);
// The damage hook, any thread: the scale of a hit on `target` by the hunter's Bowblade arrow while
// an over-drawn arrow flies (each enemy after its first takes less) or its volley falls
// (core/vr/bow_volley.h). 1 at any other time: two loads.
[[nodiscard]] float GunBowOverDamage(s32 behavior, bool bullet, bool his, bool other,
                                     const u8* target);
[[nodiscard]] bool GunImpaleReady();
// The Chikage's blood wave for this coat, as its charged stroke's momentum stops. `stroke_v`: the
// right hand's velocity at the stroke's peak (tracking space; nullptr: the hand's now).
void FireChikageWave(u8* player, u32 serial, s64 coat, s64 now, const float* stroke_v);

// The projectile launch tail (core/vr/bloodborne_quickitems.cpp, 0x19F7835, same thread as the
// emitter): VR_GUN_LOG's readback of our ray against the launched velocity, and the child
// bullets along it.
void GunLaunchTail(u8* projectile);
// Shared by both launch paths: crescent orientation and weapon projectile lifetimes.
// The launch site is about to store the lifetime from xmm0.
// True only when this launch got the physical bow's extra flight time.
bool PS4_SYSV_ABI WeaponLaunch(u8* projectile, u8* saved_ymm);

// SolveBody (loop thread): the recoil kick on the left arm's target, model space
// (gun_recoil_visual; none without a recent shot).
void GunKick(VR::Body::ModelTarget& left_target, s64 now_ns, s32 left_weapon_id);

// SolveBody (loop thread): the sword hand's kick at a blade's shot (the Reiterpallasch, the Rifle
// Spear's and the Stake Driver's blasts: gun_aim.h BladeKickOf), on the right arm's target, model
// space (gun_recoil_visual scales it too).
void BladeKick(VR::Body::ModelTarget& right_target, s64 now_ns);

// Successful Stake Driver melee discharge: native blast effect and weapon-hand recoil.
void StakeDischarge(u8* chr, s64 now_ns);

// The EquipParamWeapon row of `weapon` (WeaponParamRow 0x1F29AA0, signature-checked at install), or
// nullptr. Read only (the torch's discovery log, core/vr/torch_lift.h).
[[nodiscard]] const u8* GunWeaponParamRow(s32 weapon);

// weapon_wall (core/vr/solid_weapon.h): the left gun's line along its barrel (L_Weapon's
// gun_aim.h BarrelInWeaponBone(`attach`)), from `back` to `front` along it from the left hand's
// grip (world units); false with no gun in the left hand (or not measured yet). Game:Main.
bool GunBarrelReach(s32& attach, float& back, float& front);

// quick_tool_direct (core/vr/quick_items.h ToolUseOf): `goods`, a hunter tool, is about to be used
// with no animation (UseGoods at once); tool_aim aims its first launch: `aim` (Quick::ToolAimBy)
// 0 as its ToolAims row says, 1 where you look (the Blacksky Eye held to your eye). Game:Main.
bool NoteDirectTool(s32 goods, u8 aim = 0, const std::array<float,3>& direction = {},
                    const std::array<float,3>& origin = {});
void CancelDirectTool(); // a refused UseGoods must not leave a later launch armed

// Copied world position of the first native Tonitrus chain child. No retained guest
// pointer, raycast, or changes to the projectile simulation; used by the brief visual bridge.
struct TonitrusContact {
    s64 cast_ns{}, ns{};
    std::array<float,3> point{};
};
bool LatestTonitrusContact(TonitrusContact& contact);

// quick_tool_direct: the use clip's own event 96 effect the skipped animation would have spawned
// (Beast Roar's roar, 202002 at the hunter's dummy 220, its sound with it), once on the character
// `chr`, as the event asks for it (no slot: a node of its own). False: the effect call did not
// match this eboot (then nothing is spawned).
bool SpawnClipEffect(u8* chr, s32 ffx, s32 dummy);

} // namespace VR::Bloodborne
