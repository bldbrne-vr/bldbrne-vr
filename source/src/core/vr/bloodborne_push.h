// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include "common/types.h"

// Bloodborne (v1.09 eboot): a push for a LIVE character with no hit reaction (the user,
// 2026-11-29: "I do not want to stagger just to push them back a bit").
//
// What the game does: a hit's knock-back is part of its damage animation (AtkParam knockbackDist
// with dmgLevel), so the game has no push without a flinch. But every character's movement for the
// frame is one vector: the ChrCtrl update (0x1514500, r13 = the ChrCtrl, its owner at +0x08) asks
// its vtable +0xC0 for the frame's root-motion delta into ChrCtrl +0x150 (metres, this frame), and
// everything after it (the speed at +0x1E4, the slow-down factor +0x1E0, the throw states that
// zero it, the physics module's own move with its collision against the map and other characters)
// reads that vector.
//
// Here: a 15-byte detour at 0x1514642, right after that call (the load of the vector and the dot
// product of its length, replayed in the stub), adds the frame's share of a running push to the
// vector of the pushed character. The game then moves it as if its own animation had stepped that
// far: its clip, its AI and its physics carry on. While no push runs the stub is a flag test (no
// host call). A signature mismatch leaves it off, logged.
//
// How big an enemy is comes from the game's own NpcParam (its hit capsule, read once from the
// gameparam on a worker thread at the first player update); until it is read, or for a row it
// does not have, the size is unknown (push_policy.h UnknownShare).
namespace VR::Bloodborne {

// OnEbootLoaded (VR enabled). Logs one line.
void InstallPush(VAddr base, u64 size);
bool PushInstalled();

// Starts (or replaces) the push of `chr`: `metres` along the horizontal unit direction
// (`dir_x`, `dir_z`, world) over `seconds`, eased out. False when the detour is not in or the
// table is full. Any thread.
bool PushChr(const u8* chr, float dir_x, float dir_z, float metres, float seconds);
// How much of a push `chr` takes for its size (push_policy.h SizeShare: 1 a person or smaller,
// UnknownShare not known) and its hit capsule's radius (m; 0 not known). Any thread.
float PushSizeOf(const u8* chr, float& radius);
// The Beasthunter Saif's haste (core/vr/saif_haste.h): a kill with it, now, starts or extends the
// hunter's faster walk and run. Game:Main (the damage detour).
void StartSaifHaste();

// ... one that yields to the game's own knock-back (core/vr/push_policy.h YieldOf): it first looks
// at what the character does after the hit. It plays no hit reaction: the push as ordered. The
// game throws it back itself: `sideways_metres` along (`sideways_x`, `sideways_z`) instead (0 m:
// nothing). It flinched where it stood: the push less what it moved along (`away_x`, `away_z`,
// from the hunter to it).
struct PushOrder {
    float dir_x{0.0f}, dir_z{0.0f};
    float metres{0.0f}, seconds{0.0f};
    bool yields{false};
    float sideways_x{0.0f}, sideways_z{0.0f};
    float sideways_metres{0.0f};
    float away_x{0.0f}, away_z{0.0f};
};
bool PushChr(const u8* chr, const PushOrder& order);

// The final-damage detour (DamageStep), for a hit the main player deals another character, once
// its final damage is known: the hits that push (core/vr/push_policy.h: Logarius' Wheel's grind,
// the Stake Driver's charged blast, the Kirkhammer's heavy and charged hammer swings) push
// `target` when it lives through the hit, by its size, along the blow; the stake's and the
// hammer's never on top of the game's own knock-back. A hit that kills ends a push still running
// on its target. Tests: VR_HIT_PUSH=0 (decided and logged, not pushed); VR_HIT_PUSH_STRONG=0 (the
// stake's and the hammer's off: the wheel's grind only);
// VR_HIT_PUSH_TEST=shrug | inplace (the enemy made to shrug the blow off / to flinch where it
// stands: bloodborne_push.cpp).
void HitPush(u8* res, u8* player, u8* target, float damage);

// Arcade mode (core/vr/assist_settings.h): the game's own knock-back of any hit of the hunter's 10%
// further, once per hit, after everything that shortens it or takes it off. Truthful: untouched.
void ArcadeKnockback(u8* res, u8* player, u8* target);

// Main player update. Ends pushes whose character stopped updating; with VR_PUSH_TEST=<metres>
// (tests only) pushes the nearest live character away from the hunter every VR_PUSH_TEST_EVERY_S
// (3) over VR_PUSH_TEST_S (0.25) when one is within VR_PUSH_TEST_RANGE_M (6); VR_PUSH_TEST_CHR=<id>
// takes only that model (2710 = c2710).
void PushUpdate(u8* player);

// The dodge steer (vr.ini dodge_steer_deg / dodge_steer_deg_s, core/vr/dodge_steer.h): the same
// detour turns the hunter's own step of the frame while a quickstep or backstep plays, toward the
// left stick, gently. The VR input calls this every frame with the stick that drives the game
// (+y = ahead of the view, +x = right) and the two settings; a stick not given for 150 ms, the
// first-person VR view off (the facing reading) or a 0 setting steers nothing. Any thread.
// Logs builds log each steered dodge once (VR_DODGE_STEER_LOG=0: none, 2: every frame of it).
void SetDodgeStick(float x, float y, float max_deg, float rate_deg_s);

} // namespace VR::Bloodborne
