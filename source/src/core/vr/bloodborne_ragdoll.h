// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <atomic>
#include "common/types.h"
#include "core/vr/amygdalan_hook.h"

// Bloodborne (v1.09 eboot): instant ragdoll on a right-hand melee kill (vr.ini melee_kill_ragdoll,
// melee_ragdoll_impulse; the pure rules are core/vr/ragdoll_kill.h).
//
// What the game does (offline reverse-engineering notes): the death animations of the ordinary
// enemies (a22xx, a16x0) carry TAE event 228 ("RagdollReviveTime", args 0, 0) over their last part;
// its handler (0x1A2227B in the TAE event switch 0x1A216B0) writes the chr's ChrCtrl ragdoll request
// +0x144 = 1 and weight +0x14C = 1.0, and the ChrCtrl ragdoll update (0x1515CC0, every chr every
// frame on its own CSChrThread) turns that into RagdollIns state 2 (the bodies dynamic, the ragdoll
// drives the pose). Until then the corpse plays its death animation (the Scourge Beast rears up for
// 1.7 s).
//
// Here: the final-damage detour (core/vr/bloodborne_tuning.cpp) classifies every hit of the
// hunter's; a lethal right-hand weapon attack (BehaviorParam category 1, no bullet, the right hand,
// the target not in a throw) arms its target. A 16-byte entry detour on 0x1515CC0 compares the
// ChrCtrl with the (at most 4) armed ones and only then calls in: on the target's own update, once
// its HP is 0, the game names the hunter its killer and its death animation is in the TimeAct ring,
// a death that ends in the ragdoll (core/vr/ragdoll_deaths.h) gets the same two writes event 228
// makes, and the switch happens in that very call; on its next update the dynamic bodies are pushed
// with hknpWorld::applyBodyLinearImpulse (0xB68DB0, what the game's own ragdoll blast calls on the
// same thread) along the blade's velocity at the hit (core/vr/bloodborne_melee.h MeleeHitInfoOf).
// Everything else of the death is the game's: the death animation still runs underneath (its
// sounds, its effects), the blood echoes, drops, flags, the lock-on release, the enemy staying dead.
// Deaths by bullets, fire, bolt paper, thrown items, the left hand, falls, viscerals and backstabs,
// deaths that end animated, bosses, dissolves and NPC hunters stay as they are. A kill that would go
// limp rolls once (melee_ragdoll_vanilla_pct, 13% by default): on it, it keeps the game's own death
// too (nothing written, no push).
//
// Every site is signature-checked at install; a mismatch leaves every death vanilla and is logged.
namespace VR::Bloodborne {

// OnEbootLoaded (VR enabled), after InstallTuning (the damage detour must be in). Logs one line.
// Installed whatever melee_kill_ragdoll is at the start: the VR page (Assists > Instant ragdoll,
// Ragdoll push) changes both live, read at the kill and at the push.
void InstallRagdoll(VAddr base, u64 size);

// True when melee_kill_ragdoll asks for it now (the final-damage detour must be installed for it).
[[nodiscard]] bool RagdollWanted();

// The ChrCtrl ragdoll update's entry stub is in (InstallRagdoll): it also calls CorpseStep
// (core/vr/bloodborne_corpse.h) for the corpses watched here, on each one's own update.
[[nodiscard]] bool RagdollUpdateHooked();
inline constexpr size_t CorpseWatchSlots = 4;
// Corpse watch `slot` (< CorpseWatchSlots) is this ChrCtrl from now on (nullptr: none).
void WatchCorpse(size_t slot, u8* ctrl);

// Experimental, isolated-runtime proof: one living enemy, two seconds dynamic,
// then the game's event-228 blend back to animation. No damage or position writes.
// Only accepted with VR_AMYGDALA_HOOK_TEST=1; called on the game thread.
bool AmygdalanRecoveryTest(u8* target);
// OnEbootLoaded, after InstallStaggerSpeed. Publishes input ownership atomically.
void ArmHookHooksReady();

// Living Arm hook. Input is produced on the hunter's pose thread; native
// impulses and ragdoll requests run only on the watched enemy's own update.
using ArmHookInput = AmygdalanHook::HoldInput;
struct ArmHookStatus {
    s64 ns{}, fling_ns{}; // free strike reached native dynamic bodies
    u64 player{};
    u32 target{0xffffffffu};
    Body::Vec3 point{}, pelvis{}, original_root{}, root{};
    bool attached{};
};
// `rope`: the tether's length (m, world scale removed; below 0: the contact's distance from the
// grip now), e.g. the latch's from before the yank that stretched it.
bool BeginArmHook(u8* target, const ArmHookInput& input, Body::Vec3 contact, float rope = -1.f,
                  Body::Vec3 launch_velocity = {}, bool free_fling = false,
                  AmygdalanHook::YankBudget budget = {});
// The final damage callback, after the enemy is known to survive a physical hammer swing.
// Weigh only the struck actor, then ask its physics owner to play a living knockdown.
// Co-op: another player's game threw `target` into its living ragdoll: the same here (a free
// throw from where it was struck, `offset` from its root, with `velocity`). False: not played
// (no ragdoll module on this copy, the one living ragdoll is taken, this enemy has none).
bool CoopRemoteThrow(u8* target, Body::Vec3 offset, Body::Vec3 velocity);
// With VR off: the ragdoll hooks for the other players' living ragdolls alone.
void InstallRagdollForFlatCoop(VAddr base, u64 size);
// Co-op, the game thread: another player's Arm has this enemy limp on its tether. The first one
// held starts our own ragdoll of it from his hand; the next ones move the hand; one not held lets
// it go. False: not played here (no ragdoll on this copy, the one slot is busy, not this enemy).
struct CoopTether;
bool CoopRemoteTether(u8* target, const CoopTether& tether);
// Once a game update: his hand stays fresh between his packets; when they stop, it lets go.
void CoopRemoteTetherTick();
// Co-op, the game thread: another player's blow killed this enemy and threw it limp on his game:
// the same here once it has died here too (it waits two seconds for that).
struct CoopKill;
bool CoopRemoteKill(u8* target, const CoopKill& kill);
// Co-op, the game thread: where this enemy stands on the game that ran its ragdoll. Ours is moved
// there (a slide of a quarter second), unless our own ragdoll of it still runs.
bool CoopRemotePlace(u8* target, Body::Vec3 place);
bool TryHammerKnockdown(u8* player, u8* target, Body::Vec3 contact, Body::Vec3 drive,
                        float max_chance, float roll);
void UpdateArmHook(const ArmHookInput& input);
ArmHookStatus ArmHookNow();
// The hunter's own update, once each: a hold whose enemy has stopped updating is forgotten.
void ArmHookPlayerTick();
// A kill ragdoll is armed or at work on `target` (its body is the kill's: no knockdown, no push).
bool RagdollKillPending(const u8* target);
// Game:Main only, after the native handle resolver confirms it no longer exists.
void ForgetArmHook(u32 missing_handle);
// The Arm's slap (core/vr/amygdalan_hunger.h SlapStagger), Game:Main: now and then the enemy's own
// small flinch and a little stagger damage. True when it flinches.
bool ArmSlapStagger(u8* target, u64 bits);
const std::atomic<u64>* ArmHookTargetSlot();
float ArmHookAnimationRate(u8* chr);
// The animation rate of an enemy the Amygdalan Arm has hooked and that is still on its feet (the
// user, 2026-12-07: "amygdala hook should do 0.4 in speed not 0.5"; 0.5 before).
// (0.46 since 2026-12-07 evening, the user: "amygdala up to 0.46".)
inline constexpr float ArmStandingRate = 0.46f;
// `rate`: its animation rate while held (the Arm's standing hold; a Rifle Spear pin slower).
// `follow`: its planar step while held, none (the Arm's) or toward (x, z) world metres (a Rifle
// Spear pin: the spear's point, core/vr/rifle_spear.h FollowStep; `scale` the world's metre).
struct StandingFollow {
    bool on{};
    float x{}, z{}, scale{1.0f};
};
void SetArmStandingTarget(u8* target, const u8* ctrl, u32 handle, s64 sample,
                          float rate = ArmStandingRate,
                          StandingFollow follow = {});
// The held character's follow (call after ArmHoldsStandingMovement said it is held).
bool ArmStandingFollow(const u8* chr, StandingFollow& out);
const std::atomic<u64>* ArmStandingTargetSlot();
// Movement supplies its callback controller. Animation has only the actor. Both validate
// the controller captured at contact against the actor's current controller.
bool ArmHoldsStandingMovement(u8* chr, const u8* ctrl = nullptr);
bool ArmBlocksIncomingHit(const u8* attacker, const u8* hunter);

// The final-damage detour (DamageStep, Game:Main), for every hit whose attacker is the main player,
// after the physical swing's scaling: a lethal right-hand weapon attack arms its target. Returns the
// damage to apply: unchanged (test aids: VR_RAGDOLL_ONESHOT=1 makes such a hit lethal, =any every
// hit of the hunter's; VR_RAGDOLL_LOG=1 logs the armed blow and the ragdoll's state after it).
// `spear_shot`: the Rifle Spear's shot into its pinned enemy's wound, a bullet that kills as the
// stake's blast does (limp at once, blasted away).
float RagdollOnPlayerHit(u8* res, u8* player, float damage, bool spear_shot = false);

// Beast Claw dismemberment (core/vr/sever_policy.h), the same detour with the hit's FINAL damage:
// LOG ONLY for now (no enemy's mesh is verified for cutting yet). VR_SEVER_LOG=1 logs each of the
// claw's heavy or lethal physical hits: the struck body, the limb and the verdict. Independent of
// the instant ragdoll (melee_kill_ragdoll) and its die. Changes nothing.
void SeverOnPlayerHit(u8* res, u8* player, float damage);

// ... before everything that asks for the final damage: the lit Moonlight Sword's hits counted
// (core/vr/moonlight.h Counter), the damage as it is, or the burst's. One load while it is dark.
float MoonlightOnPlayerHit(u8* res, u8* player, float damage);
// The burst's stagger for `target`, Game:Main: false for one that has no such clip (or is busy).
bool BlastStagger(u8* target);
// Whether the Moonlight Sword's burst may throw it back and stagger it: never a boss. Also on a flat
// copy, for the other players' bursts.
bool MoonBurstTarget(const u8* enemy);

} // namespace VR::Bloodborne
