// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the GNU Affero General Public License v3.0 or later (LICENSES/AGPL-3.0-or-later.txt).
// You may copy, modify and redistribute this file, in source or compiled form, ONLY under that licence:
// keep every copyright notice, credit Bldbrne-VR, and publish your complete source under the same
// licence. Any other use is copyright infringement and terminates your rights under it (AGPL-3.0 s. 8).

#include "core/vr/shaman_blade.h"
#include "core/vr/bloodborne_evasion.h"
#include <algorithm>
#include <utility>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <xbyak/xbyak.h>

#include "common/logging/log.h"
#include "common/thread.h"
#include "core/vr/rifle_spear.h"
#include "core/vr/boss_target.h"
#include "core/vr/coop_boss_table.h"
#include "core/vr/saif_haste.h"
#include "core/vr/moonlight.h"
#include "core/vr/bloodborne_push.h"
#include "core/vr/bloodborne_stagger.h"
#include "core/vr/amygdalan_arm.h"
#include "core/vr/amygdalan_hook.h"
#include "core/vr/amygdalan_hunger.h"
#include "core/vr/item_audio.h"
#include "core/vr/beast_claw_hand.h"
#include "core/vr/beast_claw_movement.h"
#include "core/vr/burial_dash.h"
#include "core/vr/bloodborne_deflect.h"
#include "core/vr/bloodborne_gun.h"
#include "core/vr/bloodborne_held.h"
#include "core/vr/bloodborne_iframes.h"
#include "core/vr/bloodborne_layout.h"
#include "core/vr/bloodborne_coop.h"
#include "core/vr/bloodborne_melee.h"
#include "core/vr/bloodborne_motion.h"
#include "core/vr/bloodborne_ragdoll.h"
#include "core/vr/bloodborne_sever.h"
#include "core/vr/headshot.h"
#include "core/vr/bloodborne_transform.h"
#include "core/vr/blood_blast.h"
#include "core/vr/fog_impulse.h"
#include "core/vr/game_area.h"
#include "core/vr/bloodborne_tuning.h"
#include "core/vr/bloodborne_visceral_stage.h"
#include "core/vr/bloodborne_weapon_shape.h"
#include "core/vr/bloodborne_whip.h"
#include "core/vr/body_channel.h"
#include "core/vr/bow.h"
#include "core/vr/bow_channel.h"
#include "core/vr/bow_pose.h"
#include "core/vr/boom_blast.h"
#include "core/vr/combat_channel.h"
#include "core/vr/dual_blades.h"
#include "core/vr/dual_blade_lean.h"
#include "core/vr/ragdoll_kill.h"
#include "core/vr/feature_cost.h"
#include "core/vr/hook_util.h"
#include "core/vr/left_attack.h"
#include "core/vr/kos_punch.h"
#include "core/vr/kos_attack.h"
#include "core/vr/bowblade_moves.h"
#include "core/vr/melee_settings.h"
#include "core/vr/melee_window.h"
#include "core/vr/rakuyo_rear.h"
#include "core/vr/object_break_haptics.h"
#include "core/vr/object_break_hook.h"
#include "core/vr/plunge.h"
#include "core/vr/push_policy.h"
#include "core/vr/solid_weapon.h"
#include "core/vr/stake_driver.h"
#include "core/vr/transform_settings.h"
#include "core/vr/trick_weapons.h"
#include "core/vr/chikage.h"
#include "core/vr/pick_slide.h"
#include "core/vr/two_hand_grip.h"
#include "core/vr/visceral_channel.h"
#include "core/vr/visceral_intent.h"
#include "core/vr/visceral_thrust.h"
#include "core/vr/lever_smack.h"
#include "core/vr/vr_session.h"
#include "core/vr/whip_damage.h"
#include "core/vr/whip_moves.h"
#include "core/vr/shield_bash.h"
#include "core/vr/whip_settings.h"
#include "core/vr/wheel_rev.h"
#include "core/vr/whip_spin.h"
#include "core/vr/saw_unfold.h"

namespace VR::Bloodborne {

namespace {

namespace B = VR::Body;
namespace L = VR::Bloodborne::Layout;
namespace M = VR::Melee;
using Hook::Plausible;
using Hook::Read;

// Module-relative addresses in the 1.09 eboot (patch file address - 0x400000). Every prologue is
// unique in .text (offline analysis).

// BehaviorModule::InvokeAttack, `bool(BehaviorModule* = [[chr+0x3B0]+0x98], s32 bid, s32
// attackType, u32 index <= 7, s32 flags)`: TAE event 1's call. A new bid in a slot ends the old
// attack and creates the new one (CreateAttack: the BehaviorParam stamina taken once); the same
// bid only marks the slot refreshed. vt+0xE8 (UpdateAttackSlots, later in the same frame) ends
// every slot not refreshed. The game's TAE uses slots 0-2; 6 and 7 are ours.
constexpr u64 InvokeAttackRva = 0x1A293B0;
constexpr std::array<u8, 28> InvokeAttackSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48,
    0x81, 0xEC, 0x28, 0x01, 0x00, 0x00, 0x41, 0x89, 0xCE, 0x41, 0x89, 0xD7, 0x89, 0xF3,
};
constexpr u32 OffsetAttackModule = 0x98; // module bag -> the BehaviorModule InvokeAttack takes
constexpr u32 OffsetAttackSlots = 0x20;  // {u32 hit handle, u8 refreshed} x 8
constexpr u32 FirstSlot = 6;
// PlayerIns vt+0x1D0 GetBehaviorId, `s32(chr, judge, hand, 0, 0)` = 1e8 + variation * 1000 +
// judge (called through the live vtable only when the slot holds it).
constexpr u64 GetBehaviorIdRva = 0x18F9070;
constexpr std::array<u8, 28> GetBehaviorIdSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48,
    0x83, 0xEC, 0x78, 0x44, 0x89, 0xC3, 0x41, 0x89, 0xCE, 0x41, 0x89, 0xD5, 0x41, 0x89,
};
constexpr u32 SlotGetBehaviorId = 0x1D0;
constexpr s32 HandRight = -1;
constexpr s32 HandLeft = -2;
// PlayerIns vt+0x380, the attack's hand: -2 (the left weapon) for weapon style 2, or while the
// HKS input bits ([[chr+0x58]+0x38]+0x5C) hold the L2 request (0x40) without R1 (0x80) and the
// attack type [chr+0x1C4] is -1 (idle). Its bytes prove those offsets; a window is refused then.
constexpr u64 HandCodeRva = 0x18FB100;
constexpr std::array<u8, 32> HandCodeSig = {
    0x48, 0x8B, 0x87, 0xB8, 0x04, 0x00, 0x00, 0x8B, 0x50, 0x08, 0x83, 0xFA, 0x02, 0x0F, 0x95, 0xC0,
    0x0F, 0xB6, 0xC0, 0x83, 0xC8, 0xFE, 0x8B, 0xB7, 0xC4, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x4F, 0x58,
};
constexpr u32 OffsetEquip = 0x4B8; // -> +0x08 the weapon style (1 = form A one-handed, 2 = the
                                   // left weapon two-handed, 3 / 5 = form B)
constexpr u32 OffsetEquipStyle = 0x08;
constexpr u32 OffsetEquipRightSlot = 0x10; // ... +0x10 the active right slot (0..2)
constexpr u32 OffsetEquipIds = 0x64;       // ... +0x64 + 4 (slot * 2 + 1): its weapon id
// WeaponParamRow, `void(Out{s32 id; u32; u8* row; ...}*, s32 weapon)` (the shop's and the test
// kit's lookup, bloodborne_givekit.cpp): the weapon's EquipParamWeapon row (upgrade level
// stripped), whose u16 at +0xB8 is its equipModelId: the parts/wp_a_XXXX file of its model
// (weapon_wall_shape, bloodborne_weapon_shape.h).
constexpr u64 WeaponRowRva = 0x1F29AA0;
constexpr std::array<u8, 32> WeaponRowSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x50, 0x41, 0x89,
    0xF4, 0x49, 0x89, 0xFE, 0x45, 0x31, 0xC9, 0x41, 0xBF, 0xFF, 0xFF, 0xFF, 0xFF, 0x41, 0xBA, 0xFF,
};
constexpr u32 ParamModelId = 0xB8;
constexpr u32 OffsetInputBits = 0x5C;   // HKS action state (ChrCtrl +0x38): u16
constexpr u32 OffsetAttackType = 0x1C4; // PlayerIns: s32, -1 idle (4, and 11 in style 1: left)
// ChrThrowModule::TryThrowAll, `s32(ChrThrowModule* = [[chr+0x3B0]+0x88], s32 padType, s32
// throwTypeId)` -> the ThrowParam id started or -1: the R1 input's visceral / riposte / backstab
// check (pad type 3), from PlayerIns::Update like site A.
constexpr u64 TryThrowAllRva = 0x1A60620;
constexpr std::array<u8, 24> TryThrowAllSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x53, 0x48, 0x83, 0xEC, 0x68, 0x89, 0x55, 0x84, 0x89, 0x75, 0x80, 0x48,
};
constexpr s32 PadTypeR1 = 3;
constexpr u32 OffsetThrowAttackType = 0x64; // HKS action state: the throw-attack type (logs)
// The game's attack notices to its AIs (melee_telegraph; core/vr/melee_window.h TelegraphTracker).
// PlayerIns vt+0x440, `void(PlayerIns*, s32 attack type)`: what HKS act 6 (attack type) calls when
// an attack state starts (the type [chr+0x1C4] leaves -1; every right-hand attack sets 0; 4, the
// left hand's, and > 10 notify nothing): AI message 0 {type 0, mode 1, the hunter's handle} to
// every AI manager (0x12E5320). An AI whose target is the hunter arms its FindAttack timer (its
// observer's +0xB0 = 1, +0xB4 = 0.2-0.7 s at random) and raises INTERUPT_FindAttack when it runs
// out (0x12A9040); its battle script decides (FindAttack_Step / _Guard / _Act: the clinic's scourge
// beast steps away 15% of the time within 3 m). Its bytes prove the type gate and the message.
constexpr u64 NotifyAttackRva = 0x18F8EB0;
constexpr std::array<u8, 101> NotifyAttackSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83,
    0xEC, 0x28, 0x4C, 0x8B, 0x35, 0x18, 0xAD, 0xAE, 0x03, 0x49, 0x8B, 0x06, 0x48, 0x89, 0x45,
    0xD0, 0x83, 0xFE, 0x0A, 0x0F, 0x87, 0xA4, 0x00, 0x00, 0x00, 0x83, 0xFE, 0x04, 0x0F, 0x84,
    0x9B, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x87, 0xB0, 0x03, 0x00, 0x00, 0x48, 0x8B, 0x40, 0x40,
    0x48, 0x8B, 0x40, 0x08, 0x48, 0x85, 0xC0, 0x0F, 0x84, 0x83, 0x00, 0x00, 0x00, 0xC7, 0x45,
    0xB8, 0x00, 0x00, 0x00, 0x00, 0xC7, 0x45, 0xBC, 0x01, 0x00, 0x00, 0x00, 0xC7, 0x45, 0xC4,
    0xFF, 0xFF, 0xFF, 0xFF, 0xC7, 0x45, 0xC8, 0x14, 0x00, 0x00, 0x00,
};
constexpr u32 SlotNotifyAttack = 0x440;
constexpr s32 AttackTypeRight = 0;
// ChrIns vt+0x448, `void(ChrIns*)`: AI message 7 (INTERUPT_ParryTiming), what the per-update flag
// copy 0x1514DA0 sends while the HKS action state's +0x40 bit 2 is set: TAE ChrActionFlag 63, the
// first frame (0.000-0.033 s) of every attack clip. Parrying enemies time their parry by it.
constexpr u64 ParryTimingRva = 0x18C6260;
constexpr std::array<u8, 83> ParryTimingSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48,
    0x83, 0xEC, 0x28, 0x4C, 0x8B, 0x35, 0x68, 0xD9, 0xB1, 0x03, 0x49, 0x8B, 0x06, 0x48,
    0x89, 0x45, 0xD0, 0x48, 0x8B, 0x87, 0xB0, 0x03, 0x00, 0x00, 0x48, 0x8B, 0x40, 0x40,
    0x48, 0x8B, 0x40, 0x08, 0x48, 0x85, 0xC0, 0x0F, 0x84, 0x85, 0x00, 0x00, 0x00, 0x48,
    0xB9, 0x07, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x48, 0x89, 0x4D, 0xB8, 0xC7,
    0x45, 0xC4, 0xFF, 0xFF, 0xFF, 0xFF, 0xC7, 0x45, 0xC8, 0x14, 0x00, 0x00, 0x00,
};
constexpr u32 SlotParryTiming = 0x448;
constexpr s64 TelegraphMaxAgeNs = 200'000'000; // an older telegraph: the update stalled, skip it
// VR_MELEE_AI_LOG (tests): the AIs' side of the notices. [base+0x553B0A0]: the AI managers (s32
// count +0x20, array +0x28, 0xD8 bytes each), each with its AI entries [+0x98, +0xA0) (the
// dispatch 0x12E5320); entry +0x8B0 -> [.] the AI, whose +0x560 is its observer (+0xB0 the
// FindAttack timer, +0xB4 its threshold: the notice's handler 0x1222FDD writes them, the
// interrupt 0x12A9040 reads them) and whose [+0] -> vt+0x30 is its ChrIns (the handler's own
// "not myself" check).
constexpr u64 AiManagersRva = 0x553B0A0;
constexpr u64 AiDispatchRva = 0x12E5320;
constexpr std::array<u8, 83> AiDispatchSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48,
    0x83, 0xEC, 0x18, 0x49, 0x89, 0xF6, 0x4C, 0x89, 0x75, 0xC8, 0x48, 0x8B, 0x9F, 0x98,
    0x00, 0x00, 0x00, 0x4C, 0x8B, 0xAF, 0xA0, 0x00, 0x00, 0x00, 0x41, 0xB7, 0x01, 0x4C,
    0x39, 0xEB, 0x0F, 0x84, 0x0B, 0x01, 0x00, 0x00, 0x41, 0xB7, 0x01, 0x66, 0x66, 0x2E,
    0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x03, 0x48, 0x85, 0xC0,
    0x0F, 0x84, 0xE4, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0xA0, 0xB0, 0x08, 0x00, 0x00,
};
constexpr u64 AiNoticeRva = 0x1222FDD;
constexpr std::array<u8, 73> AiNoticeSig = {
    0x49, 0x8B, 0x06, 0x4C, 0x8B, 0xB0, 0x60, 0x05, 0x00, 0x00, 0x8B, 0x5B, 0x08, 0x4C, 0x89,
    0xF7, 0xE8, 0xAE, 0x9F, 0x08, 0x00, 0x41, 0xB7, 0x01, 0x48, 0x85, 0xC0, 0x0F, 0x84, 0xB0,
    0xFE, 0xFF, 0xFF, 0x83, 0xFB, 0xFF, 0x0F, 0x84, 0xA7, 0xFE, 0xFF, 0xFF, 0x48, 0x8B, 0x08,
    0x48, 0x89, 0xC7, 0xFF, 0x91, 0xA8, 0x00, 0x00, 0x00, 0x39, 0xD8, 0x0F, 0x85, 0x93, 0xFE,
    0xFF, 0xFF, 0x41, 0xC7, 0x86, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x3F,
};
constexpr u64 AiFindAttackRva = 0x12A9040;
constexpr std::array<u8, 63> AiFindAttackSig = {
    0x55, 0x48, 0x89, 0xE5, 0x53, 0x50, 0xC5, 0xFA, 0x10, 0x87, 0xB0, 0x00, 0x00, 0x00, 0xC5, 0xFA,
    0x10, 0x0D, 0x9A, 0xC7, 0x67, 0x03, 0xC5, 0xF2, 0x5C, 0x8F, 0xB4, 0x00, 0x00, 0x00, 0x31, 0xC0,
    0xC5, 0xF8, 0x2E, 0xC8, 0x76, 0x19, 0xC5, 0xF0, 0x57, 0xC9, 0xC5, 0xF8, 0x2E, 0xC1, 0x76, 0x0F,
    0xC7, 0x87, 0xB0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xB8, 0x02, 0x00, 0x00, 0x00,
};
constexpr u32 OffsetAiManagerCount = 0x20;
constexpr u32 OffsetAiManagerArray = 0x28;
constexpr u32 AiManagerSize = 0xD8;
constexpr u32 OffsetAiListBegin = 0x98;
constexpr u32 OffsetAiListEnd = 0xA0;
constexpr u32 OffsetAiEntryThink = 0x8B0;
constexpr u32 OffsetAiObserver = 0x560;
constexpr u32 OffsetAiInterrupts = 0x68;
constexpr u32 OffsetObsTimer = 0xB0;
constexpr u32 OffsetObsThreshold = 0xB4;
constexpr u32 SlotAiChr = 0x30;
// ChrIns and EnemyIns vtables (their vt+0x440 / +0x448 slots at 0x538E710 / 0x538F000).
constexpr u64 ChrInsVtableRva = 0x538E2D0;
constexpr u64 EnemyInsVtableRva = 0x538EBC0;
constexpr u32 OffsetCtrlWorld = 0x90; // ChrCtrl: the world matrix, three float4 rows {R, t}
// PlaySound, `void(u64* handle_out, const float pos[3], s32 type, s32 id)` (TAE event 128's
// call), and that event's sound type: 1, or 0xA when its table byte +3 is set.
constexpr u64 PlaySoundRva = 0x13E0290;
constexpr std::array<u8, 24> PlaySoundSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x81, 0xEC,
    0x28, 0x01, 0x00, 0x00, 0x49, 0x89, 0xF6, 0x48, 0x89, 0xFB, 0x4C, 0x8B,
};
constexpr u64 SoundTypeRva = 0x1A2641B;
constexpr std::array<u8, 23> SoundTypeSig = {
    0x48, 0x8D, 0x0D, 0x26, 0xE5, 0xD0, 0x02, 0x80, 0x79, 0x03, 0x00, 0xB9,
    0x0A, 0x00, 0x00, 0x00, 0x75, 0x05, 0xB9, 0x01, 0x00, 0x00, 0x00,
};
// TAE event 118 SpawnFFX_Blade's call, `void(SfxCtl* = chr+0x2A0, s32 slot, s32 ffx, const s32*
// base dummy, const s32* tip dummy)`: a blade trail between two weapon dummies, alive while it is
// asked for every update (a node per slot, like SfxSlotRequest). A private slot.
constexpr u64 BladeFfxRva = 0x1898E60;
constexpr std::array<u8, 32> BladeFfxSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x50, 0x4C, 0x89,
    0x45, 0xD0, 0x49, 0x89, 0xCF, 0x41, 0x89, 0xD4, 0x41, 0x89, 0xF5, 0x49, 0x89, 0xFE, 0x45, 0x85,
};
constexpr s32 TrailSlot = 30200; // the vial uses 30000-30007, the gun's flash 30100-30103
constexpr s32 TrailFfx = 250;    // the weapons' common trail (Saw Cleaver, a109, a121, ...)
// ChrIns constructor (0x18B9F05): the effect controller's vtable stored at chr+0x2A0.
constexpr u64 CtlCtorRva = 0x18B9F05;
constexpr std::array<u8, 14> CtlCtorSig = {
    0x48, 0x8D, 0x05, 0x84, 0x50, 0xA7, 0x03, 0x49, 0x89, 0x85, 0xA0, 0x02, 0x00, 0x00,
};
constexpr u64 SfxCtlVtableRva = 0x532EF90;
constexpr u32 OffsetSfxCtl = 0x2A0;
// TAE event 225 SetSPRegenRatePercent (0x1A22200): `[[[chr+0x58]+0x38]+0x34] = percent`; reset
// to 100 every update, so a pause is a 0 written every update.
constexpr u64 RegenStoreRva = 0x1A22200;
constexpr std::array<u8, 15> RegenStoreSig = {
    0x48, 0x8B, 0x40, 0x58, 0x48, 0x8B, 0x40, 0x38, 0x41, 0x8A, 0x0C, 0x24, 0x88, 0x48, 0x34,
};
constexpr u32 OffsetRegenPercent = 0x34;
// ChrIns::GetDmyPolyMtx, `s32(ChrIns*, Mtx34* out, const s32* id, u32 max)`.
constexpr u64 DmyPolyRva = 0x18C3BF0;
constexpr std::array<u8, 32> DmyPolySig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC,
    0x28, 0x41, 0x89, 0xCF, 0x48, 0x89, 0xD3, 0x48, 0x89, 0x75, 0xB0, 0x4C, 0x8B, 0x35, 0xCE, 0xFF,
};
constexpr s32 RightWeaponDummy = 300; // R_Weapon's origin (the grip)
constexpr s32 LeftWeaponDummy = 340;  // L_Weapon's origin (the left hand's grip)
constexpr s32 LeftPartDummy = 20100;  // the left weapon's dummy 100 (the gun's back end)
constexpr float GeometryFarM = 3.0f;  // a weapon part not shown answers farther from the grip
// The player BehaviorModule's vt+0xB0 (slot 0x5397CC0), `bool(module, MapObj*, res, u8 soft)`:
// every hit of the hunter's attacks on the map (0x18B8730); it asks vt+0x80 (0x1A32910) for the
// wall bounce (hitType 2 rows). The whole function (37 bytes, position independent) is replayed
// after our call; the 16 patched bytes hold no branch target (its jumps land at +0x11 and +0x23).
// (An identical copy at 0x1A332E0 belongs to another class and is not touched.)
constexpr u64 MapHitRva = 0x1A332B0;
constexpr std::array<u8, 37> MapHitSig = {
    0x55, 0x48, 0x89, 0xE5, 0x83, 0xBA, 0x10, 0x02, 0x00, 0x00, 0x1D, 0x75, 0x04,
    0x31, 0xC0, 0xEB, 0x12, 0x4C, 0x8B, 0x07, 0x0F, 0xB6, 0xC1, 0x48, 0x89, 0xD6,
    0x89, 0xC2, 0x41, 0xFF, 0x90, 0x80, 0x00, 0x00, 0x00, 0x5D, 0xC3,
};
constexpr size_t MapHitPatchLen = 16;
// The attack-hit manager [0x553D740]: entries of 0x300 bytes at [mgr+0x10] + (handle >> 16) *
// 0x300 for handles up to 0x7FFFFF ([entry] == handle), heap entries linked from [mgr] through
// +0x2F0 above (index 0x80). Entry: +0x8C the bid (InvokeAttack's own refresh check), +0xA0 the
// capsule radius, +0x210 its end A now, +0x220 / +0x230 the previous positions.
constexpr u64 HitManagerRva = 0x553D740;
constexpr u32 OffsetPool = 0x10;
constexpr u32 EntrySize = 0x300;
constexpr u32 OffsetEntryBid = 0x8C;
constexpr u32 OffsetEntryRadius = 0xA0;
constexpr u32 OffsetEntryA = 0x210;
constexpr u32 OffsetEntryPrev = 0x230;
constexpr u32 OffsetHeapNext = 0x2F0;
constexpr u64 StakeEntryCopyRva = 0x185D988;
constexpr std::array<u8, 17> StakeEntryCopySig = {
    0x48, 0x8D, 0x7B, 0x54, 0xBA, 0x71, 0x01, 0x00, 0x00,
    0x4C, 0x89, 0xEE, 0xE8, 0xDF, 0x0B, 0x36, 0x01};
constexpr u64 StakeDummyStoreRva = 0x1F1439D;
constexpr std::array<u8, 19> StakeDummyStoreSig = {
    0x44, 0x89, 0x87, 0x34, 0x01, 0x00, 0x00, 0x44, 0x89, 0x8F,
    0x38, 0x01, 0x00, 0x00, 0xC5, 0xFA, 0x11, 0x47, 0x4C};
bool g_stake_geometry = false;
// ChrIns::IsMainPlayer: its lea proves the WorldChrMan global.
constexpr u64 IsMainPlayerRva = 0x18C2D00;
constexpr std::array<u8, 24> IsMainPlayerSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xFB, 0x4C, 0x8D,
    0x35, 0x67, 0xBB, 0xC7, 0x03, 0x49, 0x8B, 0x06, 0x48, 0x85, 0xC0, 0x75,
};
constexpr u64 WorldChrManRva = 0x553E878;
constexpr u32 OffsetMainPlayer = 0x60;

// ChrData (module bag +0x20): HP, stamina and its max.
constexpr u32 OffsetHp = 0xF8;
constexpr u32 OffsetStamina = 0x134;
constexpr u32 OffsetStaminaMax = 0x138;
// InvokeAttack's stamina cost (0x1A297CB, after the hit entry is made): the row's cost (r12d)
// comes off ChrData +0x134 ([[[module+8]+0x3B0]+0x20], clamped to -50 .. max) unless that ChrData's
// +0x200 bit 0x80 is set (the game's per-character no-stamina-consumption flag: the six stamina
// subtractions of the eboot all test it, then the debug flag 0x553E88A). Its bytes prove the read
// and the flag; melee_stamina_pct=0 holds the bit for our call (core/vr/melee_window.h
// SwingStamina; 1 .. 99 let the cost come off and give all but that share back: PartialSwing).
constexpr u64 InvokeStaminaRva = 0x1A297CB;
constexpr std::array<u8, 37> InvokeStaminaSig = {
    0x49, 0x8B, 0x45, 0x08, 0x48, 0x8B, 0x80, 0xB0, 0x03, 0x00, 0x00, 0x4C, 0x8B,
    0x78, 0x20, 0x41, 0x8B, 0x9F, 0x34, 0x01, 0x00, 0x00, 0x45, 0x85, 0xE4, 0x7E,
    0x44, 0x41, 0xF6, 0x87, 0x00, 0x02, 0x00, 0x00, 0x80, 0x75, 0x5C,
};
constexpr u32 OffsetDataFlags = 0x200;
// The damage result of a hit (the final-damage detour's rcx; also the map hit's).
constexpr u32 ResDamageLevel = 0x1C; // s32: the row's dmgLevel (the hit reaction), as copied
constexpr u32 ResKnockback = 0x54;   // f32: ... and its knockbackDist (m) (2026-11-29 dump)
// f32: the hit's poise damage (AtkParam atkSuperArmor, row +0x5E, or the player's weapon's; filled
// at 0x1F13945, taken off the target's super armour at 0x1A5DAA7 x res +0x250, after this detour).
constexpr u32 ResSuperArmorDamage = 0x144;
constexpr u32 ResBid = 0x38;
constexpr u32 ResAtkParam = 0x3C;
constexpr u32 ResHand = 0x44;
constexpr u32 ResBullet = 0x14C;
constexpr u32 ResHandle = 0x1F0;
constexpr u32 ResPosition = 0x180;

constexpr s64 Ms = 1'000'000;
constexpr s64 WindowMaxAgeNs = 250 * Ms; // an older publication: the presenter stopped
constexpr s64 StaleCloseNs = 150 * Ms;   // a window closed longer ago is not opened any more
constexpr s64 HitGraceNs = 120 * Ms;     // a hit this long after the end still counts (DamageStep)
// dodge_attack (fair mode): a swing begun longer than this before a dodge is its follow-through,
// which the dodge cancels as the game's own dodge does (its i-frames stay); a younger one is a
// swing into the dodge (it goes on and ends them).
constexpr s64 DodgeCarryGraceNs = 150 * Ms;
constexpr s64 StatusLogNs = 10000 * Ms;
constexpr float RightArmMin = 0.9f;
// The hit dummy belongs to the weapon in hand: this near R_Weapon (a part not shown answers more
// than 3 m away). 2 m: the transformed Bloodletter's head is 1.05-1.5 m out of the hand, its hit
// dummy past 1.5 m, so every form-B swing was refused (the 2026-10-13 run).
constexpr float DummyNearM = 2.0f;
// ... during a flick's transform clip, which may throw the new part out past its rest (the Hunter
// Axe's head reaches 1.69 m from the grip as the haft extends, then settles at 1.30 m); a part not
// shown answers more than 3 m away.
constexpr float FlickNearM = 2.5f;
// ... on a physical whip's chain (core/vr/bloodborne_whip.h), which pays out to 6 m and more.
constexpr float WhipNearM = 9.0f;
// A whip part is in the hand when its handle dummy (12120, B_Master: it never stretches) is.
constexpr s32 WhipHandleDummy = 12120;

using InvokeAttackFn = u8(PS4_SYSV_ABI*)(void* module, s32 bid, s32 type, u32 index, s32 flags);
using GetBehaviorIdFn = s32(PS4_SYSV_ABI*)(void* chr, s32 judge, s32 hand, s32 a, s32 b);
using TryThrowAllFn = s32(PS4_SYSV_ABI*)(void* throws, s32 pad_type, s32 throw_type);
using PlaySoundFn = void(PS4_SYSV_ABI*)(u64* handle, const float* pos, s32 type, s32 id);
using BladeFfxFn = void(PS4_SYSV_ABI*)(void* ctl, s32 slot, s32 ffx, const s32* base,
                                       const s32* tip);
using DmyPolyFn = s32(PS4_SYSV_ABI*)(void* chr, void* out, const s32* ids, u32 max);
struct WeaponRowOut {
    s32 id{-1};
    u32 pad0{0};
    u8* row{nullptr};
    s32 base{-1};
    u32 pad1{0};
    s32 reinforce_id{-1};
    u32 pad2{0};
    u8* reinforce{nullptr};
};
static_assert(sizeof(WeaponRowOut) == 0x28);
using WeaponRowFn = void(PS4_SYSV_ABI*)(WeaponRowOut* out, s32 weapon);
using NotifyAttackFn = void(PS4_SYSV_ABI*)(void* chr, s32 attack_type);
using ParryTimingFn = void(PS4_SYSV_ABI*)(void* chr);
using AiChrFn = u8*(PS4_SYSV_ABI*)(void* accessor);

// ---- Install state ------------------------------------------------------------------------------

u8* g_base = nullptr;
constexpr u64 BossMenuRva = BossTarget::MenuRva;
bool g_spear_boss_layout{};
bool g_installed = false; // the attack path (physical melee can run)
bool g_physical = false;  // ... and melee=physical
bool g_visceral = false;
bool g_sound = false;
bool g_trail = false;
bool g_regen = false;
bool g_free_flag = false; // InvokeAttack's no-stamina-consumption flag matched (..._pct=0)
bool g_map_hook = false;
InvokeAttackFn g_invoke = nullptr;
using HandCodeFn = s32(PS4_SYSV_ABI*)(u8* chr);
HandCodeFn g_hand_original = nullptr;
bool g_left_hand_hook = false;
std::unique_ptr<Xbyak::CodeGenerator> g_hand_code;

s32 PS4_SYSV_ABI PhysicalAttackHand(u8* chr) {
    return M::LeftAttack::Applies(chr) ? HandLeft : g_hand_original(chr);
}

// InvokeAttack -> 0x1576090 asks PlayerIns::GetAttackHand independently of the
// behavior row. Native L2 normally selects -2 through the animation/input state.
// A physical swing has neither. Override only our scoped call on this thread;
// shooting, right/dual attacks, other actors and other threads execute the original.
bool InstallLeftAttackHand(u8* module) {
    constexpr size_t Replay = 16; // whole instructions, no relative operands
    g_hand_code = std::make_unique<Xbyak::CodeGenerator>(64);
    auto& c = *g_hand_code;
    auto* original = const_cast<u8*>(c.getCurr());
    for (size_t i = 0; i < Replay; ++i) c.db(HandCodeSig[i]);
    c.jmp(Xbyak::util::ptr[Xbyak::util::rip]);
    c.dq(reinterpret_cast<u64>(module + HandCodeRva + Replay));
    c.ready();
    if (!Hook::MakeWritable(module + HandCodeRva, Replay)) return false;
    g_hand_original = reinterpret_cast<HandCodeFn>(original);
    Hook::WriteJump(module + HandCodeRva, Replay, reinterpret_cast<void*>(&PhysicalAttackHand));
    return true;
}
TryThrowAllFn g_try_throw = nullptr;
PlaySoundFn g_play_sound = nullptr;
BladeFfxFn g_blade_ffx = nullptr;
DmyPolyFn g_dmy_poly = nullptr;
WeaponRowFn g_weapon_row = nullptr; // weapon_wall_shape: the weapons' models (WeaponRowRva)
const u8* g_sound_table = nullptr;
std::unique_ptr<Xbyak::CodeGenerator> g_code;
// VR_MELEE_LOG: 1 = + the capsule's first frames of each window, 2 = + every frame of it.
int g_log = 0;
bool g_dry_run = false;   // VR_MELEE_DRYRUN: everything decided and logged, no attack (the
                          // telegraph's AI notices are still sent: they are no attack)
bool g_telegraph = false; // the AI notices matched (melee_telegraph can send them)
bool g_ai_log = false;    // VR_MELEE_AI_LOG: the AIs' side (tests; also with melee=vanilla)
bool g_ai_god = false;    // VR_MELEE_AI_GOD (tests, with the AI log): AIs near the hunter keep HP
bool g_ai_god_lives = false; // VR_MELEE_AI_GOD=2: ... and a swing's hit that would kill leaves
                             // 1 HP (the game holds HP to its maximum, so more HP cannot be given)

s64 NowNs() {
    return B::SteadyNowNs();
}

// melee_plunge's settings as the air tracker's config (core/vr/plunge.h).
VR::Melee::Plunge::Config PlungeConfig() {
    const auto& ms = VR::Melee::GetMeleeSettings();
    VR::Melee::Plunge::Config c{};
    c.enabled = ms.plunge;
    c.min_drop_m = ms.plunge_min_drop_m;
    c.damage = ms.plunge_damage;
    c.max_hold_ns = static_cast<s64>(ms.plunge_hold_s * 1e9f);
    return c;
}
// The motion signals older than this (a menu, a load: no main-player update) are no air.
constexpr s64 AirMaxAgeNs = 250 * Ms;

std::string V3(B::Vec3 v) {
    return fmt::format("({:.3f},{:.3f},{:.3f})", v.x, v.y, v.z);
}

u8* MainPlayer() {
    if (g_base == nullptr) {
        return nullptr;
    }
    u8* const world = Read<u8*>(g_base + WorldChrManRva);
    u8* const chr = Plausible(world) ? Read<u8*>(world + OffsetMainPlayer) : nullptr;
    return Plausible(chr) ? chr : nullptr;
}

u8* Module(const u8* chr, u32 offset) {
    u8* const modules = Read<u8*>(chr + L::OffsetChrModules);
    u8* const module = Plausible(modules) ? Read<u8*>(modules + offset) : nullptr;
    return Plausible(module) ? module : nullptr;
}

u8* HksState(const u8* chr) {
    u8* const ctrl = Read<u8*>(chr + L::OffsetChrCtrl);
    u8* const state = Plausible(ctrl) ? Read<u8*>(ctrl + L::OffsetActionState) : nullptr;
    return Plausible(state) ? state : nullptr;
}

bool DummyAt(u8* chr, s32 id, B::Vec3& out) {
    if (g_dmy_poly == nullptr || id < 0) {
        return false;
    }
    alignas(16) std::array<float, 8 * 12> m{};
    if (g_dmy_poly(chr, m.data(), &id, 1) < 1) {
        return false;
    }
    out = {m[3], m[7], m[11]};
    return B::IsFinite(out);
}

// The dummy's matrix (rows of [R | t]: its axes are R's columns).
bool DummyMtx(u8* chr, s32 id, std::array<float, 12>& out) {
    if (g_dmy_poly == nullptr || id < 0) {
        return false;
    }
    alignas(16) std::array<float, 8 * 12> m{};
    if (g_dmy_poly(chr, m.data(), &id, 1) < 1) {
        return false;
    }
    std::copy_n(m.begin(), 12, out.begin());
    return B::IsFinite(B::Vec3{m[3], m[7], m[11]});
}

// `p` (world) in the frame of the dummy matrix `g`, in cm.
B::Vec3 InFrameCm(const std::array<float, 12>& g, B::Vec3 p) {
    const float dx = p.x - g[3];
    const float dy = p.y - g[7];
    const float dz = p.z - g[11];
    return {(g[0] * dx + g[4] * dy + g[8] * dz) * 100.0f,
            (g[1] * dx + g[5] * dy + g[9] * dz) * 100.0f,
            (g[2] * dx + g[6] * dy + g[10] * dz) * 100.0f};
}

s32 WeaponStyle(const u8* chr) {
    u8* const equip = Read<u8*>(chr + OffsetEquip);
    return Plausible(equip, 4) ? Read<s32>(equip + OffsetEquipStyle) : -1;
}

s32 BehaviorId(u8* chr, s32 judge, s32 hand = HandRight) {
    u8* const vtable = Read<u8*>(chr);
    if (!Plausible(vtable)) {
        return -1;
    }
    u8* const fn = Read<u8*>(vtable + SlotGetBehaviorId);
    if (fn != g_base + GetBehaviorIdRva) {
        return -1;
    }
    return reinterpret_cast<GetBehaviorIdFn>(fn)(chr, judge, hand, 0, 0);
}

// The hit entry of a handle (nullptr when it is gone or is not the attack of `bid`).
u8* HitEntry(u32 handle, s32 bid) {
    u8* const mgr = Read<u8*>(g_base + HitManagerRva);
    if (!Plausible(mgr) || handle == 0xFFFFFFFFu) {
        return nullptr;
    }
    u8* entry = nullptr;
    if (handle <= 0x7FFFFF) {
        u8* const pool = Read<u8*>(mgr + OffsetPool);
        if (!Plausible(pool)) {
            return nullptr;
        }
        entry = pool + static_cast<size_t>(handle >> 16) * EntrySize;
    } else if ((handle >> 16) == 0x80) {
        u8* e = Read<u8*>(mgr);
        for (int i = 0; i < 256 && Plausible(e); ++i) {
            if (Read<u32>(e) == handle) {
                entry = e;
                break;
            }
            e = Read<u8*>(e + OffsetHeapNext);
        }
    }
    if (entry == nullptr || Read<u32>(entry) != handle ||
        Read<s32>(entry + OffsetEntryBid) != bid) {
        return nullptr;
    }
    return entry;
}

u64 Sound(s32 id, B::Vec3 pos, s32 sound_type = -1) {
    if (!g_sound || id < 0 || g_dry_run) {
        return 0;
    }
    alignas(16) std::array<float, 4> p{pos.x, pos.y, pos.z, 1.0f};
    u64 handle = 0;
    const s32 type = sound_type >= 0 ? sound_type
                     : g_sound_table != nullptr && Read<u8>(g_sound_table + 3) != 0 ? 0xA : 1;
    g_play_sound(&handle, p.data(), type, id);
    return handle;
}

// ---- The attacks of our windows (the pose tick writes, the damage and map hooks read) ----------

struct Attack {
    s32 weapon_variation{-1};
    bool form_b{false};
    M::MoveKind kind{M::MoveKind::Light};
    M::SwingStreak streak{};
    u32 serial{0};
    s32 bid{-1};
    u32 handle{0xFFFFFFFFu};
    const M::MoveRow* row{nullptr};
    const M::MoveRow* light{nullptr}; // the form's light row (a heavy window judged light)
    bool verdict_light{false};        // a heavy window the classifier judged light (the
                                      // classifier's verdict alone; in the hit hook's own copy
                                      // also a hit that landed before it without the force)
    bool verdict_known{false};        // ... or heavy: judged at all (else a hit asks M::HitIsLight)
    float heavy_speed{0.0f};          // m/s, the hand speed its weapon's heavy takes (0: no rule)
    float force_peak{0.0f};           // m/s, the hand's peak in its stroke so far (asked of that)
    bool armed{false};                // the right trigger chose its kind (M::HitIsLight)
    bool strong_contact{false};       // a strong contact, including one still being processed
    bool hit_light{false};            // its latest hit landed before the verdict without the
                                      // force: a light's (HitInfoOf: that hit's push, sever, kill)
    s32 cost{0};                      // the stamina it took
    M::SwingStamina stamina_rule{};    // frozen for this attack, including refreshes
    int light_stamina_pct{};
    float light_pause_s{};
    float since_counted_s{10.0f};
    s64 created_ns{0};
    s64 window_open_ns{}; // One physical stroke can open attacks on both sides of a transform.
    s64 ended_ns{0}; // 0 while alive
    u32 hits{0};
    u32 walls{0};
    s64 last_wall_ns{0};
    float damage{0.0f}; // dealt so far
    float tip{0.0f};    // the blade tip's speed the pose tick last saw (m/s)
    float hand_peak{-1.0f}; // its window's peak hand speed (m/s; -1 unknown): the bonus's arm
    float tip_peak{0.0f};   // its window's peak blade-tip speed (m/s; 0 unknown)
    float arc_peak{0.0f};   // rad: the widest its stroke swept (0 unknown)
    bool hand_tracking_lost{};
    bool transform{false}; // the game's transform attack of a flick (core/vr/melee_moves.h)
    bool saw{false};       // native grinding attack: no swing-speed or cadence scaling
    bool sense_saw_contact{false}; // this paid Whirligig pulse requested contact haptics
    bool grind{false};     // ... Logarius' Wheel's while it spins (WheelGrindTick): it pushes
    bool powered{false};   // released Stake Driver charge: no swing-speed scaling
    bool flick{false};     // opened by a flick (FlickOpen): outside the combo budget
    bool two_handed{false}; // latched for the attack, even when the bonus is disabled
    float two_hand{1.0f};  // a two-handed swing's factor (MeleeWindow::two_hand; 1 = one-handed)
    float support_damage{1.0f}; // frozen when the attack starts; all its hits use the same penalty
    s64 spear_charge{};
    s64 chikage_coat{};
    bool chikage_draw{false}; // the Chikage's quick draw (chikage.h g_draw_hit_ns)
    bool ludwig_scrape{false}; // the paid scrape heavy, frozen when the attack opens
    bool blood_blast{false};  // the Bloodletter's blast (blood_blast.h): no speed scale, no x0.90
    float damage_scale{1.0f};   // ... the window's (split blades, honed: MeleeWindow::damage_scale)
    // A row of ours over the game's row it opens (core/vr/bowblade_moves.h DamageScale: the
    // Bowblade's charged swing 170 / 130, its arrow 60 / 100); 1 for the game's own rows.
    float row_scale{1.0f};
    // Opened while the hunter fell (melee_plunge, core/vr/plunge.h): held to the landing; its
    // fall's depth so far (the pose tick raises it) sets the plunge's damage.
    bool plunge{false};
    float drop_m{0.0f};
    // A whip form's own light / heavy / charged attack (not a transform attack on the chain): the
    // whip (core/vr/whip_moves.h WhipRecover, the game's pace of its moves; -1: not one), paced
    // from its lash, `created_ns` (its attack waits for the chain's tip to come up to speed, so a
    // stroke, a spin's revolution and a crack count alike; not the window's opening, which comes
    // 50 .. 250 ms before a stroke's lash); `pace` its share of a full hit, set by its first hit
    // that dealt damage (< 0: none yet; vr.ini whip_pace, core/vr/whip_damage.h).
    s32 whip_variation{-1};
    float pace{-1.0f};
    bool contact_hold{false};
};

std::mutex g_attack_mutex;

// The lit Boom Hammer's explosion (core/vr/boom_blast.h): armed by the first thing a lit heavy or
// charged swing hits (the damage and map hooks), let off by the next pose tick (the clips' FFX
// and sounds; the charged blast row kept alive on BoomBlastSlot for BlastNs). One per swing.
constexpr u32 BoomBlastSlot = 3; // the game's TAE uses 0-2, the left hand 4-5, the right 6-7
struct BoomBlastState {
    u32 serial{0};       // the swing that exploded
    bool pending{false}; // to let off at the next pose tick
    VR::BoomBlast::Blast blast{};
    s32 blast_bid{-1};
    B::Vec3 at{};       // the hit's contact (the sounds)
    const char* what{""};
    s64 hit_ns{0};
    s64 until_ns{0};    // the blast row kept alive until then (0: none)
};
BoomBlastState g_boom; // (g_attack_mutex)

std::array<Attack, 4> g_attacks{}; // the newest four (a ring)
u32 g_attack_next = 0;
// The whip forms' damage pace (vr.ini whip_pace): one meter, every whip window that hurt.
VR::Whip::PaceMeter g_whip_pace; // (g_attack_mutex)
M::WeakSwingChain g_right_weak; // same lock as the attack's hit count

Attack* FindAttack(s32 bid, u32 handle, s64 now) {
    // handle 0 (a whip's capsules 1-3, which come with other handles): the newest such attack (two
    // quick lashes share the row: the live one, not the one in its grace after the end).
    Attack* best = nullptr;
    for (Attack& a : g_attacks) {
        if (a.serial != 0 && a.bid == bid && (handle == 0 || a.handle == handle) &&
            (a.ended_ns == 0 || now - a.ended_ns <= HitGraceNs)) {
            if (handle != 0) {
                return &a;
            }
            if (best == nullptr || a.created_ns > best->created_ns) {
                best = &a;
            }
        }
    }
    return best;
}

// The first contact of a lit Boom Hammer heavy or charged swing (`a`, a copy; an enemy, or a wall
// or the ground: `what`) arms its explosion (core/vr/boom_blast.h); any other swing, or a swing
// that already exploded, nothing. Takes g_attack_mutex.
void ArmBoomBlast(const Attack& a, B::Vec3 at, const char* what, s64 now) {
    if (a.row == nullptr) {
        return;
    }
    const VR::BoomBlast::Blast blast = VR::BoomBlast::Of(
        a.weapon_variation, a.form_b, a.row->judge, a.verdict_light, a.transform);
    if (!blast.Valid()) {
        return;
    }
    std::scoped_lock lock{g_attack_mutex};
    if (g_boom.serial == a.serial) {
        return;
    }
    g_boom = {};
    g_boom.serial = a.serial;
    g_boom.pending = true;
    g_boom.blast = blast;
    g_boom.blast_bid = VR::BoomBlast::BlastBid(a.bid, a.row->judge, blast.blast_judge);
    g_boom.at = at;
    g_boom.what = what;
    g_boom.hit_ns = now;
}

// The charged blast row's (BoomBlastSlot): its hits and wall touches, while it lives and shortly
// after (the game's hit step runs after the pose tick that refreshed it). Holding g_attack_mutex.
bool BoomBlastBidLocked(s32 bid, s64 now) {
    return bid >= 0 && bid == g_boom.blast_bid && g_boom.until_ns != 0 &&
           now <= g_boom.until_ns + 250'000'000;
}

// The blade's bite (the damage / map hooks write, SolveBody reads).
std::atomic<s64> g_bite_ns{0};
std::atomic<float> g_bite_hold{0.0f};
std::atomic<bool> g_bite_wall{false};

// The visceral check of a new window (site A writes, the pose tick reads).
std::atomic<u32> g_visceral_checked{0};
// Physical viscerals (visceral_thrust=1, core/vr/visceral_thrust.h): while a visceral is open and
// a swing cannot start it, a new window waits up to this many game frames for the presenter's
// thrust verdict before its attack is created (site A writes, the pose tick reads).
std::atomic<bool> g_thrust_wait{false};
constexpr u32 ThrustWaitFrames = 8;
// Published by site A for the pose tick: bounded native retries still own this attack.
VR::SeqLock<M::Thrust::RetryHold> g_thrust_retry_hold;
M::Thrust::ReachClaim g_reach_claim;

// Statistics (the 10 s line).
struct Stats {
    std::atomic<u64> windows{0};
    std::atomic<u64> created{0};
    std::atomic<u64> failed{0};
    std::atomic<u64> denied{0};
    std::atomic<u64> aborted{0};
    std::atomic<u64> refunds{0};
    std::atomic<u64> hits{0};
    std::atomic<u64> walls{0};
    std::atomic<u64> viscerals{0};
    std::atomic<u64> telegraphs{0};
    std::atomic<u64> unpaid{0}; // windows the combo budget could not pay (no attack)
    std::atomic<u64> buffered{0}; // swings held for the game's attack window (swing_buffer_ms)
    std::atomic<u64> buffer_opened{0}; // ... whose attack then opened
};
Stats g_stats{};

// ---- The pose tick ------------------------------------------------------------------------------

// A flick mid-swing (core/vr/melee_window.h FlickJoins): the window whose stroke a transform
// joined, and where its hand-off from the old form's attack to the transform attack stands.
enum class FlickPhase : u8 {
    Old,  // the old form's attack (if any) serves the window until the switch is handed over
    Gap,  // that attack ended (the old part goes): waiting for the new form in the hand
    Live, // the transform attack (or the new form's own row) serves the rest of the window
    Done, // nothing more for this window (it ended, or the transform stopped before its switch)
};

struct FlickStroke {
    u32 window{0};
    u32 run{0};    // the transform run
    u32 serial{0}; // its squeeze
    bool to_b{false};
    s32 style{-1}; // the form it switches to
    FlickPhase phase{FlickPhase::Done};
    u32 waited{0}; // updates the new form's hit dummy was not in the hand yet
    u32 old_hits{0};
    s64 old_created_ns{0};
    s64 gap_ns{0};
};

struct TickState {
    const u8* chr{nullptr};
    s64 last_ns{0};
    u32 updates{0};
    // The weapon (every few updates).
    s32 variation{-1};
    const M::WeaponMoves* moves{nullptr};
    s32 style{-1};
    s32 style_prev{-1};
    u32 style_stable{0}; // updates the style has kept its value
    bool form_b{false};
    const char* weapon_why{"not read yet"};
    // The window being served.
    M::LatchState latch{};
    u32 visceral_held_serial{0};
    Attack cur{};         // its attack (a copy of the ring's)
    bool cur_live{false}; // created and not finalized
    u16 lashes_paid{0};   // the carried lashes `cur` paid for (WhipLashStamina)
    // The combo budget could not pay the window (Combat::MeleeWindow::unpaid): no attack, its
    // whoosh and trail only (cur holds its row), until it ends, the presenter pays at its commit
    // or a flick's transform attack takes the stroke over.
    bool unpaid_live{false};
    u32 cur_frames{0};
    bool whoosh_done{false};
    VR::Chikage::PendingWave chikage_wave{};
    s32 whoosh{-1}; // the weapon's own swing sound and blade trail (core/vr/melee_moves.h)
    s32 trail_ffx{TrailFfx};
    s32 trail_base{-1};
    s32 trail_tip{-1};
    bool trail_checked{false}; // the trail's dummies were found (or replaced by the defaults)
    B::Vec3 last_a{};
    float regen_left{0.0f};         // a whip lash's pause
    M::SwingRegenPause regen_r{};   // the right hand's swing's (given back with an aborted swing)
    M::SwingRegenPause regen_l{};   // the left hand's
    FlickStroke flick{};
    // Logs.
    s32 logged_variation{-2};
    s32 geo_variation{-2}; // the blade geometry logged for (VR_MELEE_LOG)
    s32 geo_style{-2};
    bool logged_form_b{false};
    bool logged_ok{false};
    bool first_logged{false};
    s64 last_stats_ns{0};
    const char* last_deny{nullptr};
    // Attacks through dodges (dodge_attack): this update's kept dodge takes swings (MeleeBody::
    // dodge_attack) and the last window whose attack ended a dodge's i-frames.
    bool dodge_now{false};
    s32 dodge_clip{-1};
    u32 cut_serial{0};
    u32 dodge_cancel{0}; // the swing in its follow-through as this dodge began: the dodge ends it
    // The swing buffer (swing_buffer_ms): the window held for the game's attack window.
    M::SwingBuffer buffer{};
    u32 buffer_logged{0};
    // The two-handed form's blade in R_Weapon's frame (MeleeStatus::blade_tip), measured once
    // per settled form.
    struct TwoHandGeometry {
        s32 variation{-1};
        s32 style{-1};
        bool valid{false};
        B::Vec3 tip{};
        float strike_near{0.0f};
    } two_hand_geo{};
    // The blade's ends at the last pose tick (TrackBlade), and the weapon they were read for.
    s64 blade_ns{0};
    B::Vec3 blade_base{}, blade_tip{};
    // Visual motion stays independent of the combat blade history.
    B::Vec3 moon_axis{};
    float moon_yaw{};
    s64 moon_ns{};
    bool moon_equipped{};
    s64 moon_burst_from{};
    u32 moon_burst_map{};
    B::Vec3 spear_grip{}; // sampled with blade_ns; a wrist turn can move the capsule base
    float blade_yaw{0.0f}; // the play space's heading then
    s32 blade_variation{-1};
    s32 blade_style{-1};
    // The plunge (melee_plunge): the hunter in the air, from the motion signals.
    VR::Melee::Plunge::Tracker air{};
    // Simon's Bowblade's bow form (vr.ini bow): the hand its bow hangs on (-1: not the bow).
    s8 bow_hand{-1};
    s8 bow_part{-1};
    s8 bow_arrow_part{-1}; // its part on the string hand (the game's arrow: hidden, vr.ini bow)
    bool bow_arrow_logged{false};
    std::string bow_parts{"?"}; // (logs)
};
TickState g_tick{};
struct BowStringRig {
    const u8* node{};
    const u8* skeleton{};
    s32 count{};
    s32 bone{-1};
};
BowStringRig g_bow_string_rig{}; // body/pose thread, resolved by MeleeBowGeometry
struct BowStringRequest {
    BowStringRig rig{};
    B::Vec3 target{};
    s64 ns{};
};
SeqLock<BowStringRequest> g_bow_string_request;

// Two pose ticks further apart than this give no blade velocity ...
constexpr s64 BladeTickMaxNs = 100 * Ms;
// ... nor two with the play space turned more than this between them (a snap turn; a smooth turn
// at the default 120 degrees a second is 2 to 4 degrees an update).
constexpr float BladeTurnRad = 8.0f * 3.14159265f / 180.0f;

// The right weapon's blade every pose tick (melee_kill_ragdoll: the kill ragdoll's push, read by
// the damage step through MeleeHitInfoOf): its two ends and their velocities from this tick and the
// one before. Under g_attack_mutex.
struct BladeTrack {
    bool valid{false};
    B::Vec3 base{}, tip{};
    B::Vec3 base_vel{}, tip_vel{};
    s64 ns{0};
};
BladeTrack g_blade{};
struct SpearStroke {
    s64 charge{}, sample{};
    B::Vec3 tip{};
    u32 space{};
};
SpearStroke g_spear_stroke{}; // under g_attack_mutex, like g_blade
// The last pose update's body: the arm the hunter's own and swings not held back (SpearTick's
// first two refusals), for the hit (TrySpearHit, the damage thread).
std::atomic<bool> g_spear_arm_ok{false};
RifleSpear::HandMotion g_spear_motion{}; // player pose thread only
// The right weapon's blade from its grip, at the last pose tick (MeleeBladeReach).
struct BladeReach {
    bool valid{false};
    float base{0.0f};
    float tip{0.0f};
};
BladeReach g_blade_reach{};
struct PartBlade {
    s32 key{-1};
    bool seen{false};
    s32 logged{-1};
    B::Vec3 base{};
    B::Vec3 tip{};
};
std::array<PartBlade, 2> g_part_blade{};

// A live attack during a kept dodge (dodge_attack): the dodge's invulnerability ends with it
// (dodge_attack_iframes=0; core/vr/bloodborne_iframes.h), once per window.
void DodgeAttackCut(TickState& t, u32 serial, const char* how) {
    if (!t.dodge_now || t.cut_serial == serial) {
        return;
    }
    t.cut_serial = serial;
    LOG_INFO(Core, "VR melee: #{} swing {} during the dodge (clip {}): it goes on, the attack lands",
             serial, how, t.dodge_clip);
    IframesAttackCut("swing", serial);
}

float StepSeconds(TickState& t, s64 now) {
    const float dt =
        t.last_ns != 0 ? std::clamp(static_cast<float>(now - t.last_ns) * 1e-9f, 0.0f, 0.1f) : 0.0f;
    t.last_ns = now;
    return dt;
}

// The right weapon's parts on the ChrAsm (model slots 11-14, WeaponPart vtable 0x539D100; a part
// attached to a body dummy has +0x138 = 2 and the dummy at +0x13C): the hand the Bowblade's bow
// hangs on in its bow form, 0 left (dummies 340-359) or 1 right (300-339). Neither found: the left
// (the game's bow form holds the bow in the left hand), logged.
constexpr s32 BowbladeVariation = 3200;
constexpr s32 StakeDriverVariation = 1100;
constexpr s32 BeastCutterVariation = 2400;
constexpr u32 OffsetChrAsm = 0x4D0;
constexpr u32 OffsetAsmParts = 0x28;
constexpr s32 RightPartSlot = 11;
constexpr u64 WeaponPartVtableRva = 0x539D100;
constexpr u32 OffsetPartMode = 0x138;
constexpr u32 OffsetPartDummy = 0x13C;

s8 BowHandOf(u8* chr, TickState& t) {
    u8* const parts = Read<u8*>(chr + OffsetChrAsm);
    s32 left = -1;
    s32 right = -1;
    s8 left_part = -1;
    s8 right_part = -1;
    std::string seen;
    if (Plausible(parts)) {
        for (s32 i = 0; i < 4; ++i) {
            u8* const part = Read<u8*>(parts + OffsetAsmParts + 8 * (RightPartSlot + i));
            if (!Plausible(part) || Read<u8*>(part) != g_base + WeaponPartVtableRva ||
                Read<s32>(part + OffsetPartMode) != 2) {
                continue;
            }
            const s32 dummy = Read<s32>(part + OffsetPartDummy);
            seen += fmt::format(" {}:dmy{}", i, dummy);
            if (dummy >= 340 && dummy <= 359) {
                left = dummy;
                left_part = static_cast<s8>(i);
            } else if (dummy >= 300 && dummy <= 339) {
                right = dummy;
                right_part = static_cast<s8>(i);
            }
        }
    }
    const s8 hand = left >= 0 ? 0 : right >= 0 ? 1 : 0;
    // The other hand's part: the game's own arrow (the string hand's).
    t.bow_part = hand == 0 ? left_part : right_part;
    const s8 arrow_part = hand == 0 ? right_part : left_part;
    if (arrow_part >= 0) {
        t.bow_arrow_part = arrow_part;
    }
    if (hand != t.bow_hand || seen != t.bow_parts) {
        t.bow_parts = seen;
        LOG_INFO(Core, "VR bow: the Bowblade's bow form: the bow hangs on the {} hand ({}), the {} "
                       "hand draws (parts{}){}",
                 hand == 0 ? "left" : "right",
                 left >= 0    ? fmt::format("dummy {}", left)
                 : right >= 0 ? fmt::format("dummy {}", right)
                              : std::string{"no hand dummy found: assumed"},
                 hand == 0 ? "right" : "left", seen.empty() ? " none" : seen,
                 t.bow_arrow_part >= 0
                     ? fmt::format(", the game's arrow on it: part {}", t.bow_arrow_part)
                     : std::string{", no part on it"});
    }
    return hand;
}

// stake_blast (core/vr/trick_weapons.h): the Stake Driver's transformed charged R2, its blast,
// is left out of the generated table. When the game's row for it is an attack (refType 0), the
// charged swing opens it: the heavy row's capsule with that judge. A bullet row is fired by the
// gun module instead (BladeShotTick). Looked up once; the log says which.
const M::WeaponMoves* StakeMovesFor(s32 variation, const M::WeaponMoves* moves) {
    namespace T = VR::Tricks;
    static M::WeaponMoves stake{};
    static T::StakeAttackLookup lookup;
    static s32 cached_judge = 0;
    if (variation != StakeDriverVariation || moves == nullptr || moves->rows[5].Valid() ||
        !moves->rows[4].Valid() || !T::GetTrickSettings().stake_blast || !g_stake_geometry) {
        return moves;
    }
    const s32 judge = lookup.Resolve([&](s32 j) {
        return GunBehaviorRefType(100000000 + variation * 1000 + j);
    });
    if (judge == 0) {
        return moves; // Live params unavailable: retry later, without log spam.
    }
    if (cached_judge != judge) {
        cached_judge = judge;
        if (judge > 0) {
            stake = *moves;
            stake.rows[5] = moves->rows[4];
            stake.rows[5].judge = static_cast<s16>(judge);
            stake.rows[5].charge = true;
            if (judge == 930) {
                // Retail native blast metadata; its body-relative sphere is relocated per
                // attack instance, never by changing the shared parameter table.
                stake.rows[5].stamina = 150;
                stake.rows[5].mv = 355;
                stake.rows[5].radius = 1.0f;
                stake.rows[5].dmy1 = 11206;
                stake.rows[5].dmy2 = -1;
            }
        }
        LOG_INFO(Core, "VR melee: the Stake Driver's transformed charged R2: {}",
                 judge > 0 ? fmt::format("the charged swing opens judge {}", judge)
                           : std::string{"no attack row (a bullet is the gun module's)"});
    }
    return judge > 0 ? &stake : moves;
}

// The bare right fist (2026-10-16, the tester: a swing with the empty hand played the game's punch
// animation; it should hit as the weapons do, with no animation). Its rows are left out of the
// generated table (gen_judges.py keeps only parts a right-hand weapon dummy holds; the fist's hit
// is the hand's own dummy 10100), so a bare hand had no physical moves and its swing pressed R1.
// The game's own light / heavy / charged rows of the fist (judges 0 / 150 / 170, BehaviorParam_PC
// and AtkParam_Pc of 1.09; game-derived like core/vr/melee_moves.h, for the same runtime
// extraction before the source release), used only while the game has them as attacks.
const M::WeaponMoves* FistMovesFor(s32 variation, const M::WeaponMoves* moves) {
    namespace T = VR::Tricks;
    static constexpr M::WeaponMoves fists{
        T::FistVariation,
        "Bare fist",
        {{{0, 15, 100, 10100, -1, 0.400f, 0.060f, false, -1, -1, -1, -1, 0.0f, 0.0f},
          {150, 30, 125, 10100, -1, 0.400f, 0.090f, false, -1, -1, -1, -1, 0.0f, 0.0f},
          {170, 45, 145, 10100, -1, 0.400f, 0.120f, true, -1, -1, -1, -1, 0.0f, 0.0f},
          {},
          {},
          {}}}};
    static s32 checked = 0; // 0 not looked up yet, 1 the game has them, -1 not
    static u32 retry = 0;
    if (moves != nullptr || variation != T::FistVariation) {
        return moves;
    }
    // Until the game answers for all three (its param table not up yet reads "no row": asked
    // again every 60 updates, the swing the game's R1 meanwhile).
    if (checked == 0 && retry++ % 60 == 0) {
        std::string kinds;
        bool all = true;
        bool known = true;
        for (std::size_t i = 0; i < 3; ++i) {
            const s32 judge = fists.rows[i].judge;
            const s32 kind = GunBehaviorRefType(100000000 + variation * 1000 + judge);
            kinds += fmt::format(" {}: {}", judge,
                                 kind < 0 ? "no row" : kind == 0 ? "an attack" : "not an attack");
            all = all && kind == 0;
            known = known && kind >= 0;
        }
        if (!known) {
            return moves;
        }
        checked = all ? 1 : -1;
        LOG_INFO(Core, "VR melee: the bare right fist's rows:{} -> {}", kinds,
                 all ? "a swing punches (physical, no animation)"
                     : "left to the game's R1 (a row is not an attack)");
    }
    return checked > 0 ? &fists : moves;
}

// A dismembering right-hand weapon (either form) as last told to dismemberment
// (SeverWeaponEquipped). Kept apart from the tick's own weapon: a new hunter object resets that,
// and the change must still be told (the review, 2026-11-13: it stayed "on" after a load into
// another weapon). Game thread only.
bool g_sever_weapon_signalled = false;

void ReadWeapon(u8* chr, TickState& t) {
    const s32 bid0 = BehaviorId(chr, 0);
    const s32 variation_before = t.variation;
    t.variation =
        bid0 >= 100000000 && bid0 < 200000000 && bid0 % 1000 == 0 ? (bid0 - 100000000) / 1000 : -1;
    t.moves = t.variation >= 0 ? M::FindMoves(t.variation) : nullptr;
    // whip=physical: a whip form's rows on its simulated chain (core/vr/bloodborne_whip.h).
    t.moves = WhipMovesFor(t.variation, t.moves);
    t.moves = StakeMovesFor(t.variation, t.moves);
    t.moves = FistMovesFor(t.variation, t.moves);
    if (t.variation == 101 && t.moves != nullptr && g_stake_geometry) {
        static const M::WeaponMoves punches = M::WithKosPunchRows(*t.moves);
        t.moves = &punches;
    }
    if (t.variation == BowbladeVariation && t.moves != nullptr) {
        // Simon's Bowblade's own moves (core/vr/bowblade_moves.h): the sword's charged swing, and
        // with the physical bow the arrow's stab (its hit moved onto the arrow per attack).
        static const M::WeaponMoves with_arrow = M::Bowblade::WithOwnMoves(*t.moves, true);
        static const M::WeaponMoves sword_only = M::Bowblade::WithOwnMoves(*t.moves, false);
        t.moves = g_stake_geometry && VR::Bow::GetBowSettings().enabled ? &with_arrow : &sword_only;
    }
    t.style = WeaponStyle(chr);
    if (t.style == t.style_prev && t.variation == variation_before) {
        ++t.style_stable;
    } else {
        t.style_stable = 0;
        t.style_prev = t.style;
    }
    t.form_b = VR::Tricks::PhysicalMeleeFormB(t.variation, t.style);
    // Awake with a dismembering weapon in the hand (the claw, the Burial Blade, the Chikage, the
    // Hunter Axe, Holy Moonlight Sword), in either form (sever_policy.h CanWake).
    if (const bool eligible = VR::Sever::CanWake(t.variation) &&
                              (t.variation != Moonlight::Variation || g_physical);
        eligible != g_sever_weapon_signalled) {
        g_sever_weapon_signalled = eligible;
        VR::Bloodborne::SeverWeaponEquipped(eligible);
    }
    // Simon's Bowblade's bow form (vr.ini bow, core/vr/bow.h): the hand its bow hangs on.
    t.bow_hand = t.variation == BowbladeVariation && t.form_b ? BowHandOf(chr, t) : -1;
    if (t.bow_hand < 0) {
        t.bow_arrow_part = -1;
        t.bow_arrow_logged = false;
    }
    if (t.variation < 0) {
        t.weapon_why = "no right weapon row";
    } else if (t.moves == nullptr) {
        t.weapon_why = "no physical moves for this weapon";
    } else if (t.style == 2) {
        t.weapon_why = "the left weapon held two-handed";
    } else if (t.style < 0 || t.style > 5) {
        t.weapon_why = "unknown weapon style";
    } else if (M::ChooseMove(*t.moves, t.form_b, M::MoveKind::Light).row == nullptr) {
        t.weapon_why = t.form_b ? "no physical moves in form B" : "no physical moves in form A";
    } else {
        t.weapon_why = nullptr;
    }
}

// The live dmy1 -> dmy2 distance of a row (0: a sphere row; -1: a dummy not found).
float SpanNow(u8* chr, const M::MoveRow& r) {
    if (r.dmy2 < 0) {
        return 0.0f;
    }
    B::Vec3 a{};
    B::Vec3 b{};
    return DummyAt(chr, r.dmy1, a) && DummyAt(chr, r.dmy2, b) ? B::Length(a - b) : -1.0f;
}

// The capsule radius a physical swing gives the row (core/vr/melee_window.h SwingRadius:
// melee_radius_scale, the floor, the blade fit while the part has the model's shape).
float RowRadius(u8* chr, const M::MoveRow& r, bool* fitted = nullptr) {
    const auto& ms = VR::Melee::GetMeleeSettings();
    M::RadiusConfig c{};
    c.scale = ms.radius_scale;
    c.fit = ms.radius_fit;
    c.margin = ms.radius_margin_cm * 0.01f;
    const float span_now = SpanNow(chr, r);
    const float out = M::SwingRadius(r.radius, r.blade, r.span, span_now, c);
    if (fitted != nullptr) {
        M::RadiusConfig nofit = c;
        nofit.fit = false;
        *fitted = out < M::SwingRadius(r.radius, r.blade, r.span, span_now, nofit) - 1e-4f;
    }
    return out;
}

// VR_MELEE_LOG: where the hit capsules sit on the weapon in hand, once per weapon and form (when
// the form has settled): every dummy of the right weapon's parts (groups 10-13) in the grip's
// frame (cm, R_Weapon 300's axes) and its distance from the grip, the hand each part is in (its
// nearest dummy to the right grip 300 or the left 340), the left weapon's distance from the left
// hand (the gun in the hand or holstered), and for each move of this form (and the flick's
// transform attack into it) the capsule its row asks for: dmy1 -> dmy2 in the grip's frame, the
// radius as scaled, how far from the grip it reaches against the part's farthest dummy.
void LogBladeGeometry(u8* chr, const TickState& t) {
    std::array<float, 12> g{};
    if (t.moves == nullptr || !DummyMtx(chr, RightWeaponDummy, g)) {
        return;
    }
    const B::Vec3 grip{g[3], g[7], g[11]};
    B::Vec3 left{};
    const bool have_left = DummyAt(chr, LeftWeaponDummy, left);
    static constexpr std::array<s32, 22> Suffixes = {100, 101, 102, 103, 104, 105, 106, 110,
                                                     111, 112, 113, 120, 121, 122, 123, 130,
                                                     131, 132, 133, 140, 141, 142};
    std::array<float, 4> tip_cm{-1.0f, -1.0f, -1.0f, -1.0f};
    std::array<bool, 4> part_left{};
    std::string parts;
    for (s32 group = 10; group <= 13; ++group) {
        std::string list;
        float near_r = 1e9f;
        float near_l = 1e9f;
        for (const s32 s : Suffixes) {
            const s32 id = group * 1000 + s;
            B::Vec3 p{};
            if (!DummyAt(chr, id, p) || B::Length(p - grip) > GeometryFarM) {
                continue;
            }
            const B::Vec3 l = InFrameCm(g, p);
            const float d = B::Length(p - grip) * 100.0f;
            tip_cm[group - 10] = std::max(tip_cm[group - 10], d);
            near_r = std::min(near_r, d);
            if (have_left) {
                near_l = std::min(near_l, B::Length(p - left) * 100.0f);
            }
            list += fmt::format(" {}:({:.0f},{:.0f},{:.0f}){:.0f}", id, l.x, l.y, l.z, d);
        }
        part_left[group - 10] = have_left && near_l < near_r;
        if (!list.empty()) {
            parts += fmt::format(" | part {} in the {} hand ({:.0f} cm from the right grip, {:.0f} "
                                 "from the left):{}",
                                 group, have_left && near_l < near_r ? "LEFT" : "right", near_r,
                                 have_left ? near_l : -1.0f, list);
        }
    }
    const auto capsule = [&](const char* what, const M::MoveRow& r) {
        B::Vec3 a{};
        B::Vec3 b{};
        const bool ha = DummyAt(chr, r.dmy1, a) && B::Length(a - grip) <= GeometryFarM;
        const bool hb = r.dmy2 >= 0 && DummyAt(chr, r.dmy2, b) && B::Length(b - grip) <= GeometryFarM;
        if (!ha) {
            return fmt::format(" | {} judge {}: dmy {} NOT on a part shown", what, r.judge, r.dmy1);
        }
        bool fitted = false;
        const float rad = RowRadius(chr, r, &fitted);
        const float span_now = SpanNow(chr, r);
        const float end_cm =
            std::max(B::Length(a - grip), hb ? B::Length(b - grip) : 0.0f) * 100.0f;
        const s32 group = r.Group();
        const float tip = group >= 10 && group <= 13 ? tip_cm[group - 10] : -1.0f;
        const bool on_left = group >= 10 && group <= 13 && part_left[group - 10];
        const B::Vec3 la = InFrameCm(g, a);
        const B::Vec3 lb = hb ? InFrameCm(g, b) : la;
        return fmt::format(" | {} judge {}: {}{} {} ({:.0f},{:.0f},{:.0f}) -> ({:.0f},{:.0f},{:.0f}) "
                           "radius {:.0f} cm (row {:.0f}, the blade {:.0f} cm off its axis, span "
                           "{:.0f} cm, the model's {:.0f}{}): reaches {:.0f} cm from the grip, the "
                           "part's farthest dummy {:.0f} cm{}",
                           what, r.judge, r.dmy1, hb ? fmt::format("-{}", r.dmy2) : std::string{},
                           hb ? "capsule" : "sphere", la.x, la.y, la.z, lb.x, lb.y, lb.z,
                           rad * 100.0f, r.radius * 100.0f, r.blade * 100.0f, span_now * 100.0f,
                           r.span * 100.0f, fitted ? ": fitted" : "", end_cm + rad * 100.0f, tip,
                           on_left ? " ON THE LEFT HAND'S PART" : "");
    };
    std::string rows;
    const std::size_t base = t.form_b ? 3 : 0;
    static constexpr std::array<const char*, 3> Kinds = {"light", "heavy", "charged"};
    for (std::size_t k = 0; k < 3; ++k) {
        const M::MoveRow& r = t.moves->rows[base + k];
        rows += r.Valid() ? capsule(Kinds[k], r) : fmt::format(" | {} -", Kinds[k]);
    }
    if (const M::MoveRow* tr = M::FindTransformMove(t.variation, t.form_b); tr != nullptr) {
        rows += capsule(t.form_b ? "transform attack A->B" : "transform attack B->A", *tr);
    }
    std::string gun = " | no left weapon dummy";
    if (B::Vec3 p{}; have_left && DummyAt(chr, LeftPartDummy, p)) {
        gun = fmt::format(" | the left weapon ({}) {:.0f} cm from the left hand", LeftPartDummy,
                          B::Length(p - left) * 100.0f);
    }
    LOG_INFO(Core, "VR melee: blade {} form {} (style {}){}{}{}", t.moves->name,
             t.form_b ? "B" : "A", t.style, rows, gun, parts);
}

// A weapon part's skeleton as posed now (the layout MeleeBowGeometry reads): each bone's name,
// parent and model-space transform. False (and `why`) when the part has no readable pose.
bool ReadPartPose(const u8* part, std::vector<VR::WeaponMesh::LiveBone>& out,
                  std::vector<s16>* parents_out, const char*& why) {
    out.clear();
    if (!Plausible(part) || Read<const u8*>(part) != g_base + WeaponPartVtableRva) {
        why = "no part";
        return false;
    }
    const auto* anim = Read<const u8*>(part + 0x158);
    const auto* state = Plausible(anim) ? Read<const u8*>(anim) : nullptr;
    const auto* player = Plausible(state) ? Read<const u8*>(state) : nullptr;
    const auto* node = Plausible(player) ? Read<const u8*>(player + 0x20) : nullptr;
    if (!Plausible(node)) {
        why = "no pose";
        return false;
    }
    const auto* pose = node + 0x38;
    const auto* skel = Read<const u8*>(pose);
    if (!Plausible(skel)) {
        why = "no skeleton";
        return false;
    }
    const int count = Read<s32>(skel + 0x30);
    const auto* names = Read<const u8*>(skel + 0x28);
    const auto* parents = Read<const s16*>(skel + 0x18);
    const auto* locals = Read<const B::HkQsTransform*>(pose + 0x08);
    if (count < 1 || count > 256 || Read<s32>(pose + 0x10) != count ||
        Read<s32>(skel + 0x20) != count || !Plausible(names) ||
        !Plausible(reinterpret_cast<const u8*>(parents), 2) ||
        !Plausible(reinterpret_cast<const u8*>(locals), 16)) {
        why = "bad pose";
        return false;
    }
    std::vector<B::QsTransform> model(static_cast<size_t>(count));
    out.resize(static_cast<size_t>(count));
    if (parents_out != nullptr) {
        parents_out->resize(static_cast<size_t>(count));
    }
    for (int i = 0; i < count; ++i) {
        const int parent = parents[i];
        if (parent < -1 || parent >= i) {
            why = "bad parents";
            out.clear();
            return false;
        }
        const auto local = B::FromHavok(locals[i]);
        model[i] = parent >= 0 ? B::Compose(model[parent], local) : local;
        const auto raw = Read<uintptr_t>(names + 16 * i) & ~uintptr_t{1};
        const auto* name = reinterpret_cast<const char*>(raw);
        std::string label;
        if (Plausible(reinterpret_cast<const u8*>(name), 1)) {
            std::size_t len = 0;
            while (len < 48 && name[len] != 0) {
                ++len;
            }
            label.assign(name, len);
        }
        out[static_cast<size_t>(i)] = {std::move(label), model[i].t, model[i].q};
        if (parents_out != nullptr) {
            (*parents_out)[static_cast<size_t>(i)] = static_cast<s16>(parent);
        }
    }
    return true;
}

// VR_SOLID_SHAPE_LOG: a part's skeleton as posed now, as text (name:parent:(mm)q(x,y,z,w)).
std::string PartBones(const u8* part) {
    std::vector<VR::WeaponMesh::LiveBone> bones;
    std::vector<s16> parents;
    const char* why = nullptr;
    if (!ReadPartPose(part, bones, &parents, why)) {
        return fmt::format(" {}", why);
    }
    std::string out;
    for (size_t i = 0; i < bones.size(); ++i) {
        std::string label = bones[i].name.empty() ? std::string{"?"} : bones[i].name;
        for (char& c : label) {
            if (static_cast<unsigned char>(c) < 0x21 || static_cast<unsigned char>(c) > 0x7E ||
                c == ':' || c == '|') {
                c = '_';
            }
        }
        const auto& b = bones[i];
        out += fmt::format(" {}:{}:({:.1f},{:.1f},{:.1f})q({:.4f},{:.4f},{:.4f},{:.4f})", label,
                           parents[i], b.t.x * 1000.0f, b.t.y * 1000.0f, b.t.z * 1000.0f, b.q.x,
                           b.q.y, b.q.z, b.q.w);
    }
    return out;
}

// VR_SOLID_SHAPE_LOG=1 (tests; the solid weapons' shapes): once per weapon and form, as the blade
// line, every dummy of the right weapon's parts (groups 10-13, ids 0-999 of each, every copy of
// an id) within GeometryFarM of the grip, in the grip's frame (mm, R_Weapon 300's axes) with its
// own Y and Z axes in that frame, and each part's attach dummy (-1 not attached, -2 no part).
void LogWeaponDummies(u8* chr, const TickState& t) {
    std::array<float, 12> g{};
    if (g_dmy_poly == nullptr || !DummyMtx(chr, RightWeaponDummy, g)) {
        return;
    }
    const B::Vec3 grip{g[3], g[7], g[11]};
    const auto axis = [&](B::Vec3 d) {
        return B::Vec3{g[0] * d.x + g[4] * d.y + g[8] * d.z, g[1] * d.x + g[5] * d.y + g[9] * d.z,
                       g[2] * d.x + g[6] * d.y + g[10] * d.z};
    };
    u8* const parts = Read<u8*>(chr + OffsetChrAsm);
    std::string out;
    for (s32 i = 0; i < 4; ++i) {
        s32 attach = -2;
        if (Plausible(parts)) {
            u8* const part = Read<u8*>(parts + OffsetAsmParts + 8 * (RightPartSlot + i));
            if (Plausible(part) && Read<u8*>(part) == g_base + WeaponPartVtableRva) {
                attach = Read<s32>(part + OffsetPartMode) == 2 ? Read<s32>(part + OffsetPartDummy)
                                                               : -1;
            }
        }
        std::string list;
        for (s32 s = 0; s < 1000; ++s) {
            s32 id = (10 + i) * 1000 + s;
            alignas(16) std::array<float, 8 * 12> m{};
            const s32 n = std::min(g_dmy_poly(chr, m.data(), &id, 8), 8);
            for (s32 k = 0; k < n; ++k) {
                const float* r = m.data() + 12 * k;
                const B::Vec3 p{r[3], r[7], r[11]};
                if (!B::IsFinite(p) || B::Length(p - grip) > GeometryFarM) {
                    continue;
                }
                const B::Vec3 l = InFrameCm(g, p) * 10.0f;
                const B::Vec3 y = axis({r[1], r[5], r[9]});
                const B::Vec3 z = axis({r[2], r[6], r[10]});
                list += fmt::format(" {}:({:.0f},{:.0f},{:.0f})y({:.2f},{:.2f},{:.2f})z({:.2f},"
                                    "{:.2f},{:.2f})",
                                    id, l.x, l.y, l.z, y.x, y.y, y.z, z.x, z.y, z.z);
            }
        }
        out += fmt::format(" | part {} attach {}:{}", 10 + i, attach,
                           list.empty() ? std::string{" none"} : list);
        if (attach >= 300 && attach <= 339) {
            LOG_INFO(Core, "VR solid dump: {} form {} part {} bones:{}", t.moves->name,
                     t.form_b ? "B" : "A", 10 + i,
                     PartBones(Read<u8*>(parts + OffsetAsmParts + 8 * (RightPartSlot + i))));
        }
    }
    LOG_INFO(Core, "VR solid dump: {} (variation {}) form {} (style {}){}", t.moves->name,
             t.variation, t.form_b ? "B" : "A", t.style, out);
}

// The one refusal a new swing waits out (swing_buffer_ms, M::SwingBuffer): compared by pointer.
constexpr const char* AttackWaitWhy = "the game takes no attack yet";

// Why an attack cannot start (or go on) now; nullptr: it can. `flick_stroke`: the window is the
// stroke a transform flick joined (its form change is ours: the transform attack serves it);
// `known_style`: the weapon's form just changed through our own transform (a known-good switch).
const char* BlockReason(u8* chr, const MeleeBody& body, const TickState& t, bool flick_stroke,
                        bool known_style) {
    if (!body.body) {
        return "body off";
    }
    switch (body.reason) {
    case B::GateReason::Dead:
        return "dead";
    case B::GateReason::Throw:
        return "visceral or grab";
    case B::GateReason::Ladder:
        return "ladder";
    case B::GateReason::Event:
        return "event";
    default:
        break;
    }
    if (!body.driven) {
        return "not first person";
    }
    if (VR::IsGameMenuOpen()) {
        return "menu";
    }
    if (VR::CinematicActive()) {
        return "cinematic";
    }
    if (body.attack_wait && !body.dodge_attack) {
        // A kept hit or dodge (your arm, the game's clip): no swing before its cancel window
        // (a dodge with dodge_attack takes it at once). A new swing waits swing_buffer_ms for it.
        return AttackWaitWhy;
    }
    if (body.dodge_attack && t.dodge_cancel != 0 && t.latch.active &&
        t.latch.serial == t.dodge_cancel) {
        return "the dodge cancels the swing in progress"; // its follow-through (MeleePoseTick)
    }
    if ((!body.right_ik && !body.dodge_attack) || body.right_weight < RightArmMin) {
        return "the game has the right arm";
    }
    if (body.held && body.owner_id >= 0) {
        const s32 base = body.owner_id % 1'000'000;
        if (base >= 19000 && base <= 19999) {
            return "transforming";
        }
    }
    // The weapon-only transform before its form switch has settled (no player clip to see;
    // transform_flick=0 only: with the flick a swing joins the transform).
    if (const char* transform = TransformSwingBlock(); transform != nullptr) {
        return transform;
    }
    // A flick's stroke goes on into a form without moves of its own (a whip with whip=canned):
    // the transform attack serves the rest of it.
    if (t.weapon_why != nullptr && !(flick_stroke && t.moves != nullptr)) {
        return t.weapon_why;
    }
    if (t.style_stable < 2 && !flick_stroke && !known_style) {
        return "the weapon form is changing";
    }
    // The attack's hand as the game computes it (vt+0x380): -2 would make it the left weapon's.
    const s32 attack_type = Read<s32>(chr + OffsetAttackType);
    const u8* hks = HksState(chr);
    const u16 bits = hks != nullptr ? Read<u16>(hks + OffsetInputBits) : u16{0};
    const bool l2 = (bits & 0x80) == 0 && (bits & 0x40) != 0;
    if (attack_type == 4 || (attack_type == 11 && t.style == 1) || (attack_type == -1 && l2)) {
        return "the attack would be the left hand's (L2 held)";
    }
    if (const u8* data = Module(chr, L::OffsetDataModule);
        data != nullptr && Read<s32>(data + OffsetHp) <= 0) {
        return "dead";
    }
    return nullptr;
}

void PauseRegen(u8* chr) {
    u8* const hks = HksState(chr);
    if (hks != nullptr && !g_dry_run) {
        hks[OffsetRegenPercent] = 0; // as TAE event 225 (the player update resets it)
    }
}

void Refund(u8* chr, s32 amount, u32 serial, const char* why) {
    u8* const data = Module(chr, L::OffsetDataModule);
    if (data == nullptr || amount <= 0 || g_dry_run) {
        return;
    }
    const s32 now = Read<s32>(data + OffsetStamina);
    const s32 max = Read<s32>(data + OffsetStaminaMax);
    const s32 after = std::min(now + amount, max);
    std::memcpy(data + OffsetStamina, &after, sizeof(after));
    g_stats.refunds.fetch_add(1, std::memory_order_relaxed);
    Combat::PushMeleeEvent(
        {Combat::MeleeEventKind::Refunded, serial, static_cast<float>(amount), 0.0f, NowNs(), why});
    LOG_INFO(Core, "VR melee: #{} stamina {} -> {} given back ({})", serial, now, after, why);
}

// What a physical swing does with the game's stamina (melee_stamina_pct, melee_regen_pause).
// `full`: the game's whole cost and its regen pause for a light too (the Amygdalan Arm's whip form:
// ArmWhipForm), unless swings are free.
M::SwingStamina SwingRule(M::MoveKind kind = M::MoveKind::Light, bool full = false) {
    const auto& ms = VR::Melee::GetMeleeSettings();
    return M::AttackStaminaOf(kind, full && ms.stamina_pct > 0 ? 100 : ms.stamina_pct,
                              ms.regen_pause);
}

// The Amygdalan Arm's whip form, its tentacle ours (whip=physical), weakened so that it is not
// spammed (2026-11-07: "weaken the amygdala arm whip form so that users don't just spam
// it non stop and just kill everything"; in the headset its light lashes cost 20 of 170 and the
// stamina was full again by the next: it never fell under 116 in 67 swings): each lash pays the
// game's full stamina and pauses the regen as the game's own attacks do, the regen stays paused
// while the tentacle is out on a lash or a jab (ArmLashNow; holding an enemy is not), and its hits
// fall off with distance from the hand (core/vr/whip_damage.h ContactDamageFactor).
bool ArmWhipForm(s32 variation, bool form_b) {
    return variation == 2500 && form_b && VR::Whip::GetWhipSettings().physical;
}

// The Threaded Cane's and the Beast Cutter's whip forms, the chain ours (whip=physical; the user,
// 2026-11-20: the Cane's whip "felt very easy to use, as if it can hit non stop"; "maybe their 80%
// but to pause regen", "and for the beast cutter as well"): a lash pays melee_stamina_pct of the
// game's cost as every physical swing (not the Arm's full cost), and pauses the regen for its
// move's own recovery (whip_moves.h WhipRecover, the game's clip) as the game's attack does; a
// contact-held attack carried across lashes pays for each later one (PayCarriedLashes). Spun
// without a pause, the Cane's whip empties a 100 bar in some 3.5 s, the Cutter's in some 2.
bool WhipLashStamina(s32 variation, bool form_b) {
    return form_b && VR::Whip::ContactHeldWhip(variation) && VR::Whip::GetWhipSettings().physical;
}

// " (row 30, 10% of 30)" / " (row 30)" / " (row 30, free: melee_stamina_pct=0)" for the open line.
std::string StaminaText(const M::SwingStamina& rule, s32 row_cost, s32 full) {
    if (!rule.charge) {
        return fmt::format(" (row {}, free: melee_stamina_pct=0)", row_cost);
    }
    if (rule.pct >= 100) {
        return fmt::format(" (row {})", row_cost);
    }
    return fmt::format(" (row {}, {}% of {})", row_cost, rule.pct, full);
}

// InvokeAttack on our slot, paying melee_stamina_pct of the game's cost. A partial swing (1 .. 99)
// lets CreateAttack take the game's full cost and gives all but that share back in the same call
// (nothing reads the stamina in between: the gauge only shows the share's dip); `row_cost` is the
// full cost when the game's -50 floor clipped its drop. A free swing (0) holds the game's
// no-stamina-consumption flag for the call, so CreateAttack takes nothing; whatever it still took
// goes back at once (the gauge never dips). `full`: the game's full cost of this call (0 when the
// attack existed already, or free).
u8 Invoke(u8* chr, u8* module, s32 bid, u32 slot, s32 row_cost, const M::SwingStamina& rule,
          s32* full = nullptr) {
    u8* const data = Module(chr, L::OffsetDataModule);
    if (data == nullptr) {
        return g_invoke(module, bid, 0, slot, 1);
    }
    if (rule.charge) {
        const s32 before = Read<s32>(data + OffsetStamina);
        const u8 ok = g_invoke(module, bid, 0, slot, 1);
        const s32 after = Read<s32>(data + OffsetStamina);
        const M::SwingPaid paid = M::PartialSwing(before, after, rule.pct, row_cost);
        if (paid.stamina != after) {
            std::memcpy(data + OffsetStamina, &paid.stamina, sizeof(paid.stamina));
        }
        if (full != nullptr) {
            *full = paid.full;
        }
        return ok;
    }
    const s32 before = Read<s32>(data + OffsetStamina);
    const u8 flags = Read<u8>(data + OffsetDataFlags);
    if (g_free_flag) {
        data[OffsetDataFlags] = M::FreeSwingFlags(flags);
    }
    const u8 ok = g_invoke(module, bid, 0, slot, 1);
    if (g_free_flag) {
        data[OffsetDataFlags] = M::RestoredFlags(Read<u8>(data + OffsetDataFlags), flags);
    }
    const s32 after = Read<s32>(data + OffsetStamina);
    if (const s32 keep = M::FreeSwingStamina(before, after); keep != after) {
        std::memcpy(data + OffsetStamina, &keep, sizeof(keep));
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true)) {
            LOG_WARNING(Core,
                        "VR melee: a free swing still took stamina {} -> {}: put back at once{}",
                        before, after, g_free_flag ? "" : " (the flag's bytes did not match)");
        }
    }
    return ok;
}

// Whirligig grinding: the native 931/932 rows (a148_52910), without L2, HKS input,
// or a player animation. Alternate the reserved right-hand slots at the original hit cadence;
// the engine retires an attack as soon as we stop refreshing it, just as for physical swings.
constexpr M::MoveRow SawRows[] = {
    {931, 10, 60, 12100, -1, 0.5f, 0.09f, false, -1, -1, -1, -1, 0.6f, 0.0f},
    {932, 10, 60, 12100, -1, 0.5f, 0.09f, false, -1, -1, -1, -1, 0.6f, 0.0f},
};
struct SawAttackState {
    u8* chr{nullptr};
    VR::Tricks::SawAttackClock clock{};
    Attack attack{};
    bool live{false};
    bool exhausted{false};
    VR::Tricks::SawContactProbe bite;
};
SawAttackState g_saw{};

void EndSawAttack(s64 now) {
    if (!g_saw.live) {
        return;
    }
    std::scoped_lock lock{g_attack_mutex};
    for (Attack& a : g_attacks) {
        if (a.saw && a.serial == g_saw.attack.serial && a.created_ns == g_saw.attack.created_ns) {
            a.ended_ns = now;
        }
    }
    g_saw.live = false;
}

// Filled from an already matched native damage record. No body pointers cross updates.
std::atomic<u64> g_saw_hit_receipt{};
float SawContactDepth(u32 victim, B::Vec3 blade);

void EndSawBite(s64 now) {
    if (g_saw.bite.Stop()) Combat::PublishSawContact({now, -1.0f});
}

bool SawAttackTick(u8* chr, const MeleeBody& body, const TickState& t,
                   const char* gate, float dt, s64 now) {
    namespace Tr = VR::Tricks;
    if (g_saw.chr != chr) {
        EndSawAttack(now);
        EndSawBite(now);
        g_saw = {};
        g_saw.chr = chr;
    }
    Combat::SawRequest request{};
    const bool fresh = t.variation == 3100 && t.form_b && g_physical &&
                       Tr::GetTrickSettings().saw_spin && Combat::LatestSawRequest(request) &&
                       Tr::SawFresh(request.ns, request.ns > now ? NowNs() : now);
    const bool owns = fresh && request.rev > 0.0f;
    const bool allowed = owns && gate == nullptr && body.body && !TransformRun().active;
    if (!fresh || !request.held) {
        g_saw.exhausted = false; // empty stamina requires releasing the trigger before restarting
    }
    if (!allowed) {
        EndSawAttack(now);
        EndSawBite(now);
        g_saw.clock = {};
        SetSawWeaponPose(chr, 0.0f, false);
        return owns;
    }
    bool refreshed = true;
    const bool pulse = g_saw.clock.Step(request.rev, request.held && !g_saw.exhausted, dt);
    if (!SetSawWeaponPose(chr, g_saw.clock.Time(), !g_saw.exhausted)) {
        EndSawAttack(now);
        EndSawBite(now);
        return owns;
    }
    if (!g_saw.clock.Active()) {
        EndSawAttack(now);
        EndSawBite(now);
        return owns;
    }
    u8* const module = Module(chr, OffsetAttackModule);
    u8* const data = Module(chr, L::OffsetDataModule);
    B::Vec3 blade{}, grip{};
    if (module == nullptr || data == nullptr || !DummyAt(chr, 12100, blade) ||
        !DummyAt(chr, RightWeaponDummy, grip) || B::Length(blade - grip) > DummyNearM) {
        EndSawAttack(now);
        EndSawBite(now);
        SetSawWeaponPose(chr, 0.0f, false);
        return owns;
    }
    if (pulse) {
        EndSawAttack(now);
        if (Read<s32>(data + OffsetStamina) <= 0) {
            g_saw.exhausted = true;
            EndSawBite(now);
            SetSawWeaponPose(chr, 0.0f, false);
            LOG_INFO(Core, "VR saw: stopped (no stamina; release the trigger to restart)");
            return owns;
        }
        // Keep pulse IDs distinct across hunter loads.
        static u32 pulse_id{};
        const M::MoveRow& row = SawRows[pulse_id++ & 1];
        const s32 bid = BehaviorId(chr, row.judge);
        if (bid < 0 || GunBehaviorRefType(bid) != 0) {
            g_saw.exhausted = true;
            EndSawBite(now);
            SetSawWeaponPose(chr, 0.0f, false);
            LOG_WARNING(Core, "VR saw: native grinding row {} unavailable", row.judge);
            return owns;
        }
        const u32 serial = Combat::SawSerialBit | pulse_id;
        const u32 slot = FirstSlot + (serial & 1);
        const u8 ok = g_dry_run ? 0 : Invoke(chr, module, bid, slot, row.stamina, M::SwingStamina{});
        if (ok == 0) {
            g_saw.exhausted = true;
            EndSawBite(now);
            return owns;
        }
        Attack a{};
        a.serial = serial;
        a.bid = bid;
        a.handle = Read<u32>(module + OffsetAttackSlots + slot * 8);
        a.row = &row;
        a.saw = true;
        a.sense_saw_contact = request.bite_feedback;
        a.created_ns = now;
        a.since_counted_s = Tr::SawHitS;
        g_saw.attack = a;
        g_saw.live = true;
        {
            std::scoped_lock lock{g_attack_mutex};
            g_attacks[g_attack_next++ % g_attacks.size()] = a;
        }
        LOG_DEBUG(Core, "VR saw: grinding judge {} bid {} handle {:#x}", row.judge, bid, a.handle);
    } else if (g_saw.live && !g_dry_run) {
        const Attack& a = g_saw.attack;
        const u32 slot = FirstSlot + (a.serial & 1);
        // Never let an unexpectedly retired hitbox recreate itself and charge stamina each frame.
        if (Read<u32>(module + OffsetAttackSlots + slot * 8) != a.handle ||
            HitEntry(a.handle, a.bid) == nullptr) {
            EndSawAttack(now);
        } else {
            Invoke(chr, module, a.bid, slot, a.row->stamina, M::SwingStamina{});
            if (a.sense_saw_contact && request.bite_feedback)
                refreshed = Read<u8>(module + OffsetAttackSlots + slot * 8 + 4) != 0;
        }
    }
    if (refreshed && request.bite_feedback && g_saw.live && g_saw.attack.sense_saw_contact) {
        const auto depth = g_saw.bite.Step(g_saw.attack.serial,
            g_saw_hit_receipt.load(std::memory_order_relaxed), now,
            [&](u32 victim) { return SawContactDepth(victim, blade); });
        if (depth) Combat::PublishSawContact({now, *depth});
    } else {
        // A refused refresh or disabled feedback retires this pulse's receipt.
        g_saw.attack.sense_saw_contact = false;
        EndSawBite(now);
    }
    if (g_saw.live && g_regen) {
        PauseRegen(chr);
    }
    return owns;
}

// Logarius' Wheel's grind while it spins (core/vr/wheel_rev.h Grind): the wheel's own small
// grinding row (421, a110's R1 chain: motion value 15, hit ball 0.8 m at dummy 12100) on our
// slots like the saw's, with no L2, HKS input or player animation, and no stamina (the rev drains
// HP). One attack per hit window, kept alive until the next: an enemy the wheel touches meanwhile
// takes that one hit, and the hit drives it back (bloodborne_push.h HitPush). A swing of the wheel's
// own comes first: no window while one is live.
constexpr M::MoveRow WheelGrindRow = {VR::WheelRev::GrindJudge, 0, 15, 12100, -1, 0.8f, 0.09f,
                                      false, -1, -1, -1, -1, 0.533f, 0.0f};
struct WheelGrindState {
    u8* chr{nullptr};
    VR::WheelRev::Grind clock{};
    Attack attack{};
    bool live{false};
    bool refused{false}; // the row is not there: said once
    u32 pulse{0};
};
WheelGrindState g_grind{};

void EndWheelGrind(s64 now) {
    if (!g_grind.live) {
        return;
    }
    std::scoped_lock lock{g_attack_mutex};
    for (Attack& a : g_attacks) {
        if (a.grind && a.serial == g_grind.attack.serial &&
            a.created_ns == g_grind.attack.created_ns) {
            a.ended_ns = now;
        }
    }
    g_grind.live = false;
}

void WheelGrindTick(u8* chr, const MeleeBody& body, const TickState& t, const char* gate, float dt,
                    s64 now) {
    if (g_grind.chr != chr) {
        EndWheelGrind(now);
        g_grind = {};
        g_grind.chr = chr;
    }
    float spin_t = 0.0f;
    const bool spinning = g_physical && t.variation == 1200 && t.form_b && gate == nullptr &&
                          body.body && !t.cur_live && !t.unpaid_live && !TransformRun().active &&
                          WheelSpinNow(chr, spin_t);
    const bool pulse = g_grind.clock.Step(spinning, spin_t, dt);
    u8* const module = spinning ? Module(chr, OffsetAttackModule) : nullptr;
    if (module == nullptr) {
        EndWheelGrind(now);
        return;
    }
    const M::SwingStamina free = M::SwingStaminaOf(0, false);
    if (pulse) {
        EndWheelGrind(now);
        const M::MoveRow& row = WheelGrindRow;
        const s32 bid = BehaviorId(chr, row.judge);
        if (bid < 0 || GunBehaviorRefType(bid) != 0) {
            if (!g_grind.refused) {
                g_grind.refused = true;
                LOG_WARNING(Core, "VR wheel grind: the grinding row {} is not there (bid {})",
                            row.judge, bid);
            }
            return;
        }
        const u32 serial = 0x40000000u | ++g_grind.pulse;
        const u32 slot = FirstSlot + (serial & 1);
        const u8 ok = g_dry_run ? 0 : Invoke(chr, module, bid, slot, row.stamina, free);
        if (ok == 0) {
            return;
        }
        Attack a{};
        a.serial = serial;
        a.bid = bid;
        a.handle = Read<u32>(module + OffsetAttackSlots + slot * 8);
        a.row = &row;
        a.saw = true;
        a.grind = true;
        a.weapon_variation = t.variation;
        a.form_b = true;
        a.created_ns = now;
        a.since_counted_s = VR::WheelRev::GrindEveryS;
        g_grind.attack = a;
        g_grind.live = true;
        {
            std::scoped_lock lock{g_attack_mutex};
            g_attacks[g_attack_next++ % g_attacks.size()] = a;
        }
        LOG_INFO(Core, "VR wheel grind: hit window {} at {:.2f} s of the spin (judge {} bid {} "
                       "handle {:#x})",
                 g_grind.pulse, spin_t, row.judge, bid, a.handle);
    } else if (g_grind.live && !g_dry_run) {
        const Attack& a = g_grind.attack;
        const u32 slot = FirstSlot + (a.serial & 1);
        // (As the saw: a retired hitbox is never made again within its window.)
        if (Read<u32>(module + OffsetAttackSlots + slot * 8) != a.handle ||
            HitEntry(a.handle, a.bid) == nullptr) {
            EndWheelGrind(now);
        } else {
            Invoke(chr, module, a.bid, slot, a.row->stamina, free);
        }
    }
}

// The Saw Cleaver's unfold (core/vr/saw_unfold.h): its A->B transform attack on the blade as the
// clip swings it out, with no swing of the hand; on our slots like the wheel's grind, no stamina,
// one attack per transform, ended as the switch is handed over.
struct SawUnfoldState {
    u8* chr{nullptr};
    VR::Melee::SawUnfold::Tracker track{};
    Attack attack{}; // the live one (serial 0: none)
    float opened_t{0.0f};
    u32 made_run{0}; // the transform run whose unfold attack was made
    u32 hit_run{0};  // ... and landed a hit (a swing joining it then gets no transform attack)
};
SawUnfoldState g_unfold{};

void EndSawUnfold(const char* why, s64 now) {
    g_unfold.track.Lost();
    if (g_unfold.attack.serial == 0) {
        return;
    }
    Attack a = g_unfold.attack;
    {
        std::scoped_lock lock{g_attack_mutex};
        for (Attack& r : g_attacks) {
            if (r.serial == a.serial && r.created_ns == a.created_ns) {
                if (r.ended_ns == 0) {
                    r.ended_ns = now;
                }
                a = r;
            }
        }
    }
    g_unfold.attack = {};
    if (a.hits > 0) {
        g_unfold.hit_run = g_unfold.made_run;
    }
    LOG_INFO(Core, "VR saw unfold: #{} ended ({}) {:.0f} ms after it opened: {} hit(s), {:.1f} "
                   "damage so far",
             a.serial & ~VR::Melee::SawUnfold::SerialBit, why,
             static_cast<double>(now - a.created_ns) * 1e-6, a.hits, a.damage);
}

void SawUnfoldTick(u8* chr, const MeleeBody& body, const TickState& t, const char* gate,
                   const TransformRunInfo& run, s64 now) {
    namespace U = VR::Melee::SawUnfold;
    if (g_unfold.chr != chr) {
        EndSawUnfold("another character", now);
        g_unfold = {};
        g_unfold.chr = chr;
    }
    U::Input in{};
    in.enabled = g_physical && !g_dry_run && VR::Transform::GetTransformSettings().attack;
    in.variation = t.variation;
    in.run = run.id;
    in.active = run.active;
    in.to_b = run.to_b;
    in.joined = run.id != 0 && t.flick.run == run.id; // a flick: its stroke's transform attack
    in.switch_asked = run.switch_asked || run.switched;
    in.t = run.t;
    in.free = body.body && (gate == nullptr || gate == TransformSwingBlock()) && !t.cur_live &&
              !t.unpaid_live;
    const U::Step step = g_unfold.track.Update(in);
    if (step == U::Step::None) {
        return;
    }
    if (step == U::Step::End) {
        EndSawUnfold(in.joined         ? "a swing joined the transform: its transform attack"
                     : in.switch_asked ? "the form switches"
                     : !in.active      ? "the transform ended"
                                       : "the right hand is busy",
                     now);
        return;
    }
    u8* const module = Module(chr, OffsetAttackModule);
    const M::SwingStamina free = M::SwingStaminaOf(0, false);
    if (step == U::Step::Keep) {
        const Attack& a = g_unfold.attack;
        const u32 slot = FirstSlot + (a.serial & 1);
        // (As the grind: a retired hitbox is never made again.)
        if (module == nullptr || Read<u32>(module + OffsetAttackSlots + slot * 8) != a.handle ||
            HitEntry(a.handle, a.bid) == nullptr) {
            EndSawUnfold("the game retired it", now);
        } else {
            Invoke(chr, module, a.bid, slot, a.row->stamina, free);
        }
        return;
    }
    // Open: the game's own transform attack on the form-A part, the blade that swings out.
    const M::MoveRow* row = U::Row(t.variation);
    const M::MoveRow* part = U::PartRow(t.variation);
    const s32 bid = row != nullptr ? BehaviorId(chr, row->judge) : -1;
    B::Vec3 tip{}, grip{};
    const char* refuse = nullptr;
    if (module == nullptr) {
        refuse = "no behaviour module";
    } else if (row == nullptr || part == nullptr || bid < 0 || GunBehaviorRefType(bid) != 0) {
        refuse = "no transform attack row";
    } else if (!DummyAt(chr, row->dmy1, tip) || !DummyAt(chr, RightWeaponDummy, grip) ||
               B::Length(tip - grip) > DummyNearM) {
        refuse = "the blade is not in the hand";
    }
    const u32 serial = U::SerialBit | (run.id & 0x0FFFFFFFu);
    const u32 slot = FirstSlot + (serial & 1);
    u8* entry = nullptr;
    u32 handle = 0;
    if (refuse == nullptr) {
        const u8 ok = Invoke(chr, module, bid, slot, row->stamina, free);
        handle = Read<u32>(module + OffsetAttackSlots + slot * 8);
        entry = ok != 0 ? HitEntry(handle, bid) : nullptr;
        if (entry == nullptr) {
            refuse = "the game made no attack";
        }
    }
    if (refuse != nullptr) {
        g_unfold.track.Lost();
        LOG_INFO(Core, "VR saw unfold: #{} no attack at t={:.3f}: {} (variation {} judge {} bid {})",
                 run.id, run.t, refuse, t.variation, row != nullptr ? row->judge : -1, bid);
        return;
    }
    // The capsule's radius as a form-A swing's (the unfolding blade's own fit).
    const float radius_before = Read<float>(entry + OffsetEntryRadius);
    float radius = radius_before;
    if (std::abs(radius_before - row->radius) < 0.02f) {
        radius = RowRadius(chr, *part);
        std::memcpy(entry + OffsetEntryRadius, &radius, sizeof(radius));
    }
    Attack a{};
    a.serial = serial;
    a.bid = bid;
    a.handle = handle;
    a.row = row;
    a.kind = M::MoveKind::Light;
    a.transform = true; // the game's transform attack (its damage, poise; no verdicts)
    a.saw = true;       // no swing: no speed, cadence or streak scaling; a grind's hit event
    a.weapon_variation = t.variation;
    a.form_b = false;
    a.created_ns = now;
    a.since_counted_s = 10.0f;
    g_unfold.attack = a;
    g_unfold.opened_t = run.t;
    g_unfold.made_run = run.id;
    {
        std::scoped_lock lock{g_attack_mutex};
        g_attacks[g_attack_next++ % g_attacks.size()] = a;
    }
    LOG_INFO(Core, "VR saw unfold: #{} the TRANSFORM ATTACK (judge {}, mv {}) on the unfolding "
                   "blade at t={:.3f} ({:.0f} ms after the squeeze): capsule {} -> {} radius "
                   "{:.2f} -> {:.2f} m, bid {} handle {:#x}, no stamina",
             run.id, row->judge, row->mv, run.t, static_cast<double>(now - run.start_ns) * 1e-6,
             part->dmy1, part->dmy2, radius_before, radius, bid, handle);
}

// The window's attack is over (ended, replaced, or the window gone): stamina for an onset window
// that never committed and hit nothing goes back, and the difference to a light's for a heavy
// window of which no hit was paid as a heavy's (judged light, or every hit landed before the
// verdict without the force: M::HitIsLight); `replaced` (a flick: the stroke goes on as the
// transform attack, which takes its own stamina): all of it when it hit nothing. Returns the
// finalized attack.
Attack Finalize(u8* chr, TickState& t, const Combat::MeleeWindow* w, const char* why, s64 now,
                bool replaced = false) {
    if (!t.cur_live) {
        return {};
    }
    t.cur_live = false;
    if (t.cur.contact_hold && !replaced) {
        // Its window closes with it (melee_window.h TrackerInput::ended_serial): a dodge or a kept
        // hit ends it here while the chain flies on, and the window would turn down new lashes.
        Combat::PushMeleeEvent({Combat::MeleeEventKind::Ended, t.cur.serial, 0.0f, 0.0f, now, why});
    }
    Attack a{};
    bool confirmed_light = false;
    {
        std::scoped_lock lock{g_attack_mutex};
        for (Attack& r : g_attacks) {
            if (r.serial == t.cur.serial && r.bid == t.cur.bid && r.created_ns == t.cur.created_ns) {
                r.ended_ns = now;
                // (A verdict that came with the window's last frame: the update's own sync of
                // it runs after this.)
                if (w != nullptr && w->serial == r.serial && w->verdict_known && !r.transform &&
                    r.kind != M::MoveKind::Light) {
                    r.verdict_known = true;
                    r.verdict_light = r.verdict_light || w->verdict == 0;
                }
                // Only an actual light verdict can shorten recovery. Keep the missing-window
                // estimate below for the existing cost refund alone.
                confirmed_light = r.verdict_known && r.verdict_light;
                // The trigger's heavy whose window is gone with no verdict (a new swing took its
                // place) and whose hand never had a real swing's speed: the light it was.
                if (r.armed && !r.verdict_known && !r.transform && r.kind == M::MoveKind::Heavy &&
                    r.heavy_speed > 0.0f && !(r.force_peak >= r.heavy_speed) &&
                    (w == nullptr || w->serial != r.serial || !w->open)) {
                    r.verdict_known = true;
                    r.verdict_light = true;
                }
                a = r;
            }
        }
    }
    const u8* data = Module(chr, L::OffsetDataModule);
    const bool aborted = w != nullptr && ((w->serial == a.serial && w->aborted) ||
                                          (w->prev_serial == a.serial && w->prev_aborted));
    if (aborted) {
        g_stats.aborted.fetch_add(1, std::memory_order_relaxed);
    }
    const bool untouched = a.hits == 0 && !a.strong_contact;
    if (untouched && replaced) {
        Refund(chr, a.cost, a.serial, "the stroke became the transform attack, nothing hit yet");
    } else if (untouched && aborted) {
        Refund(chr, a.cost, a.serial, "the swing never committed and hit nothing");
        t.regen_r.Abort(); // its regen pause with it (the hand only moved the weapon)
    } else if (!a.transform && M::HeavyCostBack(a.kind, a.strong_contact, a.verdict_light, a.hits) &&
               a.light != nullptr && a.row != nullptr && a.row->stamina > 0) {
        // The heavy row's cost minus the light row's (the cost the game took, scaled): judged
        // light and it hit nothing, or every hit of it was paid as a light's (judged light before
        // it landed, or landed before the verdict without the weapon's heavy speed).
        Refund(chr, a.cost - M::PartialCost(a.cost * a.light->stamina / a.row->stamina,
                                           a.light_stamina_pct), a.serial,
               a.hits == 0        ? "a wound-up swing judged light, nothing hit"
               : a.verdict_light ? "a wound-up swing judged light, its hits were lights"
                                 : "a wound-up swing's hits all landed without its heavy's "
                                   "force: lights");
        // Early light contacts alone qualify for the existing cost adjustment, but the
        // 120 ms hit grace can still deliver a heavy unless the light verdict is latched.
        t.regen_r.FinishDowngrade(a.kind, confirmed_light, a.strong_contact, a.light_pause_s);
    }
    LOG_INFO(Core,
             "VR melee: #{} {}{} ended after {:.0f} ms, {} frames ({}): {} hits {:.1f} damage, {} "
             "wall{}, stamina now {}",
             a.serial, a.transform ? "TRANSFORM ATTACK " : "", M::MoveKindName(a.kind),
             static_cast<double>(now - a.created_ns) * 1e-6, t.cur_frames, why, a.hits, a.damage,
             a.walls, aborted ? ", aborted (no commit)" : "",
             data != nullptr ? Read<s32>(data + OffsetStamina) : -1);
    return a;
}

// The first move of the form in the hand, whose hit capsule is the weapon's blade (the solid
// weapon, the blade sounds, the kill ragdoll's push, the paper wipe, the blade trail). Never the
// Bowblade's arrow stab: the arrow is no blade (solid, it would knock on the bow as it is nocked).
const M::MoveRow* FormBladeRow(const TickState& t) {
    if (t.moves == nullptr) {
        return nullptr;
    }
    const std::size_t first = t.form_b ? 3 : 0;
    for (std::size_t k = first; k < first + 3; ++k) {
        const M::MoveRow& r = t.moves->rows[k];
        if (r.Valid()) {
            return M::Bowblade::IsArrowAttack(t.variation, t.form_b, r.judge) ? nullptr : &r;
        }
    }
    return nullptr;
}

// The weapon's own swing sound and trail of `row` (its clip's), else the Saw Cleaver's. The
// Bowblade's arrow: its light slash's sound, heard from the arrow, and no trail (Refresh).
void SetSwingFx(TickState& t, const M::MoveRow& r) {
    t.whoosh = r.whoosh > 0 ? r.whoosh : t.form_b ? 611 : 610;
    // (The lit Boom Hammer's charged booms at its blast, not as it swings: core/vr/boom_blast.h.)
    t.whoosh = VR::BoomBlast::SwingSound(t.variation, t.form_b, r.judge, t.whoosh);
    t.trail_checked = false;
    if (M::Bowblade::IsArrowAttack(t.variation, t.form_b, r.judge)) {
        t.trail_ffx = 0;
        t.trail_base = r.dmy1;
        t.trail_tip = r.dmy2;
        return;
    }
    if (r.trail_ffx > 0 && r.trail_base > 0 && r.trail_tip > 0) {
        t.trail_ffx = r.trail_ffx;
        t.trail_base = r.trail_base;
        t.trail_tip = r.trail_tip;
    } else {
        const s32 group = r.Group();
        t.trail_ffx = TrailFfx;
        t.trail_base = group * 1000 + 100;
        t.trail_tip = r.dmy2 >= 0 ? r.dmy2 : group * 1000 + 110;
    }
    t.trail_checked = false;
}

// " budget 1/2" for the open line (the presenter's combo budget, as published with the window).
std::string BudgetText(const Combat::MeleeWindow& w, bool flick) {
    if (w.budget_cap == 0) {
        return {};
    }
    if (flick) {
        return fmt::format(" budget {}/{} (a flick: free)", w.budget_left, w.budget_cap);
    }
    return fmt::format(" budget {}/{} (used {}{}, back in {:.2f} s{})", w.budget_left,
                       w.budget_cap, w.budget_used,
                       w.budget_downgraded ? " as a light, wound up with one left" : "",
                       w.budget_refill_s,
                       (w.budget_late ? std::string{", paid at the commit"} : std::string{}) +
                           (w.budget_chain_step > 0
                                ? fmt::format(", chain swing {} x{:.2f}", w.budget_chain_step + 1,
                                              w.budget_chain_scale)
                                : std::string{}));
}

s32 EquippedRightId(const u8* equip) {
    if (!Plausible(equip, 4)) return -1;
    const s32 slot = Read<s32>(equip + OffsetEquipRightSlot);
    return slot >= 0 && slot <= 2 ? Read<s32>(equip + OffsetEquipIds + 4 * (slot * 2 + 1)) : -1;
}

// Opens the window's attack on `row` (core/vr/melee_moves.h): InvokeAttack on our slot, the
// game's own hit list and capsule, melee_stamina_pct of its stamina (80% by default: Invoke);
// then the swing sound, trail and (a swing that cost the game's full stamina) the regen pause.
// `transform`: the game's transform attack of a flick (FlickOpen), `since_s` its cadence, `near_m`
// how near the grip the row's hit dummy must be (the part in the hand). `soft`: a refusal is only
// logged and the window stays (a flick's stroke, whose transform attack still comes). True when
// the attack was made.
// The Bloodletter's blast was made: its cost on the hunter for MeleeSiteA (Game:Main only) ...
bool g_blood_blast_cost = false;
// ... and when, for its blood (BloodBlastFfxTick).
s64 g_blood_blast_ffx_ns = 0;

// The Bloodletter's blast: its game blood, asked for each update for its times (slot effects live
// while asked for); and, during a candidate slam, whether a live enemy's hurt capsule is at the
// flail's head (blood_blast.h g_enemy_touch_ns). Game:Main (the pose tick).
void BloodBlastFfxTick(u8* chr, const TickState& t, s64 now) {
    namespace BB = VR::BloodBlast;
    const bool flail = t.form_b && t.variation / 10 == BB::Family;
    if (g_blood_blast_ffx_ns != 0 && !flail) {
        g_blood_blast_ffx_ns = 0; // (the flail is gone: its dummy with it)
    }
    if (g_blood_blast_ffx_ns != 0) {
        const float age = static_cast<float>(now - g_blood_blast_ffx_ns) * 1e-9f;
        if (age >= 0.0f && age < BB::FlashS) {
            SpawnWeaponFfx(chr, BB::FlashSlot, BB::FlashFfx, BB::FfxDummy);
        }
        if (age >= 0.0f && age < BB::BurstS) {
            SpawnWeaponFfx(chr, BB::BurstSlot, BB::BurstFfx, BB::FfxDummy);
        } else {
            g_blood_blast_ffx_ns = 0;
        }
    }
    if (!flail || !BB::g_check_enemy.load(std::memory_order_relaxed)) {
        return;
    }
    B::Vec3 head{};
    if (!DummyAt(chr, BB::BlastDummy, head)) {
        return;
    }
    static EnemyCapsules nearby; // Game:Main only
    const size_t n = GatherEnemyCapsules(head, 2.0f, 1.0f, nearby);
    for (size_t i = 0; i < n; ++i) {
        const auto& c = nearby.capsules[i];
        const B::Vec3 a{c.a.x, c.a.y, c.a.z}, b{c.b.x, c.b.y, c.b.z};
        const B::Vec3 ab = b - a;
        const float len2 = B::Dot(ab, ab);
        const float k = len2 > 1e-8f ? std::clamp(B::Dot(head - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
        if (B::Length(head - (a + ab * k)) <= c.radius + BB::EnemyTouchM) {
            BB::g_enemy_touch_ns.store(now, std::memory_order_relaxed);
            return;
        }
    }
}

enum class SwingSource { Ordinary, BeforeTransform, AfterTransform };

bool OpenAttack(u8* chr, TickState& t, const Combat::MeleeWindow& w, float arm, s64 now,
                const M::MoveRow* row, M::MoveKind kind, M::MoveKind want, bool lighter,
                const M::MoveRow* light, bool transform, float since_s,
                float near_m, SwingSource source) {
    near_m = AmygdalanArm::MarkerLimit(t.variation, t.form_b,
                                      M::Kos::MarkerLimit(t.variation, near_m));
    u8* const module = Module(chr, OffsetAttackModule);
    u8* const data = Module(chr, L::OffsetDataModule);
    // A mechanical discharge keeps its charged row and pays the game's full cost.
    // Ordinary swings may downgrade, but a charged stake must never silently become a tap.
    const bool powered_stake = w.powered && !transform && t.variation == StakeDriverVariation &&
                               t.form_b && kind == M::MoveKind::Charged;
    // The Bloodletter's blast (core/vr/blood_blast.h): its own row, never downgraded to a tap, its
    // radius the game's, its damage not by the swing's speed.
    const bool blood_blast = row == &VR::BloodBlast::Row;
    const auto affordable = M::AffordableMove({row, kind, lighter}, light ? light :
        (t.moves ? M::ChooseMove(*t.moves, t.form_b, M::MoveKind::Light).row : nullptr),
        data ? Read<s32>(data + OffsetStamina) : 0, powered_stake || blood_blast);
    if (affordable.kind != kind) {
        LOG_INFO(Core, "VR melee: #{} {} -> light (stamina {} < strong cost {})",
                 w.serial, M::MoveKindName(kind), data ? Read<s32>(data + OffsetStamina) : 0,
                 row ? row->stamina : 0);
        row = affordable.row;
        kind = affordable.kind;
        lighter = true;
        transform = false;
    }
    const s32 judge = row != nullptr ? row->judge : -1;
    const s32 bid = judge >= 0 ? BehaviorId(chr, judge) : -1;
    const u32 slot = FirstSlot + (w.serial & 1);
    B::Vec3 dmy{}, grip{};
    const bool have_dmy = row != nullptr && DummyAt(chr, row->dmy1, dmy);
    const bool have_grip = DummyAt(chr, RightWeaponDummy, grip);
    const auto& ms = VR::Melee::GetMeleeSettings();
    auto light_rule = SwingRule(M::MoveKind::Light, !transform && ArmWhipForm(t.variation, t.form_b));
    // (The Cane's and Cutter's whip lashes: their share, and the regen paused as for a full cost.)
    const bool rear = w.rakuyo_rear && !transform;
    if (rear) {
        light_rule = M::SwingStaminaOf(M::Rakuyo::StaminaPct(light_rule.pct), ms.regen_pause);
    }
    const bool whip_lash = !transform && WhipLashStamina(t.variation, t.form_b);
    if (whip_lash) {
        light_rule.regen_pause = light_rule.charge && ms.regen_pause;
    }
    const auto stamina_rule = kind == M::MoveKind::Light
                                  ? light_rule
                                  : M::AttackStaminaOf(kind, light_rule.pct, ms.regen_pause);
    const char* refuse = nullptr;
    if (module == nullptr || data == nullptr) {
        refuse = "no behaviour module";
    } else if (w.chikage_draw_weapon >= 0 &&
               (transform || t.variation != 200 ||
                EquippedRightId(Read<const u8*>(chr + OffsetEquip)) != w.chikage_draw_weapon)) {
        refuse = "the quick draw's Chikage changed";
    } else if (row == nullptr || bid < 0) {
        refuse = "no row";
    } else if (rear && (!g_stake_geometry || t.variation != M::Rakuyo::Variation ||
                        t.form_b || kind != M::MoveKind::Light || judge != 0 ||
                        !have_grip || !have_dmy ||
                        !(std::abs(B::Length(dmy - grip) - M::Rakuyo::Reach) < 0.08f) ||
                        !(std::abs(SpanNow(chr, *row) - M::Rakuyo::Reach) < 0.06f))) {
        refuse = "joined Rakuyo short blade unavailable";
    } else if (!have_dmy) {
        refuse = "the hit dummy is not on the weapon in hand";
    } else if (have_grip && B::Length(dmy - grip) > near_m) {
        refuse = "the hit dummy is not near the hand";
    } else if (M::StaminaRefuses(stamina_rule, Read<s32>(data + OffsetStamina))) {
        refuse = "no stamina";
    }
    if (refuse != nullptr && source == SwingSource::BeforeTransform) {
        LOG_INFO(Core,
                 "VR melee: #{} {} not opened in the old form: {} (variation {} style {} judge {}); "
                 "the transform attack serves the stroke",
                 w.serial, M::MoveKindName(want), refuse, t.variation, t.style, judge);
        return false;
    }
    if (refuse != nullptr) {
        g_stats.denied.fetch_add(1, std::memory_order_relaxed);
        t.latch.active = false;
        t.latch.done = true;
        Combat::PushMeleeEvent({Combat::MeleeEventKind::Denied, w.serial, 0.0f, 0.0f, now, refuse});
        LOG_INFO(Core, "VR melee: #{} {}{} refused: {} (variation {} style {} judge {} bid {})",
                 w.serial, transform ? "TRANSFORM ATTACK " : "", M::MoveKindName(want), refuse,
                 t.variation, t.style, judge, bid);
        return false;
    }
    const s32 stamina_before = Read<s32>(data + OffsetStamina);
    u8 ok = 0;
    s32 full_cost = 0;
    if (!g_dry_run) {
        ok = Invoke(chr, module, bid, slot, row->stamina, stamina_rule, &full_cost);
    }
    const u32 handle = Read<u32>(module + OffsetAttackSlots + slot * 8);
    u8* entry = ok != 0 ? HitEntry(handle, bid) : nullptr;
    // Relocate only this attack: the Rakuyo short blade, the Kos Parasite fist,
    // Simon's Bowblade's arrow stab (core/vr/bowblade_moves.h) onto the arrow.
    const bool kos_punch = M::KosPunchInFormB(t.variation, t.form_b, judge);
    const bool arrow = M::Bowblade::IsArrowAttack(t.variation, t.form_b, judge);
    if (ok != 0 && (kos_punch || arrow || rear) &&
        (!g_stake_geometry || entry == nullptr ||
         !(rear ? M::Rakuyo::Attach({entry, EntrySize})
           : kos_punch ? M::RelocateKosPunch({entry, EntrySize})
                     : M::Bowblade::RelocateArrow({entry, EntrySize})))) {
        // InvokeAttack with a missing row retires the old slot before its failed
        // creation (retail 1.09: 1A294FC -> 1866400, then 1A2976F -> 1863970).
        // Do not leave a punch following a hidden part if the layout differs.
        g_invoke(module, -1, 0, slot, 1);
        Refund(chr, std::max(stamina_before - Read<s32>(data + OffsetStamina), 0),
               w.serial,
               rear ? "Rakuyo short blade attachment unavailable"
               : kos_punch ? "Parasite punch attachment unavailable"
                         : "the arrow's hit could not be moved onto it");
        ok = 0;
        entry = nullptr;
    }
    const s32 stamina_after = Read<s32>(data + OffsetStamina);
    const bool stake_native = t.variation == StakeDriverVariation && t.form_b &&
                              kind == M::MoveKind::Charged && judge == 930;
    if (stake_native && entry != nullptr && g_stake_geometry) {
        if (!VR::Tricks::RelocateStakeBlast({entry, EntrySize})) {
            LOG_WARNING(Core, "VR stake: charged attack geometry differs from retail 1.09");
        }
    }
    float radius_before = -1.0f;
    float radius_after = -1.0f;
    if (entry != nullptr) {
        radius_before = Read<float>(entry + OffsetEntryRadius);
        // Only the radius the row asked for (a sanity check of the offset), never twice.
        if (!stake_native && !blood_blast && std::abs(radius_before - row->radius) < 0.02f) {
            float want = RowRadius(chr, *row);
            // A whip form's capsules on the chain: wider (x1.6, at least 25 cm) so a lash that
            // lands near an enemy, or slaps the ground in front of one, catches it.
            if (IsWhipRow(row)) {
                want = std::max(want * 1.6f, 0.25f);
            }
            // The Beast Cutter, both forms, wider (2026-10-16, the tester: its swings sometimes
            // missed): form A 21 -> 22 cm; the whip's light (its 35 cm row) 39 -> 45, heavy,
            // charged and the transform attack 25 -> 31.
            if (t.variation == BeastCutterVariation) {
                want = !IsWhipRow(row) ? 0.22f : row->radius >= 0.3f ? 0.45f : 0.31f;
            }
            // The Bowblade's arrow: round the arrow, not the sword's 35 cm.
            if (arrow) {
                want = M::Bowblade::ArrowRadiusM;
            }
            // The Chikage's quick draw: wider than its swings (chikage.h DrawRadiusM).
            if (w.chikage_draw_weapon >= 0 && !transform) {
                want = std::max(want, VR::Chikage::DrawRadiusM);
            }
            if (std::abs(want - radius_before) > 0.002f) {
                radius_after = want;
                std::memcpy(entry + OffsetEntryRadius, &radius_after, sizeof(radius_after));
            }
        }
    }
    (ok != 0 ? g_stats.created : g_stats.failed).fetch_add(1, std::memory_order_relaxed);
    if (ok != 0) {
        DodgeAttackCut(t, w.serial, "opened");
    }
    Attack a{};
    a.weapon_variation = t.variation;
    a.form_b = t.form_b;
    a.serial = w.serial;
    a.bid = bid;
    a.handle = handle;
    a.kind = kind;
    a.row = row;
    a.light = light;
    a.transform = transform;
    a.powered = powered_stake;
    a.hand_tracking_lost = w.hand_tracking_lost;
    a.chikage_draw = w.chikage_draw_weapon >= 0 && !transform;
    a.ludwig_scrape = w.ludwig_scrape && !w.unpaid && !transform && kind == M::MoveKind::Heavy;
    a.blood_blast = blood_blast;
    if (RifleSpear::Impales(t.variation) && t.form_b && !transform && !w.unpaid) {
        const s64 full = RifleSpear::charge.stamp.load(std::memory_order_acquire);
        if (full > 0 && w.open_ns >= full)
            a.spear_charge = full;
        const bool saw = t.variation == RifleSpear::SawSpearVariation;
        LOG_INFO(Core, "VR {}: #{} swing in form B: the impale {}, the {} trigger {}",
                 saw ? "saw spear" : "rifle spear", w.serial,
                 a.spear_charge ? "armed: it can catch"
                 : full > 0     ? "armed only after the swing began"
                 : full < 0     ? "pinned already"
                 : saw          ? "not armed (hold the right trigger)"
                                : "not armed (hold the left trigger)",
                 saw ? "right" : "left",
                 RifleSpear::Fresh(now, RifleSpear::both_held_ns.load(std::memory_order_acquire))
                     ? "held"
                     : "not held");
    }
    a.cost = std::max(stamina_before - stamina_after, 0);
    a.stamina_rule = stamina_rule;
    // The active form and settings may change before Finalize. Use the same light terms
    // whether we open as a light or the verdict arrives at the end of a heavy window.
    a.light_stamina_pct = light_rule.pct;
    if (ok != 0 && g_regen && (kind == M::MoveKind::Light ||
                              (kind == M::MoveKind::Heavy && !transform && light != nullptr))) {
        a.light_pause_s = M::RightLightPause(ms, light_rule, t.variation, t.form_b,
                                            whip_lash ? VR::Whip::WhipRecover(t.variation, 0) : 0.0f);
    }
    a.since_counted_s = since_s;
    a.created_ns = now;
    a.window_open_ns = w.open_ns;
    // A whip form's own move (whip=physical: its rows ride the chain): paced by the game's
    // recovery of that move (MeleeDamage, whip_pace).
    a.whip_variation = !transform && t.form_b && IsWhipRow(row) &&
                               VR::Whip::WhipRecover(t.variation, static_cast<std::size_t>(kind)) > 0.0f
                           ? t.variation
                           : -1;
    a.two_hand = std::clamp(w.two_hand, 0.5f, 2.0f);
    a.contact_hold = w.contact_hold && VR::Whip::ContactHeldWhip(a.whip_variation);
    a.two_handed = w.two_handed;
    a.support_damage = VR::TwoHand::UnsupportedDamage(
        w.unsupported_family, t.variation / 10, t.form_b, transform);
    a.chikage_coat = !transform && !t.form_b && t.variation == 200 ? w.chikage_coat : 0;
    t.chikage_wave = {};
    if (a.chikage_coat && ok && !g_dry_run &&
        VR::Chikage::WaveSwing(kind == M::MoveKind::Charged, w.armed, w.powered,
                               source != SwingSource::Ordinary, a.chikage_draw) &&
        VR::Chikage::wave_rows_ready.load(std::memory_order_acquire) && GunImpaleReady()) {
        // The coat waits for the wave, which leaves as the stroke stops (MeleePoseTick's
        // chikage_wave_step); this swing's own hit takes no coat bonus.
        t.chikage_wave.serial = w.serial;
        t.chikage_wave.coat = a.chikage_coat;
        a.chikage_coat = 0;
        LOG_INFO(Core, "VR chikage: #{} charged swing with the coat: the blood wave leaves as the "
                       "stroke stops",
                 w.serial);
    } else if (a.chikage_coat && kind == M::MoveKind::Charged) {
        LOG_INFO(Core, "VR chikage: #{} charged swing, no wave (armed {} powered {} flick {} quick "
                       "draw {} rows {})",
                 w.serial, w.armed, w.powered, source != SwingSource::Ordinary, a.chikage_draw,
                 VR::Chikage::wave_rows_ready.load(std::memory_order_relaxed));
    }
    a.damage_scale = transform ? 1.0f : std::clamp(w.damage_scale, 0.25f, 3.0f);
    if (rear) a.damage_scale *= M::Rakuyo::Damage;
    a.row_scale = !transform && row != nullptr && t.variation == M::Bowblade::Variation
                      ? M::Bowblade::DamageScale(t.variation, *row, M::FindMoves(t.variation))
                      : 1.0f;
    a.verdict_light =
        !transform && w.verdict_known && w.verdict == 0 && kind != M::MoveKind::Light;
    a.verdict_known = w.verdict_known;
    a.heavy_speed = transform ? 0.0f : w.heavy_speed;
    a.force_peak = w.force_peak;
    a.armed = w.armed;
    // Opened while the hunter falls (or just landed from a deep fall): a plunge, held to the
    // landing (MeleePoseTick).
    const auto plunge_cfg = PlungeConfig();
    a.plunge = !transform && !a.powered && ok != 0 && t.air.Opens(now, plunge_cfg);
    a.drop_m = a.plunge ? t.air.Drop(now, plunge_cfg) : 0.0f;
    if (a.plunge) {
        LOG_INFO(Core,
                 "VR melee: #{} PLUNGE: opened in the air ({:.2f} m fallen, {:.1f} m/s down): "
                 "its attack holds until the landing",
                 w.serial, a.drop_m, -t.air.Current().vy);
    }
    {
        std::scoped_lock lock{g_attack_mutex};
        g_attacks[g_attack_next++ % g_attacks.size()] = a;
    }
    t.cur = a;
    t.cur_live = ok != 0 || g_dry_run;
    t.lashes_paid = 0;
    t.unpaid_live = false;
    t.cur_frames = 1;
    t.whoosh_done = false;
    t.last_a = {};
    SetSwingFx(t, *row);
    if (ok == 0 || !g_regen) {
        // Preserve any earlier recovery, including if a dry-run swing later aborts.
        t.regen_r.Open(0.0f);
    } else if (kind == M::MoveKind::Light) {
        t.regen_r.Open(a.light_pause_s, stamina_rule.regen_pause);
    } else if (stamina_rule.regen_pause) {
        // Strong attack, including a whip lash with its own move's recovery.
        const float whip_recover =
            whip_lash ? VR::Whip::WhipRecover(t.variation, static_cast<std::size_t>(kind)) : 0.0f;
        t.regen_r.Open(whip_recover > 0.0f ? whip_recover : M::RecoverSeconds(kind), true);
    } else {
        t.regen_r.Open(0.0f);
    }
    if (ok == 0 && !g_dry_run) {
        t.latch.active = false;
        t.latch.done = true;
    }
    const auto opened_event = blood_blast && ok != 0 ? Combat::MeleeEventKind::BloodBlast
                                                     : Combat::MeleeEventKind::Opened;
    Combat::PushMeleeEvent(
        {ok != 0 || g_dry_run ? opened_event : Combat::MeleeEventKind::Denied,
         w.serial, static_cast<float>(a.cost), static_cast<float>(static_cast<u8>(kind)), now,
         ok != 0 || g_dry_run ? "" : "the game made no attack"});
    if (a.powered && ok != 0) {
        ArmStakeReturn(chr, now);
        StakeDischarge(chr, now);
        Combat::PushMeleeEvent({Combat::MeleeEventKind::Shot, w.serial,
                               static_cast<float>(VR::Tricks::Shot::StakeBlast), 1.0f,
                               now, "charged melee discharge"});
    }
    LOG_BENCHMARK_INFO(Core,
             "VR melee: #{} {} {}{}{} open ({}, window {:.0f} ms old) bid={} judge={} slot {} "
             "ok={} handle={:#x} stamina {}->{}{} mv {} radius {:.2f}->{:.2f} variation "
             "{} {} form {} style {} armR={:.2f} tip {:.1f} m/s since {:.2f} s dmy {} {:.0f} mm "
             "from the grip{}{}",
             w.serial, t.moves != nullptr ? t.moves->name : "?",
             transform ? "TRANSFORM ATTACK " : "", M::MoveKindName(kind),
             lighter ? fmt::format(" (asked {})", M::MoveKindName(want)) : std::string{},
             w.committed ? "committed" : "onset", static_cast<double>(now - w.open_ns) * 1e-6, bid,
             judge, slot, ok, handle, stamina_before, stamina_after,
             StaminaText(stamina_rule, row->stamina, full_cost), row->mv,
             radius_before, radius_after >= 0.0f ? radius_after : radius_before, t.variation,
             w.committed ? "" : "(onset)", t.form_b ? "B" : "A", t.style, arm, w.tip_speed,
             since_s, row->dmy1, have_grip ? B::Length(dmy - grip) * 1000.0f : -1.0f,
             BudgetText(w, transform || t.flick.window == w.serial),
             g_dry_run ? " DRY RUN (no attack)" : "");
    return ok != 0 || g_dry_run;
}

// A window the combo budget could not pay: no attack (no stamina, no hit list), its whoosh at the
// commit and its trail while it is open (Refresh), so the swing still looks and sounds like one.
void UnpaidOpen(TickState& t, const Combat::MeleeWindow& w, const M::MoveRow* row,
                M::MoveKind kind) {
    g_stats.unpaid.fetch_add(1, std::memory_order_relaxed);
    t.cur = {};
    t.cur.serial = w.serial;
    t.cur.row = row;
    t.cur.kind = kind;
    t.cur_frames = 0;
    t.unpaid_live = row != nullptr;
    t.whoosh_done = false;
    t.last_a = {};
    if (row != nullptr) {
        SetSwingFx(t, *row);
    }
    LOG_INFO(Core,
             "VR melee: #{} {} {} NOT REGISTERED ({}, window {:.0f} ms old): combo budget {}/{}: "
             "no attack, its whoosh and trail only",
             w.serial, t.moves != nullptr ? t.moves->name : "?", M::MoveKindName(kind),
             w.committed ? "committed" : "onset",
             static_cast<double>(NowNs() - w.open_ns) * 1e-6, w.budget_left, w.budget_cap);
}

// The window's own attack (its form's light / heavy / charged row). `flick`: the stroke a transform
// flick joined, before its switch: the old form's attack while the clip may already move the part
// (the Hunter Axe's head 1.69 m out), and no refusal (the transform attack serves the stroke).
void Create(u8* chr, TickState& t, const Combat::MeleeWindow& w, float arm, s64 now,
            bool flick = false) {
    if (t.moves == nullptr || (flick && t.weapon_why != nullptr) ||
        (w.ludwig_scrape && t.variation != 810)) {
        if (flick) {
            t.flick.phase = FlickPhase::Gap; // no old-form swing: straight to the transform attack
            return;
        }
        t.latch.active = false; // (the gates refuse a weapon without moves first)
        t.latch.done = true;
        return;
    }
    const auto want = static_cast<M::MoveKind>(std::min<u8>(w.kind, 2));
    M::MoveChoice choice = M::ChooseMove(*t.moves, t.form_b, want);
    const M::MoveRow* light = M::ChooseMove(*t.moves, t.form_b, M::MoveKind::Light).row;
    if (w.rakuyo_rear && t.variation == M::Rakuyo::Variation && !t.form_b && light) {
        static const auto short_blade = M::Rakuyo::RearRow(*light);
        choice.row = light = &short_blade;
    }
    // The Bloodletter's blast without its animation (core/vr/blood_blast.h): the game's own
    // attack 930 round the flail's head, its cost on the hunter after.
    const bool blast = w.blood_blast && !flick && t.form_b && t.variation / 10 == VR::BloodBlast::Family;
    if (blast) {
        choice.row = &VR::BloodBlast::Row;
        choice.kind = M::MoveKind::Charged;
        choice.lighter = false;
    }
    if (w.unpaid) {
        // The combo budget had no charge for this swing: it does not register. A flick's stroke
        // goes straight to its transform attack (transforms never need charges).
        if (flick) {
            t.flick.phase = FlickPhase::Gap;
            LOG_INFO(Core,
                     "VR melee: #{} {} not registered (combo budget {}/{}): the flick's "
                     "transform attack serves the stroke",
                     w.serial, M::MoveKindName(want), w.budget_left, w.budget_cap);
            return;
        }
        UnpaidOpen(t, w, choice.row, choice.kind);
        return;
    }
    const bool made =
        OpenAttack(chr, t, w, arm, now, choice.row, choice.kind, want, choice.lighter, light, false,
                   w.since_counted_s,
                   blast || IsWhipRow(choice.row) ? WhipNearM : flick ? FlickNearM : DummyNearM,
                   flick ? SwingSource::BeforeTransform : SwingSource::Ordinary);
    if (blast && made && !g_dry_run) {
        namespace BB = VR::BloodBlast;
        g_blood_blast_cost = true; // (MeleeSiteA adds it: SpEffects are added there only)
        g_blood_blast_ffx_ns = now; // (BloodBlastFfxTick keeps its burst alive)
        B::Vec3 head{};
        if (DummyAt(chr, BB::BlastDummy, head)) {
            // (The fog parts as for any explosion: fog_impulse.h Burst.)
            VR::FogImpulse::bursts.Publish(now, VR::GameArea::Slot().load(std::memory_order_relaxed),
                                           VR::FogImpulse::Burst({head.x, head.y, head.z}, BB::BlastRadiusM));
        }
        LOG_INFO(Core, "VR bloodletter: BLAST #{} without the animation at the flail's head ({:.2f} {:.2f} "
                       "{:.2f})",
                 w.serial, head.x, head.y, head.z);
    }
    if (flick && !made && t.latch.active) {
        t.flick.phase = FlickPhase::Gap; // the transform attack serves the whole stroke
    }
}

// ---- A flick mid-swing (core/vr/melee_window.h FlickJoins) --------------------------------------

// The new form's hit dummy must reach the hand by then (updates at 60 fps; the transform's own
// clock: VR::GameFramesAt60).
constexpr u32 FlickPartWaitUpdates = 8;

const char* FlickPhaseName(FlickPhase p) {
    switch (p) {
    case FlickPhase::Old:
        return "old";
    case FlickPhase::Gap:
        return "gap";
    case FlickPhase::Live:
        return "live";
    case FlickPhase::Done:
        return "done";
    }
    return "?";
}

void FlickDone(TickState& t, const char* why) {
    FlickStroke& f = t.flick;
    if (f.phase == FlickPhase::Done) {
        return;
    }
    LOG_INFO(Core, "VR melee: #{} flick of transform #{}: no transform attack ({}; was {})",
             f.window, f.serial, why, FlickPhaseName(f.phase));
    f.phase = FlickPhase::Done;
    if (t.latch.serial == f.window && t.latch.active && !t.cur_live) {
        t.latch.active = false; // nothing alive for this window any more
        t.latch.done = true;
    }
}

// Every update, before the latch: a window joining the newest transform run, and the old form's
// attack ended as the switch is handed to the game (before the old part's dummies leave the blade:
// a capsule following a hidden part would sweep across the map).
void FlickTick(u8* chr, TickState& t, const Combat::MeleeWindow& w, bool have,
               const TransformRunInfo& run, s64 now) {
    FlickStroke& f = t.flick;
    const auto& ts = VR::Transform::GetTransformSettings();
    if (have && !w.powered && w.serial != 0 && w.serial != f.window && run.id != 0 && run.id != f.run &&
        !run.no_join && !(t.latch.serial == w.serial && t.latch.done)) {
        M::FlickJoinInput in{};
        in.enabled = g_physical && ts.flick;
        in.window = w.serial;
        in.open = w.open;
        in.open_ns = w.open_ns;
        in.close_ns = w.close_ns;
        in.run = run.id;
        in.run_active = run.active;
        in.switched = run.switched;
        in.press_ns = run.start_ns;
        in.now = now;
        if (M::FlickJoins(in)) {
            f = {};
            f.window = w.serial;
            f.run = run.id;
            f.serial = run.serial;
            f.to_b = run.to_b;
            f.style = run.style;
            f.phase = FlickPhase::Old;
            if (!run.switched && !run.flick) {
                TransformMakeFlick(run.id, w.serial); // the rest of the clip at the flick's pace
            }
            const M::MoveRow* row =
                ts.attack && t.variation >= 0 ? M::FindTransformMove(t.variation, run.to_b) : nullptr;
            LOG_INFO(Core,
                     "VR melee: #{} the stroke joins transform #{} ({}, {}; window {} {:.0f} ms "
                     "{} the squeeze): {}",
                     w.serial, run.serial, run.to_b ? "A->B" : "B->A",
                     run.switched ? "switched" : run.switch_asked ? "switching" : "before its switch",
                     w.open ? "open" : "closed",
                     std::abs(static_cast<double>(w.open_ns - run.start_ns)) * 1e-6,
                     w.open_ns <= run.start_ns ? "before" : "after",
                     row != nullptr ? fmt::format("the transform attack (judge {}, mv {}) after the "
                                                  "switch",
                                                  row->judge, row->mv)
                                    : std::string{ts.attack ? "no transform attack for this weapon "
                                                              "and direction: the new form's swing"
                                                            : "transform_attack=0: the new form's "
                                                              "swing"});
        }
    }
    if (f.phase == FlickPhase::Done || f.window == 0) {
        return;
    }
    if (!have || w.serial != f.window) {
        f.phase = FlickPhase::Done; // a newer window: this stroke is over
        return;
    }
    if (t.latch.serial == f.window && t.latch.done && !t.cur_live) {
        if (f.phase != FlickPhase::Live) {
            LOG_INFO(Core,
                     "VR melee: #{} flick of transform #{}: no transform attack (the stroke ended "
                     "{}; was {})",
                     f.window, f.serial,
                     run.switched ? "before the new form was in the hand" : "before the switch",
                     FlickPhaseName(f.phase));
        }
        f.phase = FlickPhase::Done; // the window is over (ended, refused)
        return;
    }
    if (run.id != f.run) {
        FlickDone(t, "a newer transform");
        return;
    }
    if (f.phase == FlickPhase::Old) {
        if (run.aborted) {
            f.phase = FlickPhase::Done; // stopped before its switch: the old form goes on
            LOG_INFO(Core, "VR melee: #{} transform #{} stopped before its switch: the stroke "
                           "goes on in the old form",
                     f.window, f.serial);
            return;
        }
        if (run.switch_asked || run.switched) {
            if (t.cur_live && t.cur.serial == f.window) {
                const Attack old = Finalize(chr, t, &w, "the form switches: the transform attack "
                                                        "takes over",
                                            now, true);
                f.old_hits = old.hits;
                f.old_created_ns = old.created_ns;
            }
            f.phase = FlickPhase::Gap;
            f.gap_ns = now;
        }
    }
    if (f.phase == FlickPhase::Gap && run.aborted) {
        FlickDone(t, "the transform stopped before its switch");
    }
}

// The stroke's attack after the switch (the latch's create or refresh while the hand-off is under
// way): the transform attack, or the new form's own row, once the new form's part is in the hand.
void FlickOpen(u8* chr, TickState& t, const Combat::MeleeWindow& w, float arm, s64 now) {
    FlickStroke& f = t.flick;
    const TransformRunInfo& run = TransformRun();
    if (run.id != f.run || run.aborted) {
        FlickDone(t, "the transform stopped before its switch");
        return;
    }
    if (!run.switched || t.style != f.style) {
        return; // the switch is not done yet
    }
    if (f.old_hits > 0 && g_unfold.chr == chr && g_unfold.hit_run != 0 &&
        g_unfold.hit_run == f.run) {
        // The Saw Cleaver's unfold already struck for this transform (SawUnfoldTick) and so did
        // this stroke before the switch: no transform attack on top (two hits per transform at
        // most). A stroke that has hit nothing yet goes on: its attack ended at the switch
        // (FlickTick), and without this one its blade passed through what it reached after it.
        FlickDone(t, "the unfolding blade already struck");
        return;
    }
    if (!w.open) {
        FlickDone(t, "the window closed before the new form was in the hand");
        return;
    }
    const auto want = static_cast<M::MoveKind>(std::min<u8>(w.kind, 2));
    const bool attack = VR::Transform::GetTransformSettings().attack;
    const M::MoveRow* row =
        attack && t.variation >= 0 ? M::FindTransformMove(t.variation, f.to_b) : nullptr;
    const bool transform = row != nullptr;
    M::MoveKind kind = want;
    bool lighter = false;
    const M::MoveRow* light = nullptr;
    if (row == nullptr && t.moves != nullptr) {
        const M::MoveChoice choice = M::ChooseMove(*t.moves, t.form_b, want);
        row = choice.row;
        kind = choice.kind;
        lighter = choice.lighter;
        light = M::ChooseMove(*t.moves, t.form_b, M::MoveKind::Light).row;
    }
    if (row == nullptr) {
        FlickDone(t, "the new form has no physical move");
        return;
    }
    // The new form's part must be in the hand (the game shows it the update after the switch). A
    // whip's: its handle (the transform attack's tip dummy rides the chain, paying out with the
    // flick: core/vr/bloodborne_whip.h).
    const bool whip = IsWhipRow(row) && row->Group() == WhipHandleDummy / 1000;
    B::Vec3 dmy{}, grip{};
    if (!DummyAt(chr, whip ? WhipHandleDummy : row->dmy1, dmy) ||
        !DummyAt(chr, RightWeaponDummy, grip) ||
        B::Length(dmy - grip) > AmygdalanArm::MarkerLimit(t.variation, t.form_b, FlickNearM)) {
        if (++f.waited > VR::GameFramesAt60(FlickPartWaitUpdates)) {
            FlickDone(t, "the new form's hit dummy never came to the hand");
        }
        return;
    }
    // Its cadence: the stroke's own, but a second hit of the same stroke (the old form's attack
    // already hit) counts from that attack (the game's own R1 -> trick attack takes 0.57 s).
    const float since =
        f.old_hits > 0 ? static_cast<float>(now - f.old_created_ns) * 1e-9f : w.since_counted_s;
    OpenAttack(chr, t, w, arm, now, row, kind, want, lighter, light, transform, since,
               whip ? WhipNearM : FlickNearM, SwingSource::AfterTransform);
    if (t.cur_live) {
        f.phase = FlickPhase::Live;
        t.cur.flick = true;
        {
            std::scoped_lock lock{g_attack_mutex};
            for (Attack& r : g_attacks) {
                if (r.serial == t.cur.serial && r.created_ns == t.cur.created_ns) {
                    r.flick = true;
                }
            }
        }
        if (w.budget_used > 0 && f.old_hits == 0) {
            // The combo budget: the stroke is the transform's now (charges back).
            Combat::PushMeleeEvent({Combat::MeleeEventKind::BudgetRefund, w.serial,
                                    static_cast<float>(w.budget_used), 0.0f, now,
                                    "a flick before its own attack hit anything"});
        }
        LOG_INFO(Core,
                 "VR melee: #{} flick of transform #{}: {} {:.0f} ms after the squeeze, {:.0f} ms "
                 "after the switch ({} updates waited for the new part)",
                 f.window, f.serial,
                 transform ? fmt::format("the TRANSFORM ATTACK (judge {})", row->judge)
                           : fmt::format("the new form's {} row (judge {})",
                                         M::MoveKindName(kind), row->judge),
                 static_cast<double>(now - run.start_ns) * 1e-6,
                 static_cast<double>(now - run.switched_ns) * 1e-6, f.waited);
    } else {
        f.phase = FlickPhase::Done;
    }
}

// The lit Boom Hammer's explosion armed by a hit (ArmBoomBlast): its clip's FFX on the head and
// its sounds at the contact, once; the charged blast row refreshed on BoomBlastSlot for BlastNs
// (each pose tick; the game ends it the first update it is not), while the lit hammer is in hand.
void BoomBlastTick(u8* chr, const TickState& t, s64 now) {
    bool let_off = false;
    BoomBlastState b{};
    {
        std::scoped_lock lock{g_attack_mutex};
        if (g_boom.pending) {
            g_boom.pending = false;
            g_boom.until_ns = g_boom.blast_bid >= 0 ? now + VR::BoomBlast::BlastNs : 0;
            let_off = true;
        } else if (g_boom.until_ns == 0 || now > g_boom.until_ns) {
            return;
        }
        b = g_boom;
    }
    // Only with the lit hammer still in hand, and never a stale one (a load, a long stall).
    const bool lit = t.variation == VR::BoomBlast::Variation && t.form_b;
    if (!lit || now - b.hit_ns > 250'000'000 || g_dry_run) {
        if (let_off) {
            LOG_INFO(Core, "VR melee: #{} Boom Hammer explosion not let off ({})", b.serial,
                     g_dry_run ? "dry run" : !lit ? "the lit hammer is no longer in hand"
                                                  : "too late after the hit");
        }
        return;
    }
    if (let_off) {
        int effects = 0;
        for (const s32 ffx : b.blast.ffx) {
            if (ffx >= 0 && SpawnClipEffect(chr, ffx, VR::BoomBlast::HeadDummy)) {
                ++effects;
            }
        }
        std::array<u64, 3> sounds{};
        for (size_t i = 0; i < b.blast.sounds.size(); ++i) {
            sounds[i] = Sound(b.blast.sounds[i], b.at);
        }
        // The blast spends the fire, whatever it hit (the presenter puts it out).
        Combat::PushMeleeEvent({Combat::MeleeEventKind::Blast, b.serial,
                                b.blast_bid >= 0 ? 1.0f : 0.0f, 0.0f, now, "explosion"});
        LOG_INFO(Core,
                 "VR melee: #{} Boom Hammer EXPLOSION on {} at {}: {} of FFX {} / {} on {}, sounds "
                 "{} {} {} (h={:#x} {:#x} {:#x}){}, {:.0f} ms after the hit",
                 b.serial, b.what, V3(b.at), effects, b.blast.ffx[0], b.blast.ffx[1],
                 VR::BoomBlast::HeadDummy, b.blast.sounds[0], b.blast.sounds[1], b.blast.sounds[2],
                 sounds[0], sounds[1], sounds[2],
                 b.blast_bid >= 0 ? fmt::format(", the blast {} for {} ms", b.blast_bid,
                                                VR::BoomBlast::BlastNs / 1'000'000)
                                  : std::string{},
                 static_cast<double>(now - b.hit_ns) * 1e-6);
    }
    if (b.blast_bid >= 0 && now <= b.until_ns) {
        if (u8* const module = Module(chr, OffsetAttackModule); module != nullptr) {
            g_invoke(module, b.blast_bid, 0, BoomBlastSlot, 1);
        }
    }
}

// A contact-held whip attack's later lashes (melee_window.h Window::lashes, WhipLashStamina): each
// pays the light lash's share of the game's cost (the attack's own rule) and pauses the regen for
// the light move's recovery, as a new attack would. False: the stamina ran out before one, which
// is not paid (the caller ends the attack: the next lash is a new swing, refused at no stamina).
bool PayCarriedLashes(u8* chr, TickState& t, u16 lashes) {
    const M::SwingStamina& rule = t.cur.stamina_rule;
    const s32 variation = t.cur.weapon_variation;
    const VR::Whip::WhipMoves* const whip = VR::Whip::FindWhip(variation);
    u8* const data = Module(chr, L::OffsetDataModule);
    while (t.lashes_paid < lashes) {
        if (!rule.charge || !WhipLashStamina(variation, t.cur.form_b) || whip == nullptr ||
            data == nullptr || g_dry_run) {
            t.lashes_paid = lashes; // free swings (melee_stamina_pct=0), not a lash rule, or nothing to pay from
            return true;
        }
        const s32 before = Read<s32>(data + OffsetStamina);
        if (rule.refuse_empty && before <= 0) {
            LOG_INFO(Core, "VR melee: #{} carried lash {}: no stamina ({}), the attack ends",
                     t.cur.serial, t.lashes_paid + 1, before);
            return false;
        }
        const s32 cost = M::PartialCost(whip->rows[0].stamina, rule.pct);
        const s32 after = std::max(before - cost, M::StaminaFloor);
        std::memcpy(data + OffsetStamina, &after, sizeof(after));
        ++t.lashes_paid;
        if (rule.regen_pause && g_regen) {
            t.regen_left = std::max(t.regen_left, VR::Whip::WhipRecover(variation, 0));
        }
        static std::atomic<u32> told{0};
        if (told.fetch_add(1, std::memory_order_relaxed) < 40) {
            LOG_INFO(Core, "VR melee: #{} carried lash {}: stamina {} -> {} ({}% of {})", t.cur.serial,
                     t.lashes_paid, before, after, rule.pct, whip->rows[0].stamina);
        }
    }
    return true;
}

void Refresh(u8* chr, TickState& t, const Combat::MeleeWindow& w, s64 now) {
    u8* const module = Module(chr, OffsetAttackModule);
    if (module == nullptr || (!t.cur_live && !t.unpaid_live) || t.cur.row == nullptr) {
        return;
    }
    const bool unpaid = !t.cur_live; // the combo budget's: no attack to keep alive
    const u32 slot = FirstSlot + (t.cur.serial & 1);
    u8 ok = 1;
    if (!g_dry_run && !unpaid) {
        // Never recreate a contact sweep or a relocated hit here: it would
        // spend stamina again and reset the hit list (and a punch's or the arrow's moved hit:
        // the arrow would hit with the sword's dummies again).
        const bool pinned_attack =
            M::Rakuyo::IsRear(t.cur.weapon_variation, t.cur.form_b, t.cur.row) ||
            t.cur.weapon_variation == VR::Tricks::KosRuneVariation ||
            M::KosPunchInFormB(t.cur.weapon_variation, t.cur.form_b, t.cur.row->judge) ||
            M::Bowblade::IsArrowAttack(t.cur.weapon_variation, t.cur.form_b, t.cur.row->judge);
        if ((t.cur.contact_hold || pinned_attack) &&
            (Read<u32>(module + OffsetAttackSlots + slot * 8) != t.cur.handle ||
             HitEntry(t.cur.handle, t.cur.bid) == nullptr)) {
            Finalize(chr, t, &w, "physical attack lost its native attack", now);
            t.latch.active = false;
            t.latch.done = true;
            return;
        }
        // A carried whip attack's later lashes pay their stamina (PayCarriedLashes); none left:
        // it ends, and the next lash is a new swing (refused at no stamina: the dull buzz).
        if (t.cur.contact_hold && w.serial == t.cur.serial && w.carried_lashes > t.lashes_paid &&
            !PayCarriedLashes(chr, t, w.carried_lashes)) {
            Finalize(chr, t, &w, "no stamina for the carried lash", now);
            t.latch.active = false;
            t.latch.done = true;
            return;
        }
        // (A new attack here would cost the swing's share again: it must not happen, logged.)
        ok = Invoke(chr, module, t.cur.bid, slot, t.cur.row->stamina, t.cur.stamina_rule);
        const u32 handle = Read<u32>(module + OffsetAttackSlots + slot * 8);
        if (handle != t.cur.handle) {
            // The game ended it and made a new one (it must not: a second hit list, stamina).
            LOG_WARNING(Core, "VR melee: #{} the attack's handle changed {:#x} -> {:#x}",
                        t.cur.serial, t.cur.handle, handle);
            std::scoped_lock lock{g_attack_mutex};
            for (Attack& r : g_attacks) {
                if (r.serial == t.cur.serial && r.created_ns == t.cur.created_ns) {
                    r.handle = handle;
                }
            }
            t.cur.handle = handle;
        }
    }
    ++t.cur_frames;
    (void)ok;
    // The quick draw's capsule follows the swing, not only where the blade is (the user,
    // 2026-11-20 night: "it needs to properly account for the swing"): the game tests it where
    // the blade is at each update, some 30 a second, and a fast draw's tip goes 1.2-1.6 m between
    // two. Its radius is widened by half the blade's travel since the last (chikage.h
    // DrawSweepRadius): the capsules of two updates overlap and nothing the blade passed within
    // DrawRadiusM of between them is skipped (a wide cut ending on the right still takes the
    // enemy ahead it crossed); several enemies alike.
    // VR_CHIKAGE_LOG: every frame, the nearest live enemy's hurt capsule from the swept blade (the
    // path between the two updates, in four steps), the travel and the radius set.
    static const bool draw_watch = std::getenv("VR_CHIKAGE_LOG") != nullptr;
    static u32 sweep_serial = 0; // Game:Main only
    static B::Vec3 sweep_a{}, sweep_b{};
    if (w.serial == t.cur.serial && w.chikage_draw_weapon >= 0 && t.cur.row != nullptr && !unpaid) {
        B::Vec3 a{}, b{};
        if (DummyAt(chr, t.cur.row->dmy1, a) && DummyAt(chr, t.cur.row->dmy2, b)) {
            const bool have_prev = sweep_serial == t.cur.serial;
            const B::Vec3 pa = have_prev ? sweep_a : a, pb = have_prev ? sweep_b : b;
            const float travel = std::max(B::Length(a - pa), B::Length(b - pb));
            sweep_serial = t.cur.serial;
            sweep_a = a;
            sweep_b = b;
            u8* const entry = HitEntry(t.cur.handle, t.cur.bid);
            const float radius = VR::Chikage::DrawSweepRadius(travel);
            if (entry != nullptr && !g_dry_run) {
                std::memcpy(entry + OffsetEntryRadius, &radius, sizeof(radius));
            }
            if (draw_watch) {
                static EnemyCapsules caps; // Game:Main only
                float best = 99.0f;
                if (GatherEnemyCapsules((a + b) * 0.5f, 4.0f, 1.0f, caps) > 0) {
                    const auto e = [](B::Vec3 p) { return Evade::Vec3{p.x, p.y, p.z}; };
                    for (int step = 0; step <= 4; ++step) {
                        const float s = static_cast<float>(step) * 0.25f;
                        const B::Vec3 sa = pa + (a - pa) * s, sb = pb + (b - pb) * s;
                        for (size_t c = 0; c < caps.count && c < EnemyCapsules::Max; ++c) {
                            Evade::Vec3 p{}, q{};
                            const float d2 = Evade::SegSegClosest(e(sa), e(sb), e(caps.capsules[c].a),
                                                                  e(caps.capsules[c].b), p, q);
                            best = std::min(best, std::sqrt(std::max(d2, 0.0f)) - caps.capsules[c].radius);
                        }
                    }
                }
                LOG_INFO(Core,
                         "VR chikage: draw #{} f{}: the swept blade {} from the nearest enemy, "
                         "travel {:.0f} cm, capsule {:.0f} cm round it, tip {:.1f} m/s",
                         t.cur.serial, t.cur_frames,
                         best < 90.0f ? fmt::format("{:.0f} cm", best * 100.0f) : std::string{"> 4 m"},
                         travel * 100.0f, radius * 100.0f, w.tip_speed);
            }
        }
    }
    // The classifier's verdict on a heavy window (a wound-up swing judged light), and the blade's
    // speed for the damage hook.
    const bool judged_light = w.serial == t.cur.serial && w.verdict_known && w.verdict == 0 &&
                              t.cur.kind != M::MoveKind::Light && !t.cur.transform;
    t.cur.verdict_light = t.cur.verdict_light || judged_light;
    if (!unpaid) {
        std::scoped_lock lock{g_attack_mutex};
        for (Attack& r : g_attacks) {
            if (r.serial == t.cur.serial && r.created_ns == t.cur.created_ns) {
                r.verdict_light = r.verdict_light || judged_light;
                if (w.serial == t.cur.serial) {
                    r.tip = w.tip_speed;
                    r.hand_peak = w.hand_peak; // a hit after the next window opened keeps it
                    r.hand_tracking_lost = w.hand_tracking_lost;
                    r.verdict_known = r.verdict_known || w.verdict_known;
                    if (!r.transform) {
                        r.heavy_speed = w.heavy_speed;
                    }
                    r.force_peak = std::max(r.force_peak, w.force_peak);
                    r.tip_peak = w.tip_peak;
                    r.arc_peak = w.arc_peak;
                    // Two-handed (both hands moved): known once the left hand has moved.
                    r.two_hand = VR::TwoHand::CombineSwingFactor(
                        r.two_hand, std::clamp(w.two_hand, 0.5f, 2.0f));
                    r.two_handed = r.two_handed || w.two_handed;
                }
                if (r.plunge) {
                    r.drop_m = std::max(r.drop_m, t.air.Drop(now, PlungeConfig()));
                    t.cur.drop_m = r.drop_m;
                }
            }
        }
    }
    const auto& ms = VR::Melee::GetMeleeSettings();
    B::Vec3 base{}, tip{};
    bool have_base = DummyAt(chr, t.trail_base, base);
    bool have_tip = DummyAt(chr, t.trail_tip, tip);
    if (!t.trail_checked) {
        t.trail_checked = true;
        B::Vec3 grip{};
        const bool have_grip = DummyAt(chr, RightWeaponDummy, grip);
        const float near_m = AmygdalanArm::MarkerLimit(t.variation, t.form_b,
            M::Kos::MarkerLimit(t.variation, IsWhipRow(t.cur.row) ? WhipNearM : DummyNearM));
        const auto on_part = [&](bool have, B::Vec3 p) {
            return have && (!have_grip || B::Length(p - grip) <= near_m);
        };
        const bool base_ok = on_part(have_base, base);
        const bool tip_ok = on_part(have_tip, tip);
        if (!base_ok || !tip_ok) {
            // A dummy of the clip's trail that is not on the part in hand (the Saw Cleaver's form
            // B names 101, its part has 100) is replaced by the default end, 100 at the tip or
            // the row's second dummy; the other one is kept (its form-B trail 12100 -> 12110,
            // tip to mid-blade, as the game's clip), the clip's FFX only while one of its own
            // dummies is.
            const s32 group = t.cur.row->Group();
            const s32 def_base = group * 1000 + 100;
            const s32 def_tip = t.cur.row->dmy2 >= 0 ? t.cur.row->dmy2 : group * 1000 + 110;
            const s32 old_base = t.trail_base;
            const s32 old_tip = t.trail_tip;
            if (!base_ok) {
                t.trail_base = def_base;
            }
            if (!tip_ok) {
                t.trail_tip = def_tip;
            }
            if (t.trail_base == t.trail_tip || (!base_ok && !tip_ok)) {
                t.trail_base = def_base;
                t.trail_tip = def_tip;
                t.trail_ffx = TrailFfx;
            }
            if (g_log >= 1) {
                LOG_INFO(Core, "VR melee: #{} trail dummies {} / {} not on the part; {} / {} (FFX {})",
                         t.cur.serial, old_base, old_tip, t.trail_base, t.trail_tip, t.trail_ffx);
            }
            have_base = DummyAt(chr, t.trail_base, base);
            have_tip = DummyAt(chr, t.trail_tip, tip);
        }
    }
    if (w.committed && !t.whoosh_done && ms.whoosh) {
        t.whoosh_done = true;
        const B::Vec3 at = have_base && have_tip ? (base + tip) * 0.5f : base;
        const u64 h = Sound(t.whoosh, at);
        if (g_log >= 1) {
            LOG_INFO(Core, "VR melee: #{} whoosh {} at {} (h={:#x}), trail FFX {} {} -> {}{}",
                     t.cur.serial, t.whoosh, V3(at), h, t.trail_ffx, t.trail_base, t.trail_tip,
                     have_base && have_tip ? "" : " (no dummies: no trail)");
        }
    }
    // (The Bowblade's arrow draws none: SetSwingFx; its dummies only place the whoosh.)
    const bool arrow_stab =
        M::Bowblade::IsArrowAttack(t.cur.weapon_variation, t.cur.form_b, t.cur.row->judge);
    if (ms.trail && g_trail && have_base && have_tip && !arrow_stab && !g_dry_run) {
        u8* const ctl = chr + OffsetSfxCtl;
        if (Read<u8*>(ctl) == g_base + SfxCtlVtableRva) {
            g_blade_ffx(ctl, TrailSlot, t.trail_ffx, &t.trail_base, &t.trail_tip);
        }
    }
    // The capsule against the blade (VR_MELEE_LOG): the hit entry's end A this frame, where it was
    // before, and the dummy it hangs from.
    if (!unpaid && (g_log >= 2 || (g_log >= 1 && t.cur_frames <= 4))) {
        u8* const entry = HitEntry(t.cur.handle, t.cur.bid);
        B::Vec3 dmy{};
        const bool have_dmy = DummyAt(chr, t.cur.row->dmy1, dmy);
        if (entry != nullptr) {
            const B::Vec3 a{Read<float>(entry + OffsetEntryA),
                            Read<float>(entry + OffsetEntryA + 4),
                            Read<float>(entry + OffsetEntryA + 8)};
            const B::Vec3 prev{Read<float>(entry + OffsetEntryPrev),
                               Read<float>(entry + OffsetEntryPrev + 4),
                               Read<float>(entry + OffsetEntryPrev + 8)};
            LOG_INFO(Core,
                     "VR melee: #{} f{} capsule A {} (prev {}, moved {:.1f} cm) radius {:.2f} | "
                     "dmy {} {} -> A {:.1f} mm | last frame's dmy -> A {:.1f} mm",
                     t.cur.serial, t.cur_frames, V3(a), V3(prev), B::Length(a - prev) * 100.0f,
                     Read<float>(entry + OffsetEntryRadius), t.cur.row->dmy1, V3(dmy),
                     have_dmy ? B::Length(a - dmy) * 1000.0f : -1.0f,
                     B::LengthSq(t.last_a) > 0.0f ? B::Length(a - t.last_a) * 1000.0f : -1.0f);
        } else if (g_log >= 2) {
            LOG_INFO(Core, "VR melee: #{} f{} no hit entry for handle {:#x} | dmy {} {}",
                     t.cur.serial, t.cur_frames, t.cur.handle, t.cur.row->dmy1, V3(dmy));
        }
        if (have_dmy) {
            t.last_a = dmy;
        }
    }
    (void)now;
}

void LogStats(TickState& t, s64 now) {
    if (now - t.last_stats_ns < StatusLogNs || g_stats.windows.load() == 0) {
        return;
    }
    t.last_stats_ns = now;
    LOG_INFO(Core,
             "VR melee: STATS windows={} attacks={} failed={} denied={} aborted={} refunds={} "
             "hits={} walls={} viscerals={} telegraphs={} unpaid={} buffered={} (opened {})",
             g_stats.windows.load(), g_stats.created.load(), g_stats.failed.load(),
             g_stats.denied.load(), g_stats.aborted.load(), g_stats.refunds.load(),
             g_stats.hits.load(), g_stats.walls.load(), g_stats.viscerals.load(),
             g_stats.telegraphs.load(), g_stats.unpaid.load(), g_stats.buffered.load(),
             g_stats.buffer_opened.load());
}

// ---- The map-hit detour (DamageStep) ------------------------------------------------------------

u32 PS4_SYSV_ABI MeleeMapHit(u8* module, u8* /*map*/, u8* res, u32 /*soft*/) {
    if (!g_physical || res == nullptr || !Plausible(module)) {
        return 0;
    }
    u8* const player = MainPlayer();
    if (player == nullptr || Read<u8*>(module + L::OffsetOwner) != player) {
        return 0;
    }
    const s64 now = NowNs();
    const s32 bid = Read<s32>(res + ResBid);
    const u32 handle = Read<u32>(res + ResHandle);
    u32 serial = 0;
    bool report = false;
    bool whip = false;
    Attack claimed{};
    {
        std::scoped_lock lock{g_attack_mutex};
        Attack* a = FindAttack(bid, handle, now);
        if (a == nullptr) {
            // A whip's capsules 1-3 down the chain come with other handles (as in MeleeDamage).
            a = FindAttack(bid, 0, now);
            if (a != nullptr && !IsWhipRow(a->row) &&
                !(a->weapon_variation == 2500 && a->form_b)) {
                a = nullptr;
            }
        }
        if (a == nullptr && BoomBlastBidLocked(bid, now)) {
            // The lit Boom Hammer's charged blast on the ground or a wall: an explosion, never
            // the canned bounce (its swing reported the clank already).
            return 1;
        }
        if (a == nullptr) {
            // No swing claims it (its window and grace are over, the chain still on the floor):
            // while we drive the Beast Cutter's or the Threaded Cane's chain it is that chain's,
            // and the game's canned bounce took both arms (the 2026-11-08 Cutter runs; the Cane's
            // "hit a wall" on every touch of geometry, 2026-11-09): the chain never staggers the
            // hunter; nor does the Kos Parasite's tendril (101). Otherwise (the cane's own form,
            // every other weapon) the game's own.
            if (const WhipChainState chain = WhipChainNow(now);
                chain.applies &&
                (chain.variation == 2400 || chain.variation == 2200 || chain.variation == 101)) {
                static s64 logged_ns = 0;
                if (now - logged_ns > 500 * Ms) {
                    logged_ns = now;
                    LOG_INFO(Core, "VR melee: a wall touch of the whip's chain after its swing (bid {} "
                                   "handle {:#x}): the game's bounce suppressed", bid, handle);
                }
                return 1;
            }
            return 0;
        }
        serial = a->serial;
        whip = IsWhipRow(a->row) || (a->weapon_variation == 2500 && a->form_b);
        // The first contact only: a blade dragged along a wall touches it every frame.
        report = ++a->walls == 1;
        a->last_wall_ns = now;
        claimed = *a;
        // (A wall struck before the verdict without the force: no heavy's blast, as an enemy.)
        claimed.verdict_light =
            claimed.verdict_light || (!claimed.transform &&
                                      M::HitIsLight(
                                          claimed.kind, claimed.verdict_known, claimed.force_peak,
                                          claimed.heavy_speed, claimed.armed,
                                          static_cast<float>(now - claimed.created_ns) * 1e-9f));
        // A lit hammer can already have earned its heavy explosion without an enemy hit.
        if (report && claimed.row &&
            VR::BoomBlast::Of(claimed.weapon_variation, claimed.form_b, claimed.row->judge,
                              claimed.verdict_light, claimed.transform).Valid()) {
            a->strong_contact = true;
        }
    }
    if (report) {
        const B::Vec3 at{Read<float>(res + ResPosition), Read<float>(res + ResPosition + 4),
                         Read<float>(res + ResPosition + 8)};
        ArmBoomBlast(claimed, at, "the ground or a wall", now); // (a lit heavy or charged)
        g_stats.walls.fetch_add(1, std::memory_order_relaxed);
        if (!whip) {
            // (A whip's chain metres out on the floor does not catch the hand: the clank only.)
            g_bite_wall.store(true, std::memory_order_relaxed);
            g_bite_hold.store(0.06f, std::memory_order_relaxed);
            g_bite_ns.store(now, std::memory_order_release);
        }
        Combat::PushMeleeEvent({Combat::MeleeEventKind::Wall, serial, 1.0f, 0.0f, now, ""});
        LOG_INFO(Core,
                 "VR melee: #{} WALL at {} (bid {} atk {}): the game's bounce suppressed, t={:.3f}",
                 serial, V3(at), bid, Read<s32>(res + ResAtkParam),
                 static_cast<double>(now) * 1e-9);
    }
    return 1; // never the canned wall bounce for a physical swing (sparks and sound stay)
}

bool InstallMapHit(u8* module) {
    if (std::memcmp(module + MapHitRva, MapHitSig.data(), MapHitSig.size()) != 0) {
        LOG_WARNING(Core, "VR melee: map-hit detour NOT installed: {:#x} differs (live {})",
                    MapHitRva, Hook::HexBytes(module + MapHitRva, MapHitSig.size()));
        return false;
    }
    using namespace Xbyak::util;
    auto& c = *g_code;
    c.align(16);
    auto* const entry = const_cast<u8*>(c.getCurr());
    Xbyak::Label suppress;
    // Entry rsp = 8 (mod 16); five pushes: 0 (mod 16) at the call.
    c.push(rbp);
    c.mov(rbp, rsp);
    c.push(rbx);
    c.push(r12);
    c.push(r13);
    c.push(r14);
    c.mov(rbx, rdi);
    c.mov(r12, rsi);
    c.mov(r13, rdx);
    c.mov(r14, rcx);
    c.mov(rax, reinterpret_cast<u64>(&MeleeMapHit));
    c.call(rax);
    c.test(eax, eax);
    c.jnz(suppress);
    c.mov(rdi, rbx);
    c.mov(rsi, r12);
    c.mov(rdx, r13);
    c.mov(rcx, r14);
    c.pop(r14);
    c.pop(r13);
    c.pop(r12);
    c.pop(rbx);
    c.pop(rbp);
    for (const u8 b : MapHitSig) { // the original function, verbatim
        c.db(b);
    }
    c.L(suppress);
    c.xor_(eax, eax);
    c.pop(r14);
    c.pop(r13);
    c.pop(r12);
    c.pop(rbx);
    c.pop(rbp);
    c.ret();
    c.ready();
    u8* const at = module + MapHitRva;
    if (!Hook::MakeWritable(at, MapHitPatchLen)) {
        LOG_ERROR(Core, "VR melee: could not make {:#x} writable; map-hit detour not installed",
                  MapHitRva);
        return false;
    }
    Hook::WriteJump(at, MapHitPatchLen, entry);
    return true;
}

// ---- The telegraph (main-player update) ---------------------------------------------------------

u32 g_telegraph_handled = 0;
std::atomic<s64> g_telegraph_sent_ns{0}; // the last notice we sent (the AI log tells it apart)
std::atomic<u32> g_telegraph_sent{0};
// Why a swing cannot attack now (the pose tick's last gate; nullptr: it can).
std::atomic<const char*> g_gate_block{"not read yet"};

// A new telegraph from the presenter: the game's own attack notices, as a vanilla attack's start
// sends them (HKS act 6 -> vt+0x440; the clip's first frame -> message 7), in the same update
// stage (PlayerIns::Update: vanilla's R1 input check calls vt+0x440 here too). Nothing of the
// hunter's own state changes: no attack type, no animation, no flag.
void TelegraphTick(u8* player, s64 now) {
    Combat::MeleeTelegraph tg{};
    if (!g_telegraph || !Combat::LatestMeleeTelegraph(tg) || tg.serial == g_telegraph_handled) {
        return;
    }
    g_telegraph_handled = tg.serial;
    const char* skipped = nullptr;
    u8* const vtable = Read<u8*>(player);
    const u8* data = Module(player, L::OffsetDataModule);
    if (VR::Melee::GetMeleeSettings().telegraph == 0) {
        skipped = "melee_telegraph=off";
    } else if (now - tg.ns > TelegraphMaxAgeNs) {
        skipped = "stale";
    } else if (VR::IsGameMenuOpen() || VR::CinematicActive()) {
        skipped = "menu or cinematic";
    } else if (data == nullptr || Read<s32>(data + OffsetHp) <= 0) {
        skipped = "dead";
    } else if (const char* block = g_gate_block.load(std::memory_order_relaxed); block != nullptr) {
        skipped = block; // no swing can follow (a dodge, a hit taken, a transform, ...)
    } else if (!Plausible(vtable) ||
               Read<u8*>(vtable + SlotNotifyAttack) != g_base + NotifyAttackRva ||
               Read<u8*>(vtable + SlotParryTiming) != g_base + ParryTimingRva) {
        skipped = "not the player's notices";
    }
    if (skipped == nullptr) { // (also in a dry run: a notice is no attack; the AI tests use it)
        g_telegraph_sent_ns.store(now, std::memory_order_relaxed);
        g_telegraph_sent.store(tg.serial, std::memory_order_relaxed);
        reinterpret_cast<NotifyAttackFn>(g_base + NotifyAttackRva)(player, AttackTypeRight);
        reinterpret_cast<ParryTimingFn>(g_base + ParryTimingRva)(player);
        g_stats.telegraphs.fetch_add(1, std::memory_order_relaxed);
    }
    LOG_INFO(Core, "VR melee: telegraph #{} ({}{}): {} {:.0f} ms after the presenter{}", tg.serial,
             tg.why != nullptr ? tg.why : "",
             tg.window != 0 ? fmt::format(", window #{}", tg.window) : std::string{},
             skipped != nullptr ? fmt::format("skipped ({})", skipped)
                                : std::string{"the AIs got the attack notice (FindAttack) and "
                                              "the parry timing"},
             static_cast<double>(now - tg.ns) * 1e-6, "");
}

// VR_MELEE_AI_LOG (tests): every AI's FindAttack timer, read every main-player update: a notice
// (the timer jumps to 1: ours, or the game's own for a vanilla attack), the interrupt (back to 0),
// and the animations of the AIs' characters within AiWatchM of the hunter (new ids only), so a
// step, guard or counter can be matched with the notice before it.
struct AiWatch {
    u8* ai{nullptr};
    u8* chr{nullptr};
    float timer{0.0f};
    s64 notice_ns{0}; // the newest notice (0: none pending)
    u32 notice_serial{0};
    const u8* ring{nullptr};
    s32 ring_write{-1};
    s32 last_id{-1};
    bool seen{false};
};
std::array<AiWatch, 48> g_ai{};
s64 g_ai_list_ns = 0;
constexpr float AiWatchM = 8.0f;

B::Vec3 ChrPos(const u8* chr) {
    u8* const ctrl = Read<u8*>(chr + L::OffsetChrCtrl);
    if (!Plausible(ctrl)) {
        return {1e9f, 1e9f, 1e9f};
    }
    const u8* w = ctrl + OffsetCtrlWorld;
    return {Read<float>(w + 0x0C), Read<float>(w + 0x1C), Read<float>(w + 0x2C)};
}

u8* AiChr(u8* ai) {
    u8* const accessor = Read<u8*>(ai);
    u8* const vtable = Plausible(accessor) ? Read<u8*>(accessor) : nullptr;
    u8* const fn = Plausible(vtable) ? Read<u8*>(vtable + SlotAiChr) : nullptr;
    if (!Plausible(fn) || fn < g_base || fn >= g_base + ChrInsVtableRva) { // (code is below)
        return nullptr;
    }
    u8* const chr = reinterpret_cast<AiChrFn>(fn)(accessor);
    if (!Plausible(chr)) {
        return nullptr;
    }
    u8* const cv = Read<u8*>(chr);
    return cv == g_base + ChrInsVtableRva || cv == g_base + EnemyInsVtableRva ? chr : nullptr;
}

void AiWatchTick(u8* player, s64 now) {
    u8* const mgrs = Read<u8*>(g_base + AiManagersRva);
    if (!Plausible(mgrs)) {
        return;
    }
    const s32 count = std::min(Read<s32>(mgrs + OffsetAiManagerCount), 8);
    u8* const array = Read<u8*>(mgrs + OffsetAiManagerArray);
    if (count <= 0 || !Plausible(array)) {
        return;
    }
    for (AiWatch& a : g_ai) {
        a.seen = false;
    }
    const B::Vec3 me = ChrPos(player);
    u32 total = 0;
    for (s32 m = 0; m < count; ++m) {
        u8* const mgr = array + static_cast<size_t>(m) * AiManagerSize;
        u8* p = Read<u8*>(mgr + OffsetAiListBegin);
        u8* const end = Read<u8*>(mgr + OffsetAiListEnd);
        for (int k = 0; k < 256 && Plausible(p) && p < end; ++k, p += 8) {
            u8* const entry = Read<u8*>(p);
            u8* const think = Plausible(entry) ? Read<u8*>(entry + OffsetAiEntryThink) : nullptr;
            u8* const ai = Plausible(think) ? Read<u8*>(think) : nullptr;
            u8* const obs = Plausible(ai) ? Read<u8*>(ai + OffsetAiObserver) : nullptr;
            if (!Plausible(obs)) {
                continue;
            }
            ++total;
            AiWatch* slot = nullptr;
            for (AiWatch& a : g_ai) {
                if (a.ai == ai) {
                    slot = &a;
                    break;
                }
            }
            if (slot == nullptr) {
                for (AiWatch& a : g_ai) {
                    if (a.ai == nullptr) {
                        slot = &a;
                        *slot = {};
                        slot->ai = ai;
                        slot->chr = AiChr(ai);
                        slot->timer = Read<float>(obs + OffsetObsTimer);
                        break;
                    }
                }
            }
            if (slot == nullptr) {
                continue;
            }
            slot->seen = true;
            const float timer = Read<float>(obs + OffsetObsTimer);
            const float threshold = Read<float>(obs + OffsetObsThreshold);
            const float dist = slot->chr != nullptr ? B::Length(ChrPos(slot->chr) - me) : -1.0f;
            if (timer > slot->timer + 0.5f) {
                // A notice: ours if we sent one this update or the last few.
                const bool ours =
                    now - g_telegraph_sent_ns.load(std::memory_order_relaxed) < 100'000'000;
                slot->notice_ns = now;
                slot->notice_serial = ours ? g_telegraph_sent.load(std::memory_order_relaxed) : 0;
                LOG_INFO(Core,
                         "VR melee: AI {} (chr {}, {:.1f} m) NOTICE from {}: FindAttack timer "
                         "{:.2f} -> {:.2f}, fires after {:.2f} of it (entry {} think==entry {})",
                         fmt::ptr(ai), fmt::ptr(slot->chr), dist,
                         ours ? fmt::format("our telegraph #{}", slot->notice_serial)
                              : std::string{"the game (a vanilla attack)"},
                         slot->timer, timer, threshold, fmt::ptr(entry), ai == entry ? 1 : 0);
            } else if (slot->notice_ns != 0 && timer <= 0.0f && slot->timer > 0.0f) {
                LOG_INFO(Core,
                         "VR melee: AI {} (chr {}, {:.1f} m) FINDATTACK interrupt {:.0f} ms after "
                         "the notice{} (interrupt bits {:#x})",
                         fmt::ptr(ai), fmt::ptr(slot->chr), dist,
                         static_cast<double>(now - slot->notice_ns) * 1e-6,
                         slot->notice_serial != 0
                             ? fmt::format(" (telegraph #{})", slot->notice_serial)
                             : std::string{},
                         Read<u64>(ai + OffsetAiInterrupts));
                slot->notice_ns = 0;
            }
            slot->timer = timer;
            // The character's new animations while it is near.
            if (slot->chr == nullptr || dist < 0.0f || dist > AiWatchM) {
                slot->ring = nullptr;
                continue;
            }
            if (u8* const cd = g_ai_god ? Module(slot->chr, L::OffsetDataModule) : nullptr;
                cd != nullptr) {
                const s32 hp = Read<s32>(cd + OffsetHp);
                const s32 max = Read<s32>(cd + OffsetHp + 4);
                if (hp > 0 && hp < max && max < 100000) {
                    std::memcpy(cd + OffsetHp, &max, sizeof(max)); // test only: never dies
                }
            }
            u8* const ta = Module(slot->chr, L::OffsetTimeActModule);
            if (ta == nullptr || Read<u8*>(ta) != g_base + L::TimeActVtableRva) {
                continue;
            }
            const s32 write = Read<s32>(ta + L::OffsetTimeActWrite);
            if (write < 0 || write >= L::TimeActRingSize) {
                continue;
            }
            if (ta != slot->ring) {
                slot->ring = ta;
                slot->ring_write = write;
                continue;
            }
            for (s32 i = 0;
                 i < (write - slot->ring_write + L::TimeActRingSize) % L::TimeActRingSize; ++i) {
                const s32 index = (slot->ring_write + i) % L::TimeActRingSize;
                const s32 id = Read<s32>(ta + L::OffsetTimeActRing + index * L::TimeActEntrySize);
                if (id == slot->last_id) {
                    continue;
                }
                slot->last_id = id;
                const s64 since = g_telegraph_sent_ns.load(std::memory_order_relaxed);
                LOG_INFO(Core, "VR melee: AI chr {} anim {} ({:.1f} m){}", fmt::ptr(slot->chr), id,
                         dist,
                         since != 0 && now - since < 3'000'000'000
                             ? fmt::format(", {:.0f} ms after telegraph #{}",
                                           static_cast<double>(now - since) * 1e-6,
                                           g_telegraph_sent.load(std::memory_order_relaxed))
                             : std::string{});
            }
            slot->ring_write = write;
        }
    }
    for (AiWatch& a : g_ai) {
        if (a.ai != nullptr && !a.seen) {
            a = {}; // gone (a load, a death)
        }
    }
    if (now - g_ai_list_ns > 10'000'000'000) {
        g_ai_list_ns = now;
        std::string nearby;
        for (const AiWatch& a : g_ai) {
            if (a.chr != nullptr) {
                const float d = B::Length(ChrPos(a.chr) - me);
                if (d < 30.0f) {
                    nearby += fmt::format(" [{} {:.1f} m]", fmt::ptr(a.chr), d);
                }
            }
        }
        LOG_INFO(Core, "VR melee: AI watch: {} AIs in {} managers; within 30 m:{}", total, count,
                 nearby.empty() ? std::string{" none"} : nearby);
    }
}

// The hunter landed (core/vr/plunge.h): a plunge's attack still live gets its landing (haptics,
// the log); it holds land_grace more, then ends (MeleePoseTick's latch).
void PlungeLanded(TickState& t, const VR::Melee::Plunge::State& s, s64 now) {
    if (!t.cur_live || !t.cur.plunge) {
        if (g_log >= 1 && s.landed_drop_m >= 0.5f) {
            LOG_INFO(Core, "VR melee: landed from {:.2f} m (no plunge in progress)",
                     s.landed_drop_m);
        }
        return;
    }
    u32 hits = 0;
    {
        std::scoped_lock lock{g_attack_mutex};
        for (const Attack& r : g_attacks) {
            if (r.serial == t.cur.serial && r.created_ns == t.cur.created_ns) {
                hits = r.hits;
            }
        }
    }
    Combat::PushMeleeEvent({Combat::MeleeEventKind::Plunge, t.cur.serial, s.landed_drop_m,
                            hits > 0 ? 1.0f : 0.0f, now, ""});
    LOG_INFO(Core, "VR melee: #{} PLUNGE landed from {:.2f} m, {} hit{} so far, {:.0f} ms after "
                   "it opened",
             t.cur.serial, s.landed_drop_m, hits, hits == 1 ? "" : "s",
             static_cast<double>(now - t.cur.created_ns) * 1e-6);
}

// ---- The left hand's swings (melee_left, core/vr/trick_weapons.h) -------------------------------
//
// A left swing (the presenter's second swing tracker: Combat::LatestMeleeWindowLeft) opens an
// attack of the left hand's own: the second blade of a transformed Blade of Mercy or Rakuyo, the
// Beast Claw's left claw, the Kos Parasite's parasite (the right weapon's rows), or a left-hand
// melee weapon's (the Torch, the Fist of Gratia, the fist: its own rows, hand -2). No table knows
// which rows those are (the generated one keeps the right hand's only), so observe the game's
// native attack slots until a candidate's capsule is seen at the left fist. Never invoke an
// unknown row to discover its side: it could hit with the right weapon or body before we check.
// Once learned, the game's own attack, as the right hand's: its stamina rule, slots 4 / 5 (the
// right hand's are 6 / 7, the game's own 0 .. 2), kept alive every update, ended by not refreshing.
// Light swings only (one row), paid from the right hand's combo budget (the presenter); no flick
// or plunge of its own. An eligible gun in the left hand (Tricks::PunchGun) punches with the
// bare fist's learned row, the gun in the hand: its first hitbox must show at the left fist
// (CheckGunPunch), else gun punches stay off. A window that closed without its swing (no commit,
// or the presenter dropped it as the off hand's counter-motion) and hit nothing gives its stamina
// back; one closed so before the game ever saw it open makes no attack. A refusal is sent back
// (LeftDenied: the deny tick, the charge back).
constexpr u32 LeftFirstSlot = 4;
constexpr s32 LeftDefaultCost = 20;
constexpr float LeftApartM = 0.30f;    // do not learn a side with the fists together
constexpr float GunPunchReachM = 0.5f; // a gun punch's hitbox this close to the left fist ...
constexpr float KnownRowReachM = 1.0f; // ... a known row's (the Torch's burning head) this close
// ... seen within this many updates of its attack, at 60 fps (VR::GameFramesAt60: the hitbox
// comes on the attack's own clock, so as long in time at any game frame rate).
constexpr u32 GunPunchFrames = 6;

// A left attack not seen in the game before (the fist's punch with a gun or a shield in the hand,
// a known row: Tricks::KnownLeftRow): unknown until its first attack shows where it hits. Each
// left weapon's own (`what`: the gun's variation, minus the shield's family, the row's key), so a
// shield's failing never turns a gun's punches off.
enum class GunPunch : u8 { Unknown, Good, Bad };
struct HitCheck {
    s32 what{0};
    GunPunch state{GunPunch::Unknown};
};
// Separate checks for four gun variations, two shields, and three native left-melee rows.
std::array<HitCheck, 10> g_hit_checks{};
GunPunch& HitCheckOf(s32 what) {
    for (HitCheck& c : g_hit_checks) {
        if (c.what == what) {
            return c.state;
        }
    }
    for (HitCheck& c : g_hit_checks) {
        if (c.what == 0) {
            c.what = what;
            return c.state;
        }
    }
    return g_hit_checks.back().state;
}

struct LeftTick {
    s32 key{-1};         // what the rows were found for (variation * 10 + form B)
    s32 hand{HandRight}; // the rows' hand: -1 the right weapon's part, -2 the left weapon
    s32 variation{-1};
    bool gun{false}; // a handgun's punch: the fist's rows (variation 100), the gun in the hand
    s32 check{0};    // its first hit checked at the left fist for this (HitCheckOf; 0: none)
    M::Kos::LeftCheck kos_check{}; // Milkweed: each swing checked against its own tentacle
    s32 punch{0};    // the gun's variation, minus the shield's family (0: no punch)
    std::array<s32, 24> judges{};
    u32 count{0};
    u32 next{0}; // the learned row (or the one being tried)
    bool verified{false};
    // The right weapon's left part learns from your first swings (CheckLeftProbe): the live attack
    // tries judges[next]; a wrong one ended opens the next within the same swing (reprobe); a row
    // whose side two swings never showed is passed over (unseen).
    bool probing{false};
    bool reprobe{false};
    u8 unseen{0};
    s32 cost{LeftDefaultCost};
    s32 whoosh{-1}; // the dual blades' left swing sound (the right weapon's light row's; -1: none)
    M::LatchState latch{};
    u32 visceral_held_serial{0}; // only a deferred stroke loses the closed-window grace
    // The live attack (its identity also under g_attack_mutex: the damage step reads it).
    M::LeftAttack::Source source{};
    M::WeakSwingChain weak_chain{};
    u8 weak_position{};
    bool live{false};
    u32 serial{0};
    s32 bid{-1};
    u32 slot{0};
    u32 handle{0};
    u32 frames{0};
    float damage_scale{1.0f}; // its window's (split blades, honed: MeleeWindow::damage_scale)
    s32 paid{0}; // the stamina it took
    u32 hits{0}; // (under g_attack_mutex: the damage step counts them)
    // As the damage step sees it (MeleeLeftHitInfoOf: the left claw's cut), synced each update
    // under g_attack_mutex: its swing's fastest tip and widest sweep (rad) so far, and whether its
    // row is the left part's for sure (learned: one still being tried may hit on the right side).
    float tip_peak{0.0f};
    float arc_peak{0.0f};
    bool sure{false};
    s32 split_variation{}; // this attack's split weapon, captured under the hit lookup lock
    u32 bash_charged_serial{0}; // the shield bash that took the charge (all its hits charged)
    // A shield bash's or a split blade's: its window's peak hand speed (m/s, synced; the bash's
    // force, the blade's weak arm).
    float hand_peak{0.0f};
    bool hand_tracking_lost{};
    s64 created_ns{0};
    s64 ended_ns{0};
    const char* logged_why{nullptr};
#ifndef BBVR_NO_LOGS
    s64 diagnostic_ns{0}; // weapon lookup snapshots, at most once every two seconds
#endif
};
LeftTick g_left{};

// The rows learned (vr.ini melee_left_rows, as read at start; then this update's own copy).
std::string& LearnedLeftRows() {
    static std::string rows = VR::Tricks::GetTrickSettings().left_rows;
    return rows;
}

// A row learned before, in this session or an earlier one: the weapon keeps it through its
// transforms (a split, a join) and from session to session.
void RestoreLeftRow(LeftTick& l) {
    if (l.key == VR::BeastClaw::EmbraceLeftKey) {
        // ScanLeftRows admits just the native left claw. Ignore cached guesses and
        // never use fist proximity (crossed claws can put the tip nearer the other fist).
        l.verified = l.count == 1;
        return;
    }
    const s32 learned = VR::Tricks::LeftRowOf(LearnedLeftRows(), l.key);
    const bool kos = l.key == M::Kos::LeftKey;
    const s32 judge = M::Kos::PreferredLeftJudge(l.key, learned, VR::Tricks::KnownLeftRow(l.key));
    for (u32 i = 0; judge >= 0 && i < l.count; ++i) {
        if (l.judges[i] == judge) {
            l.next = i;
            l.verified = true;
            if (kos) {
                l.check = 0; // no session-wide fist/side check for a moving tentacle
            } else if (learned < 0 && l.check == 0) {
                l.check = l.key; // known, never seen: its first hit is checked
            }
            LOG_INFO(Core, "VR melee left: judge {} {}", judge,
                     learned >= 0 && !kos ? "remembered (melee_left_rows)"
                                  : "known: the game's own left-hand attack");
            return;
        }
    }
    if (kos) l.count = 0; // missing native row: never probe unrelated right-hand attacks
}

// The weapon's attack rows (refType 0) its left hand may use: the right weapon's transformed
// form's (judges 400 .. 999) that are not the right hand's own (the table's) nor its B->A trick
// attack (790) or a shot (800 ..); a left weapon's L2 (800 ..) first, then its others (0 .. 399).
void ScanLeftRows(LeftTick& l, const M::WeaponMoves* moves) {
    l.count = 0;
    l.next = 0;
    l.verified = false;
    std::string list;
    const auto add = [&](s32 judge) {
        if (l.count >= l.judges.size()) {
            return;
        }
        if (moves != nullptr && l.hand == HandRight) {
            for (const M::MoveRow& r : moves->rows) {
                if (r.judge == judge) {
                    return; // the right hand's own
                }
            }
        }
        if (GunBehaviorRefType(100000000 + l.variation * 1000 + judge) == 0) {
            l.judges[l.count++] = judge;
            list += fmt::format(" {}", judge);
        }
    };
    if (l.key == VR::BeastClaw::EmbraceLeftKey) {
        // The rune reverses the opening pair. Never probe another row if this one is absent.
        add(VR::Tricks::KnownLeftRow(l.key));
    } else if (l.hand == HandLeft) {
        for (s32 j = 800; j <= 899; ++j) {
            add(j);
        }
        for (s32 j = 0; j <= 399; ++j) {
            add(j);
        }
    } else {
        for (s32 j = 400; j <= 999; ++j) {
            if (j != 790 && (j < 800 || j > 899)) {
                add(j);
            }
        }
    }
    LOG_INFO(Core, "VR melee left: variation {} ({}): native attack rows to observe:{}", l.variation,
             l.gun                ? "a handgun's punch: the fist's, learned with the hand empty"
             : l.hand == HandLeft ? "the left weapon"
                                  : "the right weapon's left part",
             list.empty() ? std::string{" none"} : list);
}

void LeftEnd(LeftTick& l, const char* why, s64 now) {
    if (!l.live) {
        return;
    }
    {
        std::scoped_lock lock{g_attack_mutex};
        l.live = false;
        l.ended_ns = now;
    }
    LOG_INFO(Core, "VR melee left: #{} ended after {} frames ({})", l.serial, l.frames, why);
}

// The attack is over: ended, its stamina back when it was no swing (`refund`: its window never
// committed, or was dropped as the off hand's counter-motion) and it hit nothing, as the right
// hand's (Finalize).
void LeftFinalize(u8* chr, LeftTick& l, bool refund, const char* why, s64 now) {
    LeftEnd(l, why, now);
    u32 hits = 0;
    {
        std::scoped_lock lock{g_attack_mutex};
        hits = l.hits;
    }
    if (refund && hits == 0 && l.paid > 0) {
        Refund(chr, l.paid, l.serial, "a left swing that never came and hit nothing");
        g_tick.regen_l.Abort(); // its regen pause with it
    }
    l.paid = 0;
}

void LeftOpen(u8* chr, LeftTick& l, const Combat::MeleeWindow& w, s64 now) {
    u8* const module = Module(chr, OffsetAttackModule);
    u8* const data = Module(chr, L::OffsetDataModule);
    const s32 judge = l.judges[l.next];
    // A gun's punch: the fist's row itself (the game's id for the left hand is the gun's).
    const s32 bid = l.gun ? 100000000 + VR::Tricks::FistVariation * 1000 + judge
                          : BehaviorId(chr, judge, l.hand);
    M::SwingStamina rule = SwingRule(M::MoveKind::Light);
    // Gun punches only; preserve exhaustion/recovery flags. Dual-wield parts have punch=0,
    // shields have negative family ids. Right-hand attacks and shooting use other paths.
    rule.pct = VR::Tricks::GunPunchStaminaPct(l.punch, rule.pct);
    const bool changed_claw = l.key == VR::BeastClaw::EmbraceLeftKey &&
                              bid != 100000000 + l.variation * 1000 + judge;
    const bool probe = !l.verified && l.hand == HandRight && !l.gun; // a left part's: tried
    const char* refuse = changed_claw                          ? "Embrace left claw changed"
                         : !l.verified && !probe               ? "no observed left-hand row"
                         : w.unpaid                           ? "combo budget unpaid"
                         : module == nullptr || data == nullptr ? "no behaviour module"
                         : bid < 0                            ? "no row"
                         : M::StaminaRefuses(rule, Read<s32>(data + OffsetStamina))
                             ? "no stamina"
                             : nullptr;
    if (refuse != nullptr) {
        l.latch.active = false;
        l.latch.done = true;
        Combat::PushMeleeEvent({Combat::MeleeEventKind::LeftDenied, w.serial, 0.0f, 0.0f, now,
                                refuse});
        LOG_INFO(Core, "VR melee left: #{} refused: {} (judge {})", w.serial, refuse, judge);
        return;
    }
    const u32 slot = LeftFirstSlot + (w.serial & 1);
    if (l.key == M::Kos::LeftKey) {
        l.kos_check.Begin(now);
        B::Vec3 marker{}, grip{};
        const bool seen = DummyAt(chr, M::Kos::LeftTip, marker) &&
                          DummyAt(chr, LeftWeaponDummy, grip);
        // Seed the preceding endpoint before Invoke creates the collision entry.
        l.kos_check.Step(now, false, {}, seen, marker, grip);
    }
    l.probing = probe;
    l.reprobe = false;
    const s32 before = Read<s32>(data + OffsetStamina);
    const u8 ok = [&] {
        if (g_dry_run) return u8{0};
        M::LeftAttack::Scope scope(M::LeftAttack::NativeWeapon(l.variation, l.gun) ? chr : nullptr);
        return Invoke(chr, module, bid, slot, l.cost, rule);
    }();
    const u32 handle = Read<u32>(module + OffsetAttackSlots + slot * 8);
    const s32 after = Read<s32>(data + OffsetStamina);
    if (ok != 0 && g_regen) {
        // The left hand's swing pauses the regen as the right hand's light does.
        const auto& ms = VR::Melee::GetMeleeSettings();
        const float pause = M::RegenPauseSeconds(rule, ms.regen_pause, M::MoveKind::Light,
                                                 M::RecoverSeconds(M::MoveKind::Light),
                                                 ms.light_regen_pause_s);
        g_tick.regen_l.Open(VR::BeastClaw::LightPause(pause, l.variation, l.hand == HandRight));
    }
    {
        std::scoped_lock lock{g_attack_mutex};
        l.live = ok != 0;
        l.source = {l.variation, l.hand == HandRight, l.gun, l.punch < 0};
        l.serial = w.serial;
        l.damage_scale = std::clamp(w.damage_scale, 0.25f, 3.0f);
        l.bid = bid;
        l.slot = slot;
        l.handle = handle;
        l.frames = 0;
        l.paid = ok != 0 ? std::max(before - after, 0) : 0;
        l.hits = 0;
        l.weak_position = 0;
        l.tip_peak = 0.0f;
        l.arc_peak = 0.0f;
        l.hand_peak = w.hand_peak;
        l.hand_tracking_lost = w.hand_tracking_lost;
        l.sure = l.verified && !l.probing;
        l.split_variation = !l.gun && l.hand == HandRight && DualBlades::IsDualBlades(l.variation)
                                ? l.variation : 0;
        l.created_ns = now;
        l.ended_ns = 0;
    }
    LOG_INFO(Core, "VR melee left: #{} open judge {} bid {} slot {} ok={} stamina {} -> {}{}",
             w.serial, judge, bid, slot, ok, before, after,
             l.gun   ? " (a punch with the gun in the hand)"
             : probe ? fmt::format(" (trying it: candidate {} of {})", l.next + 1, l.count)
                     : std::string{});
    if (ok == 0 && !g_dry_run) {
        // As the right hand's Denied: the deny tick, the charge back.
        Combat::PushMeleeEvent({Combat::MeleeEventKind::LeftDenied, w.serial, 0.0f, 0.0f, now,
                                "the game made no attack"});
    }
    // The dual blades' left blade whooshes as the right one does (2026-10-14): the
    // weapon's own light swing sound, once as its attack opens, at the left hand.
    B::Vec3 at{};
    if (ok != 0 && l.whoosh > 0 && VR::Melee::GetMeleeSettings().whoosh &&
        DummyAt(chr, LeftWeaponDummy, at)) {
        const u64 h = Sound(l.whoosh, at);
        LOG_INFO(Core, "VR melee left: #{} whoosh {} at {} (h={:#x})", w.serial, l.whoosh, V3(at),
                 h);
    }
}

// Milkweed's left hit follows its left-part dummy even when crossing the right
// hand. A missing/stale pose rejects this swing only; the next swing checks anew.
void CheckKosLeft(u8* chr, LeftTick& l, const u8* entry, s64 now) {
    B::Vec3 hit{}, marker{}, grip{};
    const bool attached = g_stake_geometry && entry != nullptr &&
                          M::Kos::LeftAttachment({entry, EntrySize});
    if (attached) {
        hit = {Read<float>(entry + OffsetEntryA), Read<float>(entry + OffsetEntryA + 4),
               Read<float>(entry + OffsetEntryA + 8)};
    }
    const bool seen = DummyAt(chr, M::Kos::LeftTip, marker) &&
                      DummyAt(chr, LeftWeaponDummy, grip);
    if (l.kos_check.Step(now, attached, hit, seen, marker, grip) != M::Kos::Check::Reject)
        return;
    LeftFinalize(chr, l, true, "Milkweed left tentacle attachment not ready", now);
    l.latch.active = false;
    l.latch.done = true; // do not retry this window or disable later swings
}

// The first punch with a gun in the hand: the fist's row with another weapon in that hand is
// untested, so its hitbox must show up at the left fist. Else it ends now (its stamina back unless
// it hit) and gun punches stay off (logged); with the fists together, the hitbox between them or
// not built yet, ask again next update.
void CheckGunPunch(u8* chr, LeftTick& l, s64 now) {
    GunPunch& state = HitCheckOf(l.check);
    const float reach = l.gun ? GunPunchReachM : KnownRowReachM;
    const auto off = [&](const char* why) {
        state = GunPunch::Bad;
        LeftFinalize(chr, l, true, why, now);
    };
    u8* const entry = HitEntry(l.handle, l.bid);
    B::Vec3 left{};
    B::Vec3 right{};
    B::Vec3 a{};
    if (entry != nullptr) {
        a = {Read<float>(entry + OffsetEntryA), Read<float>(entry + OffsetEntryA + 4),
             Read<float>(entry + OffsetEntryA + 8)};
    }
    if (entry == nullptr || !B::IsFinite(a) || B::LengthSq(a) == 0.0f ||
        !DummyAt(chr, LeftWeaponDummy, left) || !DummyAt(chr, RightWeaponDummy, right)) {
        if (l.frames >= VR::GameFramesAt60(GunPunchFrames)) {
            LOG_INFO(Core, "VR melee left: #{} a punch with the gun in the hand: no hitbox seen in "
                           "{} updates: gun punches off for this session", l.serial, l.frames);
            off("the gun punch showed no hitbox");
        }
        return;
    }
    if (M::LeftAttack::NativeWeapon(l.variation, l.gun) && l.judges[l.next] == 800) {
        // Retail 1.09 torch/Gratia L2 hit0 uses local dummy 100. GetAttackHand=-2
        // maps it to the left weapon (20100), not the body or right weapon.
        B::Vec3 weapon{};
        if (!DummyAt(chr, 20100, weapon)) {
            if (l.frames >= VR::GameFramesAt60(GunPunchFrames))
                off("left weapon dummy unavailable");
            return;
        }
        const float error = B::Length(a - weapon);
        const float reach = B::Length(weapon - left);
        const bool ok = M::LeftAttack::AtWeapon(error, reach);
        LOG_INFO(Core, "VR melee left: #{} native weapon check {}: hit to dummy 20100 {:.3f} m, "
                       "dummy to grip {:.3f} m: {}", l.serial, l.check, error, reach,
                 ok ? "on the left weapon" : "wrong placement; off for this session");
        if (ok) state = GunPunch::Good;
        else off("native left attack is not on its weapon dummy");
        return;
    }
    if (B::Length(left - right) < LeftApartM) {
        return; // the fists together: no side to tell
    }
    const float to_left = B::Length(a - left);
    const float to_right = B::Length(a - right);
    const VR::Tricks::CapsuleSide side = VR::Tricks::SideOf(to_left, to_right);
    if (side == VR::Tricks::CapsuleSide::Unsure && to_left <= reach) {
        return; // between the fists: no side to tell yet
    }
    const bool ok = to_left <= reach && side == VR::Tricks::CapsuleSide::Left;
    LOG_INFO(Core, "VR melee left: #{} the first hit {} (check {}): its hitbox {:.2f} m from the left "
                   "fist, {:.2f} m from the right: {}",
             l.serial, l.gun ? "of a punch with a gun or shield in the hand" : "of a known row",
             l.check, to_left, to_right,
             ok ? "at the left hand, on" : "NOT at the left hand, off for this session");
    if (ok) {
        state = GunPunch::Good;
    } else {
        off("the gun punch's hitbox is not at the hand");
    }
}

// A left part's row being tried (VR::Tricks::ProbeStep): its hitbox at the left fist, learned and
// kept in vr.ini (melee_left_rows); at the right one, ended now (its stamina back unless it hit)
// and the next candidate opens within the same swing; its side unseen, ended, tried again next
// swing, passed over after two such swings.
void CheckLeftProbe(u8* chr, LeftTick& l, s64 now) {
    namespace Tr = VR::Tricks;
    u8* const entry = HitEntry(l.handle, l.bid);
    B::Vec3 left{};
    B::Vec3 right{};
    B::Vec3 a{};
    if (entry != nullptr) {
        a = {Read<float>(entry + OffsetEntryA), Read<float>(entry + OffsetEntryA + 4),
             Read<float>(entry + OffsetEntryA + 8)};
    }
    const bool seen = entry != nullptr && B::IsFinite(a) && B::LengthSq(a) > 0.0f &&
                      DummyAt(chr, LeftWeaponDummy, left) &&
                      DummyAt(chr, RightWeaponDummy, right) &&
                      B::Length(left - right) >= LeftApartM;
    const float to_left = seen ? B::Length(a - left) : 0.0f;
    const float to_right = seen ? B::Length(a - right) : 0.0f;
    const s32 judge = l.judges[l.next];
    switch (Tr::ProbeStep(seen, to_left, to_right, l.frames,
                          VR::GameFramesAt60(Tr::ProbeFrames))) {
    case Tr::Probe::Wait:
        return;
    case Tr::Probe::Learned:
        l.probing = false;
        l.verified = true;
        l.unseen = 0;
        LearnedLeftRows() = Tr::WithLeftRow(LearnedLeftRows(), l.key, judge);
        VR::SaveSetting("melee_left_rows", LearnedLeftRows());
        LOG_INFO(Core,
                 "VR melee left: #{} learned judge {} from your swing: its hitbox {:.2f} m from "
                 "the left fist, {:.2f} m from the right (kept in vr.ini: melee_left_rows)",
                 l.serial, judge, to_left, to_right);
        return;
    case Tr::Probe::Wrong:
        LOG_INFO(Core,
                 "VR melee left: #{} judge {} is the right hand's ({:.2f} m from the right fist): "
                 "the next one",
                 l.serial, judge, to_right);
        LeftFinalize(chr, l, true, "a right-hand row", now);
        l.unseen = 0;
        ++l.next;
        l.reprobe = l.next < l.count;
        return;
    case Tr::Probe::Unseen:
        LeftFinalize(chr, l, true, "its hitbox's side unseen", now);
        if (++l.unseen >= 2) {
            LOG_INFO(Core, "VR melee left: judge {}: its side never showed: the next one", judge);
            l.unseen = 0;
            ++l.next;
        }
        return;
    }
}

// A learned row, or a left part's row being tried, is refreshed.
void LeftRefresh(u8* chr, LeftTick& l, s64 now) {
    if (!l.live) {
        return;
    }
    u8* const module = Module(chr, OffsetAttackModule);
    if (module == nullptr || (!l.verified && !l.probing)) {
        LeftEnd(l, "no verified attack", now);
        return;
    }
    const bool kos = l.key == M::Kos::LeftKey;
    const u8* const kos_entry = kos ? HitEntry(l.handle, l.bid) : nullptr;
    if (kos && (Read<u32>(module + OffsetAttackSlots + l.slot * 8) != l.handle ||
                kos_entry == nullptr)) {
        // Invoke can create a replacement if the old attack was retired. This
        // swing has already paid; never give it another charge or fresh hit list.
        LeftFinalize(chr, l, false, "Milkweed left attack ended natively", now);
        l.latch.active = false;
        l.latch.done = true;
        return;
    }
    if (l.probing) {
        CheckLeftProbe(chr, l, now);
        if (!l.live) {
            return; // not refreshed: the game ends it this update
        }
    }
    if (kos && !l.kos_check.Accepted()) {
        CheckKosLeft(chr, l, kos_entry, now);
        if (!l.live) return;
    } else if (l.check != 0 && HitCheckOf(l.check) == GunPunch::Unknown) {
        CheckGunPunch(chr, l, now);
        if (!l.live) {
            return; // not refreshed: the game ends it this update
        }
    }
    if (!g_dry_run) {
        M::LeftAttack::Scope scope(M::LeftAttack::NativeWeapon(l.variation, l.gun) ? chr : nullptr);
        g_invoke(module, l.bid, 0, l.slot, 1);
    }
    ++l.frames;
}

// Read only: slots 0..2 belong to the game's animations: a left weapon's row (a torch's, the
// fists') shows in the game's own L2 attack. (The right weapon's left part learns from your first
// swings instead, CheckLeftProbe: physical swings never let the game show one; one shown anyway
// is learned here too.)
void ObserveLeftRow(u8* chr, LeftTick& l) {
    if (l.verified || l.count == 0) {
        return;
    }
    u8* const module = Module(chr, OffsetAttackModule);
    B::Vec3 left{};
    B::Vec3 right{};
    if (module == nullptr || !DummyAt(chr, LeftWeaponDummy, left) ||
        !DummyAt(chr, RightWeaponDummy, right) || B::Length(left - right) < LeftApartM) {
        return;
    }
    for (u32 slot = 0; slot < 3; ++slot) {
        const u8* const native = module + OffsetAttackSlots + slot * 8;
        if (Read<u8>(native + 4) == 0) {
            continue; // not refreshed by a native attack this update
        }
        for (u32 i = 0; i < l.count; ++i) {
            const s32 bid = BehaviorId(chr, l.judges[i], l.hand);
            u8* const entry = bid >= 0 ? HitEntry(Read<u32>(native), bid) : nullptr;
            if (entry == nullptr) {
                continue;
            }
            const B::Vec3 a{Read<float>(entry + OffsetEntryA),
                            Read<float>(entry + OffsetEntryA + 4),
                            Read<float>(entry + OffsetEntryA + 8)};
            if (B::IsFinite(a) && B::LengthSq(a) > 0.0f &&
                VR::Tricks::SideOf(B::Length(a - left), B::Length(a - right)) ==
                    VR::Tricks::CapsuleSide::Left) {
                l.next = i;
                l.verified = true;
                LearnedLeftRows() = VR::Tricks::WithLeftRow(LearnedLeftRows(), l.key, l.judges[i]);
                VR::SaveSetting("melee_left_rows", LearnedLeftRows());
                LOG_INFO(Core,
                         "VR melee left: learned judge {} from native slot {} (kept in vr.ini: "
                         "melee_left_rows)",
                         l.judges[i], slot);
                return;
            }
        }
    }
}

// Every update after the right hand's (MeleePoseTick): whose left hand, its rows, its window.
void LeftMeleeTick(u8* chr, const TickState& t, const MeleeBody& body, s64 now,
                   Combat::MeleeStatus& status) {
    namespace Tr = VR::Tricks;
    auto& l = g_left;
    s32 variation = -1;
    s32 hand = HandRight;
    bool gun = false;
    s32 punch = 0; // the gun's variation, minus the shield's family (its first hit's check)
    if (t.variation >= 0 && t.form_b && Tr::LeftPartWeapon(t.variation)) {
        variation = t.variation;
    } else if (t.style >= 0 && t.style != 2 && t.style != 3) { // the left weapon in its hand
        // Judge 0 is a generic action for guns, not their equipped weapon variation.
        // Read the same weapon-specific L2 row that the shooting path uses.
        const s32 v = Tr::LeftWeaponVariation(BehaviorId(chr, Tr::LeftWeaponJudge, HandLeft));
        VR::Body::BodyStatus body_status{};
        const bool shield = VR::Body::LatestBodyStatus(body_status) &&
                            Tr::IsShieldFamily(body_status.left_weapon_family);
        if (Tr::LeftMeleeWeapon(v) || Tr::PunchGun(v) || shield) {
            gun = Tr::PunchGun(v) || shield; // a shield bashes with the fist's punch, as a gun
            variation = gun ? Tr::FistVariation : v; // a gun's punch: the fist's rows (and key)
            hand = HandLeft;
            punch = shield ? -body_status.left_weapon_family : gun ? v : 0;
        }
    }
    const s32 key = variation >= 0 ? variation * 10 + (hand == HandRight ? 1 : 0) : -1;
    if (key != l.key || gun != l.gun || punch != l.punch) {
        LeftEnd(l, "another weapon", now);
        l.latch.active = false;
        l.latch.done = true;
        l.key = key;
        l.hand = hand;
        l.variation = variation;
        l.punch = punch;
        l.check = punch; // (a known row's, RestoreLeftRow)
        l.gun = gun;
        l.cost = LeftDefaultCost;
        l.count = 0;
        l.probing = false;
        l.reprobe = false;
        l.unseen = 0;
        if (variation >= 0) {
            ScanLeftRows(l, hand == HandRight ? t.moves : nullptr);
            RestoreLeftRow(l);
            l.whoosh = hand == HandRight ? 611 : -1; // (the form-B default, as the right's)
            if (hand == HandRight && t.moves != nullptr && t.variation != 101) {
                // Kos 101's new right-hand form-B rows are punches, not the
                // left part's rows. Preserve that part's existing cost and sound.
                if (const M::MoveRow* light = M::ChooseMove(*t.moves, true, M::MoveKind::Light).row;
                    light != nullptr) {
                    l.cost = light->stamina; // the right hand's light: the same weapon's pace
                    if (light->whoosh > 0) {
                        l.whoosh = light->whoosh; // ... and its swing sound
                    }
                }
            }
        }
    }
    if (g_physical && Tr::GetTrickSettings().melee_left && !l.gun) {
        ObserveLeftRow(chr, l); // (a gun's punch is never shown: its trigger shoots)
    }
    const TransformRunInfo& run = TransformRun();
    const char* why = !Tr::GetTrickSettings().melee_left ? "melee_left=0"
                      : !g_physical                      ? "melee=canned"
                      : variation < 0                    ? "no left-hand blade or weapon"
                      : M::LeftAttack::NativeWeapon(variation, gun) && !g_left_hand_hook
                          ? "native left attack hand hook unavailable"
                      : l.next >= l.count                ? "no left-hand row found"
                      : !l.verified && l.gun ? "a punch with the gun: the fist's punch is not "
                                               "learned yet (punch once with the hand empty)"
                      : !l.verified && l.hand == HandLeft
                          ? "waiting to observe a native left attack"
                      : l.check != 0 && HitCheckOf(l.check) == GunPunch::Bad
                          ? "its first hit was not at the left hand (off for this session)"
                      : VR::IsGameMenuOpen()              ? "menu"
                      : VR::CinematicActive()             ? "cinematic"
                      : !body.body || !body.driven       ? "body off"
                      : run.active                       ? "a transform is running"
                      : !body.left_ik || body.left_weight < 0.5f ? "the game has the left arm"
                                                                 : nullptr;
#ifndef BBVR_NO_LOGS
    // Read-only comparison with the gun's judge-800 lookup. Do not use these values to
    // select an attack: this diagnoses weapons rejected before a left swing can open.
    if (l.diagnostic_ns == 0 || now - l.diagnostic_ns >= 2'000'000'000) {
        l.diagnostic_ns = now;
        const s32 lookup0 = BehaviorId(chr, 0, HandLeft);
        const s32 lookup800 = BehaviorId(chr, 800, HandLeft);
        const auto decoded = [](s32 bid) {
            return bid >= 100000000 && bid < 200000000 ? (bid - 100000000) / 1000 : -1;
        };
        VR::Body::BodyStatus bs{};
        Combat::GunStatus gs{};
        const bool have_body = VR::Body::LatestBodyStatus(bs);
        const bool have_gun = Combat::LatestGunStatus(gs);
        LOG_INFO(Core,
                 "VR melee left DIAG: style={} right_variation={} form_b={} "
                 "judge0={} variation0={} supported0={} judge800={} variation800={} "
                 "supported800={} body_status={} body_age_ms={} left_family={} left_slot={} "
                 "gun_status={} gun_age_ms={} gun_family={} gun_in_hand={} gun_direct={} "
                 "selected={} hand={} punch={} rows={} next={} verified={} check={} "
                 "physical={} enabled={} driven={} left_ik={} left_weight={:.2f} gate={}",
                 t.style, t.variation, t.form_b, lookup0, decoded(lookup0),
                 Tr::LeftMeleeWeapon(decoded(lookup0)) || Tr::PunchGun(decoded(lookup0)),
                 lookup800, decoded(lookup800),
                 Tr::LeftMeleeWeapon(decoded(lookup800)) || Tr::PunchGun(decoded(lookup800)),
                 have_body, have_body ? (now - bs.steady_ns) / 1'000'000 : -1,
                 bs.left_weapon_family, bs.left_weapon_slot, have_gun,
                 have_gun ? (now - gs.ns) / 1'000'000 : -1, static_cast<unsigned>(gs.family),
                 gs.in_hand, gs.direct_ok, variation, hand, punch, l.count, l.next, l.verified,
                 l.check, g_physical, Tr::GetTrickSettings().melee_left, body.driven,
                 body.left_ik, body.left_weight, why != nullptr ? why : "ready");
    }
#endif
    if (why != l.logged_why) {
        l.logged_why = why;
        LOG_INFO(Core, "VR melee left: {}", why == nullptr ? "left swings attack" : why);
    }
    Combat::MeleeWindow w{};
    const bool have = Combat::LatestMeleeWindowLeft(w) && now - w.ns <= WindowMaxAgeNs;
    M::LatchInput li{};
    li.have = have;
    li.serial = w.serial;
    li.open = have && w.open;
    li.paid = !w.unpaid;
    // (A window that closed without its swing before an update saw it open makes no attack.)
    li.stale = have && !w.open &&
               (w.aborted || (w.close_ns != 0 && now - w.close_ns > StaleCloseNs));
    li.gates = why == nullptr;
    if (have && w.serial != l.latch.serial && l.live) {
        // A newer window replaced the live one before an update saw it close (the latch just stops
        // refreshing it): finished here, its stamina back when it was no swing.
        LeftFinalize(chr, l, w.prev_serial == l.serial && w.prev_aborted, "a new swing", now);
    }
    // Do not let a new off-hand attack spoil a right-hand stab while its verdict/native
    // check is pending. Existing left attacks are not restarted or charged twice.
    Combat::ThrustState thrust{};
    Combat::VisceralOpen opening{};
    const auto& ms = M::GetMeleeSettings();
    bool reserve = false;
    const bool unseen_close = have && !w.open && !li.stale && l.latch.serial != w.serial;
    if ((!l.latch.active || l.latch.serial != w.serial) && have &&
        (w.open || (unseen_close && g_thrust_wait.load(std::memory_order_relaxed))) &&
        g_visceral && ms.visceral && ms.visceral_thrust && !ms.visceral_swing &&
        Combat::VisceralOpenChannel().Load(opening) && opening.open) {
        // A pull can outlast the hand's forward motion. Include a short stroke first seen
        // closed during the pull, so it cannot land via the normal closed-window grace.
        M::Thrust::RetryHold retry{};
        reserve = (w.open && Combat::ThrustChannel().Load(thrust) &&
                   M::Thrust::ForwardIntent(thrust, opening, now)) ||
                  (g_thrust_retry_hold.Load(retry) &&
                   retry.HoldsOffhand(opening, now, w.open ? now : w.close_ns));
    }
    switch (M::Thrust::StepOffhand(l.latch, li, l.visceral_held_serial, reserve)) {
    case M::LatchStep::Create:
        LeftOpen(chr, l, w, now);
        break;
    case M::LatchStep::Refresh:
        LeftRefresh(chr, l, now);
        if (l.reprobe && !l.live && have && w.open && w.serial == l.serial && why == nullptr) {
            LeftOpen(chr, l, w, now); // a left part's next candidate, in the same swing
        }
        break;
    case M::LatchStep::End: {
        // Its swing never came (no commit, or the off hand's counter-motion): the stamina back
        // unless it hit something.
        const bool aborted = have && w.serial == l.serial && w.aborted;
        const char* end = why != nullptr ? why : aborted ? "no swing" : "the window closed";
        LeftFinalize(chr, l, aborted, end, now);
        break;
    }
    case M::LatchStep::Deny:
        Combat::PushMeleeEvent({Combat::MeleeEventKind::LeftDenied, w.serial, 0.0f, 0.0f, now,
                                why != nullptr ? why : "?"});
        LOG_INFO(Core, "VR melee left: #{} refused ({})", w.serial, why != nullptr ? why : "?");
        break;
    case M::LatchStep::Wait:
    case M::LatchStep::Idle:
        if (!l.latch.active) {
            LeftEnd(l, "over", now);
        }
        break;
    }
    // The live attack's swing for the damage step (MeleeLeftHitInfoOf): its own window's tip speed
    // and sweep, kept for the attack (a newer window replaces the latest one), and whether its row
    // is learned by now (a probe may learn it mid-swing).
    const bool sure = l.verified && !l.probing;
    // (Its swing's peaks: only the Beast Claw's left claw cuts.)
    const bool swing = have && l.live && w.serial == l.serial &&
                       VR::BeastClaw::IsVariation(l.variation);
    // (... and a shield bash's hand: how hard it shoves, core/vr/shield_bash.h Force.)
    const bool bash = have && l.live && w.serial == l.serial && l.punch < 0 &&
                      w.hand_peak > l.hand_peak;
    // (... and a split blade's: its weak arm, melee_weak_arm_speed.)
    const bool split_arm = have && l.live && w.serial == l.serial && l.split_variation != 0 &&
                           (w.hand_peak > l.hand_peak || w.hand_tracking_lost != l.hand_tracking_lost);
    if ((l.live && sure != l.sure) || bash || split_arm ||
        (swing && (w.tip_peak > l.tip_peak || w.tip_speed > l.tip_peak ||
                   w.arc_peak > l.arc_peak))) {
        std::scoped_lock lock{g_attack_mutex};
        l.sure = sure;
        if (swing) {
            l.tip_peak = std::max({l.tip_peak, w.tip_peak, w.tip_speed});
            l.arc_peak = std::max(l.arc_peak, w.arc_peak);
        }
        if (bash || split_arm) {
            l.hand_peak = w.hand_peak;
            l.hand_tracking_lost = w.hand_tracking_lost;
        }
    }
    status.left_ok = why == nullptr;
    status.left_why = why != nullptr ? why : "";
    status.left_learning = variation >= 0 && g_physical && Tr::GetTrickSettings().melee_left &&
                           !l.verified && !l.gun;
    status.left_handled = l.latch.serial;
    status.left_dual = variation >= 0 && hand == HandRight;
    status.left_gun = l.gun;
    status.left_shield = l.punch < 0;
}

// The damage step's shield bash (ShieldBashHitOf): the damage record it was for, by its address
// and its attack (HitPush reads it right after, on the same thread, once).
struct BashMark {
    const u8* res{nullptr};
    s32 bid{-1};
    u32 handle{0};
    ShieldBashHit hit{};
};
thread_local BashMark t_bash{};

// The damage step: a hit of the left swing's attack (its row and capsule): the left hand's impact.
bool LeftMeleeHit(u8* res, float& damage, s64 now, DualBlades::LeanHit& blade_hit) {
    const s32 bid = Read<s32>(res + ResBid);
    const u32 handle = Read<u32>(res + ResHandle);
    u32 serial = 0;
    bool gun = false;
    bool shield = false;
    bool charged = false;
    bool weak_arm = false;
    float weak_scale = 1.0f;
    float streak_scale = 1.0f; // a proper hit's (M::StreakScale)
    float streak_poise = 1.0f;
    u8 streak_position = 0;
    float hand_peak = 0.0f;
    float scale = 1.0f;
    t_bash = {};
    {
        std::scoped_lock lock{g_attack_mutex};
        LeftTick& l = g_left;
        if (l.bid < 0 || bid != l.bid || handle != l.handle ||
            (!l.live && now - l.ended_ns > HitGraceNs)) {
            return false;
        }
        serial = l.serial;
        gun = l.source.gun;
        scale = l.damage_scale;
        if (l.sure && l.split_variation) {
            blade_hit = {l.created_ns, l.split_variation, true};
        }
        if (l.split_variation && !gun) {
            hand_peak = l.hand_peak;
            const auto& ms = VR::Melee::GetMeleeSettings();
            const auto cfg = M::SwingDamageConfig(false, false, ms.weak_arm_speed);
            weak_arm = ms.speed_damage && !l.hand_tracking_lost && M::WeakArm(hand_peak, cfg);
            if (ms.speed_damage) {
                l.weak_chain.Record(l.weak_position, weak_arm, damage, now);
                streak_position = l.weak_position;
                // The split blades are small weapons (M::AlwaysSmallWeapon).
                const float streak = M::StreakScale(l.weak_position, weak_arm, false, hand_peak, cfg);
                streak_poise = std::min(streak, M::SmallStreakPoise(streak_position));
                if (weak_arm) {
                    weak_scale = M::WeakArmFactor(hand_peak, cfg) * streak;
                } else {
                    streak_scale = streak;
                }
            }
        }
        ++l.hits;
        // A shield bash (core/vr/shield_bash.h): its first hit takes a waiting charge, and every
        // hit of that bash is a charged one.
        shield = l.source.shield;
        if (shield) {
            hand_peak = l.hand_peak;
            charged = l.bash_charged_serial == serial;
            if (!charged && VR::ShieldBash::TakeCharge(VR::Body::SteadyNowNs())) {
                l.bash_charged_serial = serial;
                charged = true;
            }
        }
    }
    if (shield) {
        namespace SB = VR::ShieldBash;
        if (charged && std::isfinite(damage) && damage > 0.0f) {
            damage *= SB::ChargedDamageScale;
        }
        const s32 row_level = Read<s32>(res + ResDamageLevel);
        const s32 level = SB::LevelOf(row_level, charged);
        if (level != row_level) {
            std::memcpy(res + ResDamageLevel, &level, sizeof(level));
        }
        t_bash = {res, bid, handle, {charged, hand_peak}};
        LOG_INFO(Core, "VR shield bash: #{} {}hit at {:.1f} m/s, dmg {:.1f}{}, hit reaction {} -> {}",
                 serial, charged ? "CHARGED " : "", hand_peak, damage,
                 charged ? fmt::format(" (x{:.1f})", SB::ChargedDamageScale) : std::string{},
                 row_level, level);
    }
    // The split blades' (a honed one's: core/vr/dual_blades.h); else its damage is the game's.
    const float before = damage;
    if (scale != 1.0f && std::isfinite(damage) && damage > 0.0f) {
        damage *= scale;
    }
    // A split blade's weak arm (melee_weak_arm_speed: a wrist flick of the left hand), as the
    // right hand's: less damage and no stagger.
    s32 weak_level = 0;
    if (weak_arm) {
        if (std::isfinite(damage) && damage > 0.0f) {
            damage *= weak_scale;
        }
        weak_level = Read<s32>(res + ResDamageLevel);
        const s32 no_level = 0;
        const float no_knock = 0.0f;
        std::memcpy(res + ResDamageLevel, &no_level, sizeof(no_level));
        std::memcpy(res + ResKnockback, &no_knock, sizeof(no_knock));
    } else if (streak_position > 0) {
        // The hit streak, as the right hand's (M::StreakScale / StreakReaction).
        if (streak_scale < 1.0f && std::isfinite(damage) && damage > 0.0f) {
            damage *= streak_scale;
        }
        const s32 level = Read<s32>(res + ResDamageLevel);
        const s32 lighter = M::StreakReaction(level, streak_position, false);
        if (lighter != level)
            std::memcpy(res + ResDamageLevel, &lighter, sizeof(lighter));
        const float knock = Read<float>(res + ResKnockback);
        if (streak_scale < 1.0f && std::isfinite(knock) && knock > 0.0f) {
            const float less = knock * streak_scale;
            std::memcpy(res + ResKnockback, &less, sizeof(less));
        }
        if (streak_scale < 1.0f || lighter != level)
            LOG_INFO(Core, "VR melee left: #{} streak {}: damage x{:.2f}, hit reaction {} -> {}",
                     serial, streak_position, streak_scale, level, lighter);
    }
    if (streak_poise < 1.0f) {
        const float poise = Read<float>(res + ResSuperArmorDamage);
        if (std::isfinite(poise) && poise > 0.0f) {
            const float less = poise * streak_poise;
            std::memcpy(res + ResSuperArmorDamage, &less, sizeof(less));
        }
    }
    Combat::PushMeleeEvent(
        {Combat::MeleeEventKind::LeftHit, serial, damage, 0.09f, now, "", scale});
    // A gun's punch: whose attack rating it hits with (the gun's, or the right weapon's?).
    LOG_INFO(Core, "VR melee left: #{} HIT dmg {:.1f}{}{}{}", serial, damage,
             gun ? " (a punch with the gun in the hand)" : "",
             scale != 1.0f ? fmt::format(" ({:.1f} x{:.2f}: split blades)", before, scale)
                           : std::string{},
             weak_arm ? fmt::format(", weak arm {:.1f} m/s: x{:.2f}, no stagger (reaction {} -> 0)",
                                    hand_peak, weak_scale, weak_level)
                      : std::string{});
    return true;
}

// ---- Confirmed object destruction (feedback only) --------------------------------------------
// 1.09: 0x18B8430 processes an attack on a MapObj. At 0x18B8507 it calls
// 0x15A50B0(object=r12, result=rbx, ...). That function subtracts object HP (+0x1FA)
// and, only when it reaches zero, calls the break action (0x17ED4C0) and returns 1.
// Observe its return at 0x18B850C: eax is the break result, r14 the attacker, rbx the
// hit result. Do not call the native function again, change its return, or retain the object.
constexpr std::array<u8, 28> ObjectBreakCallSig = {
    0x49, 0x8B, 0x06, 0x4C, 0x89, 0xF7, 0xFF, 0x90, 0xA8, 0x01, 0x00, 0x00,
    0x34, 0x01, 0x0F, 0xB6, 0xD0, 0x4C, 0x89, 0xE7, 0x48, 0x89, 0xDE,
    0xE8, 0xA4, 0xCB, 0xCE, 0xFF,
};
constexpr std::array<u8, 65> ObjectBreakResultSig = {
    0x29, 0xC8, 0x31, 0xC9, 0x66, 0x85, 0xC0, 0x66, 0x0F, 0x4F, 0xC8,
    0x66, 0x89, 0x8B, 0xFA, 0x01, 0x00, 0x00, 0x0F, 0x8F, 0x12, 0xFA, 0xFF, 0xFF,
    0x48, 0x8D, 0xBB, 0x10, 0x02, 0x00, 0x00, 0x49, 0x8D, 0xB4, 0x24, 0x80, 0x01,
    0x00, 0x00, 0xBA, 0x01, 0x00, 0x00, 0x00, 0xE8, 0xAD, 0x7B, 0x24, 0x00,
    0x49, 0x8B, 0xB4, 0x24, 0xE0, 0x01, 0x00, 0x00, 0xB0, 0x01, 0x89, 0x85,
    0xC0, 0xFB, 0xFF, 0xFF,
};
constexpr std::array<u8, 9> ObjectBreakReturnSig = {
    0x8B, 0x85, 0xC0, 0xFB, 0xFF, 0xFF, 0x0F, 0xB6, 0xC0,
};
std::unique_ptr<Xbyak::CodeGenerator> g_object_break_code;
VR::Haptics::ObjectBreak::Gate g_object_break_gate; // g_attack_mutex

void PS4_SYSV_ABI MeleeObjectBroken(u8* res, u8* attacker) {
    if (!g_physical || res == nullptr || attacker == nullptr || attacker != MainPlayer() ||
        Read<s32>(res + ResBullet) != -1) {
        return; // enemy, bullet, explosion or scripted destruction: no held-weapon impact
    }
    const s64 now = NowNs();
    const s32 bid = Read<s32>(res + ResBid);
    const u32 handle = Read<u32>(res + ResHandle);
    u32 serial = 0;
    unsigned hand = 1;
    bool both = false;
    {
        std::scoped_lock lock{g_attack_mutex};
        s64 created = 0;
        const LeftTick& l = g_left;
        if (l.bid >= 0 && bid == l.bid && handle == l.handle &&
            (l.live || (now >= l.ended_ns && now - l.ended_ns <= HitGraceNs))) {
            if (!l.sure) {
                return; // an unverified left-row probe must not fall through to a right whip
            }
            hand = 0;
            serial = l.serial;
            created = l.created_ns;
        } else {
            Attack* a = FindAttack(bid, handle, now);
            if (a == nullptr) {
                // The same checked extra-capsule allowance as the native map-hit path.
                a = FindAttack(bid, 0, now);
                if (a != nullptr && !IsWhipRow(a->row) &&
                    !(a->weapon_variation == 2500 && a->form_b)) {
                    a = nullptr;
                }
            }
            if (a == nullptr) {
                return;
            }
            serial = a->serial;
            created = a->created_ns;
            both = a->two_handed;
        }
        if (!g_object_break_gate.Admit(hand, serial, created)) {
            return;
        }
    }
    Combat::PushMeleeEvent({Combat::MeleeEventKind::ObjectBreak, serial,
                          static_cast<float>(hand), both ? 1.0f : 0.0f, now, ""});
    // No enemy-hit counters, stamina refunds, hone consumption or combat state changes.
}

bool InstallObjectBreak(u8* module) {
    namespace Native = VR::Haptics::ObjectBreak::Native;
    if (std::memcmp(module + Native::SiteRva, Native::SiteSig.data(),
                    Native::SiteSig.size()) != 0 ||
        std::memcmp(module + 0x18B84F0, ObjectBreakCallSig.data(), ObjectBreakCallSig.size()) != 0 ||
        std::memcmp(module + 0x15A58E2, ObjectBreakResultSig.data(), ObjectBreakResultSig.size()) != 0 ||
        std::memcmp(module + 0x15A58A9, ObjectBreakReturnSig.data(), ObjectBreakReturnSig.size()) != 0) {
        LOG_WARNING(Core, "VR melee: object-break feedback unavailable (1.09 signature differs)");
        return false;
    }
    auto code = std::make_unique<Xbyak::CodeGenerator>(4096);
    // Non-breaking contacts never enter host code or save vector registers. Preserve flags
    // on both paths; the original eax (used later by the game) is also preserved by the helper.
    const u64 resume = reinterpret_cast<u64>(module + Native::SiteRva + Native::SiteSig.size());
    void* const entry = Native::Emit(*code, reinterpret_cast<void*>(&MeleeObjectBroken), resume);
    code->ready();
    u8* const site = module + Native::SiteRva;
    if (!Hook::MakeWritable(site, Native::SiteSig.size())) {
        LOG_WARNING(Core, "VR melee: could not install object-break feedback");
        return false;
    }
    // Keep the executable storage alive before publishing its address to the guest.
    g_object_break_code = std::move(code);
    Hook::WriteJump(site, Native::SiteSig.size(), entry);
    return true;
}

} // Anonymous namespace

void InstallMelee(VAddr base, u64 size) {
    if (g_base != nullptr) {
        return;
    }
    auto* const module = reinterpret_cast<u8*>(base);
    const auto& ms = VR::Melee::GetMeleeSettings();
    bool physical = ms.physical;
    if (const char* env = std::getenv("VR_MELEE"); env != nullptr) {
        physical = std::string_view{env} != "vanilla" && std::string_view{env} != "0";
    }
    if (const char* value = std::getenv("VR_MELEE_LOG"); value != nullptr) {
        g_log = std::max(std::atoi(value), 1);
    }
    g_dry_run = std::getenv("VR_MELEE_DRYRUN") != nullptr;
    if (size <= WorldChrManRva + 8) {
        LOG_INFO(Core, "VR melee: eboot too small ({:#x}) for Bloodborne 1.09; melee is vanilla",
                 size);
        return;
    }
    // VR_MELEE_AI_LOG (tests): the AIs' side of the attack notices, also with melee=vanilla (the
    // game's own attacks for comparison).
    if (std::getenv("VR_MELEE_AI_LOG") != nullptr) {
        g_ai_log =
            std::memcmp(module + AiDispatchRva, AiDispatchSig.data(), AiDispatchSig.size()) == 0 &&
            std::memcmp(module + AiNoticeRva, AiNoticeSig.data(), AiNoticeSig.size()) == 0 &&
            std::memcmp(module + AiFindAttackRva, AiFindAttackSig.data(), AiFindAttackSig.size()) ==
                0;
        if (g_ai_log) {
            g_base = module;
            g_ai_god = std::getenv("VR_MELEE_AI_GOD") != nullptr;
            if (const char* god = std::getenv("VR_MELEE_AI_GOD"); god != nullptr) {
                g_ai_god_lives = god[0] == '2';
            }
        }
        LOG_INFO(Core, "VR melee: AI log {}{}", g_ai_log ? "on" : "NOT on (a signature differs)",
                 g_ai_god ? " (VR_MELEE_AI_GOD: the AIs near the hunter keep their HP)" : "");
    }
    if (!physical) {
        LOG_INFO(Core, "VR melee: melee=vanilla: a swing presses R1 / R2 (the game's attack "
                       "animation)");
        return;
    }
    g_base = module;
    // The retail enemy-damage HUD compares the victim handle to three boss handles.
    // Verify the pointer load, offset, count, compare and stride before using its layout.
    g_spear_boss_layout = BossTarget::Verified(module, size);
    struct Site {
        const char* name;
        u64 rva;
        const u8* sig;
        size_t length;
    };
    const std::array<Site, 7> sites = {{
        {"InvokeAttack", InvokeAttackRva, InvokeAttackSig.data(), InvokeAttackSig.size()},
        {"GetBehaviorId", GetBehaviorIdRva, GetBehaviorIdSig.data(), GetBehaviorIdSig.size()},
        {"hand code", HandCodeRva, HandCodeSig.data(), HandCodeSig.size()},
        {"GetDmyPolyMtx", DmyPolyRva, DmyPolySig.data(), DmyPolySig.size()},
        {"IsMainPlayer", IsMainPlayerRva, IsMainPlayerSig.data(), IsMainPlayerSig.size()},
        {"PlaySound", PlaySoundRva, PlaySoundSig.data(), PlaySoundSig.size()},
        {"event 128 sound type", SoundTypeRva, SoundTypeSig.data(), SoundTypeSig.size()},
    }};
    bool ok = true;
    std::string bad;
    for (const Site& s : sites) {
        if (std::memcmp(module + s.rva, s.sig, s.length) != 0) {
            ok = false;
            bad += fmt::format(" {} at {:#x} (live {})", s.name, s.rva,
                               Hook::HexBytes(module + s.rva, std::min<size_t>(s.length, 24)));
        }
    }
    if (ok) {
        s32 disp{};
        std::memcpy(&disp, module + IsMainPlayerRva + 13, sizeof(disp));
        if (IsMainPlayerRva + 17 + static_cast<s64>(disp) != WorldChrManRva) {
            ok = false;
            bad += " WorldChrMan proof";
        }
    }
    if (!ok) {
        g_base = nullptr;
        LOG_WARNING(Core, "VR melee: physical melee NOT installed:{}; a swing presses R1 / R2",
                    bad);
        return;
    }
    g_stake_geometry =
        std::memcmp(module + StakeEntryCopyRva, StakeEntryCopySig.data(), StakeEntryCopySig.size()) == 0 &&
        std::memcmp(module + StakeDummyStoreRva, StakeDummyStoreSig.data(), StakeDummyStoreSig.size()) == 0;
    g_invoke = reinterpret_cast<InvokeAttackFn>(module + InvokeAttackRva);
    g_dmy_poly = reinterpret_cast<DmyPolyFn>(module + DmyPolyRva);
    if (std::memcmp(module + WeaponRowRva, WeaponRowSig.data(), WeaponRowSig.size()) == 0) {
        g_weapon_row = reinterpret_cast<WeaponRowFn>(module + WeaponRowRva);
    } else {
        LOG_WARNING(Core, "VR melee: WeaponParamRow does not match: no fitted solid shapes (the "
                          "weapons' lines as before)");
    }
    g_play_sound = reinterpret_cast<PlaySoundFn>(module + PlaySoundRva);
    {
        s32 disp{};
        std::memcpy(&disp, module + SoundTypeRva + 3, sizeof(disp));
        g_sound_table = module + SoundTypeRva + 7 + disp;
    }
    g_sound = true;
    g_visceral =
        std::memcmp(module + TryThrowAllRva, TryThrowAllSig.data(), TryThrowAllSig.size()) == 0;
    if (g_visceral) {
        g_try_throw = reinterpret_cast<TryThrowAllFn>(module + TryThrowAllRva);
    }
    g_trail = std::memcmp(module + BladeFfxRva, BladeFfxSig.data(), BladeFfxSig.size()) == 0 &&
              std::memcmp(module + CtlCtorRva, CtlCtorSig.data(), CtlCtorSig.size()) == 0;
    if (g_trail) {
        g_blade_ffx = reinterpret_cast<BladeFfxFn>(module + BladeFfxRva);
    }
    g_regen = std::memcmp(module + RegenStoreRva, RegenStoreSig.data(), RegenStoreSig.size()) == 0;
    g_free_flag = std::memcmp(module + InvokeStaminaRva, InvokeStaminaSig.data(),
                              InvokeStaminaSig.size()) == 0;
    g_telegraph =
        std::memcmp(module + NotifyAttackRva, NotifyAttackSig.data(), NotifyAttackSig.size()) ==
            0 &&
        std::memcmp(module + ParryTimingRva, ParryTimingSig.data(), ParryTimingSig.size()) == 0;
    try {
        g_code = std::make_unique<Xbyak::CodeGenerator>(512);
        g_map_hook = InstallMapHit(module);
    } catch (const Xbyak::Error& error) {
        LOG_ERROR(Core, "VR melee: code emission failed ({}); no map-hit detour", error.what());
        g_map_hook = false;
    }
    try {
        g_left_hand_hook = InstallLeftAttackHand(module);
    } catch (const Xbyak::Error& error) {
        LOG_ERROR(Core, "VR melee: left attack hand hook failed ({})", error.what());
    }
    LOG_INFO(Core, "VR melee left: scoped native weapon hand selection {}",
             g_left_hand_hook ? "ready" : "unavailable (torch/Gratia swings disabled)");
    try {
        const bool object_break_ready = InstallObjectBreak(module);
        LOG_INFO(Core, "VR melee: confirmed object-break feedback {}",
                 object_break_ready ? "ready" : "unavailable");
    } catch (const Xbyak::Error& error) {
        LOG_WARNING(Core, "VR melee: object-break feedback unavailable ({})", error.what());
    }
    g_installed = true;
    g_physical = true;
    LOG_INFO(Core,
             "VR melee: physical melee installed (InvokeAttack, GetBehaviorId, hand code, "
             "GetDmyPolyMtx, WorldChrMan, PlaySound ok; visceral {}, trail {}, regen pause {}, "
             "free-swing flag {}, map-hit detour {}, AI notices {}): the swing is the attack, {} "
             "weapons with moves, swings {} | {}{}{}",
             g_visceral ? "ok" : "MISMATCH (none)", g_trail ? "ok" : "MISMATCH (none)",
             g_regen ? "ok" : "MISMATCH (none)",
             g_free_flag ? "ok" : "MISMATCH (a free swing's stamina put back after the call)",
             g_map_hook ? "ok" : "MISMATCH (bounces stay)",
             g_telegraph ? "ok" : "MISMATCH (no telegraph)", M::Moves.size(),
             SwingRule().pct >= 100 ? std::string{"cost the game's stamina"}
             : SwingRule().charge   ? fmt::format("cost {}% of the game's stamina", SwingRule().pct)
                                    : std::string{"cost no stamina"},
             VR::Melee::MeleeSettingsText(),
             g_log > 0 ? fmt::format(" log={}", g_log) : std::string{},
             g_dry_run ? " DRY RUN (no attack)" : "");
}

namespace {
// Same generation-checked WorldChrMan lookup used by bloodborne_deflect.cpp. Only
// the integer handle crosses frames; the resolved pointer is borrowed for this call.
u8* ItemBladeTarget(u32 handle) {
    if (!g_base || !VR::ShamanBlade::CharacterHandle(handle)) return nullptr;
    u8* const mgr = Read<u8*>(g_base + WorldChrManRva);
    u8* const blocks = Plausible(mgr) ? Read<u8*>(mgr + 0x08) : nullptr;
    if (!Plausible(blocks)) return nullptr;
    const s32 block_count = Read<s32>(blocks + 0x18);
    const u32 block = (handle >> 14) & 0x3f, slot = handle & 0x3fff;
    if (block_count < 0 || block_count > 64 || block >= static_cast<u32>(block_count+2))
        return nullptr;
    u8* const set = Read<u8*>(mgr + 0x850 + 8*block);
    if (!Plausible(set)) return nullptr;
    const s32 count = Read<s32>(set);
    if (count <= 0 || count > 0x4000 || slot >= static_cast<u32>(count)) return nullptr;
    u8* const entries = Read<u8*>(set + 0x08);
    u8* const chr = Plausible(entries) ? Read<u8*>(entries + 0x38*slot) : nullptr;
    if (!Plausible(chr) || Read<u32>(chr+0x08) != handle) return nullptr;
    const u8* const vtable = Read<u8*>(chr);
    return vtable == g_base+ChrInsVtableRva || vtable == g_base+EnemyInsVtableRva ? chr : nullptr;
}

float SawContactDepth(u32 handle, B::Vec3 blade) {
    const u8* victim = ItemBladeTarget(handle);
    if (!victim || victim == g_saw.chr || !B::IsFinite(blade)) return -1.0f;
    const u8* data = Module(victim, L::OffsetDataModule);
    if (!data || Read<s32>(data + L::OffsetHp) <= 0) return -1.0f;
    const auto root = ChrPos(victim);
    if (!B::IsFinite(root)) return -1.0f;

    return VictimSawBiteDepth(victim, root, blade);
}

bool ItemBladePath(u8* player, B::Vec3 base, B::Vec3 point, float scale) {
    // Check that the hand has not been carried through scenery before checking the
    // blade. A ray starting at an already-clipped hand alone could miss that wall.
    const B::Vec3 chest = ChrPos(player) + B::Vec3{0,1.2f*scale,0};
    const float radius=VR::ShamanBlade::ContactRadius(scale);
    if (!MapSpherePathClear(chest,base,radius)) return false;
    return B::LengthSq(point-base) <= 1e-10f ||
           MapSpherePathClear(base,point,radius);
}
} // namespace

bool EnemyControllerMatches(u32 handle, const u8* chr, const u8* ctrl) {
    const u8* live = ItemBladeTarget(handle);
    return live && live == chr && Read<const u8*>(live + L::OffsetChrCtrl) == ctrl;
}

bool ItemBladeContactStillValid(u32 target, B::Vec3 base, B::Vec3 point, float scale) {
    namespace S = VR::ShamanBlade;
    if (!g_installed || !g_physical || !S::ValidScale(scale) ||
        !S::Finite(base) || !S::Finite(point)) return false;
    u8* const player = MainPlayer();
    u8* const chr = ItemBladeTarget(target);
    if (!player || !chr || chr==player || !B::IsFinite(ChrPos(player)) ||
        B::Length(point-ChrPos(player)) > 3.0f*scale ||
        B::Length(base-point) > .5f*scale || !ItemBladePath(player,base,point,scale)) return false;
    u8* const data = Module(chr,L::OffsetDataModule);
    if (!data || Read<s32>(data+L::OffsetHp)<=0) return false;
    std::array<VR::GrabCamera::CollisionCapsule,64> capsules{};
    const size_t n=VictimCapsules(chr,ChrPos(chr),scale,capsules);
    for (size_t i=0; i<n; ++i) {
        B::Vec3 ignored{};
        if (S::Touch(point,point,point,point,scale,capsules[i],ignored)) return true;
    }
    return false;
}

bool ItemBladeContact(B::Vec3 a0, B::Vec3 b0, B::Vec3 a1, B::Vec3 b1,
                      float scale, B::Vec3& contact, u32& target) {
    namespace S = VR::ShamanBlade;
    if (!g_installed || !g_physical || !S::Finite(a0) || !S::Finite(b0) ||
        !S::Finite(a1) || !S::Finite(b1) || !S::ValidScale(scale) ||
        B::Length(a1-a0) > .35f*scale || B::Length(b1-b0) > .35f*scale) return false;
    u8* const player = MainPlayer();
    if (!player || !B::IsFinite(ChrPos(player)) ||
        B::Length(b1-ChrPos(player)) > 3.0f*scale) return false;
    u8* const managers = Read<u8*>(g_base+AiManagersRva);
    if (!Plausible(managers)) return false;
    const s32 count = Read<s32>(managers+OffsetAiManagerCount);
    u8* const array = Read<u8*>(managers+OffsetAiManagerArray);
    if (count <= 0 || count > 8 || !Plausible(array)) return false;
    std::array<VR::GrabCamera::CollisionCapsule, 64> capsules{};
    for (s32 m=0; m<count; ++m) {
        u8* const manager = array+static_cast<size_t>(m)*AiManagerSize;
        u8* entry = Read<u8*>(manager+OffsetAiListBegin);
        u8* const end = Read<u8*>(manager+OffsetAiListEnd);
        for (int k=0; k<256 && Plausible(entry) && entry<end; ++k, entry+=8) {
            u8* const node = Read<u8*>(entry);
            u8* const think = Plausible(node) ? Read<u8*>(node+OffsetAiEntryThink) : nullptr;
            u8* const ai = Plausible(think) ? Read<u8*>(think) : nullptr;
            u8* const chr = Plausible(ai) ? AiChr(ai) : nullptr;
            if (!chr || chr==player || !B::IsFinite(ChrPos(chr)) ||
                B::LengthSq(ChrPos(chr)-b1)>36.0f*scale*scale) continue;
            const u32 handle=Read<u32>(chr+0x08);
            if (!S::CharacterHandle(handle)) continue;
            u8* const data = Module(chr,L::OffsetDataModule);
            if (!data || Read<s32>(data+L::OffsetHp)<=0) continue;
            const size_t n = VictimCapsules(chr,ChrPos(chr),scale,capsules);
            for (size_t c=0; c<n; ++c) {
                B::Vec3 point{};
                if (!S::Touch(a0,b0,a1,b1,scale,capsules[c],point)) continue;
                if (!ItemBladePath(player,a1,point,scale)) continue;
                contact=point;
                target=handle;
                return true;
            }
        }
    }
    return false;
}

namespace {
// The same bounded native AI lists for both queries. Filter roots before reading health or rigs.
template<class InRange, class Visit>
bool VisitNearbyEnemies(const u8* player, InRange in_range, Visit visit) {
    u8* const managers = player ? Read<u8*>(g_base+AiManagersRva) : nullptr;
    if (!Plausible(managers)) return false;
    const s32 count = Read<s32>(managers+OffsetAiManagerCount);
    u8* const array = Read<u8*>(managers+OffsetAiManagerArray);
    // Central Yharnam reports 17 managers in the native runtime. Eight was a
    // sampling limit in the old AI observer, not the maximum valid native count.
    // Keep the walk bounded; each list and the resulting capsule store are capped too.
    if (count == 0) return true;
    if (count < 0 || count > 64 || !Plausible(array)) return false;
    bool complete = true;
    for (s32 m=0; m<count; ++m) {
        u8* const manager = array+static_cast<size_t>(m)*AiManagerSize;
        const u8* const begin = Read<u8*>(manager+OffsetAiListBegin);
        const u8* const end = Read<u8*>(manager+OffsetAiListEnd);
        if (begin == end) continue;
        const auto first = reinterpret_cast<uintptr_t>(begin);
        const auto last = reinterpret_cast<uintptr_t>(end);
        if (!Plausible(begin) || !Plausible(end) || last < first ||
            (last - first) % sizeof(u8*) != 0) {
            complete = false;
            continue;
        }
        const size_t slots = (last - first) / sizeof(u8*);
        const size_t limit = std::min<size_t>(slots, 256);
        if (slots > limit) complete = false;
        for (size_t k = 0; k < limit; ++k) {
            u8* const node = Read<u8*>(begin + k * sizeof(u8*));
            u8* const think = Plausible(node) ? Read<u8*>(node+OffsetAiEntryThink) : nullptr;
            u8* const ai = Plausible(think) ? Read<u8*>(think) : nullptr;
            u8* const chr = Plausible(ai) ? AiChr(ai) : nullptr;
            if (!chr || chr==player) continue;
            const B::Vec3 root = ChrPos(chr);
            if (!B::IsFinite(root) || !in_range(root) ||
                !VR::ShamanBlade::CharacterHandle(Read<u32>(chr + 0x08))) continue;
            u8* const data = Module(chr,L::OffsetDataModule);
            if (!data || Read<s32>(data+L::OffsetHp)<=0) continue;
            if (!visit(chr, root)) return false;
        }
    }
    return complete;
}
} // namespace

size_t GatherEnemyCapsules(B::Vec3 centre, float reach, float scale, EnemyCapsules& out) {
    namespace S = VR::ShamanBlade;
    out.count = 0;
    if (!g_installed || !S::Finite(centre) || !S::ValidScale(scale) || !std::isfinite(reach) ||
        reach <= 0) return 0;
    u8* const player = MainPlayer();
    // The live enemies near it (their root within `reach` plus a tall one's 6 m), nearest first,
    // so a full store keeps the ones that matter.
    struct Near { u8* chr; B::Vec3 root; float d2; };
    std::array<Near, 64> near_list;
    size_t found = 0;
    const float r = reach+6.0f*scale;
    VisitNearbyEnemies(player, [&](B::Vec3 root) { return B::LengthSq(root - centre) <= r * r; },
        [&](u8* chr, B::Vec3 root) {
            const float d2 = B::LengthSq(root - centre);
            if (found < near_list.size()) {
                near_list[found++] = {chr, root, d2};
            } else {
                // Full: replace the farthest if this one is nearer.
                size_t farthest = 0;
                for (size_t i=1; i<found; ++i)
                    if (near_list[i].d2 > near_list[farthest].d2) farthest = i;
                if (d2 < near_list[farthest].d2) near_list[farthest] = {chr, root, d2};
            }
            return true;
        });
    std::sort(near_list.begin(), near_list.begin()+static_cast<std::ptrdiff_t>(found),
              [](const Near& a, const Near& b) { return a.d2 < b.d2; });
    static std::array<VR::GrabCamera::CollisionCapsule, 64> scratch; // Game:Main only
    for (size_t i=0; i<found && out.count<EnemyCapsules::Max; ++i) {
        const size_t n = VictimCapsules(near_list[i].chr,near_list[i].root,scale,scratch);
        const u32 handle = Read<u32>(near_list[i].chr+0x08);
        for (size_t c=0; c<n && c<scratch.size() && out.count<EnemyCapsules::Max; ++c) {
            const auto& cap = scratch[c];
            // VictimCapsules validated the shape. This gather also limits its radius by scale.
            if (cap.radius > 2.0f * scale) continue;
            out.capsules[out.count] = cap;
            out.handle[out.count++] = handle;
        }
    }
    return out.count;
}

static bool SphereHitsCapsulesWithin(B::Vec3 from, B::Vec3 to, float radius, float scale,
                                     const EnemyCapsules& caps, float& fraction, B::Vec3& away,
                                     u32* target, float max_length_m, bool* precise_tip = nullptr) {
    namespace S = VR::ShamanBlade;
    if (!S::Finite(from) || !S::Finite(to) || !S::ValidScale(scale) || !std::isfinite(radius) ||
        radius <= 0 || radius > scale) return false;
    const float length = B::Length(to-from);
    if (!(length >= 0.0f && length <= max_length_m * scale)) return false;
    const auto e = [](B::Vec3 p) { return Evade::Vec3{p.x,p.y,p.z}; };
    float best = 2.0f;
    for (size_t c=0; c<caps.count && c<EnemyCapsules::Max; ++c) {
        const auto& cap = caps.capsules[c];
        Evade::Vec3 p{}, q{};
        const float d2 = Evade::SegSegClosest(e(from),e(to),e(cap.a),e(cap.b),p,q);
        const float r = radius+cap.radius;
        if (!(d2 <= r*r)) continue;
        // The first touch: back from the closest point along the path by what the spheres
        // overlap there.
        const B::Vec3 at{p.x,p.y,p.z};
        const float t = length > 1e-6f
            ? std::clamp((B::Length(at-from)-std::sqrt(r*r-d2))/length, 0.0f, 1.0f)
            : 0.0f;
        if (t < best) {
            best = t;
            away = B::Vec3{p.x-q.x, 0.0f, p.z-q.z};
            if (target) *target = caps.handle[c];
            if (precise_tip) *precise_tip = AmygdalanHook::PreciseTip(d2, cap.radius, scale);
        }
    }
    if (best > 1.0f) return false;
    fraction = best;
    return true;
}

bool SphereHitsCapsules(B::Vec3 from, B::Vec3 to, float radius, float scale,
                        const EnemyCapsules& caps, float& fraction, B::Vec3& away, u32* target) {
    return SphereHitsCapsulesWithin(from, to, radius, scale, caps, fraction, away, target, 2.f);
}

namespace {
struct ChikageDash {
    bool active{false};
    s64 start_ns{0};
    B::Vec3 dir{};
    float done{0.0f}; // m covered
};

// The Church Pick moves the hunter further than the Chikage's dash, and faster: its way is
// swept at three heights, not at the chest alone (the user: "Make sure we don't clip through
// walls etc"). The game's own sphere casts against the map, each a sweep (no step is long enough
// to jump a wall): the shins (33 to 77 cm up: a low wall, a railing's foot, stairs going up; a
// curb passes under it), the chest (as the Chikage's dash), the head (125 to 175 cm: a beam, an
// arch). What stops it, or nullptr. A cast that cannot be made counts as blocked.
const char* SlideBlocked(B::Vec3 feet, B::Vec3 dir, float reach) {
    struct Probe {
        float height, radius;
        const char* what;
    };
    static constexpr Probe Probes[] = {{1.0f, 0.30f, "a wall"},
                                       {0.55f, 0.22f, "a low wall or a step up"},
                                       {1.5f, 0.25f, "an overhang"}};
    for (const Probe& p : Probes) {
        const B::Vec3 from = feet + B::Vec3{0.0f, p.height, 0.0f};
        const B::Vec3 to = from + dir * reach;
        if (MapSpherePathClear(from, to, p.radius)) {
            continue;
        }
        // Something touches the sphere where it starts (he stopped at it, or stands by it): the
        // way that LEAVES it is free, when the sphere's core passes all of it and nothing touches
        // where it ends. Into it or along it he is stopped as ever. (Without this, once stopped at
        // a thing every way was stopped "after 0 cm", straight back from it as well: the mock, and
        // the third headset session's runs of "a wall after 0 cm".)
        B::Vec3 normal{};
        float fraction{1.0f};
        if (SweepMapSphere(from, to, p.radius, normal, fraction) == MapSweep::Hit &&
            fraction <= 0.02f && MapSpherePathClear(from, to, p.radius * 0.5f) &&
            MapSpherePathClear(to, to + dir * 0.05f, p.radius)) {
            continue;
        }
        return p.what;
    }
    return nullptr;
}
// The narrower second cast starts higher to find stairs or floors missed by the first.
bool PickSlideFloor(B::Vec3 point, float& rise) {
    return PickHook::SlideFloorRise([&](float above, float radius, float& fraction, float& normal_y) {
        B::Vec3 normal{};
        const auto result = SweepMapSphere(point + B::Vec3{0.0f, above, 0.0f},
                                           point - B::Vec3{0.0f, PickHook::GroundBelowM, 0.0f},
                                           radius, normal, fraction);
        normal_y = normal.y;
        return result == MapSweep::Hit;
    }, rise);
}

using DashWarpFn = void(PS4_SYSV_ABI*)(u8*, float*, float*, u32);
DashWarpFn DashWarp(const u8* player) {
    // Both retail 1.09 PlayerIns tables relocate slot +0x5F8 to the same function.
    constexpr u64 PlayerTable = 0x538F310, PlayerSubclassTable = 0x538FA80, WarpRva = 0x18CD600;
    if (!Plausible(player)) return nullptr;
    const u8* vtable = Read<u8*>(player);
    if (vtable != g_base + PlayerTable && vtable != g_base + PlayerSubclassTable) return nullptr;
    u8* fn = Read<u8*>(vtable + 0x5F8);
    return fn == g_base + WarpRva ? reinterpret_cast<DashWarpFn>(fn) : nullptr;
}

ChikageDash g_dash{}; // player's update only
// A positive request is the Chikage's timestamp. A negative request identifies a Pick order.
std::atomic<s64> g_dash_request{0};
// `scanned` false: the enemies could not all be checked (0 m: the slide does not move blind).
float PickSlideTravel(const u8* player, B::Vec3 feet, B::Vec3 dir, float metres, float stop_m,
                      bool& scanned) {
    scanned = false;
    if (!g_installed || !Plausible(player) || !B::IsFinite(feet) || !B::IsFinite(dir)) return 0.f;
    PickHook::SlideSweep sweep(feet, dir, metres, stop_m);
    // The existing gather considers 64 nearby characters. Keep that cap, streaming
    // all verified bones on each. Dense rigs must not hide a later enemy in the path.
    int rigs_left = 64;
    const bool clear = VisitNearbyEnemies(player, [&](B::Vec3 root) { return sweep.MayReach(root); },
        [&](u8* chr, B::Vec3 root) {
            return rigs_left-- > 0 && ClipPickSlide(chr, root, sweep);
        });
    // (A visit ended by a body right in the way is a full answer: no room.)
    scanned = clear || sweep.Travel() <= 0.f;
    return clear ? sweep.Travel() : 0.f;
}

// ---- The Church Pick's anchor (core/vr/pick_hook.h) ----
// The presenter's two asks, taken by the player's update through the dash's own request slot (so
// nothing more runs per update for them until one is asked): a DRIVE (the hunter follows the way
// the presenter adds to each frame: the hands hauling him to the anchor, then his speed carrying
// on), and a HOP (the vault: an arc up and forward).
enum class PickAsk : u8 { Drive, Hop };
struct PickOrder {
    PickAsk ask{PickAsk::Drive};
    u32 serial{0};
    s64 asked_ns{0};
    float stop_m{VR::Chikage::DashStopM}; // Drive: how near an enemy's body he stops
    float per_m{0.0f};                    // Drive: stamina a metre
    float forward_m{0.0f}, up_m{0.0f}, seconds{0.0f}; // Hop: the way he faces
    int stamina{0};                       // Hop: its cost
    float dir_x{0.0f}, dir_z{0.0f};       // Hop: the way he goes (none: the way he faces)
};
std::mutex g_pick_mutex;
PickOrder g_pick_order{};         // under g_pick_mutex
std::atomic<u32> g_pick_state{0}; // (serial << 4) | PickMove (bloodborne_melee.h)
std::atomic<u64> g_drive_way{0};  // PickHook::PackDrive: the way asked of the drive so far
std::atomic<u64> g_drive_walk{0}; // ... and his own walking now (the same word: m/s for metres)
std::atomic<s64> g_drive_ns{0};   // ... when it was last renewed
std::atomic<bool> g_hop_flying{false}; // a vault carries him (PickHopFlying)
std::atomic<s64> g_pick_carry_ns{0};   // the last update a drive or a vault moved him

struct PickDrive {
    bool active{false};
    u32 serial{0};
    float x{0.0f}, z{0.0f}; // the way made (or given up) so far
    float stop_m{VR::Chikage::DashStopM};
    float per_m{0.0f};
    float owed{0.0f}; // stamina not taken yet (under one point)
    float moved{0.0f};
    int paid{0};
    u32 state{PickMove::Moving};
    B::Vec3 from{1e9f, 0.0f, 0.0f}; // where he was at its first stretch (the log's)
    B::Vec3 put{1e9f, 0.0f, 0.0f};  // where the last stretch put him
    s64 last_ns{0};                 // ... and when it was looked at last
    float own{0.0f};                // his way between the stretches, not theirs (the log's: his
                                    // own walking; under zero, the game took a stretch back)
};
struct PickHop {
    bool active{false};
    u32 serial{0};
    s64 start_ns{0};
    B::Vec3 dir{};
    float y0{0.0f};
    float forward_m{0.0f}, up_m{0.0f}, seconds{0.0f};
    float done{0.0f};   // m forward of its pace (what something ahead held back counts as done)
    float made{0.0f};   // m forward really made (the log's)
    float top{0.0f};    // the highest he was found over y0 (the log's: did the game keep him up)
    bool walled{false}; // something ahead held it back at least once (the log's)
    bool put{false};    // where the vault last put him (its height): the game's answer to it
    float put_y{0.0f};
};
PickDrive g_drive{}; // player's update only
PickHop g_hop{};     // player's update only

void SetPickState(u32 serial, u32 state) {
    g_pick_state.store((serial << 4) | state, std::memory_order_release);
}

// An ask taken, the player's update.
void TakePickOrder(u8* player, u32 serial, s64& now, const u8* physics) {
    const bool can_warp = Plausible(physics);
    PickOrder order{};
    {
        std::scoped_lock lock{g_pick_mutex};
        if (g_pick_order.serial != serial) return;
        order = g_pick_order;
    }
    if (order.asked_ns > now) now = NowNs();
    const bool timely = order.asked_ns > 0 && now - order.asked_ns < 200'000'000;
    if (!timely || !can_warp) {
        LOG_INFO(Core, "VR pick hook: ask #{} not taken ({})", serial,
                 timely ? "the game's warp is not the one known" : "taken too late, or no player");
        SetPickState(serial, PickMove::Over);
        return;
    }
    if (order.ask == PickAsk::Drive) {
        if (g_hop.active) {
            // (A vault in the air is never cut short by a drive: the review, 2026-12-03, and the
            // user's "it just drops me down straight". The presenter anchors nothing meanwhile.)
            LOG_INFO(Core, "VR pick hook: drive #{} not taken: the vault #{} is in the air",
                     serial, g_hop.serial);
            SetPickState(serial, PickMove::Over);
            return;
        }
        g_drive = {};
        g_drive.active = true;
        g_drive.serial = serial;
        g_drive.stop_m = std::clamp(order.stop_m, 0.1f, 2.0f);
        g_drive.per_m = std::isfinite(order.per_m) ? std::clamp(order.per_m, 0.0f, 100.0f) : 0.0f;
        SetPickState(serial, PickMove::Moving);
        LOG_INFO(Core, "VR pick hook: drive #{} begun ({:.1f} stamina a metre, stops {:.0f} cm "
                       "from an enemy); no dodge clip, no i-frames",
                 serial, g_drive.per_m, g_drive.stop_m * 100.0f);
        return;
    }
    const B::Vec3 feet = ChrPos(player);
    // (Physics +0x1D4: his yaw; facing (-sin, -cos), as the Chikage's dash goes.)
    const float yaw = Read<float>(physics + 0x1D4);
    if (!std::isfinite(yaw) || !(order.up_m > 0.0f && order.up_m <= PickHook::MaxVaultHeightM) ||
        !(order.forward_m >= 0.0f && order.forward_m <= PickHook::MaxSlideM) ||
        !(order.seconds >= 0.15f && order.seconds <= 2.0f) || !B::IsFinite(feet) ||
        std::abs(feet.x) > 1e8f) {
        LOG_INFO(Core, "VR pick hook: hop #{} not made (invalid parameters, or no place)", serial);
        SetPickState(serial, PickMove::Over);
        return;
    }
    const int paid = PayHunterStamina(player, order.stamina);
    if (paid < 0) {
        LOG_INFO(Core, "VR pick hook: hop #{} refused: not {} stamina to pay for it", serial,
                 order.stamina);
        SetPickState(serial, PickMove::NoStamina);
        return;
    }
    g_drive.active = false;
    g_hop = {};
    g_hop.active = true;
    g_hop.serial = serial;
    g_hop.start_ns = now;
    // The way he goes (the stick's, as the presenter read it), else the way he faces: a vault
    // backing away or to the side goes that way, never at what he faces.
    const float way = std::hypot(order.dir_x, order.dir_z);
    const bool going_way = std::isfinite(way) && way > 0.5f && way < 1.5f;
    g_hop.dir = going_way ? B::Vec3{order.dir_x / way, 0.0f, order.dir_z / way}
                          : B::Vec3{-std::sin(yaw), 0.0f, -std::cos(yaw)};
    g_hop.y0 = feet.y;
    g_hop.forward_m = order.forward_m;
    g_hop.up_m = order.up_m;
    g_hop.seconds = order.seconds;
    g_hop_flying.store(true, std::memory_order_release);
    SetPickState(serial, PickMove::Moving);
    LOG_INFO(Core, "VR pick hook: hop #{}: {:.0f} cm up, {:.0f} cm the way he {} ({:.2f}, "
                   "{:.2f}) over {:.2f} s, {} stamina paid; no dodge clip, no i-frames",
             serial, g_hop.up_m * 100.0f, g_hop.forward_m * 100.0f,
             going_way ? "goes" : "faces", g_hop.dir.x, g_hop.dir.z, g_hop.seconds, paid);
}

void WarpHunter(DashWarpFn warp, u8* player, const u8* physics, B::Vec3 to) {
    alignas(16) std::array<float, 4> position{to.x, to.y, to.z, 1.0f};
    alignas(16) std::array<float, 4> rotation{};
    std::memcpy(rotation.data(), physics + 0x1D0, sizeof(rotation));
    warp(player, position.data(), rotation.data(), 1);
}

// The drive's next stretch: what is left of the way asked, as far as the map, the enemies and
// his stamina allow. What cannot be made is given up (he does not catch it up later).
// (A slide's stretch climbs onto a step or a stair up to this high, PickDriveTick: each stretch
// on its own, from the ground it stands on, never added up over a flight. 0.5 at first; the user,
// 2026-12-03: "give it a bit leeway by 5cm more".)
constexpr float PickStepUpM = 0.55f;

void PickDriveTick(u8* player, s64 now, DashWarpFn warp, const u8* physics) {
    const auto over = [&](const char* why) {
        g_drive.active = false;
        // (How far he really is from where it began: his own walking, and whatever the game
        // made of the way, are in it.)
        const B::Vec3 at = ChrPos(player);
        const float real = g_drive.from.x < 1e8f && B::IsFinite(at)
                               ? std::hypot(at.x - g_drive.from.x, at.z - g_drive.from.z)
                               : -1.0f;
        LOG_INFO(Core, "VR pick hook: drive #{} over ({}): {:.0f} cm made, {} stamina; he is "
                       "{:.0f} cm from where it began, {:.0f} cm of it between the stretches "
                       "(his own walking)",
                 g_drive.serial, why, g_drive.moved * 100.0f, g_drive.paid, real * 100.0f,
                 g_drive.own * 100.0f);
        SetPickState(g_drive.serial, PickMove::Over);
    };
    if (now - g_drive_ns.load(std::memory_order_relaxed) > 250'000'000) {
        over("its frames stopped");
        return;
    }
    const PickHook::DriveWay way =
        PickHook::UnpackDrive(g_drive_way.load(std::memory_order_relaxed));
    if (way.serial != (g_drive.serial & 0x3FFFFFu)) return; // (not this drive's yet)
    const float dt = g_drive.last_ns != 0
                         ? std::clamp(static_cast<float>(now - g_drive.last_ns) * 1e-9f, 0.0f, 0.05f)
                         : 0.0f;
    g_drive.last_ns = now;
    B::Vec3 left{way.x - g_drive.x, 0.0f, way.z - g_drive.z};
    const float asked = B::Length(left);
    if (!(asked > 0.002f)) return; // (nothing of the drive's: his walking is the game's)
    const B::Vec3 me = ChrPos(player);
    if (!warp || !Plausible(physics) || !B::IsFinite(me) || std::abs(me.x) > 1e8f) {
        over("could not warp");
        return;
    }
    if (g_drive.from.x > 1e8f) {
        g_drive.from = me;
    }
    if (g_drive.put.x < 1e8f) {
        g_drive.own += std::hypot(me.x - g_drive.put.x, me.z - g_drive.put.z);
    }
    if (asked > 0.6f) {
        left = left * (0.6f / asked); // (an update's most: 54 m/s at 90 a second)
    }
    // His own walk or run goes on under the drive. On the update a stretch is warped the game's
    // own movement of him is mostly lost (the mock, walking at full stick, 4 m/s: with a stroke
    // that made 4 m he went 4.9 m/s; the third headset session, the user: "trying to slide while
    // moving, my movement overwrite the slide so it never slid"): it is made with the stretch,
    // at the presenter's word of his speed, and costs nothing.
    const PickHook::DriveWay walking =
        PickHook::UnpackDrive(g_drive_walk.load(std::memory_order_relaxed));
    B::Vec3 walk{walking.x * dt, 0.0f, walking.z * dt};
    if (walking.serial != (g_drive.serial & 0x3FFFFFu) || !(B::Length(walk) <= 0.5f)) {
        walk = {};
    }
    const B::Vec3 stretch = left + walk;
    const float want = B::Length(stretch);
    if (!(want > 1e-4f)) return;
    const B::Vec3 dir = stretch * (1.0f / want);
    const auto give_up = [&](u32 state, const char* at) {
        g_drive.x = way.x;
        g_drive.z = way.z;
        g_drive.put = {1e9f, 0.0f, 0.0f};
        if (g_drive.state != state) {
            g_drive.state = state;
            SetPickState(g_drive.serial, state);
            LOG_INFO(Core, "VR pick hook: drive #{} stopped at {} after {:.0f} cm",
                     g_drive.serial, at, g_drive.moved * 100.0f);
        }
    };
    bool scanned = true;
    const float travel = PickSlideTravel(player, me, dir, want, g_drive.stop_m, scanned);
    if (!(travel > 1e-4f)) {
        give_up(PickMove::Enemy, scanned ? "an enemy" : "enemies that could not all be checked");
        return;
    }
    // The ground where the stretch ends, from a metre up: a step or a stair up is climbed onto
    // (the walls' sweeps start 33 cm up, so a step passes under them; at his own height the
    // stretch put his feet inside the stairs and he fell through them: the user, 2026-12-03, "I
    // slide against stairs, and rather than going up the stairs, went right through them"). Up
    // to PickStepUpM a stretch; higher, a wall. Down, his own fall as before. Found first, and
    // the walls' sweeps made from there: from his own feet the next steps of a flight going up
    // are always at the shins' height ahead ("I still get stuck on stairs ... I can slide
    // backwards but not forward": 17 slides stopped at "a low wall or a step up").
    float rise{};
    const bool destination = PickSlideFloor(me + dir * travel, rise);
    if (!destination || !PickHook::SlideGroundSupported(travel, false, [&](float d) {
            if (d == travel) return true; // destination already sampled
            float intermediate{};
            return PickSlideFloor(me + dir * d, intermediate) && intermediate <= PickStepUpM;
        })) {
        give_up(PickMove::Drop, "a drop (no ground confirmed)");
        return;
    }
    if (rise > PickStepUpM) {
        give_up(PickMove::Wall, "a step up too high to climb");
        return;
    }
    const float lift = rise > 0.01f ? rise : 0.0f;
    if (const char* wall = SlideBlocked(me + B::Vec3{0.0f, lift, 0.0f}, dir, travel + 0.25f)) {
        give_up(PickMove::Wall, wall);
        return;
    }
    // (What of the stretch is the drive's own: its way, and its stamina.)
    const float share = travel / want;
    const B::Vec3 made = left * share;
    g_drive.owed += B::Length(made) * g_drive.per_m;
    if (g_drive.owed >= 1.0f) {
        const int cost = static_cast<int>(g_drive.owed);
        const int paid = PayHunterStamina(player, cost);
        if (paid < 0) {
            g_drive.owed = 0.0f;
            give_up(PickMove::NoStamina, "the end of his stamina");
            return;
        }
        g_drive.owed -= static_cast<float>(cost);
        g_drive.paid += paid;
    }
    const B::Vec3 to{me.x + dir.x * travel, me.y + lift, me.z + dir.z * travel};
    WarpHunter(warp, player, physics, to);
    g_pick_carry_ns.store(now, std::memory_order_relaxed);
    g_drive.put = to;
    g_drive.moved += B::Length(made);
    if (travel < want) {
        give_up(PickMove::Enemy, "an enemy");
        return;
    }
    g_drive.x += made.x;
    g_drive.z += made.z;
    if (g_drive.state != PickMove::Moving) {
        g_drive.state = PickMove::Moving;
        SetPickState(g_drive.serial, PickMove::Moving);
    }
}

// The vault's next stretch: up and over along an arc (4 up t (1 - t)), forward while nothing is
// ahead; a ceiling stops the rise and the ground under him ends it. Past its time the arc goes
// on down, at the same pace forward, until he lands (the user, 2026-12-03: "it just drops me
// down straight. So the momentum should continue ... the curve should go like up and down. It
// shouldn't like go like up and then down a cliff"): only HopFallT of its time on (3.84 times
// its height under where it began) does the game's own fall have him. Something ahead holds it
// back only while it is there (over a low wall it goes on), the map not answering ends it (never
// sinking through a floor it cannot see), and so does a stagger, a grab or his death.
constexpr float HopFallT = 1.6f;
constexpr float HopGroundAboveM = 0.6f; // the arc's ground found from this far over him
// Found this much over where the vault put him, on its way down: the game stood him on something.
constexpr float HopPushedUpM = 0.05f;
void PickHopTick(u8* player, s64 now, DashWarpFn warp, const u8* physics) {
    const auto over = [&](const char* why) {
        g_hop.active = false;
        g_hop_flying.store(false, std::memory_order_release);
        LOG_INFO(Core, "VR pick hook: hop #{} over ({}): {:.0f} cm forward{}, found up to {:.0f} "
                       "cm up of the {:.0f} asked",
                 g_hop.serial, why, g_hop.made * 100.0f,
                 g_hop.walled ? " (held back by something ahead for a while)" : "",
                 g_hop.top * 100.0f, g_hop.up_m * 100.0f);
        SetPickState(g_hop.serial, PickMove::Over);
    };
    const B::Vec3 me = ChrPos(player);
    if (!warp || !Plausible(physics) || !B::IsFinite(me) || std::abs(me.x) > 1e8f) {
        over("could not warp");
        return;
    }
    const float t = static_cast<float>(now - g_hop.start_ns) * 1e-9f / g_hop.seconds;
    if (!std::isfinite(t) || t < 0.0f) {
        over("its clock");
        return;
    }
    g_hop.top = std::max(g_hop.top, me.y - g_hop.y0);
    if (t >= HopFallT) {
        over("its time: the game's own fall from here");
        return;
    }
    if (B::BodyStatus body{}; B::LatestBodyStatus(body) && (!body.driven || body.daze != 0)) {
        over("staggered, grabbed or down: the game has him");
        return;
    }
    // VR_TEST_OLD_HOP_LANDING (tests only: before/after replays): the landing as before 9b0cd55cd,
    // looked for from just over the arc and only on the way down.
    static const bool old_landing = std::getenv("VR_TEST_OLD_HOP_LANDING") != nullptr;
    // On its way down, the game's own collision has the last word: found higher than where the
    // vault put him, the game has stood him on something, and he has landed. (The user's 12-03
    // vault in Oedon Chapel came down into a flight of stairs that no sweep under the arc saw:
    // each began inside the steps. The game pushed him up out of them for three updates while
    // the arc kept him going, then down through them, under the map.) Down from here is the
    // game's, as on any landing. Normally it has him a few cm under where he was put.
    if (!old_landing && g_hop.put && t > 0.5f && me.y - g_hop.put_y > HopPushedUpM) {
        over("the game stood him on something");
        return;
    }
    const B::Vec3 up{0.0f, 1.0f, 0.0f};
    float travel = 0.0f;
    const float step = g_hop.forward_m * t - g_hop.done;
    bool held_back = false;
    if (step > 1e-4f && B::LengthSq(g_hop.dir) > 0.0f) {
        bool scanned = true;
        travel = PickSlideTravel(player, me, g_hop.dir, step, VR::Chikage::DashStopM, scanned);
        if (travel > 1e-4f && SlideBlocked(me, g_hop.dir, travel + 0.25f) != nullptr) {
            travel = 0.0f;
        }
        travel = std::max(travel, 0.0f);
        held_back = travel < step;
        g_hop.walled = g_hop.walled || held_back;
    }
    const B::Vec3 next{me.x + g_hop.dir.x * travel, me.y, me.z + g_hop.dir.z * travel};
    const float want_y = g_hop.y0 + g_hop.up_m * 4.0f * t * (1.0f - t);
    float y = want_y;
    if (want_y > me.y) {
        const B::Vec3 head = next + up * 1.7f;
        if (!MapSpherePathClear(head, head + up * (want_y - me.y + 0.05f), 0.25f)) {
            y = me.y; // a ceiling: no higher
        }
    }
    if (old_landing) {
        if (t > 0.5f && want_y <= me.y) {
            B::Vec3 normal{};
            float fraction{};
            const MapSweep ground = SweepMapSphere(next + up * 0.5f,
                                                   B::Vec3{next.x, want_y - 0.05f, next.z}, 0.12f,
                                                   normal, fraction);
            if (ground != MapSweep::Clear) {
                over(ground == MapSweep::Hit ? "the ground under him"
                                             : "the map not answering: the game's own fall");
                return;
            }
        }
        WarpHunter(warp, player, physics, {next.x, y, next.z});
        g_pick_carry_ns.store(now, std::memory_order_relaxed);
        g_hop.done += held_back ? step : travel;
        g_hop.made += travel;
        return;
    }
    // VR_TEST_HOP_LOG (tests only): every update of the vault, where the arc wants him, where the
    // game has him, and what is under and ahead of him.
    static const bool hop_log = std::getenv("VR_TEST_HOP_LOG") != nullptr;
    if (hop_log) {
        B::Vec3 n1{};
        float f1{};
        const B::Vec3 hi{next.x, me.y + 3.0f, next.z};
        const B::Vec3 lo{next.x, me.y - 3.0f, next.z};
        const MapSweep g = SweepMapSphere(hi, lo, 0.12f, n1, f1);
        LOG_INFO(Core, "VR hop log: #{} t {:.2f} me {} want_y {:.2f} y {:.2f} travel {:.3f} of {:.3f}{}"
                       " | ground at next from +3 m: {}",
                 g_hop.serial, t, V3(me), want_y, y, travel, step, held_back ? " (held back)" : "",
                 g == MapSweep::Hit ? fmt::format("{:.2f}", hi.y + (lo.y - hi.y) * f1 - 0.12f)
                 : g == MapSweep::Clear ? std::string{"none in 6 m"}
                                        : std::string{"unavailable"});
    }
    // The ground where the arc goes, from HopGroundAboveM over the higher of him and the arc
    // (from just over the arc, its way down into a flight of stairs going up began inside the
    // steps and never met them: the user's 12-03 vault in Oedon Chapel went on to the end of its
    // time inside them and he fell through the map). Ground over the arc is stood on: rising,
    // the arc lifts onto it; coming down, he lands on it.
    {
        B::Vec3 normal{};
        float fraction{};
        const float from_y = std::max(me.y, y) + HopGroundAboveM;
        const B::Vec3 top{next.x, from_y, next.z};
        const B::Vec3 bottom{next.x, y - 0.05f, next.z};
        const MapSweep ground = SweepMapSphere(top, bottom, 0.12f, normal, fraction);
        const bool falling = t > 0.5f && want_y <= me.y;
        if (ground == MapSweep::Hit) {
            const float ground_y = top.y + (bottom.y - top.y) * fraction - 0.12f;
            if (falling || ground_y >= y) {
                WarpHunter(warp, player, physics, {next.x, std::max(ground_y, y), next.z});
                g_pick_carry_ns.store(now, std::memory_order_relaxed);
                g_hop.put = true;
                g_hop.put_y = std::max(ground_y, y);
                g_hop.made += travel;
                if (falling) {
                    over("the ground under him");
                    return;
                }
                g_hop.done += held_back ? step : travel;
                return;
            }
        } else if (ground == MapSweep::Unavailable && falling) {
            over("the map not answering: the game's own fall");
            return;
        }
    }
    WarpHunter(warp, player, physics, {next.x, y, next.z});
    g_pick_carry_ns.store(now, std::memory_order_relaxed);
    g_hop.put = true;
    g_hop.put_y = y;
    // (Held back, the pace goes on without him: over the thing, no leap to catch up.)
    g_hop.done += held_back ? step : travel;
    g_hop.made += travel;
}
} // namespace

void RequestChikageDash(s64 now) {
    g_dash_request.store(now, std::memory_order_release);
}

namespace {
u32 AskPick(PickOrder order) {
    std::scoped_lock lock{g_pick_mutex};
    order.serial = (g_pick_order.serial + 1) & 0x3FFFFFu;
    order.serial = order.serial != 0 ? order.serial : 1;
    order.asked_ns = NowNs();
    g_pick_order = order;
    g_pick_state.store(order.serial << 4, std::memory_order_release);
    g_dash_request.store(-static_cast<s64>(order.serial), std::memory_order_release);
    return order.serial;
}
} // namespace

u32 StartPickDrive(float stamina_per_m, bool latch) {
    PickOrder order{};
    order.ask = PickAsk::Drive;
    order.per_m = stamina_per_m;
    order.stop_m = latch ? PickHook::LatchStopM : VR::Chikage::DashStopM;
    const u32 serial = AskPick(order);
    PushPickDrive(serial, 0.0f, 0.0f);
    return serial;
}

void PushPickDrive(u32 serial, float x, float z, float walk_x, float walk_z) {
    g_drive_walk.store(PickHook::PackDrive(serial, walk_x, walk_z), std::memory_order_relaxed);
    g_drive_way.store(PickHook::PackDrive(serial, x, z), std::memory_order_relaxed);
    g_drive_ns.store(NowNs(), std::memory_order_relaxed);
}

u32 RequestPickHop(float forward_m, float up_m, float seconds, int stamina, float dir_x,
                   float dir_z) {
    PickOrder order{};
    order.ask = PickAsk::Hop;
    order.dir_x = dir_x;
    order.dir_z = dir_z;
    order.forward_m = forward_m;
    order.up_m = up_m;
    order.seconds = seconds;
    order.stamina = stamina;
    return AskPick(order);
}

u32 PickMoveState() {
    return g_pick_state.load(std::memory_order_acquire);
}

bool PickHopFlying() {
    return g_hop_flying.load(std::memory_order_acquire);
}

bool PickCarrying(s64 now_ns) {
    const s64 at = g_pick_carry_ns.load(std::memory_order_relaxed);
    return at != 0 && now_ns - at < 100'000'000;
}

// Each player update: the Chikage draw's dash, or the Church Pick's drive or hop: the next
// stretch, warped (ChrIns vt+0x5F8, as the visceral test places its target), or its end.
// VR_TEST_PLACE="x,y,z,seconds" (tests only: a recorded headset moment replayed in the mock): the
// hunter warped once to that world position (game units), that many seconds after the first
// player update. Read once.
void TestPlaceTick(u8* player, s64 now) {
    struct Place {
        bool on{false};
        B::Vec3 at{};
        double seconds{0.0};
    };
    static const Place place = [] {
        Place p{};
        if (const char* v = std::getenv("VR_TEST_PLACE"); v != nullptr && *v) {
            p.on = std::sscanf(v, "%f,%f,%f,%lf", &p.at.x, &p.at.y, &p.at.z, &p.seconds) == 4;
        }
        return p;
    }();
    static s64 first = 0;
    static bool done = false;
    if (!place.on || done) return;
    if (first == 0) first = now;
    if (static_cast<double>(now - first) * 1e-9 < place.seconds) return;
    const auto warp = DashWarp(player);
    u8* const physics = warp ? Module(player, 0x68) : nullptr;
    if (!warp || !Plausible(physics)) return;
    done = true;
    const B::Vec3 was = ChrPos(player);
    WarpHunter(warp, player, physics, place.at);
    LOG_INFO(Core, "VR test place: the hunter warped from {} to {}", V3(was), V3(place.at));
}

void ChikageDashTick(u8* player, s64 now) {
    namespace Ck = VR::Chikage;
    {
        static const bool place = std::getenv("VR_TEST_PLACE") != nullptr;
        if (place) TestPlaceTick(player, now);
    }
    // The idle path needs no read-modify-write and no guest player/module lookup.
    if (!g_dash.active && !g_drive.active && !g_hop.active &&
        !g_dash_request.load(std::memory_order_relaxed)) {
        return;
    }
    const s64 asked = g_dash_request.exchange(0, std::memory_order_acq_rel);
    if (asked > now) now = NowNs();
    const auto warp = DashWarp(player);
    u8* const physics = warp ? Module(player, 0x68) : nullptr;
    if (asked > 0) {
        if (Plausible(physics) && now >= asked && now - asked < 200'000'000) {
            const float yaw = Read<float>(physics + 0x1D4);
            g_dash = {true, asked, B::Vec3{-std::sin(yaw), 0.0f, -std::cos(yaw)}, 0.0f};
        }
    } else if (asked < 0) {
        TakePickOrder(player, static_cast<u32>(-asked), now, physics);
    }
    if (g_drive.active) {
        PickDriveTick(player, now, warp, physics);
    }
    if (g_hop.active) {
        PickHopTick(player, now, warp, physics);
    }
    if (!g_dash.active) {
        return;
    }
    const auto stop = [](const char* why, float done) {
        g_dash.active = false;
        LOG_INFO(Core, "VR chikage: the dash {} after {:.0f} cm", why, done * 100.0f);
    };
    const float t = static_cast<float>(now - g_dash.start_ns) * 1e-9f;
    const float want = Ck::DashM * Ck::DashAt(t);
    const float step = want - g_dash.done;
    if (!Plausible(physics) || !std::isfinite(t) || t > Ck::DashS + 0.1f) {
        stop("ended", g_dash.done);
        return;
    }
    if (!(step > 1e-4f)) {
        if (t >= Ck::DashS) stop("ended", g_dash.done);
        return;
    }
    const B::Vec3 me = ChrPos(player);
    if (!warp || !B::IsFinite(me) || std::abs(me.x) > 1e8f) {
        stop("could not warp", g_dash.done);
        return;
    }
    // A wall (the body's sphere at the chest, a little ahead of the step), no ground under the
    // next step (a drop), or an enemy right ahead: it stops there.
    const B::Vec3 up{0.0f, 1.0f, 0.0f};
    const B::Vec3 next = me + g_dash.dir * step;
    const B::Vec3 chest = me + up * 1.0f;
    if (!MapSpherePathClear(chest, chest + g_dash.dir * (step + 0.25f), 0.3f)) {
        stop("stopped at a wall", g_dash.done);
        return;
    }
    if (MapSpherePathClear(next + up * 0.5f, next - up * 0.7f, 0.12f)) {
        stop("stopped at a drop", g_dash.done);
        return;
    }
    if (EnemyCloseAhead(player, Ck::DashStopM)) {
        stop("stopped at an enemy", g_dash.done);
        return;
    }
    WarpHunter(warp, player, physics, {next.x, me.y, next.z});
    g_dash.done = want;
}

namespace {
// A live enemy's hurt capsule within `within_m` of the hunter (level), within 60 degrees of the
// level unit direction `ahead`. `caps`: the caller's buffer.
bool EnemyCloseAlong(const u8* player, B::Vec3 ahead, float within_m, EnemyCapsules& caps) {
    if (!Plausible(player)) return false;
    const B::Vec3 me = ChrPos(player);
    if (!B::IsFinite(ahead) || !B::IsFinite(me) || std::abs(me.x) > 1e8f) return false;
    if (GatherEnemyCapsules(me, within_m + 1.0f, 1.0f, caps) == 0) return false;
    const auto e = [](B::Vec3 p) { return Evade::Vec3{p.x, p.y, p.z}; };
    for (size_t c = 0; c < caps.count && c < EnemyCapsules::Max; ++c) {
        Evade::Vec3 p{}, q{};
        Evade::SegSegClosest(e(me), e(me + B::Vec3{0.0f, 1.8f, 0.0f}), e(caps.capsules[c].a),
                             e(caps.capsules[c].b), p, q);
        const B::Vec3 off{q.x - me.x, 0.0f, q.z - me.z};
        const float level = B::Length(off);
        if (level - caps.capsules[c].radius > within_m) continue;
        if (level < 1e-3f || B::Dot(off, ahead) >= 0.5f * level) return true;
    }
    return false;
}

} // namespace

bool EnemyCloseAhead(const u8* player, float within_m) {
    if (!Plausible(player)) return false;
    u8* const physics = Module(player, 0x68);
    if (!Plausible(physics)) return false;
    // (Physics +0x1D4: his yaw; facing (-sin, -cos): the visceral test's placing below.)
    const float yaw = Read<float>(physics + 0x1D4);
    if (!std::isfinite(yaw)) return false;
    static EnemyCapsules caps; // Game:Main only
    return EnemyCloseAlong(player, B::Vec3{-std::sin(yaw), 0.0f, -std::cos(yaw)}, within_m, caps);
}

bool ItemSphereEnemyHit(B::Vec3 from, B::Vec3 to, float radius, float scale, float& fraction,
                        B::Vec3& away, u32* target) {
    static EnemyCapsules caps; // Game:Main only (the render tick): 16 KB once, off the stack
    if (!B::IsFinite(from) || !B::IsFinite(to)) return false;
    const B::Vec3 mid = from+(to-from)*.5f;
    if (GatherEnemyCapsules(mid, .5f*B::Length(to-from)+radius, scale, caps) == 0) return false;
    return SphereHitsCapsules(from, to, radius, scale, caps, fraction, away, target);
}

bool MeleePhysicalWanted() {
    return g_installed && g_physical;
}

// A character's world frame: ChrCtrl's matrix (three float4 rows {R, t}); `axes`: R's columns.
static bool CtrlFrame(const u8* ctrl, B::Vec3& pos, std::array<B::Vec3, 3>& axes) {
    if (!Plausible(ctrl)) return false;
    const u8* w = ctrl + OffsetCtrlWorld;
    std::array<float, 12> m{};
    for (int i = 0; i < 12; ++i) m[i] = Read<float>(w + 4 * i);
    pos = {m[3], m[7], m[11]};
    axes = {B::Vec3{m[0], m[4], m[8]}, B::Vec3{m[1], m[5], m[9]}, B::Vec3{m[2], m[6], m[10]}};
    for (const auto& a : axes)
        if (!B::IsFinite(a) || std::abs(B::Length(a) - 1.f) > .1f) return false;
    return B::IsFinite(pos);
}

// An enemy's weight from its hit capsules near `at` (their volume as flesh, world scale removed):
// a living ragdoll's bodies have no mass of their own until it goes limp.
static float CapsuleKg(const u8* target, u32 handle, float scale,
                       const EnemyCapsules* gathered = nullptr) {
    float volume = 0.f;
    const auto add = [&](const VR::GrabCamera::CollisionCapsule& c) {
        const float r = c.radius / scale, l = B::Length(c.b - c.a) / scale;
        volume += 3.14159265f * r * r * l + 4.f / 3.f * 3.14159265f * r * r * r;
    };
    if (gathered && gathered->count < EnemyCapsules::Max) {
        for (size_t i = 0; i < gathered->count; ++i)
            if (gathered->handle[i] == handle) add(gathered->capsules[i]);
    } else {
        // A full broad-phase result can end halfway through this enemy. Read only
        // its own validated bodies, also used by a free fling with no prior gather.
        std::array<VR::GrabCamera::CollisionCapsule, 64> caps;
        const size_t n = VictimCapsules(target, ChrPos(target), scale, caps);
        for (size_t i = 0; i < n && i < caps.size(); ++i)
            if (caps[i].radius <= 2.f * scale) add(caps[i]);
    }
    return std::isfinite(volume) ? volume * VR::AmygdalanHook::FleshKgPerM3 : 0.f;
}

struct ArmStroke {
    u64 player{};
    u32 space{};
    s64 sample{};
    float scale{}, dt{};
    B::Vec3 root{}, middle{}, tip{}, old_root{}, old_middle{}, old_tip{};
};
static VR::SeqLock<ArmStroke> g_arm_stroke;

namespace {
struct SpearHit {
    u32 handle{};
    const u8* actor{};
    const u8* ctrl{};
    s64 charge{}, hit{};
    B::Vec3 contact{};
    u32 space{};
    int yank_bonus{};
};
VR::SeqLock<SpearHit> g_spear_hit;
std::atomic<s64> g_spear_pending{};
struct SpearPin {
    int variation{-1}; // the spear that caught it (RifleSpear::Impales)
    SpearHit hit{};
    const u8* player{};
    RifleSpear::Hold hold{};
    B::Vec3 local{}, point{}, direction{};
    s64 until{};
    float scale{};
    float depth{RifleSpear::DepthM}; // how far up the shaft its wound may stay (CatchDepth)
    float slack{};                   // how far off the spear's line it was caught (m)
    float stood_x{}, stood_z{};      // where the enemy stood when it was caught (Leash)
    bool warned{}; // its "about to work free" vibration sent
    s64 told{};    // its last "on the point" log line
};
SpearPin g_pin{}; // Pose tick and BladeShotTick, both on the player's update.
s64 g_spear_blood_until{};
// The stream of blood from the spear's point (SpearTick: a burst each update until then): as it
// goes in, as it is yanked out, as the gun fires into the wound (the most).
// (The user, 2026-12-02, after the mock clips: "Maybe a tad less blood thrown": 450 / 200 / 1100.)
constexpr s64 SpearCatchBloodNs = 300'000'000;
constexpr s64 SpearYankBloodNs = 150'000'000;
constexpr s64 SpearShotBloodNs = 800'000'000;
constexpr s64 SpearShotFlashNs = 150'000'000;
constexpr s32 SpearShotBurstSlot = BloodBlast::BurstSlot + 2; // 30343: the shot's second burst
s64 g_spear_shot_blood_until{};
// The spear's blade may be this far (m, at world scale 1) from the wound before it is out. 1.2
// from its point until 2026-12-07: the hand easing back and turning after a natural thrust
// reached that within half a second (7 of the user's 13 holds in the headset). At 3 the mock's
// hand could swing the spear 2 m clear of the enemy and keep the hold to its end; 1.8 lets the
// natural drift be and ends a spear plainly taken away.
constexpr float SpearWoundM = 1.8f;
struct SpearVolley {
    SpearHit victim{};
    s32 bid{};
    s64 fired{};
    B::Vec3 direction{};
};
VR::SeqLock<SpearVolley> g_spear_volley;
std::atomic<s64> g_spear_volley_ns{};
std::atomic<s64> g_spear_kick_ns{}; // hit receipt, applied after native damage/HP commits
// The shot's other pellets on the same enemy (a spread: the first takes the x3, a later one may
// kill): its kill is the shot's all the same. Game:Main only (the damage detour).
const u8* g_spear_shot_actor{};
s64 g_spear_shot_ns{};
s32 g_spear_shot_bid{};

bool OrdinarySpearTarget(u32 handle) {
    if (!g_spear_boss_layout) return false;
    const auto* menu = Read<const u8*>(g_base + BossMenuRva);
    if (!Plausible(menu)) return false;
    for (size_t i = 0; i < 3; ++i)
        if (Read<u32>(menu + 0x165c + i * 0x14) == handle) return false;
    return true;
}

u8* SpearVictim(const SpearHit& h) {
    u8* target = ItemBladeTarget(h.handle);
    if (!target || target != h.actor || Read<const u8*>(target + L::OffsetChrCtrl) != h.ctrl ||
        !OrdinarySpearTarget(h.handle) || RifleSpear::SpecialBossRow(Read<s32>(target + 0x70)))
        return nullptr;
    const auto* data = Module(target, L::OffsetDataModule);
    if (!data || Read<s32>(data + L::OffsetHp) <= 0) return nullptr;
    const auto* mod = Module(target, L::OffsetThrowModule);
    const auto* node = mod ? Read<const u8*>(mod + L::OffsetThrowNode) : nullptr;
    return Plausible(node) && Read<u8>(node + L::OffsetThrowState) ? nullptr : target;
}

void EndSpearPin() {
    if (!g_pin.hit.charge) return;
    RifleSpear::charge.Unpin(g_pin.hit.charge); // (a shot already spent it: then nothing)
    SetArmStandingTarget(nullptr, nullptr, 0, 0);
    g_pin = {};
}

void TrySpearHit(const Attack& a, u8* target, u8* res, float damage, s64 now) {
    // (Logs, 2026-12-02: the user's first headset try made no impale. One line per hit of a
    // form-B Rifle Spear swing: the first gate it failed, or the roll.)
    static s64 told{};
    const auto no = [&](const char* why) {
        if (told != a.created_ns) {
            told = a.created_ns;
            LOG_INFO(Core, "VR rifle spear: hit {:.0f} with no impale: {}", damage, why);
        }
    };
    const auto chord = RifleSpear::both_held_ns.load(std::memory_order_acquire);
    if (g_dry_run || !Plausible(target) || target == MainPlayer() || !(damage >= 1.f)) return;
    if (!RifleSpear::Fresh(NowNs(), chord)) return no("the impale's trigger was not held");
    if (!a.spear_charge) return no("the impale was not armed when the swing opened");
    if (a.spear_charge != RifleSpear::charge.stamp.load(std::memory_order_acquire))
        return no("the arming was let go or spent");
    // (The gun's hooks only for the Rifle Spear: its shot through the pin.)
    if (!IsStaggerSpeedInstalled() || !PushInstalled() ||
        (a.weapon_variation == RifleSpear::Variation && !GunImpaleReady()))
        return no("a hook it needs is not installed");
    // What the confirmation an update later would refuse and is already known here, before the
    // hit's reaction is taken off (a refused catch then left the enemy neither pinned nor
    // flinching): the arm not ours, or swings held back, at the last pose update.
    if (!g_spear_arm_ok.load(std::memory_order_acquire))
        return no("the arm is not driven by your hand, or swings are held back");
    const u32 handle = Read<u32>(target + 8);
    const u8* ctrl = Read<const u8*>(target + L::OffsetChrCtrl);
    SpearHit hit{handle, target, ctrl, a.spear_charge, now,
        {Read<float>(res + ResPosition), Read<float>(res + ResPosition + 4),
         Read<float>(res + ResPosition + 8)}};
    if (!Plausible(ctrl) || !B::IsFinite(hit.contact) || !SpearVictim(hit))
        return no("the target cannot be pinned (a boss, thrown, dead or gone)");
    const auto* data = Module(target, L::OffsetDataModule);
    if (!data || damage >= Read<s32>(data + L::OffsetHp)) return no("the hit killed it");
    B::Anchor anchor{};
    if (!B::LatestAnchor(anchor) || !anchor.valid || !RifleSpear::Fresh(NowNs(), anchor.steady_ns) ||
        !VR::ShamanBlade::ValidScale(anchor.world_scale)) return no("no fresh anchor");
    const float scale = anchor.world_scale;
    std::scoped_lock lock{g_attack_mutex};
    static s64 last_attempt{};
    const auto sampled = NowNs();
    if (last_attempt == a.created_ns) return;
    if (!g_blade.valid || !RifleSpear::Fresh(sampled, g_blade.ns)) return no("no fresh blade");
    // Native damage can arrive just after the hand stops at the end of the jab.
    if (g_spear_stroke.charge != a.spear_charge || !RifleSpear::Fresh(sampled, g_spear_stroke.sample) ||
        g_spear_stroke.sample < a.created_ns - RifleSpear::FreshNs)
        return no("the swing was not a straight thrust along the spear (fast enough, point first)");
    if (!RifleSpear::OnSpear(hit.contact, g_blade.base, g_blade.tip, g_spear_stroke.tip, scale))
        return no("the contact was not on the spear");
    last_attempt = a.created_ns; // Multiple capsules or enemies never reroll the stroke.
    // Claim at damage time. A right release between this hit and the next pose
    // already belongs to the impale; BladeShotTick runs after that pose validates it.
    // VR_RIFLE_SPEAR_TEST_PIN=1 (tests): every clean catch wins its roll.
    static const bool always = [] {
        const char* v = std::getenv("VR_RIFLE_SPEAR_TEST_PIN");
        return v != nullptr && v[0] == '1';
    }();
    if (!always && !RifleSpear::Wins(AmygdalanHook::ContactBits(a.created_ns, handle)))
        {
        static const std::string missed =
            fmt::format("the impale roll missed ({}%)", RifleSpear::WinPercent);
        return no(missed.c_str());
    }
    if (RifleSpear::charge.Pin(a.spear_charge)) {
        hit.space = g_spear_stroke.space;
        hit.yank_bonus = RifleSpear::SawYankBonus(a.weapon_variation, damage);
        g_spear_hit.Store(hit);
        g_spear_pending.store(hit.charge, std::memory_order_release);
        // No knock-back on the hit that impales (the user, 2026-12-03: the enemy "pushed back ...
        // it looks as if it is stabbing the air"): its flinch plays, slowed, on the point.
        // ... and no hit reaction at all (2026-12-07): with only the knock-back off, the row's
        // flinch still played, and a flinching enemy's recoil does not go through the step the
        // hold replaces: it was thrown 1.5 m in half a second with the hold on (the user's
        // headset logs, and "the enemy recoils and is pushed back ... big enemies can be stabbed
        // because they don't stagger"). Damage level 0, as the wheel's grind and the Arm's
        // fling do: the enemy's own clip carries on, slowed, where it stands.
        const float knock = Read<float>(res + ResKnockback);
        const s32 level = Read<s32>(res + ResDamageLevel);
        const float no_knock = 0.0f;
        const s32 no_level = 0;
        std::memcpy(res + ResKnockback, &no_knock, sizeof(no_knock));
        std::memcpy(res + ResDamageLevel, &no_level, sizeof(no_level));
        const bool saw = a.weapon_variation == RifleSpear::SawSpearVariation;
        LOG_INFO(Core, "VR {}: hit {:.0f}: IMPALED (its hit reaction {} and knock-back {:.2f} m "
                       "taken off; {})",
                 saw ? "saw spear" : "rifle spear", damage, level, knock,
                 saw ? "the left hand is free; draw the spear back hard to yank it out"
                     : "let go of the right trigger to fire into the wound");
        // The hold from this moment, not from the catch's confirmation an update later (it lapses
        // by itself within AmygdalanHook::MaxAgeNs if the catch is not confirmed).
        SetArmStandingTarget(target, ctrl, handle, NowNs(), RifleSpear::PinnedRate);
    } else {
        no("the charge was taken at the same moment");
    }
}

s64 TakePendingSpearCharge() {
    return g_spear_pending.load(std::memory_order_acquire)
               ? g_spear_pending.exchange(0, std::memory_order_acq_rel) : 0;
}

void SpearTick(u8* chr, const TickState& t, const MeleeBody& body, s64 now, s64 pending) {
    const bool equipped = t.form_b && RifleSpear::Impales(t.variation) &&
                          (!g_pin.hit.charge || t.variation == g_pin.variation);
    if (g_spear_blood_until) {
        if (equipped && now < g_spear_blood_until) {
            SpawnWeaponFfx(chr, BloodBlast::BurstSlot, BloodBlast::BurstFfx, 12120);
            // The shot into the wound (the user: "sprays TONS of blood"): a second burst at the
            // muzzle in a slot of its own, and the Bloodletter's blood flash at its start.
            if (now < g_spear_shot_blood_until) {
                SpawnWeaponFfx(chr, SpearShotBurstSlot, BloodBlast::BurstFfx, 12130);
                if (g_spear_shot_blood_until - now > SpearShotBloodNs - SpearShotFlashNs)
                    SpawnWeaponFfx(chr, BloodBlast::FlashSlot, BloodBlast::FlashFfx, 12120);
            }
        } else {
            g_spear_blood_until = 0;
            g_spear_shot_blood_until = 0;
        }
    }
    if (g_spear_kick_ns.load(std::memory_order_acquire)) {
        const auto fired = g_spear_kick_ns.exchange(0, std::memory_order_acq_rel);
        SpearVolley volley{};
        if (fired && now >= fired && now - fired <= 250'000'000 &&
            fired >= VR::LastPlayerArrivalNs() && g_spear_volley.Load(volley) && volley.fired == fired) {
            if (auto* victim = SpearVictim(volley.victim); victim && !RagdollKillPending(victim))
                PushChr(victim, volley.direction.x, volley.direction.z,
                        2.1f * Assists::live.PushScale(), .28f);
        }
    }
    if (g_spear_volley_ns.load(std::memory_order_relaxed)) {
        auto stamp = g_spear_volley_ns.load(std::memory_order_acquire);
        if (stamp && (now < stamp || now - stamp > 180'000'000))
            g_spear_volley_ns.compare_exchange_strong(stamp, 0);
    }
    if (!pending && !g_pin.hit.charge) return;
    // (Logs, 2026-12-02 headset: three catches at the hit, none confirmed here: no pin, no flash,
    // no feedback. Why a catch is not confirmed, or a pin ends: one line each.)
    // The damage hook has already claimed this squeeze. Every abandoned confirmation
    // must return that exact claim, even if tracking or the hit snapshot was lost.
    auto rollback = RifleSpear::charge.RollbackUnlessConfirmed(pending);
    const bool confirming = !g_pin.hit.charge;
    const auto lost = [&](const char* why, bool end) {
        if (confirming) {
            LOG_INFO(Core, "VR rifle spear: the catch NOT confirmed: {}", why);
            // The hold the hit itself began (TrySpearHit) goes with the catch: EndSpearPin below
            // only ends a confirmed pin's, and left to lapse it held the enemy up to 100 ms more.
            SetArmStandingTarget(nullptr, nullptr, 0, 0);
        } else {
            LOG_INFO(Core, "VR rifle spear: the pin ends after {:.2f} s: {}",
                     static_cast<float>(now - g_pin.hit.hit) * 1e-9f, why);
        }
        if (end) EndSpearPin();
    };
    const s64 arrival = VR::LastPlayerArrivalNs();
    B::HandsSample hands{};
    B::Anchor anchor{};
    if (!equipped) return lost("not an impaling spear in form B", true);
    if (!body.driven || !body.right_ik) return lost("the arm is not driven by your hand", true);
    if (body.held) return lost("swings are held back", true);
    if (VR::IsGameMenuOpen() || VR::MenuPanelActive() || VR::CinematicActive() ||
        TransformRun().active)
        return lost("a menu, cinematic or transform", true);
    if (!B::LatestHands(hands) || !B::IsTracked(hands.hand[1]) || !B::LatestAnchor(anchor) ||
        !anchor.valid || !VR::ShamanBlade::ValidScale(anchor.world_scale))
        return lost("no tracked hand or anchor", true);
    if (!RifleSpear::Fresh(now, t.blade_ns)) return lost("the blade's pose is stale", true);
    const auto sampled = NowNs(); // Input can publish a new hand pose during this game update.
    const B::Vec3 axis = B::Normalize(t.blade_tip - t.blade_base, {});
    if (!RifleSpear::Fresh(sampled, hands.steady_ns) || !RifleSpear::Fresh(sampled, anchor.steady_ns) ||
        B::LengthSq(axis) < .9f)
        return lost("the hand or anchor sample is stale", true);
    SpearHit hit = g_pin.hit;
    if (!hit.charge && (!pending || !g_spear_hit.Load(hit) || hit.charge != pending ||
                        !RifleSpear::Fresh(sampled, hit.hit)))
        return lost("the catch is too old by this update", false);
    if (hit.space != hands.space_serial) return lost("the tracking space changed", true);
    u8* victim = hit.charge >= arrival ? SpearVictim(hit) : nullptr;
    B::Vec3 root{};
    std::array<B::Vec3, 3> axes{};
    if (!victim) return lost("the enemy cannot be pinned now (dead, thrown or a boss)", true);
    if (!CtrlFrame(hit.ctrl, root, axes)) return lost("no frame for the enemy", true);
    if (!g_pin.hit.charge) {
        if (RagdollKillPending(victim)) return lost("the enemy is dying", false);
        if (const float off = RifleSpear::FromSpearSq(hit.contact, t.blade_base, t.blade_tip);
            off > anchor.world_scale * anchor.world_scale) {
            LOG_INFO(Core, "VR rifle spear: the catch NOT confirmed: the spear is {:.2f} m "
                           "from the wound (over 1 m)",
                     std::sqrt(off));
            SetArmStandingTarget(nullptr, nullptr, 0, 0); // (the hit's own hold, not left to lapse)
            return;
        }
        LOG_INFO(Core, "VR rifle spear: the catch confirmed: pinned for {:.1f} s",
                 static_cast<float>(RifleSpear::Duration(
                     AmygdalanHook::ContactBits(hit.hit, hit.handle))) * 1e-9f);
        const B::Vec3 delta = hit.contact - root;
        g_pin.hit = hit;
        g_pin.variation = t.variation;
        rollback.Cancel();
        g_pin.player = chr;
        g_pin.hold = {};
        g_pin.hold.base = t.spear_grip;
        g_pin.hold.axis = axis;
        g_pin.hold.caught = now;
        g_pin.scale = anchor.world_scale;
        {
            // Where it was caught is where it stays: only the spear's later movement moves it.
            const B::Vec3 off = hit.contact - t.blade_tip;
            const float along = B::Dot(off, axis);
            g_pin.depth = RifleSpear::CatchDepth(along, g_pin.scale);
            g_pin.slack = std::min(std::sqrt(B::LengthSq(off - axis * along)) / g_pin.scale,
                                   RifleSpear::ContactM);
            g_pin.stood_x = root.x;
            g_pin.stood_z = root.z;
        }
        g_pin.local = {B::Dot(delta, axes[0]), B::Dot(delta, axes[1]), B::Dot(delta, axes[2])};
        g_pin.until = now + RifleSpear::Duration(AmygdalanHook::ContactBits(hit.hit, hit.handle));
        VR::ItemAudio::Play(VR::ItemAudio::Splash, now, .85f, .88f);
        RifleSpear::impale_ns.store(now, std::memory_order_relaxed); // its red flash
        Combat::PushMeleeEvent({Combat::MeleeEventKind::SpearImpale, 0, 0.f, 0.f, now});
        // Blood at the wound as it goes in (the user: "lots of blood should be splattered"): the
        // burst now and a stream from the point for SpearCatchBloodNs (the tick above).
        SpawnWeaponFfx(chr, BloodBlast::BurstSlot, BloodBlast::BurstFfx, 12120);
        g_spear_blood_until = now + SpearCatchBloodNs;
    }
    g_pin.point = root + axes[0] * g_pin.local.x + axes[1] * g_pin.local.y + axes[2] * g_pin.local.z;
    g_pin.direction = axis;
    // Where the enemy should stand for its wound to sit on the spear (its planar step, the hold's).
    B::Vec3 to =
        root + (RifleSpear::WoundOnSpear(g_pin.point, t.blade_tip, axis, g_pin.scale, g_pin.depth,
                                         g_pin.slack) -
                g_pin.point);
    RifleSpear::Leash(g_pin.stood_x, g_pin.stood_z, g_pin.scale, to.x, to.z);
    if constexpr (Common::Log::Enabled) {
        // (Tests, VR_PUSH_TRACE, each update: where the enemy is against where it was caught,
        // and whether the hold has it.)
        static const bool trace = std::getenv("VR_PUSH_TRACE") != nullptr;
        if (trace)
        LOG_INFO(Core, "VR rifle spear: pin {:.2f} s: the enemy at ({:.2f}, {:.2f}, {:.2f}), {:.2f} m "
                       "from where it was caught; the hold {}",
                 static_cast<float>(now - g_pin.hold.caught) * 1e-9f, root.x, root.y, root.z,
                 std::hypot(root.x - g_pin.stood_x, root.z - g_pin.stood_z),
                 ArmHoldsStandingMovement(victim, hit.ctrl) ? "has it" : "does NOT have it");
    }
    if (now - g_pin.told >= 500'000'000) {
        // (Logs: how well the enemy stays on the point, twice a second.)
        g_pin.told = now;
        const B::Vec3 off = g_pin.point - t.blade_tip;
        const float along = B::Dot(off, axis);
        LOG_INFO(Core, "VR rifle spear: pinned {:.1f} s: the wound {:.2f} m up the shaft, {:.2f} m "
                       "off its line; the enemy {:.2f} m from where that puts it",
                 static_cast<float>(now - g_pin.hold.caught) * 1e-9f, -along,
                 std::sqrt(B::LengthSq(off - axis * along)),
                 std::hypot(to.x - root.x, to.z - root.z));
    }
    if (!g_pin.warned && now >= g_pin.until - RifleSpear::WarnNs && now < g_pin.until) {
        g_pin.warned = true;
        Combat::PushMeleeEvent({Combat::MeleeEventKind::SpearSlipping, 0, 0.f, 0.f, now});
        LOG_INFO(Core, "VR rifle spear: the pinned enemy is working free ({:.1f} s left): the "
                       "warning vibration",
                 static_cast<float>(g_pin.until - now) * 1e-9f);
    }
    if (now >= g_pin.until) {
        // The game handles the shot just after this pose. Honor an on-time release that
        // arrived between updates, while still checking withdrawal, death and recenter.
        Combat::BladeShot queued{};
        if (!Combat::LatestBladeShot(queued) ||
            !RifleSpear::CanFire(queued.impale_charge, hit.charge, queued.press_ns, g_pin.until, now))
            return lost("its time ran out", true);
    }
    if (chr != g_pin.player) return lost("another hunter", true);
    const auto step = g_pin.hold.Step(t.spear_grip, axis, g_pin.scale, t.blade_ns);
    // (From the blade, not its point alone: run through, the point is far past the wound.)
    const float from_wound =
        std::sqrt(RifleSpear::FromSpearSq(g_pin.point, t.blade_base, t.blade_tip));
    if (step != RifleSpear::HoldStep::Keep || from_wound > SpearWoundM * g_pin.scale) {
        if (hit.yank_bonus && g_pin.variation == RifleSpear::SawSpearVariation &&
            step == RifleSpear::HoldStep::Yank && now < g_pin.until &&
            from_wound <= SpearWoundM * g_pin.scale && !RagdollKillPending(victim)) {
            auto* data = Module(victim, L::OffsetDataModule);
            const int loss = g_pin.hold.ApplyYank(data ? data + L::OffsetHp : nullptr, step,
                                                  t.blade_ns, hit.yank_bonus);
            if (loss) CoopEnemyHealthDown(hit.handle, loss);
        }
        // The yank (the user: "we either yank the weapon (plays sound and everything resumes)"):
        // pulled back, swept or turned out, or its point drawn out of the wound: a wet pull, a
        // little blood off the point, and the enemy moves again.
        const B::Vec3 off = t.spear_grip - g_pin.hold.base;
        const float depth = B::Dot(off, g_pin.hold.axis);
        LOG_INFO(Core, "VR rifle spear: YANKED out after {:.2f} s (back {:.2f} m from its deepest, "
                       "sideways {:.2f} m, axis turned {:.0f} deg, the point {:.2f} m from the "
                       "wound, {})",
                 static_cast<float>(now - g_pin.hold.caught) * 1e-9f, g_pin.hold.deepest - depth,
                 std::sqrt(B::LengthSq(off - g_pin.hold.axis * depth)),
                 std::acos(std::clamp(B::Dot(axis, g_pin.hold.axis), -1.0f, 1.0f)) * 57.29578f,
                 from_wound, g_pin.hold.settled ? "settled" : "in the jab's recoil");
        VR::ItemAudio::Play(VR::ItemAudio::Splash, now, .7f, 1.3f);
        SpawnWeaponFfx(chr, BloodBlast::BurstSlot, BloodBlast::BurstFfx, 12120);
        g_spear_blood_until = now + SpearYankBloodNs;
        EndSpearPin();
        return;
    }
    SetArmStandingTarget(victim, hit.ctrl, hit.handle, now, RifleSpear::PinnedRate,
                         {true, to.x, to.z, g_pin.scale});
}
} // namespace

// A firearm can kill with any main-hand weapon equipped. A surviving head hit
// can warm the model for the next shot, but never queues a cut.
void SeverGunHeadshot(const u8* result, u8* target, float damage, const std::array<char, 64>& head) {
    if (!SeverEnabled() || !g_spear_boss_layout ||
        Read<const u8*>(target) != g_base + EnemyInsVtableRva)
        return;
    const auto* data = Module(target, L::OffsetDataModule);
    if (!data) return;
    const s32 hp = Read<s32>(data + L::OffsetHp);
    if (hp <= 0 || !(damage > 0.f) || !std::isfinite(damage)) return;
    if (!Headshot::Lethal(damage, hp)) {
        SeverPrefetch(target, /*opportunistic=*/true);
        return;
    }
    const auto handle = Read<u32>(target + 8);
    if (!handle || handle == 0xffffffffu || !OrdinarySpearTarget(handle) ||
        RifleSpear::SpecialBossRow(Read<s32>(target + 0x70)) || !SeverCutsCharacter(target) ||
        SeverKnown(target))
        return;
    const auto* mod = Module(target, L::OffsetThrowModule);
    const auto* node = mod ? Read<const u8*>(mod + L::OffsetThrowNode) : nullptr;
    if (Plausible(node) && Read<u8>(node + L::OffsetThrowState))
        return;
    const auto site = VR::Sever::SiteOf(head.data());
    if (site.limb != VR::Sever::Limb::Head)
        return;
    const std::array<float, 3> contact{Read<float>(result + ResPosition),
                                      Read<float>(result + ResPosition + 4),
                                      Read<float>(result + ResPosition + 8)};
    SeverKill(target, site, contact, {}, /*heavy=*/false, /*projectile=*/true);
}

bool SpearShotAim(u8* player, s64 charge, s64 released, s64 now, B::Vec3& origin, B::Vec3& dir) {
    if (!RifleSpear::CanFire(charge, g_pin.hit.charge, released, g_pin.until, now) ||
        g_pin.player != player || charge < VR::LastPlayerArrivalNs() || !SpearVictim(g_pin.hit))
        return false;
    dir = g_pin.direction;
    origin = g_pin.point - dir * (.28f * g_pin.scale);
    return true;
}

void SpearShotRefused(s64 charge) {
    if (!charge || charge != g_pin.hit.charge) return;
    LOG_INFO(Core, "VR rifle spear: the pin ends after {:.2f} s: the shot into the wound was refused",
             static_cast<float>(NowNs() - g_pin.hit.hit) * 1e-9f);
    EndSpearPin();
}

void SpearShotFired(u8* player, s64 charge, s64 now) {
    if (charge != g_pin.hit.charge || player != g_pin.player) return;
    LOG_INFO(Core, "VR rifle spear: the pin ends after {:.2f} s: FIRED into the wound",
             static_cast<float>(now - g_pin.hit.hit) * 1e-9f);
    // The shot into the wound (the user: "throws the enemy back and sprays TONS of blood").
    g_spear_blood_until = now + SpearShotBloodNs;
    g_spear_shot_blood_until = now + SpearShotBloodNs;
    SpawnWeaponFfx(player, BloodBlast::BurstSlot, BloodBlast::BurstFfx, 12120);
    EndSpearPin();
}

void SpearPrepareVolley(s32 bid, s64 now) {
    g_spear_volley.Store({g_pin.hit, bid, now, g_pin.direction});
    g_spear_volley_ns.store(now, std::memory_order_release);
}

void SpearCancelVolley() { g_spear_volley_ns.store(0, std::memory_order_release); }

// A Saw Spear pin's enemy stays on the point: any other hit of the hunter's on it (his gun, a tool,
// a punch: the left hand the impale leaves free) keeps its damage but not its flinch or knock-back
// (a flinch's recoil gets past the hold and threw it off the point, the 12-07 note in TrySpearHit).
// A killing hit is left as the game made it (its death and ragdoll): `damage` is the final one, the
// left hand's bonus and a headshot's in it. Game:Main, as the pin.
void SteadyPinnedHit(u8* res, u8* target, float damage) {
    if (!g_pin.hit.charge || g_pin.variation != RifleSpear::SawSpearVariation || res == nullptr ||
        target == nullptr || target != g_pin.hit.actor || !std::isfinite(damage) || damage <= 0.0f) {
        return;
    }
    const auto* data = Module(target, L::OffsetDataModule);
    if (data == nullptr || damage >= static_cast<float>(Read<s32>(data + L::OffsetHp))) {
        return;
    }
    const s32 level = Read<s32>(res + ResDamageLevel);
    const float knock = Read<float>(res + ResKnockback);
    const s32 no_level = 0;
    const float no_knock = 0.0f;
    std::memcpy(res + ResDamageLevel, &no_level, sizeof(no_level));
    std::memcpy(res + ResKnockback, &no_knock, sizeof(no_knock));
    LOG_INFO(Core, "VR saw spear: a hit of {:.0f} on the pinned enemy: it stays on the point (its "
                   "hit reaction {} and knock-back {:.2f} m taken off)",
             damage, level, knock);
}

bool SpearShotDamage(u8* target, s32 bid, float& damage) {
    // Native pellets retain their spread, defense, and kill handling. Reward one
    // confirmed pellet on the actual pinned victim, never a bystander or a later shot.
    const s64 now = NowNs();
    if (g_spear_shot_actor && target == g_spear_shot_actor && bid == g_spear_shot_bid &&
        now >= g_spear_shot_ns && now - g_spear_shot_ns <= 250'000'000)
        return true; // another pellet of the same shot into the same wound (no second x3)
    s64 fired = g_spear_volley_ns.load(std::memory_order_acquire);
    if (!fired) return false;
    // (Logs, 2026-12-03 headset: two shots into the wound killed with the game's own death, no
    // blast: why a pellet is not the shot into the wound, once per shot.)
    static s64 told{};
    const auto no = [&](const char* why) {
        if (told != fired) {
            told = fired;
            LOG_INFO(Core, "VR rifle spear: a pellet {:.0f} ms after the shot is not its hit into "
                           "the wound: {} (bid {})",
                     static_cast<double>(now - fired) * 1e-6, why, bid);
        }
        return false;
    };
    if (now < fired || now - fired > 180'000'000 || fired < VR::LastPlayerArrivalNs()) {
        g_spear_volley_ns.compare_exchange_strong(fired, 0);
        return no("too late");
    }
    SpearVolley v{};
    if (!g_spear_volley.Load(v) || v.fired != fired) return no("no volley");
    if (v.bid != bid) return no("another bullet row");
    if (target != v.victim.actor) return no("another character");
    if (!SpearVictim(v.victim)) return no("the pinned enemy cannot be the victim now");
    if (!g_spear_volley_ns.compare_exchange_strong(fired, 0)) return no("taken");
    LOG_INFO(Core, "VR rifle spear: the shot hit the wound: {:.0f} damage x3", damage);
    g_spear_shot_actor = target;
    g_spear_shot_ns = fired;
    g_spear_shot_bid = bid;
    damage = std::min(damage * 3.f, 2.e9f);
    g_spear_kick_ns.store(fired, std::memory_order_release);
    return true;
}

s32 VisceralEffectOf(const u8* chr, u64* hash, std::string* ids);

// Game:Main only. Resolve one recent victim at launch and impact, never search
// the world for targets. Damage follows the same nonlethal path as a puncture.
static ArmHunger::Opportunity g_hunger;

static void HungerTick(u8* chr, const TickState& t, const MeleeBody& body,
                       const AmygdalanHook::Input& in, B::Vec3 grip, float scale,
                       float speed, bool free, s64 arrival) {
    namespace A = ArmHunger;
    auto& chance = g_hunger;
    static A::Windup windup;
    static size_t parts{};
    static A::ReachPose reach;
    static A::Hit hit;
    static bool spent{};
    static s64 idle_since{};
    const auto now = in.now;
    const bool folded = !in.transformed;
    const auto cancel = [&chance] {
        if (reach.start) {
            reach = {};
            A::pose.Store({});
        }
        chance.Cancel();
    };
    if (reach.start && (reach.player != in.player || reach.folded != folded ||
                        reach.start < arrival || now < reach.start)) cancel();
    if (reach.start && now - reach.start >= A::End) {
        reach = {};
        A::pose.Store({});
        if (!chance.pending) chance.Cancel();
    }
    const bool available = in.ready && in.tracked && free && in.sample > 0 && now >= in.sample &&
                           now - in.sample <= AmygdalanHook::MaxAgeNs && !g_dry_run;
    const bool resting = available && speed < A::ReachSpeed && !t.cur_live && !t.unpaid_live &&
                         !t.latch.active && !body.attack_wait && !body.dodge_attack &&
                         body.reason != B::GateReason::Throw && body.reason != B::GateReason::Dead &&
                         body.reason != B::GateReason::Event && body.reason != B::GateReason::Ladder;
    if (folded || !resting || speed >= A::RestSpeed || reach.start) idle_since = 0;
    else if (!idle_since || idle_since < arrival) idle_since = now;
    A::guard.Store(idle_since ? A::Guard{now, in.player, grip, idle_since} : A::Guard{});
    if (!available) return cancel();
    if (chance.seen < arrival) chance.Cancel();
    const float range = A::Range(folded) * scale;
    if (!reach.start && !chance.second && now >= chance.cooldown) {
        A::Hit incoming{}, outgoing{};
        if (!A::incoming.Load(incoming) || !A::Fresh(incoming, now, arrival, in.player))
            incoming = {};
        if (!A::outgoing.Load(outgoing) || !A::Fresh(outgoing, now, arrival, in.player))
            outgoing = {};
        const bool threat = incoming.ns > outgoing.ns;
        const auto& latest = threat ? incoming : outgoing;
        if (latest.ns > chance.seen) {
            hit = latest;
            if (!hit.damage) hit.damage = 2 * AmygdalanHook::CatchDamage;
            chance.Observe(hit.ns, AmygdalanHook::ContactBits(hit.ns, hit.handle), folded, threat);
        }
    }
    // A very occasional, purely cosmetic sniff of an existing lock point.
    // No target lookup, damage, AI stimulus or world scan.
    if (!chance.pending && !reach.start) {
        static s64 next_look{};
        if (!resting || now < next_look || now < chance.cooldown || now - arrival < 5000 * A::Ms ||
            (chance.seen && now - chance.seen < 5000 * A::Ms)) return;
        next_look = now + 3000 * A::Ms;
        constexpr u32 LockChosen = 0xF8, LockPoint = 0x100; // bloodborne_facing.cpp
        if (!Read<u8>(chr + LockChosen) || AmygdalanHook::ContactBits(now, 0) % 100 >= 15 ||
            !Combat::MeleeHandsIdle(now, WindowMaxAgeNs) || !A::ReflexIdle(A::reflex, now) ||
            BlockReason(chr, body, t, false, false)) return;
        const auto point = Read<B::Vec3>(chr + LockPoint);
        if (!B::IsFinite(point) || B::Length(point - grip) > range ||
            !ItemBladePath(chr, grip, point, scale)) return;
        next_look = now + 25000 * A::Ms;
        idle_since = 0;
        A::guard.Store({});
        reach = {now, in.player, point, true, folded};
        A::pose.Store(reach);
        return;
    }
    const bool idle = resting && Combat::MeleeRightIdle(now, WindowMaxAgeNs);
    if (reach.start) {
        if (!idle) return cancel();
        if (spent || reach.curious) return;
    }
    if (!A::Fresh(hit, now, arrival, in.player)) return cancel();
    if (reach.start) {
        if (now - reach.start < A::Strike && !windup.Adjust(now - reach.start)) return;
    } else if (!chance.Due(now, idle)) {
        return;
    }
    A::Contact touch{};
    const bool striking = reach.start && now - reach.start >= A::Strike;
    if (striking && (!A::contact.Load(touch) || !A::AtContact(reach, touch, now))) return;
    auto* target = ItemBladeTarget(hit.handle);
    if (!target || reinterpret_cast<u64>(target) != hit.victim ||
        Read<const u8*>(target) != g_base + EnemyInsVtableRva ||
        BlockReason(chr, body, t, false, false) || VisceralEffectOf(target, nullptr, nullptr) >= 0)
        return cancel();
    auto* data = Module(target, L::OffsetDataModule);
    const int hp = data ? Read<s32>(data + L::OffsetHp) : 0;
    // Only the recent victim of our own hit can draw a feeding gesture.
    const bool feeding = data && hp == 0 && hit.hp > 0 && !reach.start && !chance.second &&
        now - hit.ns <= 2000 * A::Ms && AmygdalanHook::ContactBits(hit.ns, hit.handle) % 4 == 0;
    if (!feeding && (hp <= 1 || (hit.hp && hp >= hit.hp))) return cancel();
    const auto me = ChrPos(chr), pos = ChrPos(target);
    const auto* physics = Module(chr, 0x68);
    if (!physics || !B::IsFinite(me) || !B::IsFinite(pos)) return cancel();
    const float yaw = Read<float>(physics + 0x1D4);
    const B::Vec3 ahead{-std::sin(yaw), 0.f, -std::cos(yaw)};
    const auto close = [&](B::Vec3 p) {
        const B::Vec3 delta{p.x - me.x, 0, p.z - me.z};
        return B::IsFinite(p) && B::Length(p - grip) <= range &&
               B::Length(delta) <= range && B::Dot(delta, ahead) > .5f * B::Length(delta) &&
               ItemBladePath(chr, grip, p, scale);
    };
    if (striking) {
        spent = true;
        if (!close(touch.tip) || !ItemBladeContactStillValid(hit.handle, touch.tip, touch.tip, scale))
            return;
        // Contact checks may span a concurrent damage update. Never restore
        // the earlier HP sample if the target was hit during the checks.
        const int current = Read<s32>(data + L::OffsetHp);
        const int loss = A::SlapLoss(current, hit.damage);
        if (!loss) return;
        const int remaining = current - loss;
        std::memcpy(data + L::OffsetHp, &remaining, sizeof(remaining));
        CoopEnemyHealthDown(hit.handle, loss);
        const u64 bits = AmygdalanHook::ContactBits(now, hit.handle);
        ArmSlapStagger(target, bits >> 40);
        chance.Landed(folded, bits);
        VR::ItemAudio::Play(VR::ItemAudio::Splash, now, .44f, 1.1f);
        VR::ItemAudio::Play(VR::ItemAudio::Insect, now, .23f, 1.18f);
        Combat::PushMeleeEvent({Combat::MeleeEventKind::ArmSlap, 0, 0.f, 0.f, now});
        return;
    }
    std::array<GrabCamera::CollisionCapsule, 64> caps{};
    const size_t count = feeding ? 0 : VictimCapsules(target, pos, scale, caps);
    if (reach.start) {
        // The live list is compacted when a body part disappears. In that
        // case keep the original aim instead of following a shifted index.
        if (count != parts || windup.part >= count) return;
        const auto& part = caps[windup.part];
        const auto aim = A::Windup::Follow(reach.point, (part.a + part.b) * .5f, scale);
        if (B::LengthSq(aim - reach.point) > .000025f * scale * scale && close(aim)) {
            reach.point = aim;
            A::pose.Store(reach);
        }
        return;
    }
    B::Vec3 point{};
    bool found = feeding;
    float best = std::numeric_limits<float>::max();
    for (size_t i = 0; i < count; ++i) {
        const auto centre = (caps[i].a + caps[i].b) * .5f;
        const float distance = B::Length(centre - grip), score = A::PreyScore(grip, centre, scale);
        if (!(distance > .6f * scale && distance < range && score < best)) continue;
        point = centre;
        windup = {i};
        best = score;
        found = true;
    }
    if (feeding) point = pos + B::Vec3{0, .22f * scale, 0};
    if (!found || !close(point)) {
        cancel();
        if (folded && !feeding) chance.Wait(now);
        return;
    }
    if (!A::ReflexIdle(A::reflex, now)) return cancel();
    idle_since = 0;
    A::guard.Store({});
    chance.Started(now, AmygdalanHook::ContactBits(now, hit.handle), folded);
    parts = count;
    reach = {now, in.player, point, feeding || chance.curious, folded};
    if (!reach.curious)
        Combat::PushMeleeEvent({Combat::MeleeEventKind::ArmStir, 0, 0.f, 0.f, now});
    spent = false;
    A::pose.Store(reach);
}

// Main-player adapter: physical tip contacts and static-map checks here; native
// ragdoll forces execute on the selected enemy's own update in bloodborne_ragdoll.
static void AmygdalanHookProbe(u8* chr, const TickState& t, const MeleeBody& body, s64 now) {
    namespace H = VR::AmygdalanHook;
    // Explicit test mode only, in a copied-save fixture. No weapon/input needed:
    // exercise the native recovery before allowing a player's hook to request it.
    static const bool recovery_test = [] {
        const char* value = std::getenv("VR_AMYGDALA_HOOK_TEST");
        return value && std::strcmp(value, "1") == 0;
    }();
    static const bool trial = [] {
        const char* value = std::getenv("VR_AMYGDALA_HOOK_TRIAL");
        return value && std::strcmp(value, "1") == 0 && H::Enabled();
    }();
    if (recovery_test || trial) {
        static s64 first{}, next{};
        static bool sent{};
        static ArmHookInput simulated{};
        static B::Vec3 start_grip{}, start_root{};
        static s64 caught{}, report{};
        static float max_moved{};
        static int round{};
        static bool cancellation_sent{};
        if (trial && caught) {
            const float elapsed = static_cast<float>(now - caught) * 1e-9f;
            const auto state = ArmHookNow();
            const float speed = round == 3 ? 1.6f : .6f;
            const float travel = std::clamp((elapsed - .3f) * speed, 0.f, 1.2f);
            simulated.grip = start_grip + B::Vec3{0, 0, -travel};
            simulated.velocity = {0, 0, elapsed > .3f && travel < 1.2f ? -speed : 0.f};
            if (round == 3) {
                simulated.grip.y += travel * .5f;
                simulated.velocity.y = -simulated.velocity.z * .5f;
            }
            simulated.ns = now;
            simulated.held = elapsed < (round == 3 ? 1.f : 3.f);
            simulated.clear =
                state.attached && MapSpherePathClear(simulated.grip, state.point, .04f);
            if (round == 1 && elapsed > 1.5f)
                simulated.clear = false;
            if (round == 4 && elapsed > 1.5f && !cancellation_sent) {
                // A producer can publish a bad context and recover before the
                // enemy's next callback. The second update must not revive it.
                auto invalid = simulated;
                ++invalid.space;
                UpdateArmHook(invalid);
                cancellation_sent = true;
            }
            if (!(round == 2 && elapsed > 1.5f))
                UpdateArmHook(simulated);
            if (state.ns > 0)
                max_moved = std::max(max_moved, B::Length(state.root - start_root));
            if (now >= report) {
                LOG_INFO(Core,
                         "VR Arm hook TRIAL: round {} t {:.2f} attached={} root moved {:.3f}m",
                         round, elapsed, state.attached, max_moved);
                report = now + 250'000'000;
            }
            if (elapsed > 7.f) {
                u8* target = ItemBladeTarget(simulated.target);
                u8* data = target ? Module(target, L::OffsetDataModule) : nullptr;
                u8* ctrl = target ? Read<u8*>(target + 0x58) : nullptr;
                u8* rag = Plausible(ctrl) ? Read<u8*>(ctrl + 0x20) : nullptr;
                LOG_INFO(Core,
                         "VR Arm hook TRIAL: COMPLETE round {} released={} state={} hp={} max "
                         "moved {:.3f}m",
                         round, state.target == H::NoTarget,
                         Plausible(rag) ? Read<s32>(rag + 0xC0) : -1,
                         data ? Read<s32>(data + L::OffsetHp) : -1, max_moved);
                ++round;
                caught = 0;
                sent = round >= 5 || state.target != H::NoTarget;
            }
            return;
        }
        // VR_AMYGDALA_HOOK_TRIAL_COOP=1 (co-op tests): the wait starts once another player is here.
        static const bool coop_wait = std::getenv("VR_AMYGDALA_HOOK_TRIAL_COOP") != nullptr;
        if (coop_wait && !CoopInSession() && !sent) {
            first = 0;
            return;
        }
        if (!first)
            first = now;
        if (!sent && now - first > 20'000'000'000 && now >= next) {
            next = now + 1'000'000'000;
            static EnemyCapsules candidates;
            GatherEnemyCapsules(ChrPos(chr), 50.f, 1.f, candidates);
            LOG_INFO(Core, "VR Arm recovery TEST: looking for a target, {} capsules",
                     candidates.count);
            for (size_t i = 0; i < candidates.count; ++i) {
                u8* target = ItemBladeTarget(candidates.handle[i]);
                if (trial && target) {
                    if (Read<s32>(target + 0x74) != 2630)
                        continue;
                    const auto cap = candidates.capsules[i];
                    const B::Vec3 point = (cap.a + cap.b) * .5f;
                    ArmHookInput in{};
                    in.ns = now;
                    in.player = reinterpret_cast<u64>(chr);
                    in.target = candidates.handle[i];
                    in.grip = point + B::Vec3{0, 0, -1.2f};
                    in.strength = 30;
                    in.held = true;
                    in.clear = MapSpherePathClear(in.grip, point, .04f);
                    if (BeginArmHook(target, in, point)) {
                        simulated = in;
                        start_grip = in.grip;
                        start_root = ChrPos(target);
                        caught = now;
                        max_moved = 0;
                        cancellation_sent = false;
                        sent = true;
                        break;
                    }
                } else if (target && AmygdalanRecoveryTest(target)) {
                    sent = true;
                    break;
                }
            }
            if (!sent && !trial) {
                u8* managers = Read<u8*>(g_base + AiManagersRva);
                const s32 count =
                    Plausible(managers) ? Read<s32>(managers + OffsetAiManagerCount) : 0;
                u8* array =
                    count > 0 && count <= 64 ? Read<u8*>(managers + OffsetAiManagerArray) : nullptr;
                int alive = 0;
                for (s32 m = 0; m < count && Plausible(array) && !sent; ++m) {
                    u8* manager = array + static_cast<size_t>(m) * AiManagerSize;
                    u8* entry = Read<u8*>(manager + OffsetAiListBegin);
                    u8* end = Read<u8*>(manager + OffsetAiListEnd);
                    for (int n = 0; n < 256 && Plausible(entry) && entry < end; ++n, entry += 8) {
                        u8* node = Read<u8*>(entry);
                        u8* think =
                            Plausible(node) ? Read<u8*>(node + OffsetAiEntryThink) : nullptr;
                        u8* ai = Plausible(think) ? Read<u8*>(think) : nullptr;
                        u8* target = Plausible(ai) ? AiChr(ai) : nullptr;
                        u8* data =
                            target && target != chr ? Module(target, L::OffsetDataModule) : nullptr;
                        if (!data || Read<s32>(data + L::OffsetHp) <= 0)
                            continue;
                        ++alive;
                        const float distance = B::Length(ChrPos(target) - ChrPos(chr));
                        LOG_INFO(Core, "VR Arm recovery TEST: c{} {:.1f}m hp {}",
                                 Read<s32>(target + 0x74), distance, Read<s32>(data + L::OffsetHp));
                        if (distance < 60.f && AmygdalanRecoveryTest(target)) {
                            sent = true;
                            break;
                        }
                    }
                }
                LOG_INFO(Core, "VR Arm recovery TEST: {} managers, {} living targets", count,
                         alive);
            }
        }
        if (trial)
            return; // scripted input owns this isolated fixture, never live controller input
    }
    ArmHookPlayerTick();
    auto status = ArmHookNow();
    if (status.target != H::NoTarget && !ItemBladeTarget(status.target)) {
        ForgetArmHook(status.target);
        status = {};
    }
    // Player stamina belongs to Game:Main. The enemy physics callback only posts a receipt.
    H::YankDebit debit{};
    if (H::yank_debit_ready.load(std::memory_order_acquire) && H::yank_debit.Load(debit)) {
        H::yank_debit_ready.store(false, std::memory_order_relaxed);
        if (debit.player == reinterpret_cast<u64>(chr) && debit.start >= VR::LastPlayerArrivalNs()) {
            if (auto* data = Module(chr, L::OffsetDataModule)) {
                const s32 current = Read<s32>(data + OffsetStamina);
                if (current > 0) {
                    const s32 remaining = std::max(0, current - debit.points);
                    std::memcpy(data + OffsetStamina, &remaining, sizeof(remaining));
                }
            }
        }
    }
    if (!H::ProbeEnabled() && !H::Active())
        return;
    static H::Catch probe;
    static float yaw{};
    static bool had_yaw{};
    static B::Vec3 last_grip{}, velocity{};
    static s64 last_grip_ns{};
    // The latch (every hit, the enemy still on its feet): its handle, the contact point in its own
    // frame, the rope's length, when it took hold and the last strain tick; whether a yank may
    // pull it (light enough, a ragdoll) and whether a yank was refused (logged).
    struct Latch {
        u32 handle{H::NoTarget};
        const u8* actor{};
        const u8* ctrl{};
        B::Vec3 local{};
        float rope{}, kg{};
        s64 start{}, strain{}, deadline{}, over_since{};
        B::Vec3 catch_grip{};
        H::YankGesture gesture{};
        bool movable{}, refused{}, warned{};
    };
    static Latch latch{};
    B::HandsSample hands{};
    B::Anchor anchor{};
    B::Vec3 tip{}, grip{};
    const bool have_hands = B::LatestHands(hands);
    const bool have_anchor = B::LatestAnchor(anchor) && anchor.valid && anchor.steady_ns > 0 &&
                             now >= anchor.steady_ns && now - anchor.steady_ns <= H::MaxAgeNs &&
                             VR::ShamanBlade::ValidScale(anchor.world_scale);
    const float scale = have_anchor ? anchor.world_scale : 1.f;
    H::Input input{};
    input.now = now;
    input.sample = hands.steady_ns;
    input.player = reinterpret_cast<u64>(chr);
    input.space = hands.space_serial;
    input.variation = t.variation;
    input.transformed = t.form_b;
    input.tracked = have_hands && B::IsTracked(hands.hand[1]);
    const auto intent = t.variation == 2500
                            ? VR::Whip::LatestSwingInput(now, H::MaxAgeNs)
                            : VR::Whip::SwingInput{};
    const auto trigger = intent.arm_trigger;
    input.trigger = trigger == VR::Whip::ArmTrigger::Held ? 1.f : 0.f;
    ArmHunger::FoldedRig rig{};
    const bool folded = t.variation == 2500 && !t.form_b && intent.folded_arm_open &&
        ArmHunger::folded_rig.Load(rig) && rig.FreshFor(now, input.player);
    input.ready = (folded || (t.form_b && trigger != VR::Whip::ArmTrigger::Unavailable)) &&
                  g_physical && body.body && body.driven && body.right_ik && !body.held &&
                  have_anchor && VR::IsImmersive() && !VR::IsGameMenuOpen() &&
                  !VR::MenuPanelActive() && !TransformRun().active &&
                  TransformSwingBlock() == nullptr && VR::Whip::GetWhipSettings().physical &&
                  t.variation == 2500;
    if (folded) {
        // The animation already resolved the folded grip. Only a hook needs the native tip.
        grip = rig.grip;
    } else if (input.ready) {
        input.ready = DummyAt(chr, RightWeaponDummy, grip) && DummyAt(chr, 12100, tip) &&
                      B::IsFinite(grip) && B::IsFinite(tip) &&
                      B::Length(tip - grip) <= (H::MaxTetherM +
                          (probe.Target() != H::NoTarget ? H::HandoffOvershootM : 0.f)) * scale;
    }
    input.tip = tip * (1.f / scale);
    input.grip = grip * (1.f / scale);
    const u32 before = probe.Target();
    if (!std::isfinite(body.base_yaw) ||
        (had_yaw &&
         std::abs(std::remainder(body.base_yaw - yaw, 2.f * 3.14159265f)) > BladeTurnRad)) {
        input.ready = false; // a snap turn cannot sweep through an enemy
    }
    yaw = body.base_yaw;
    had_yaw = input.ready;
    static s64 next_catch{};
    static H::GrabRecovery recovery{};
    static s64 arrival{};
    const auto current_arrival = VR::LastPlayerArrivalNs();
    const bool new_hunter = current_arrival != arrival;
    if (new_hunter) {
        recovery = {};
        g_hunger = {};
        arrival = current_arrival;
        H::recovery_until.store(0, std::memory_order_relaxed);
    }
    if (now < recovery.until && input.trigger > 0.f) {
        input.ready = false;
        static s64 logged_until{};
        if (logged_until != recovery.until) {
            logged_until = recovery.until;
            LOG_INFO(Core, "VR Arm hook: no catch for {:.2f} s more (the pause after two catches)",
                     static_cast<float>(recovery.until - now) * 1e-9f);
        }
    }
    const bool listening = t.variation == 2500 && H::Active();
    const bool was_listening = ArmHunger::listening.load(std::memory_order_relaxed);
    static s64 equipped{};
    static bool last_form{};
    if (listening != was_listening || (listening && last_form != t.form_b)) {
        last_form = t.form_b;
        equipped = now;
        ArmHunger::listening.store(listening, std::memory_order_relaxed);
    }
    // Run one final cancellation tick when the player puts the Arm away.
    if (listening || was_listening) {
        HungerTick(chr, t, body, input, grip, scale, intent.arm_speed,
                   listening && (folded || trigger == VR::Whip::ArmTrigger::Open) && before == H::NoTarget &&
                   status.target == H::NoTarget && now >= recovery.until, std::max(arrival, equipped));
    }
    // Only form B can drive the player's hook.
    if (!t.form_b) input.ready = false;
    const auto lash_pose = input.ready ? ArmLashNow(now) : ArmLashState{};
    const bool search = probe.Step(input, lash_pose.automatic);
    if (before != H::NoTarget && probe.Target() == H::NoTarget) next_catch = now + 300'000'000;
    if (before != H::NoTarget && probe.Target() == H::NoTarget && !H::Enabled())
        LOG_INFO(Core, "VR Arm hook PROBE: released candidate {:#x}; no enemy state changed",
                 before);
    ArmHookInput native{};
    native.ns = input.sample;
    native.player = input.player;
    native.space = input.space;
    native.target = probe.Target();
    native.scale = scale;
    native.grip = grip;
    if (input.sample != last_grip_ns) {
        const float dt = last_grip_ns && input.sample > last_grip_ns
                             ? static_cast<float>(input.sample - last_grip_ns) * 1e-9f
                             : 0.f;
        velocity = input.ready && dt > 0 && dt <= .1f ? (grip - last_grip) * (1.f / dt) : B::Vec3{};
        if (!B::IsFinite(velocity) || B::Length(velocity) > 12.f * scale)
            velocity = {};
        last_grip = grip;
        last_grip_ns = input.sample;
    }
    native.velocity = velocity;
    const auto* player_data = Read<const u8*>(chr + 0x3C0);
    if (Plausible(player_data))
        native.strength = Read<s32>(player_data + 0x58);
    if (H::Enabled()) {
        const bool fresh = status.ns > 0 && now >= status.ns && now - status.ns <= H::MaxAgeNs &&
                           status.player == input.player;
        static s64 played_fling{};
        if (fresh && status.fling_ns > played_fling && now >= status.fling_ns &&
            now - status.fling_ns <= H::MaxAgeNs) {
            played_fling = status.fling_ns;
            VR::ItemAudio::Play(VR::ItemAudio::Insect, played_fling);
        }
        // The latch: the contact point carried with the enemy as it moves and turns; it lets go
        // with the trigger, a blocked or overextended tether, or the standing enemy's escape.
        bool latched = false, yank = false;
        u8* held = nullptr;
        B::Vec3 point{};
        if (latch.handle != H::NoTarget) {
            bool map_blocked = false;
            bool escaped = false;
            const char* why = probe.Target() != latch.handle ? " (the trigger let go, or the catch was lost)"
                              : !input.ready                 ? " (the Arm could not hook this frame)"
                                                             : " (it died, or its position could not be read)";
            std::string reach_text;
            held = probe.Target() == latch.handle ? ItemBladeTarget(latch.handle) : nullptr;
            if (held && (held != latch.actor || Read<const u8*>(held + L::OffsetChrCtrl) != latch.ctrl ||
                         latch.start < VR::LastPlayerArrivalNs())) {
                probe.Cancel();
                held = nullptr;
            }
            u8* const held_data = held ? Module(held, L::OffsetDataModule) : nullptr;
            B::Vec3 pos{};
            std::array<B::Vec3, 3> axes{};
            if (held_data && Read<s32>(held_data + L::OffsetHp) > 0 && CtrlFrame(latch.ctrl, pos, axes)) {
                point = pos + axes[0] * latch.local.x + axes[1] * latch.local.y +
                        axes[2] * latch.local.z;
                const B::Vec3 chest = ChrPos(chr) + B::Vec3{0, 1.2f * scale, 0};
                const float stretch = B::Length(point - grip);
                const float inv_scale = 1.f / scale;
                const auto to = (point - grip) * inv_scale;
                const auto travel = (grip - latch.catch_grip) * inv_scale;
                const auto speed = velocity * inv_scale;
                const bool in_reach =
                    H::StandingInReach(stretch * inv_scale, latch.rope * inv_scale,
                        latch.movable, latch.gesture.settled, speed,
                        travel - latch.gesture.last_slow_travel, to, travel);
                if (in_reach) {
                    latch.over_since = 0;
                } else if (latch.over_since == 0) {
                    latch.over_since = now;
                }
                const bool graced = !in_reach &&
                    H::ReachGrace(stretch * inv_scale, latch.rope * inv_scale, now - latch.over_since);
                latched = input.ready && B::IsFinite(point) && (in_reach || graced);
                if (input.ready && B::IsFinite(point) && !latched) {
                    why = "";
                    reach_text = fmt::format(" (out of reach: {:.2f} m, rope {:.2f} m, {:.0f} ms past it, "
                                             "hand {:.1f} m/s)",
                                             stretch * inv_scale, latch.rope * inv_scale,
                                             static_cast<float>(now - latch.over_since) * 1e-6f,
                                             B::Length(speed));
                }
                if (latched) {
                    map_blocked = !MapSpherePathClear(chest, grip, .04f * scale) ||
                                  !MapSpherePathClear(grip, point, .04f * scale);
                    latched = !map_blocked;
                }
                if (latched) {
                    const auto action = H::StandingStep(latch.gesture, latch.start, latch.deadline,
                        input.sample, latch.movable, speed, travel, to, latch.rope * inv_scale,
                        intent.arm_speed);
                    yank = action == H::StandingAction::Pull;
                    escaped = action == H::StandingAction::Escape;
                    if (escaped) {
                        latched = false;
                        probe.Cancel(); // another catch needs a fresh squeeze
                    }
                }
                if (latched && input.sample < latch.deadline - H::WarningLeadNs &&
                    stretch > latch.rope + .05f * scale &&
                    now - latch.strain > 250'000'000) {
                    // Straining against it: the rope taut, a tick now and then.
                    Combat::PushMeleeEvent(
                        {Combat::MeleeEventKind::Corpse, 1, .45f, 0.f, now, "Arm hook strain"});
                    latch.strain = now;
                }
            }
            if (!latched) {
                next_catch = now + 300'000'000;
                LOG_INFO(Core, "VR Arm hook: latch on {:#x} let go after {:.1f} s{}{}", latch.handle,
                         static_cast<float>(now - latch.start) * 1e-9f,
                         escaped ? " (enemy broke free)" : map_blocked ? " (map blocked rope)" : why,
                         escaped || map_blocked ? std::string{} : reach_text);
                latch = {};
            }
            H::latch_status.Store({now, input.player, point, latched, escaped, latch.deadline});
        }
        if (probe.Target() != H::NoTarget && (!fresh || !status.attached) && !latched)
            probe.Cancel();
        native.target = probe.Target();
        native.held = input.ready && native.target != H::NoTarget;
        // The caught enemy's lever (H::LeverWay): the hand's turn at the yank and the way out to
        // the enemy then; the native pull goes for the lever's tip.
        static B::Quat lever_q0{};
        static B::Vec3 lever_way0{};
        const auto turn = H::HandTurnNow();
        const bool turn_fresh = turn.ns > 0 && now >= turn.ns && now - turn.ns <= H::MaxAgeNs &&
                                turn.player == input.player;
        bool yanked = false;
        if (yank && native.held && native.target == latch.handle) {
            // Limp now, pulled by the latch's own rope (the step back stretched it past that).
            ArmHookInput in = native;
            in.clear = true; // the latch checked both lines this update
            lever_way0 = turn_fresh ? B::Normalize(point - grip, B::Vec3{}) : B::Vec3{};
            lever_q0 = turn.q;
            in.lever = lever_way0;
            const auto stroke = velocity * (1.f / scale);
            const auto* data = Module(chr, L::OffsetDataModule);
            const auto budget = data ? H::PriceYank(B::Length(stroke), Read<s32>(data + OffsetStamina),
                                                    Read<s32>(data + OffsetStaminaMax))
                                     : H::YankBudget{0, 0.f};
            if (budget.power <= 0.f) {
                LOG_INFO(Core, "VR Arm hook: yank on {:#x} not priced (no stamina reading): let go",
                         latch.handle);
                probe.Cancel();
                latched = native.held = false;
                native.target = H::NoTarget;
                next_catch = now + 300'000'000;
                latch = {};
                H::latch_status.Store({now, input.player, point, false});
            } else {
                yanked = BeginArmHook(held, in, point, latch.rope / scale,
                                      H::ThrowVelocity(stroke, latch.kg), false, budget);
            }
            if (yanked) {
                LOG_INFO(Core, "VR Arm hook: yanked {:#x} after {:.1f} s: limp, pulled{}",
                         latch.handle, static_cast<float>(now - latch.start) * 1e-9f,
                         turn_fresh ? ", swung by the hand's turn" : "");
                latch = {};
                H::latch_status.Store({now, input.player, point, false});
            } else if (latched && !latch.refused) {
                LOG_INFO(Core, "VR Arm hook: yanked {:#x}, but it could not go limp now: still "
                               "latched", latch.handle);
                latch.refused = true;
            }
        }
        // (Held still only if a yank can pull it: a boss, or anything else too heavy or with no
        // ragdoll, stays hooked and keeps moving and fighting. The user, 2026-11-30: "it's ok if
        // we can hook a boss but ... it shouldn't freeze, it should keep moving".)
        if (!g_pin.hit.charge)
            SetArmStandingTarget(latched && !yanked && latch.movable ? held : nullptr, latch.ctrl,
                                 latch.handle, now);
        if (latched && !yanked && H::WarnBeforeEscape(input.sample, latch.deadline, latch.warned))
            Combat::PushMeleeEvent({Combat::MeleeEventKind::ArmEscapeWarning, 1, 0.f, 0.f,
                                    latch.deadline - H::WarningLeadNs});
        native.lever = turn_fresh && (yanked || (fresh && status.attached))
                           ? H::LeverWay(lever_q0, turn.q, lever_way0)
                           : B::Vec3{};
        const B::Vec3 chest = ChrPos(chr) + B::Vec3{0, 1.2f * scale, 0};
        const bool released = fresh && status.attached && status.target != H::NoTarget &&
                              probe.ReleasedTarget() == status.target;
        if (released) native.target = status.target;
        native.clear = (native.held || released) &&
                       (yanked || (fresh && MapSpherePathClear(chest, grip, .04f * scale) &&
                                   MapSpherePathClear(grip, status.point, .04f * scale)));
        UpdateArmHook(native);
    }
    if (before != H::NoTarget && probe.Target() == H::NoTarget) {
        if (!new_hunter && H::Enabled()) g_hunger.HookReleased(now);
        if (recovery.second) {
            recovery.Released(now);
            H::recovery_until.store(recovery.until, std::memory_order_relaxed);
            probe.Cancel();
        }
    }
    // The tentacle's outer half sweeps too, not only its tip: swung out, the tip runs a 3 m circle
    // round the hand and passes behind an enemy nearer than that while the tentacle goes through
    // it (the mock, 2026-11-06: whipped back and forth across a Scourge Beast 2 m off, nothing
    // caught). The part's dummy 130 (on the middle joint's link) and the point halfway from it to
    // the tip, each from where it was last update.
    static B::Vec3 last_mid{}, last_half{};
    static s64 last_mid_ns{};
    B::Vec3 mid{};
    const bool have_mid = input.ready && DummyAt(chr, 12130, mid) && B::IsFinite(mid) &&
                          B::Length(mid - grip) <= H::MaxTetherM * scale;
    const bool mid_fresh = probe.Continuous() && have_mid && last_mid_ns > 0 && input.sample > last_mid_ns &&
                           input.sample - last_mid_ns <= H::MaxAgeNs;
    const B::Vec3 half = (mid + tip) * .5f, was_mid = last_mid, was_half = last_half;
    B::Vec3 root{};
    const bool have_root = have_mid && DummyAt(chr, 12110, root) && B::IsFinite(root) &&
                           B::LengthSq(root - grip) <= H::MaxTetherM * H::MaxTetherM * scale * scale;
    static ArmStroke previous{};
    if (!have_root || !input.tracked || lash_pose.automatic) {
        if (previous.dt > 0.f) g_arm_stroke.Store({});
        previous = {};
    } else if (!body.hands_reused && input.sample != previous.sample) {
        ArmStroke s{input.player, input.space, input.sample, scale, 0.f, root, mid, tip};
        if (trigger == VR::Whip::ArmTrigger::Open && intent.arm_speed >= 3.f &&
            previous.sample && input.sample > previous.sample && input.sample - previous.sample <= H::MaxAgeNs &&
            previous.player == input.player && previous.space == input.space && previous.scale == scale &&
            B::LengthSq(tip - previous.tip) <= 2.25f * scale * scale &&
            B::LengthSq(mid - previous.middle) <= 2.25f * scale * scale &&
            B::LengthSq(root - previous.root) <= 2.25f * scale * scale) {
            s.dt = static_cast<float>(input.sample - previous.sample) * 1e-9f;
            s.old_root = previous.root;
            s.old_middle = previous.middle;
            s.old_tip = previous.tip;
            g_arm_stroke.Store(s);
        } else if (previous.dt > 0.f) {
            g_arm_stroke.Store({});
        }
        previous = s;
    }
    if (have_mid && !body.hands_reused) {
        last_mid = mid;
        last_half = half;
        last_mid_ns = input.sample;
    } else if (!have_mid) {
        last_mid_ns = 0; // A missing joint breaks the sweep; the next pose still tests for contact.
    }
    if (!search || body.hands_reused || now < recovery.until || now < next_catch ||
        ArmHookTargetSlot()->load(std::memory_order_acquire) != 0)
        return;
    const B::Vec3 from = probe.PreviousTip() * scale;
    const float enemy_radius = .065f * scale;
    const float wall_radius = .04f * scale;
    const B::Vec3 chest = ChrPos(chr) + B::Vec3{0, 1.2f * scale, 0};
    if (!MapSpherePathClear(chest, grip, wall_radius))
        return;
    // All five checks use the same hunter and enemy poses. Gather the live hurtboxes once.
    static EnemyCapsules hook_caps; // Game:Main only
    if (!GatherEnemyCapsules(grip, H::MaxTetherM * scale, scale, hook_caps)) return;
    // Also test the actual outer capsule (the native row uses 12130 -> 12100).
    // Three moving points alone leave gaps along it when the jab stops on an enemy.
    const std::array<std::pair<B::Vec3, B::Vec3>, 5> sweeps{
        {{from, tip}, {was_half, half}, {was_mid, mid}, {mid, tip}, {root, mid}}};
    float fraction{};
    float catch_rope{};
    B::Vec3 away{}, swept_from{}, swept_to{};
    u32 handle = H::NoTarget;
    bool hit = false;
    // Test the tip first so a brush cannot preempt a precise catch.
    if (lash_pose.refused) return;
    bool tip_hit = false, precise_tip = false;
    const auto sweep_count = sweeps.size();
    for (std::size_t s = 0; s < sweep_count && !hit; ++s) {
        if ((s == 1 || s == 2) && !mid_fresh) continue;
        if (s == 3 && !have_mid) continue;
        if (s == 4 && !have_root) continue;
        const auto& [a, b] = sweeps[s];
        if ((s == 1 || s == 2) && B::Length(b - a) > 1.5f * scale)
            continue; // a jump (a load, a recentre), not a sweep through the world between
        // A section of the current lash is real geometry. The thrown-item step limit
        // still applies to sweeps between samples, where a long chord could be a jump.
        const float limit = s >= 3 ? 2.f * H::MaxTetherM : 2.f;
        hit = SphereHitsCapsulesWithin(a, b, enemy_radius, scale, hook_caps, fraction, away,
                                       &handle, limit, s == 0 ? &precise_tip : nullptr);
        if (hit) {
            const B::Vec3 contact = a + (b - a) * fraction;
            // Occlusion is needed up to the contact, not beyond the enemy to the missed tip.
            catch_rope = B::Length(contact - grip);
            const float rope = catch_rope / scale;
            hit = rope >= H::MinRopeM && rope <= H::MaxRopeM &&
                  MapSpherePathClear(grip, contact, wall_radius) &&
                  (B::LengthSq(contact - a) <= 1e-10f || MapSpherePathClear(a, contact, wall_radius));
        }
        tip_hit = s == 0;
        swept_from = a;
        swept_to = b;
    }
    if (!hit)
        return;
    u8* const target = ItemBladeTarget(handle);
    u8* const data = target ? Module(target, L::OffsetDataModule) : nullptr;
    if (!data || Read<s32>(data + L::OffsetHp) <= 0)
        return;
    if (H::Enabled()) {
        // After an accepted contact the tip follows the enemy, which stays on
        // its feet. A yank (above) makes one light enough with a ragdoll go limp and be pulled
        // (core/vr/bloodborne_ragdoll.cpp); anything heavier, or with no ragdoll (bosses too),
        // keeps its own movement.
        const B::Vec3 contact = swept_from + (swept_to - swept_from) * fraction;
        const s32 model = Read<s32>(target + 0x74);

        const bool ragdoll = VR::Ragdoll::ChrCanRagdoll(model);
        B::Vec3 pos{};
        std::array<B::Vec3, 3> axes{};
        const u8* const ctrl = Read<const u8*>(target + L::OffsetChrCtrl);
        if (input.sample < VR::LastPlayerArrivalNs() || !CtrlFrame(ctrl, pos, axes))
            return;
        // Commit the catch before feedback: overlapping capsules and later held frames
        // cannot repeat either the puncture or its sound.
        if (!(tip_hit && precise_tip)) {
            if (!tip_hit && !lash_pose.casting && !lash_pose.lashing) return;
            static H::BrushAttempt brush{};
            if (!brush.Try(arrival, lash_pose.stroke, H::ContactBits(input.sample, handle), tip_hit)) return;
        }
        if (!probe.Contact(handle, true, true))
            return;
        const float kg = CapsuleKg(target, handle, scale, &hook_caps);
        recovery.Caught(now);
        const B::Vec3 d = contact - pos;
        latch = {};
        latch.handle = handle;
        latch.actor = target;
        latch.ctrl = ctrl;
        latch.local = {B::Dot(d, axes[0]), B::Dot(d, axes[1]), B::Dot(d, axes[2])};
        latch.rope = catch_rope;
        latch.kg = kg;
        latch.catch_grip = grip;
        latch.start = input.sample;
        latch.deadline = latch.start + H::BreakawayDelayNs(latch.start, handle);
        latch.strain = now;
        latch.movable = ragdoll && kg > 0.f && kg <= H::AnchoredKg;
        SetArmStandingTarget(latch.movable ? target : nullptr, ctrl, handle, now);
        H::latch_status.Store({now, input.player, contact, true, false, latch.deadline});
        if (latch.movable)
            Combat::PushMeleeEvent({Combat::MeleeEventKind::ArmLatch, 0, 0.f, 0.f, now});
        else
            Combat::PushMeleeEvent({Combat::MeleeEventKind::Corpse, 1, 1.f, 0.f, now, "Arm anchored"});
        if (!g_dry_run) {
            const s32 hp = Read<s32>(data + L::OffsetHp);
            const s32 remaining = H::CatchHp(hp);
            if (remaining != hp) {
                std::memcpy(data + L::OffsetHp, &remaining, sizeof(remaining));
                CoopEnemyHealthDown(handle, hp - remaining); // (co-op: the game does not carry it)
            }
            VR::ItemAudio::Play(VR::ItemAudio::Splash, now, .72f, .92f);
            if (VR::Whip::GetWhipSettings().arm_latch_blood) {
                H::StorePuncture(now, grip, contact); // its spurt of blood (AddArmGush)
            }
        }
        LOG_INFO(Core, "VR Arm hook: the lash hit c{} {:#x} hp {}, about {:.0f} kg by its capsules: {}",
                 model, handle, Read<s32>(data + L::OffsetHp), kg,
                 latch.movable ? "latched, a yank pulls it"
                 : ragdoll     ? "too heavy: latched, never moved"
                               : "no ragdoll: latched, never moved");
    }
    if (probe.Contact(handle, true, true)) {
        if (!H::Enabled())
            LOG_INFO(Core,
                     "VR Arm hook PROBE: tip touched living c{} handle {:#x}, hp {}; "
                     "candidate only, living ragdoll recovery NOT enabled",
                     Read<s32>(target + 0x74), handle, Read<s32>(data + L::OffsetHp));
    }
}

void ClearTrackedBlade(TickState& t) {
    if (t.blade_ns) {
        std::scoped_lock lock{g_attack_mutex};
        g_blade.valid = false;
        g_spear_stroke = {};
        g_spear_motion = {};
        t.blade_ns = 0;
    }
    g_blade_reach.valid = false;
}

// The right weapon's blade (MeleeBladeSegment: its hit capsule, base -> tip) this update and its
// velocity since the last one, for the kill ragdoll's push and the weapon against the walls. A
// weapon or form change, a gap or a snap turn starts over; the hands reused (a stereo pair's
// second eye) wait for the next sample, the velocity then over both updates.
void TrackBlade(u8* chr, TickState& t, const MeleeBody& body, s64 now) {
    if (t.blade_ns) {
        const bool continuous_yaw = body.base_yaw == t.blade_yaw ||
            std::abs(std::remainder(body.base_yaw - t.blade_yaw, 2.f * 3.14159265f)) <= BladeTurnRad;
        if (!continuous_yaw || t.blade_variation != t.variation || t.blade_style != t.style ||
            now < t.blade_ns || now - t.blade_ns > BladeTickMaxNs) {
            ClearTrackedBlade(t);
        }
    }
    if (body.hands_reused || now == t.blade_ns) {
        return;
    }
    B::Vec3 base{}, tip{}, grip{};
    const char* how = nullptr;
    if (!MeleeBladeSegment(chr, base, tip, how, &grip)) {
        ClearTrackedBlade(t);
        return;
    }
    // Its reach from the grip (weapon_wall's solid blade, the body's: along R_Weapon -Y).
    g_blade_reach = {true, B::Length(base - grip), B::Length(tip - grip)};
    bool posted = false;
    if (t.blade_ns) {
        const float inv_dt = 1e9f / static_cast<float>(now - t.blade_ns);
        const B::Vec3 base_vel = (base - t.blade_base) * inv_dt;
        const B::Vec3 tip_vel = (tip - t.blade_tip) * inv_dt;
        if (B::IsFinite(base_vel) && B::IsFinite(tip_vel)) {
            SpearStroke thrust{};
            if (RifleSpear::Impales(t.variation) && t.form_b) {
                const auto full = RifleSpear::charge.stamp.load(std::memory_order_acquire);
                if (full > 0) {
                    const auto chord = RifleSpear::both_held_ns.load(std::memory_order_acquire);
                    B::HandsSample hands{};
                    if (chord && B::LatestHands(hands) && B::IsTracked(hands.hand[1])) {
                        const auto observed = NowNs();
                        const auto& hand = hands.hand[1];
                        if (RifleSpear::Fresh(observed, chord) && RifleSpear::Fresh(observed, hands.steady_ns)) {
                            const auto velocity = g_spear_motion.Velocity(hand.p, hand.v, hand.velocity_valid,
                                hands.steady_ns, full, hands.space_serial);
                            if (RifleSpear::Thrust(B::Normalize(tip - base),
                                                  B::TrackingToWorld(velocity, body.base_yaw, 1.f), 1.f))
                                thrust = {full, hands.steady_ns, tip, hands.space_serial};
                        } else {
                            g_spear_motion = {};
                        }
                    } else {
                        g_spear_motion = {};
                    }
                }
            }
            {
                std::scoped_lock lock{g_attack_mutex};
                g_blade = {true, base, tip, base_vel, tip_vel, now};
                if (thrust.charge) g_spear_stroke = thrust;
            }
            // A blow at a Chalice lever (core/vr/lever_smack.h; the lever side reads it; outside
            // the Chalice Dungeons the post returns at once).
            VR::Lever::Smack::Posted().PostBlade({base, tip, base_vel, tip_vel, now, true});
            posted = true;
        } else {
            ClearTrackedBlade(t);
        }
    }
    if (!posted) // a gap, a turn or a weapon change: the next sample's path starts from here
        VR::Lever::Smack::Posted().PostBlade({base, tip, {}, {}, now, false});
    t.blade_ns = now;
    t.blade_base = base;
    if (RifleSpear::Impales(t.variation) && t.form_b) t.spear_grip = grip;
    t.blade_tip = tip;
    t.blade_yaw = body.base_yaw;
    t.blade_variation = t.variation;
    t.blade_style = t.style;
}

// Game:Main. Keep the effect lifetime on the hunter and only consume a queued
// impact after the current character and weapon have been resolved.
void MoonBurstTick(u8* chr, TickState& t, s64 now) {
    namespace Ml = VR::Moonlight;
    const bool pending = Ml::burst_ask.load(std::memory_order_relaxed) != 0;
    if (!pending && !t.moon_burst_from) return;
    const auto request = pending ? Ml::burst_ask.exchange(0, std::memory_order_acquire) : 0;
    if (t.variation != Ml::Variation || !t.form_b) {
        t.moon_burst_from = 0;
        return;
    }
    const s64 arrival = VR::LastPlayerArrivalNs();
    const u32 map = Read<u32>(chr + VR::GameArea::PlayerMapOffset);
    if (!VR::GameArea::AreaOf(map)) {
        t.moon_burst_from = 0;
        return;
    }
    if (request) {
        Ml::Hits h{};
        if (Ml::hits.Load(h, 3) && Ml::CurrentBurst(h, request, now, arrival, map)) {
            t.moon_burst_from = now;
            t.moon_burst_map = map;
            const B::Vec3 at{h.at[0], h.at[1], h.at[2]}, me = ChrPos(chr);
            int thrown = 0, staggered = 0;
            VisitNearbyEnemies(
                chr, [&](B::Vec3 root) { return std::hypot(root.x - at.x, root.z - at.z) <= Ml::BurstReachM &&
                                                std::abs(root.y - at.y) <= 2.5f; },
                [&](u8* enemy, B::Vec3 root) {
                    if (!MoonBurstTarget(enemy)) return true;
                    // (From the hunter, not from the hit: it may have landed on the far side.)
                    const B::Vec3 away = B::Normalize(B::Vec3{root.x - me.x, 0.f, root.z - me.z}, {0.f, 0.f, 1.f});
                    float radius = 0.f;
                    const float metres = Ml::BurstPushM * PushSizeOf(enemy, radius);
                    staggered += BlastStagger(enemy);
                    thrown += PushChr(enemy, away.x, away.z, metres, .28f);
                    CoopEnemyBurst(Read<u32>(enemy + 0x08), away.x, away.z, metres);
                    return true;
                });
            LOG_INFO(Core, "VR moonlight: the burst at {:.2f} {:.2f} {:.2f}: {} thrown back, {} staggered", at.x, at.y,
                     at.z, thrown, staggered);
            PlayWeaponSound(chr, Ml::BurstSound, true);
            VR::FogImpulse::bursts.Publish(now, map, VR::FogImpulse::Burst(h.at, 1.4f));
        }
    }
    if (!t.moon_burst_from) return;
    const s64 age = (now - t.moon_burst_from) / 1'000'000;
    if (t.moon_burst_from < arrival || t.moon_burst_from <= Ml::LastRoomExit() ||
        t.moon_burst_map != map || age >= Ml::BurstPartsMs) {
        t.moon_burst_from = 0;
        return;
    }
    for (const auto& p : Ml::BurstParts) {
        if (age < p.to_ms) SpawnWeaponFfx(chr, p.slot, p.ffx, p.dummy);
    }
}

// Reuse the combat segment whenever available. With wall contacts and ragdolls
// off, read only the sword's endpoints. A light must never enable contacts,
// post lever hits, or take the attack lock. Reusing the other eye's pose must
// not renew its timestamp or reset the swing flare.
void UpdateMoonlight(u8* chr, TickState& t, const MeleeBody& body, s64 now, bool tracking) {
    Moonlight::Charge charge{};
    // Keep stacks across trigger releases, never across a weapon change or
    // a new character. The pose tick resets TickState on a new hunter.
    const bool equipped = t.variation == Moonlight::Variation && t.form_b && g_physical;
    if (equipped && !t.moon_equipped)
        Moonlight::equipped_since.store(now, std::memory_order_relaxed);
    t.moon_equipped = equipped;
    // The hunter's own animations (a hit, a dodge, a fall) carry the sword and its light with it.
    if (!equipped || !Moonlight::ReadCharge(now, charge)) {
        t.moon_ns = 0;
        Moonlight::Extinguish();
        return;
    }
    if (body.hands_reused || now == t.moon_ns) return;
    B::Vec3 base = t.blade_base, tip = t.blade_tip;
    const char* how = nullptr;
    if (tracking ? t.blade_ns != now : !MeleeBladeSegment(chr, base, tip, how, nullptr)) {
        t.moon_ns = 0; // a missed frame: the last light holds, and fades out by its age if more follow
        return;
    }
    const auto axis = tip - base;
    float speed = 0.f;
    if (t.moon_ns && now > t.moon_ns && now - t.moon_ns <= BladeTickMaxNs &&
        std::abs(std::remainder(body.base_yaw - t.moon_yaw, 2.f * 3.14159265f)) <= BladeTurnRad) {
        speed = B::Length(axis - t.moon_axis) * (1e9f / static_cast<float>(now - t.moon_ns));
    }
    t.moon_ns = now;
    t.moon_axis = axis;
    t.moon_yaw = body.base_yaw;
    const auto mid = base + axis * .58f;
    Moonlight::Publish(now, charge, {mid.x, mid.y, mid.z}, speed);
}

void TrackPartBlades(u8* chr, const TickState& t) {
    for (auto& blade : g_part_blade) {
        blade.key = -1;
        blade.seen = false;
    }
    if (!VR::Tricks::GetTrickSettings().weapon_wall || !t.form_b ||
        !VR::Tricks::LeftPartWeapon(t.variation)) {
        return;
    }
    const s32 key = t.variation * 10 + 1;
    u8* const parts = Read<u8*>(chr + OffsetChrAsm);
    const auto attachment = [&](int i) -> s32 {
        if (!Plausible(parts)) {
            return -1;
        }
        u8* const part = Read<u8*>(parts + OffsetAsmParts + 8 * (RightPartSlot + i));
        if (!Plausible(part) || Read<u8*>(part) != g_base + WeaponPartVtableRva ||
            Read<s32>(part + OffsetPartMode) != 2) {
            return -1;
        }
        return Read<s32>(part + OffsetPartDummy);
    };
    for (int hand = 0; hand < 2; ++hand) {
        PartBlade& blade = g_part_blade[hand];
        blade.key = key;
        std::array<float, 12> grip{};
        s32 found = -1;
        if (DummyMtx(chr, hand == 0 ? LeftWeaponDummy : RightWeaponDummy, grip)) {
            VR::Solid::Shape line{};
            const auto point = [&](int id, B::Vec3& p) {
                B::Vec3 world{};
                if (!DummyAt(chr, id, world)) {
                    return false;
                }
                p = InFrameCm(grip, world) * 0.01f;
                return true;
            };
            found = VR::Solid::AttachedPartLine(hand, attachment, point, line);
            if (found >= 0) {
                blade.seen = true;
                blade.base = line.base;
                blade.tip = line.tip;
            }
        }
        if (blade.logged != key * 2 + (found >= 0 ? 1 : 0)) {
            blade.logged = key * 2 + (found >= 0 ? 1 : 0);
            LOG_INFO(Core, "VR solid: {} part of variation {}: group {}, line {} cm",
                     hand == 0 ? "left" : "right", t.variation, found,
                     blade.seen ? B::Length(blade.tip - blade.base) * 100.0f : 0.0f);
        }
    }
}

// weapon_wall_shape (bloodborne_weapon_shape.h): each hand's fitted shape, what the other
// weapon meets (the walls meet the line). Once its weapon, form and the parts in that hand
// have stayed the same SettleState::DelayNs (a transform's clip has ended), each part's live
// skeleton and its frame on the grip are captured and the fit is asked for (once per weapon, form
// and parts for the session); g_shape_key is the key the body looks up (0: none, the line as
// before: until it has settled, the whips, a weapon without parts in that hand, the setting
// off). weapon_wall=2 (weapons solid against each other only) has it too.
std::array<WeaponShape::SettleState, 2> g_shape_track{};
std::array<std::atomic<u64>, 2> g_shape_key{};
// The split blades' shine (core/vr/dual_blades.h): the same key, for its model (Request::shine),
// whatever the solid weapons' settings (the hone works without them). Game:Main only.
std::array<u64, 2> g_shine_key{};

void ClearWeaponShape() {
    for (std::size_t hand = 0; hand < g_shape_track.size(); ++hand) {
        g_shape_track[hand].Reset();
        g_shape_key[hand].store(0, std::memory_order_relaxed);
        g_shine_key[hand] = 0;
    }
}

// The parts of the right weapon in one hand: which they are, the grip dummies they hang on, and the
// key of what they look like (weapon, form, hand, parts).
struct HeldParts {
    std::array<u8*, 4> part{};
    std::array<s32, 4> attach{};
    int count{0};
    u64 key{0xcbf29ce484222325ull};
};

HeldParts ReadHeldParts(const u8* chr, s32 weapon, s32 style, bool form_b, bool left) {
    HeldParts held{};
    const auto mix = [&](s64 v) {
        for (int b = 0; b < 8; ++b) {
            held.key = (held.key ^ static_cast<u64>((v >> (8 * b)) & 0xFF)) * 0x100000001b3ull;
        }
    };
    mix(weapon);
    mix(style);
    mix(form_b);
    mix(left);
    u8* const parts = Read<u8*>(chr + OffsetChrAsm);
    if (!Plausible(parts)) {
        return held;
    }
    for (s32 i = 0; i < 4; ++i) {
        u8* const part = Read<u8*>(parts + OffsetAsmParts + 8 * (RightPartSlot + i));
        if (!Plausible(part) || Read<u8*>(part) != g_base + WeaponPartVtableRva ||
            Read<s32>(part + OffsetPartMode) != 2) {
            continue;
        }
        const s32 dummy = Read<s32>(part + OffsetPartDummy);
        if (dummy < (left ? 340 : 300) || dummy > (left ? 379 : 339)) {
            continue;
        }
        held.part[static_cast<size_t>(i)] = part;
        held.attach[static_cast<size_t>(i)] = dummy;
        mix(i * 1000 + dummy);
        ++held.count;
    }
    return held;
}

// Asks the worker once for the shape of those parts as they are now (`shine`: the steel's model too).
void AskShape(u8* chr, const HeldParts& held, s32 weapon, s32 style, bool form_b, bool left, bool shine) {
    WeaponShape::Request r{};
    r.key = held.key;
    r.weapon = weapon;
    r.style = style;
    r.form_b = form_b;
    r.left = left;
    r.shine = shine;
    WeaponRowOut param{};
    g_weapon_row(&param, weapon);
    if (Plausible(param.row, 2)) {
        r.model = Read<u16>(param.row + ParamModelId);
    }
    std::array<float, 12> grip{};
    const bool have_grip = DummyMtx(chr, left ? LeftWeaponDummy : RightWeaponDummy, grip);
    std::string why;
    for (s32 i = 0; i < 4 && have_grip; ++i) {
        if (held.part[static_cast<size_t>(i)] == nullptr) {
            continue;
        }
        WeaponShape::Part part{};
        part.index = i;
        std::array<float, 12> at{};
        if (!DummyMtx(chr, held.attach[static_cast<size_t>(i)], at)) {
            why = fmt::format("no dummy {}", held.attach[static_cast<size_t>(i)]);
            break;
        }
        part.to_grip = VR::WeaponMesh::Mul(VR::WeaponMesh::Inverse(grip), at);
        const char* pose_why = nullptr;
        if (!ReadPartPose(held.part[static_cast<size_t>(i)], part.bones, nullptr, pose_why)) {
            // No animation of its own (the Blade of Mercy, the Kirkhammer's sword): its bind
            // pose, checked against its dummies like any other.
            part.bones.clear();
            if (std::string_view{pose_why} != "no pose") {
                why = fmt::format("part {}: {}", i, pose_why);
                break;
            }
        }
        // Its dummies where the game has them, to check the posed model against (and to lay a
        // bone the skeleton poses otherwise on them).
        static constexpr std::array<s32, 44> MarkerIds = {
            100, 101, 102, 103, 104, 105, 106, 110, 111, 112, 113, 120, 121, 122, 123,
            130, 131, 132, 133, 140, 141, 142, 143, 200, 201, 202, 203, 204, 205, 206,
            207, 208, 209, 210, 211, 212, 213, 214, 215, 216, 217, 218, 219, 220};
        alignas(16) std::array<float, 32 * 12> m{};
        for (const s32 suffix : MarkerIds) {
            s32 id = (10 + i) * 1000 + suffix;
            const s32 n = std::min(g_dmy_poly(chr, m.data(), &id, 32), 32);
            for (s32 k = 0; k < n; ++k) {
                const float* row = m.data() + 12 * k;
                const B::Vec3 world{row[3], row[7], row[11]};
                const B::Vec3 local = InFrameCm(grip, world) * 0.01f;
                if (B::IsFinite(local) && B::Length(local) <= GeometryFarM) {
                    part.markers.push_back({suffix, local});
                }
            }
        }
        r.parts.push_back(std::move(part));
    }
    if (!have_grip) {
        why = "no grip dummy";
    }
    if (!why.empty() || r.model < 0 || static_cast<int>(r.parts.size()) != held.count) {
        LOG_WARNING(Core, "VR solid: weapon {} style {}: not fitted ({}); its line as before",
                    weapon, style, why.empty() ? "no model in its param row" : why);
        r.parts.clear();
        r.model = -1;
    }
    WeaponShape::Ask(std::move(r));
}

void WeaponShapeTick(u8* chr, const TickState& t, s64 now, bool left = false) {
    const std::size_t hand = left ? 0 : 1;
    const auto clear = [&] {
        g_shape_track[hand].Reset();
        g_shape_key[hand].store(0, std::memory_order_relaxed);
        g_shine_key[hand] = 0;
    };
    // Only the two reviewed paired blades use a second fitted shape.
    if (left && (!t.form_b || (t.variation != 400 && t.variation != 2700))) {
        clear();
        return;
    }
    const auto& ts = VR::Tricks::GetTrickSettings();
    const M::MoveRow* row = FormBladeRow(t);
    u8* const equip = Read<u8*>(chr + OffsetEquip);
    u8* const parts = Read<u8*>(chr + OffsetChrAsm);
    // Collision requests a fitted shape independently of the material effect.
    const bool shape = ts.weapon_wall && ts.weapon_wall_shape &&
                       // A cached rigid fit cannot follow the moving tentacle's pose.
                       !(t.variation == 2500 && t.form_b && VR::Whip::GetWhipSettings().physical);
    // Request the checked steel mesh once with the fit, never on a trigger pull.
    const bool shine = !left && ((!t.form_b && t.variation == 200 && ts.chikage_scabbard) ||
                                 (t.form_b && t.variation == Moonlight::Variation && g_physical));
    if ((!shape && !shine) || g_weapon_row == nullptr || row == nullptr || IsWhipRow(row) ||
        !Plausible(equip, 4) || !Plausible(parts)) {
        clear();
        return;
    }
    const s32 weapon = EquippedRightId(equip);
    const HeldParts held = ReadHeldParts(chr, weapon, t.style, t.form_b, left);
    const u64 key = held.key;
    if (weapon <= 0 || held.count == 0) {
        clear();
        return;
    }
    // Not before it has settled, fitted before or not: a form fitted earlier applied at the flip
    // would meet the other weapon where the transform's clip has not yet put the blade.
    const bool settled = g_shape_track[hand].Ready(key, now);
    g_shape_key[hand].store(settled && shape ? key : 0, std::memory_order_relaxed);
    g_shine_key[hand] = settled && shine ? key : 0;
    if (!settled || WeaponShape::Asked(key)) {
        return;
    }
    AskShape(chr, held, weapon, t.style, t.form_b, left, shine);
}

// Chikage blood and Moonlight: the overlay model and line
// (WeaponShape::GetShine), for the in-frame list on another thread. Every update, but the worker
// is asked only when a hand's key changes or its model is not done yet, and the channel written
// only when what it holds changes. Game:Main only.
void PublishDualBlades(const TickState& t, s64 now) {
    static VR::DualBlades::Lines lines{};
    static std::array<u64, 2> known{}; // the key each hand's entry is done for (0: none)
    static bool published = false;
    const bool moon = t.variation == Moonlight::Variation && t.form_b;
    bool changed = !published;
    for (std::size_t hand = 0; hand < 2; ++hand) {
        const u64 key = g_shine_key[hand];
        if (key == known[hand]) {
            continue;
        }
        WeaponShape::Shine s{};
        if (key != 0 && !WeaponShape::GetShine(key, s)) {
            s = {}; // not done yet: none until it is (asked again next update)
        } else {
            known[hand] = key;
        }
        if (lines.model[hand] != s.model || lines.base[hand] != s.base || lines.tip[hand] != s.tip) {
            lines.model[hand] = s.model;
            lines.base[hand] = s.base;
            lines.tip[hand] = s.tip;
            changed = true;
        }
    }
    const bool ready = moon && lines.model[1] != 0;
    if (ready != (lines.moon_ready_ns != 0)) {
        lines.moon_ready_ns = ready ? now : 0;
        changed = true;
    }
    if (changed) {
        VR::DualBlades::LinesChannel().Store(lines);
        published = true;
    }
}

DualBlades::Lines PartnerMoonSteel(u8* chr, std::size_t slot, s64 now) {
    struct Track {
        WeaponShape::SettleState settle{};
        u64 key{0};
        DualBlades::Lines lines{};
    };
    static std::array<Track, 4> tracks{}; // (Game:Main)
    if (slot >= tracks.size() || g_weapon_row == nullptr || g_dmy_poly == nullptr) {
        return {};
    }
    Track& t = tracks[slot];
    u8* const equip = chr != nullptr ? Read<u8*>(chr + OffsetEquip) : nullptr;
    const s32 weapon = EquippedRightId(equip);
    if (weapon <= 0) {
        t = {};
        return {};
    }
    const s32 style = Read<s32>(equip + OffsetEquipStyle);
    HeldParts held = ReadHeldParts(chr, weapon, style, true, false);
    held.key ^= 0x4d6f6f6e50617274ull; // (his capture is never our own weapon's)
    if (held.count == 0) {
        t = {};
        return {};
    }
    if (!t.settle.Ready(held.key, now)) {
        return {};
    }
    if (t.key != held.key) {
        if (!WeaponShape::Asked(held.key)) {
            AskShape(chr, held, weapon, style, true, false, true);
        }
        WeaponShape::Shine s{};
        if (!WeaponShape::GetShine(held.key, s)) {
            return {}; // the worker is at it
        }
        t.key = held.key;
        t.lines = {};
        t.lines.model[1] = s.model;
        t.lines.base[1] = s.base;
        t.lines.tip[1] = s.tip;
        t.lines.moon_ready_ns = s.model != 0 ? now : 0;
        LOG_INFO(Core, "VR coop: another player's Moonlight blade: its steel for the runes is model {:#x}", s.model);
    }
    return t.lines;
}

void MeleePoseTick(u8* chr, const MeleeBody& body) {
    // The weapon-only transform shares this tick and its right-arm state (and goes first: its
    // gate holds swings back while the form changes).
    TransformPoseTick(chr, body);
    // ... and the physical whip (whip=physical: the chain of a whip form on the hand).
    WhipPoseTick(chr, body);
    // Refresh at the same pose-update point as attack regen pauses, even without physical
    // attack rows installed.
    DeflectRegenTick(chr);
    if (!g_installed || chr == nullptr) {
        if (ArmHunger::listening.load(std::memory_order_relaxed)) {
            ArmHunger::listening.store(false, std::memory_order_relaxed);
            ArmHunger::guard.Store({});
            ArmHunger::pose.Store({});
        }
        if (g_saw.live) {
            const auto now = NowNs();
            EndSawAttack(now);
            EndSawBite(now);
            g_saw.clock = {};
        }
        RifleSpear::charge.Unpin(TakePendingSpearCharge());
        EndSpearPin();
        g_tick.chikage_wave.serial = 0;
        ClearTrackedBlade(g_tick);
        g_tick.moon_equipped = false;
        g_tick.moon_burst_from = 0;
        if (Moonlight::burst_ask.load(std::memory_order_relaxed)) {
            Moonlight::burst_ask.store(0, std::memory_order_relaxed);
        }
        Moonlight::Extinguish();
        ClearWeaponShape();
        SetSawWeaponPose(nullptr, 0.0f, false);
        g_part_blade = {};
        if (g_sever_weapon_signalled) {
            // Melee not running (or no hunter): no eligible weapon is being swung.
            g_sever_weapon_signalled = false;
            VR::Bloodborne::SeverWeaponEquipped(false);
        }
        return;
    }
    auto& t = g_tick;
    const s64 now = NowNs();
    BloodBlastFfxTick(chr, t, now); // the Bloodletter's blast: its blood, and the enemy at its head
    if (t.chikage_wave.serial && now - t.last_ns > WindowMaxAgeNs) {
        t.chikage_wave.serial = 0; // no late follow-through across a pause in hunter updates
    }
    const float dt = StepSeconds(t, now);
    if (chr != t.chr) {
        RifleSpear::charge.Unpin(TakePendingSpearCharge());
        EndSpearPin();
        g_spear_blood_until = 0;
        // A new character object (a load): nothing of the old one carries over.
        Moonlight::burst_ask.store(0, std::memory_order_relaxed);
        Moonlight::Extinguish();
        ClearTrackedBlade(t);
        ClearWeaponShape();
        const M::LatchState latch = t.latch;
        t = {};
        t.chr = chr;
        t.last_ns = now;
        t.latch = latch;
        t.latch.active = false;
        t.latch.done = true;
        std::scoped_lock lock{g_attack_mutex};
        const M::LatchState left_latch = g_left.latch;
        g_left = {};
        g_right_weak = {};
        g_left.latch.serial = left_latch.serial;
        g_left.latch.done = true;
    }
    // The plunge (melee_plunge): the hunter in the air, from his last update's motion signals.
    const VR::Melee::Plunge::Config plunge_cfg = PlungeConfig();
    const AirSample air = LatestAir();
    const auto& air_state = t.air.Step(
        {air.valid && now - air.steady_ns < AirMaxAgeNs, air.grounded, air.y, air.steady_ns},
        plunge_cfg);
    if (air_state.landed) {
        PlungeLanded(t, air_state, now);
    }
    // A dodge begins (dodge_attack, fair mode): a swing begun more than DodgeCarryGraceNs before it
    // is in its follow-through; the dodge cancels it as the game's own dodge would and keeps its
    // i-frames (BlockReason ends it this update). One begun just before is a swing into the dodge.
    if (body.dodge_attack && (!t.dodge_now || body.owner_id != t.dodge_clip)) {
        // (Arcade mode keeps the dodge's i-frames as dodge_attack_iframes=1 does: no cancel.)
        const bool fair = !VR::GetSettings().dodge_attack_iframes && !Assists::live.Arcade();
        t.dodge_cancel = fair && t.cur_live && now - t.cur.created_ns > DodgeCarryGraceNs
                             ? t.cur.serial
                             : 0;
    } else if (!body.dodge_attack) {
        t.dodge_cancel = 0;
    }
    t.dodge_now = body.dodge_attack;
    t.dodge_clip = body.owner_id;
    if (t.cur_live && t.cur.serial != t.dodge_cancel) {
        DodgeAttackCut(t, t.cur.serial, "still running"); // a swing carried into the dodge
    }
    if (!t.first_logged) {
        t.first_logged = true;
        LOG_INFO(Core,
                 "VR melee: first pose tick on thread '{}' (body {}, driven {}, right {} "
                 "{:.2f})",
                 Common::GetCurrentThreadName(), body.body ? 1 : 0, body.driven ? 1 : 0,
                 body.right_ik ? "yours" : "game's", body.right_weight);
    }
    // Arcade shortens the pause after a swing by 40% for both hands.
    const float regen_dt = dt * Assists::live.RegenRate();
    t.regen_left = std::max(t.regen_left - regen_dt, 0.0f);
    t.regen_r.Tick(regen_dt);
    t.regen_l.Tick(regen_dt);
    // The Arm's whip form: no regen while its tentacle lashes (ArmWhipForm).
    const bool arm_lashing = ArmWhipForm(t.variation, t.form_b) &&
                             SwingRule(M::MoveKind::Light, true).regen_pause &&
                             ArmLashNow(now).lashing;
    if (t.regen_left > 0.0f || t.regen_r.On() || t.regen_l.On() || arm_lashing) {
        PauseRegen(chr);
    }
    Combat::MeleeWindow w{};
    const bool have = Combat::LatestMeleeWindow(w) && now - w.ns < WindowMaxAgeNs;
    const bool new_window = have && w.serial != t.latch.serial;
    if (t.updates++ % 4 == 0 || new_window) {
        ReadWeapon(chr, t);
    } else if (const s32 style = WeaponStyle(chr); style != t.style) {
        ReadWeapon(chr, t); // a transform: at once
    }
    if (t.variation != t.logged_variation || t.form_b != t.logged_form_b ||
        (t.weapon_why == nullptr) != t.logged_ok) {
        t.logged_variation = t.variation;
        t.logged_form_b = t.form_b;
        t.logged_ok = t.weapon_why == nullptr;
        LOG_INFO(Core, "VR melee: right weapon {} (variation {}) form {} (style {}): {}",
                 t.moves != nullptr ? t.moves->name : "?", t.variation, t.form_b ? "B" : "A",
                 t.style,
                 t.weapon_why == nullptr ? "physical swings"
                                         : fmt::format("R1 / R2 ({})", t.weapon_why));
    }
    // The lit Boom Hammer's explosion of a hit since the last update (core/vr/boom_blast.h).
    BoomBlastTick(chr, t, now);
    MoonBurstTick(chr, t, now);
    // Hide only an empty hand. Keep the remembered slot while hidden: the game's hide
    // override destroys the part, and rediscovering it every tick caused the blinking.
    Combat::BowVisual bow_visual{};
    if (t.bow_hand >= 0 && t.bow_arrow_part >= 0 && VR::Bow::GetBowSettings().enabled &&
        Combat::BowVisualChannel().Load(bow_visual) && bow_visual.ns > 0 &&
        now >= bow_visual.ns && now - bow_visual.ns < 250 * Ms && !bow_visual.arrow) {
        HideRightWeaponPart(chr, static_cast<u32>(t.bow_arrow_part));
    }
    // The blade's motion for the kill ragdoll (melee_kill_ragdoll) and its reach for the solid
    // weapons (weapon_wall, the body's): every update, swing or not; and in the Chalice Dungeons
    // for their levers whatever those say (lever_smack.h; asked only when both are off).
    const bool track_blade =
        ((t.variation == VR::Push::KirkhammerVariation || RifleSpear::Impales(t.variation)) &&
         t.form_b && g_physical) ||
        VR::GetSettings().melee_kill_ragdoll || VR::Tricks::GetTrickSettings().weapon_wall ||
        VR::Lever::Smack::InChalice();
    if (track_blade) {
        TrackBlade(chr, t, body, now);
    } else if (t.blade_ns) {
        ClearTrackedBlade(t);
    }
    if (t.variation == Moonlight::Variation || t.moon_equipped) {
        UpdateMoonlight(chr, t, body, now, track_blade);
    }
    TrackPartBlades(chr, t);
    g_spear_arm_ok.store(body.driven && body.right_ik && !body.held, std::memory_order_release);
    const s64 pending_spear = TakePendingSpearCharge();
    if (pending_spear || RifleSpear::Impales(t.variation) || g_pin.hit.charge || g_spear_blood_until)
        SpearTick(chr, t, body, now, pending_spear);
    AmygdalanHookProbe(chr, t, body, now);
    WeaponShapeTick(chr, t, now);
    WeaponShapeTick(chr, t, now, true);
    PublishDualBlades(t, now);
    // (After a transform: once its clip has settled, about 1.5 s after the switch.)
    static const bool dump_dummies = std::getenv("VR_SOLID_SHAPE_LOG") != nullptr;
    if ((g_log >= 1 || dump_dummies) && t.moves != nullptr && t.style_stable >= 12 &&
        (t.variation != t.geo_variation || t.style != t.geo_style)) {
        t.geo_variation = t.variation;
        t.geo_style = t.style;
        if (g_log >= 1) {
            LogBladeGeometry(chr, t);
        }
        if (dump_dummies) {
            LogWeaponDummies(chr, t);
        }
    }
    // A flick mid-swing: the window joins the transform; its old-form attack ends as the switch
    // is handed over, the transform attack opens once the new form is in the hand.
    const TransformRunInfo& run = TransformRun();
    FlickTick(chr, t, w, have, run, now);
    const bool flick_stroke =
        have && t.flick.window == w.serial && t.flick.phase != FlickPhase::Done;
    const bool known_style = run.switched && run.style == t.style && run.switched_ns != 0 &&
                             now - run.switched_ns < 1'000'000'000;
    const char* gate = BlockReason(chr, body, t, flick_stroke, known_style);
    if (SawAttackTick(chr, body, t, gate, dt, now)) {
        gate = "the saw's grinding attack"; // never create an ordinary swing alongside the spin
    }
    WheelGrindTick(chr, body, t, gate, dt, now); // Logarius' Wheel grinds while it spins
    SawUnfoldTick(chr, body, t, gate, run, now); // the Saw Cleaver's unfold hits
    g_gate_block.store(gate, std::memory_order_relaxed); // (a telegraph needs a swing possible)
    {
        // Which clip takes the right arm (2026-11-08: "the game's R1 seeps in").
        static const char* last_gate = nullptr;
        static constexpr const char* GameArm = "the game has the right arm";
        if (gate != last_gate && gate != nullptr && std::strcmp(gate, GameArm) == 0) {
            LOG_INFO(Core, "VR melee: the game took the right arm: clip {} (held {}, the gate {})",
                     body.owner_id, body.held, static_cast<int>(body.reason));
        }
        last_gate = gate;
    }
    const bool stale_close = !w.open && w.close_ns != 0 && now - w.close_ns > StaleCloseNs;
    const auto chikage_wave_step = [&] {
        auto& wave = t.chikage_wave;
        const u32 serial = wave.serial;
        if (!serial) return;
        const bool own = w.serial == serial;
        const bool fresh = have && (own ? !stale_close
                                        : w.open_ns > 0 && now - w.open_ns <= StaleCloseNs);
        const bool allowed = fresh && gate == nullptr && t.cur_live && t.cur.serial == serial &&
                             t.variation == 200 && !t.form_b && !flick_stroke && !t.cur.transform;
        B::Vec3 velocity{};
        bool has_velocity = false;
        if (allowed && own && w.open && !w.stroke_interrupted && w.tip_speed >= wave.peak) {
            B::HandsSample hands{};
            const auto& hand = hands.hand[1];
            if (B::LatestHands(hands) && hand.velocity_valid && B::IsFinite(hand.v)) {
                velocity = hand.v;
                has_velocity = true;
            }
        }
        if (const s64 coat = wave.Advance(w, allowed, has_velocity ? &velocity : nullptr)) {
            const auto direction = wave.v;
            FireChikageWave(chr, serial, coat, now, wave.has_v ? direction.data() : nullptr);
        }
    };
    // A new window replaces the one served: that one is over.
    if (new_window && t.cur_live) {
        chikage_wave_step();
        Finalize(chr, t, &w, "a new window", now);
    }
    if (new_window) {
        t.unpaid_live = false;
    }
    M::LatchInput li{};
    li.have = have;
    li.serial = w.serial;
    // A physical whip's chain hurts only while it moves fast (core/vr/bloodborne_whip.h): its
    // attack waits for the chain's tip to come up to speed (the window may close first: the lash
    // after it still hits, else none) and ends once the tip has slowed. A flick's transform attack
    // is the transform's.
    const WhipChainState chain = WhipChainNow(now);
    const bool whip_slow = chain.applies && !chain.fast && !flick_stroke;
    // A physical whip still lashing after the swing's window keeps its attack (the chain's lag).
    // A plunge's attack holds until the hunter has landed (core/vr/plunge.h).
    const bool plunge_hold = have && t.cur_live && t.cur.plunge && w.serial == t.cur.serial &&
                             t.air.Holds(now, t.cur.created_ns, plunge_cfg);
    li.open = (w.open && !(whip_slow && t.latch.active)) || (have && WhipHoldsWindow(w, now)) ||
              plunge_hold;
    li.stale = stale_close;
    li.gates = gate == nullptr;
    li.ready = !g_visceral || !VR::Melee::GetMeleeSettings().visceral ||
               g_visceral_checked.load(std::memory_order_acquire) == w.serial;
    // The swing buffer: a new swing refused only because the game takes no attack yet (a kept
    // stagger's attack window about to open) waits for it, its window still open, at most
    // swing_buffer_ms; then (or at any other refusal) the latch refuses it as before.
    const bool buffer_pending =
        have && (w.serial != t.latch.serial || (!t.latch.active && !t.latch.done));
    const s64 buffer_ns =
        static_cast<s64>(VR::Melee::GetMeleeSettings().swing_buffer_ms * 1e6f);
    const bool buffering =
        t.buffer.Hold(w.serial, buffer_pending, gate == AttackWaitWhy, w.open, now, buffer_ns);
    if (buffering) {
        li.ready = false;
        li.max_wait = 1u << 30; // until the game's window or the buffer's end
        if (t.buffer_logged != w.serial) {
            t.buffer_logged = w.serial;
            g_stats.buffered.fetch_add(1, std::memory_order_relaxed);
            LOG_INFO(Core,
                     "VR melee: #{} swing held ({}): up to {:.0f} ms for the game's attack window",
                     w.serial, AttackWaitWhy, buffer_ns / 1e6);
        }
    }
    if (g_thrust_wait.load(std::memory_order_relaxed)) {
        // The thrust verdict first (as long in time at any game frame rate).
        li.max_wait = std::max(li.max_wait, VR::GameFramesAt60(ThrustWaitFrames));
    }
    M::Thrust::RetryHold retry{};
    const bool new_attack = !t.latch.active || t.latch.serial != w.serial;
    Combat::ThrustState stroke{};
    if (new_attack && g_thrust_retry_hold.Load(retry) &&
        retry.Holds(w.serial, now,
                    retry.stabs && Combat::ThrustChannel().Load(stroke) &&
                        M::Thrust::StrokeVerdict(stroke, w.serial) ==
                            M::Thrust::Verdict::Thrust)) {
        t.visceral_held_serial = w.serial;
        li.ready = false;
        li.max_wait = 1u << 30; // released by site A or the absolute deadline above
    }
    if (new_attack && w.serial != 0 && w.serial == t.visceral_held_serial) {
        li.gates = li.gates && w.open; // no deferred hit after this stroke ended
    }
    if (whip_slow && !t.latch.active) {
        li.ready = false;
        li.max_wait = 1u << 30; // until the chain is fast, or the next window
    }
    if (new_window) {
        g_stats.windows.fetch_add(1, std::memory_order_relaxed);
    }
    const M::LatchStep step =
        g_reach_claim.Step(t.latch, li, t.visceral_held_serial, now, g_thrust_retry_hold);
    const s64 held_ns = t.buffer_logged == w.serial ? t.buffer.HeldNs(w.serial, now) : 0;
    if (step == M::LatchStep::Create && held_ns > 0) {
        g_stats.buffer_opened.fetch_add(1, std::memory_order_relaxed);
        LOG_INFO(Core, "VR melee: #{} held {:.0f} ms: the game takes attacks again, its attack opens",
                 w.serial, held_ns / 1e6);
    }
    switch (step) {
    case M::LatchStep::Create:
        if (flick_stroke && t.flick.phase != FlickPhase::Old) {
            FlickOpen(chr, t, w, body.right_weight, now); // the switch is under way or done
        } else {
            Create(chr, t, w, body.right_weight, now, flick_stroke);
        }
        chikage_wave_step();
        break;
    case M::LatchStep::Refresh:
        if (flick_stroke && t.flick.phase == FlickPhase::Gap) {
            FlickOpen(chr, t, w, body.right_weight, now);
        } else if (t.unpaid_live && !t.cur_live && !w.unpaid && w.serial == t.cur.serial) {
            // The presenter paid for it at its commit (a charge came back): its attack now (its
            // whoosh once).
            LOG_INFO(Core, "VR melee: #{} paid at its commit: the attack opens now", w.serial);
            const bool whooshed = t.whoosh_done;
            Create(chr, t, w, body.right_weight, now, flick_stroke);
            t.whoosh_done = t.whoosh_done || (t.cur_live && whooshed);
        } else {
            Refresh(chr, t, w, now);
        }
        chikage_wave_step();
        break;
    case M::LatchStep::End:
        t.unpaid_live = false;
        chikage_wave_step();
        Finalize(chr, t, have ? &w : nullptr,
                 !have             ? "no window"
                 : gate != nullptr ? gate
                                   : "the window closed",
                 now);
        break;
    case M::LatchStep::Deny:
        g_stats.denied.fetch_add(1, std::memory_order_relaxed);
        Combat::PushMeleeEvent({Combat::MeleeEventKind::Denied, w.serial, 0.0f, 0.0f, now, gate});
        LOG_INFO(Core, "VR melee: #{} {} refused ({}){}", w.serial,
                 M::MoveKindName(static_cast<M::MoveKind>(std::min<u8>(w.kind, 2))),
                 gate != nullptr ? gate : "?",
                 held_ns > 0 ? fmt::format(" after holding it {:.0f} ms", held_ns / 1e6)
                             : std::string{});
        break;
    case M::LatchStep::Wait:
    case M::LatchStep::Idle:
        break;
    }
    if (step == M::LatchStep::Idle && t.cur_live && !t.latch.active) {
        chikage_wave_step();
        Finalize(chr, t, have ? &w : nullptr, "over", now);
    }
    if (!t.latch.active) {
        t.unpaid_live = false;
    }
    Combat::MeleeStatus status{};
    status.ns = now;
    status.installed = g_installed;
    status.physical = g_physical;
    // A flick's stroke keeps the swing route while it lasts, also into a form without moves of
    // its own (the presenter would close the window and press R1 / R2 for the rest of it).
    const bool flick_live = flick_stroke && w.open && t.flick.phase != FlickPhase::Done;
    status.ok = g_physical && body.body && (t.weapon_why == nullptr || flick_live);
    status.variation = t.variation;
    status.form_b = t.form_b;
    status.charged_melee = t.moves != nullptr && t.moves->rows[t.form_b ? 5 : 2].Valid();
    // Publish geometry, not world velocity: XR differentiates this tip on its final steered
    // pose in tracking space, so locomotion/snap turns cannot manufacture an attack. Measured
    // once per settled form (the dummies of a spinning part move; the dmy lookups are not free).
    if (t.style == 3 && VR::TwoHand::SharedHandle(t.variation / 10)) {
        auto& g = t.two_hand_geo;
        if (g.variation != t.variation || g.style != t.style) {
            g = {};
            g.variation = t.variation;
            g.style = t.style;
        }
        if (!g.valid && t.style_stable >= 12) {
            B::Vec3 base{}, tip{};
            const char* how = nullptr;
            float strike_near = 0.0f;
            std::array<float, 12> grip{};
            if (MeleeBladeSegment(chr, base, tip, how, nullptr, &strike_near) &&
                DummyMtx(chr, RightWeaponDummy, grip)) {
                g.tip = InFrameCm(grip, tip) * 0.01f;
                g.strike_near = strike_near;
                g.valid = B::IsFinite(g.tip) && B::Length(g.tip) > 0.05f && std::isfinite(strike_near);
            }
        }
        status.blade_tip_valid = g.valid;
        status.blade_tip = g.tip;
        status.blade_strike_near = g.strike_near;
    }
    status.bow_hand = t.bow_hand;
    status.bow_direct = t.bow_hand >= 0 && VR::Bow::GetBowSettings().direct && GunBowDirectOk();
    status.handled = t.latch.serial;
    {
        const VR::Melee::Plunge::State& air = t.air.Current();
        status.falling = plunge_cfg.enabled && air.airborne && air.descending;
        status.fall_m = status.falling ? air.drop_m : 0.0f;
    }
    LeftMeleeTick(chr, t, body, now, status);
    status.why = !body.body                ? "body off"
                 : status.ok               ? ""
                 : t.weapon_why != nullptr ? t.weapon_why
                                           : "";
    Combat::PublishMeleeStatus(status);
    LogStats(t, now);
}

// ---- Physical viscerals (visceral_thrust=1; core/vr/visceral_thrust.h) --------------------------

// A target in its visceral stagger carries these SpEffects (the gun parry's stagger a000_002100
// has both, 3.6 s; the charged swing's back stagger too).
constexpr std::array<s32, 2> VisceralEffects = {52, 53};
constexpr u32 OffsetChrSpEffects = 0x1C8; // ChrIns -> SpEffect list: first node +0x08
constexpr u32 OffsetEffectHead = 0x08;
constexpr u32 OffsetEffectFlags = 0x1C;
constexpr u32 OffsetEffectId = 0x40;
constexpr u32 OffsetEffectNext = 0x58;
constexpr u32 EffectSkipMask = 0x800C0003;
constexpr s64 VisceralTargetNs = 8'000'000'000; // the last target hit is followed this long
constexpr float VisceralOpenM = 6.0f;           // ... while this near
constexpr s64 ThrustMaxAgeNs = 300'000'000;     // an older thrust is not acted on
constexpr s64 ThrustStateMaxAgeNs = 500'000'000; // the presenter's state is current

struct VisceralWatch {
    u8* target{nullptr};
    s64 hit_ns{0}; // zero when the watched enemy cannot be a pending stagger
    bool open{false};
    u32 serial{0};
    s32 effect{-1};
    s64 open_ns{0};
    u64 effects_hash{0}; // VR_MELEE_LOG: the target's SpEffects, logged on change
};
VisceralWatch g_vwatch{};
u32 g_thrust_handled = 0;
M::Thrust::EarlyThrust g_early_thrust; // site A only
M::Thrust::ReachRetry g_thrust_retry;
M::Thrust::PullBudget g_pulls; // site A only, as g_thrust_retry

bool IsChr(const u8* chr) {
    if (!Plausible(chr)) {
        return false;
    }
    const u8* const vt = Read<const u8*>(chr);
    return vt == g_base + ChrInsVtableRva || vt == g_base + EnemyInsVtableRva;
}

// The first of VisceralEffects the character has (-1: none); `hash` / `ids` (logs) the list.
s32 VisceralEffectOf(const u8* chr, u64* hash = nullptr, std::string* ids = nullptr) {
    u8* const list = Read<u8*>(chr + OffsetChrSpEffects);
    if (!Plausible(list)) {
        return -1;
    }
    s32 found = -1;
    u8* node = Read<u8*>(list + OffsetEffectHead);
    for (u32 i = 0; i < 256 && Plausible(node); ++i) {
        if ((Read<u32>(node + OffsetEffectFlags) & EffectSkipMask) == 0) {
            const s32 id = Read<s32>(node + OffsetEffectId);
            if (found < 0 && std::find(VisceralEffects.begin(), VisceralEffects.end(), id) !=
                                 VisceralEffects.end()) {
                found = id;
            }
            if (hash != nullptr) {
                *hash = *hash * 1000003u + static_cast<u32>(id);
            }
            if (ids != nullptr && i < 24) {
                *ids += fmt::format(" {}", id);
            }
        }
        node = Read<u8*>(node + OffsetEffectNext);
    }
    return found;
}

// VR_MELEE_AI_SPFX=<id>,... (tests, with VR_MELEE_AI_LOG): these SpEffects on the hunter and on
// every AI's character, logged as they come and go (4640: what the Tiny Music Box's bullet 400
// puts on every character within its 10 m, the SpEffect m24_01's EMEVD 12414808 / 12414809 wait
// for on Father Gascoigne to make him stagger), and the AI observers' message bits (+0xB8: the AI
// messages 1 / 4 / 5 / 6 set 0x1 / 0x40 / 0x80 / 0x100, the handler 0x1222E70) as they change.
struct SpfxSlot {
    const u8* chr{nullptr};
    u32 mask{0};
    u16 flags{0};
    std::array<s64, 8> since{};
    bool seen{false};
};
std::array<SpfxSlot, 49> g_spfx{};
std::array<s32, 8> g_spfx_ids{};
s32 g_spfx_count = -1; // -1: not read yet

void SpfxWatchTick(u8* player, s64 now) {
    if (g_spfx_count < 0) {
        g_spfx_count = 0;
        if (const char* env = std::getenv("VR_MELEE_AI_SPFX"); env != nullptr) {
            for (const char* p = env; *p != 0 && g_spfx_count < 8;) {
                char* end = nullptr;
                const long id = std::strtol(p, &end, 10);
                if (end == p) {
                    ++p;
                    continue;
                }
                g_spfx_ids[static_cast<size_t>(g_spfx_count++)] = static_cast<s32>(id);
                p = end;
            }
            LOG_INFO(Core, "VR melee: SPFX watch: {} SpEffect ids from VR_MELEE_AI_SPFX ({})",
                     g_spfx_count, env);
        }
    }
    if (g_spfx_count == 0 || !Plausible(player)) {
        return;
    }
    const auto mask_of = [](const u8* chr) {
        u32 mask = 0;
        u8* const list = Read<u8*>(chr + OffsetChrSpEffects);
        if (!Plausible(list)) {
            return mask;
        }
        u8* node = Read<u8*>(list + OffsetEffectHead);
        for (u32 i = 0; i < 256 && Plausible(node); ++i) {
            const s32 id = Read<s32>(node + OffsetEffectId);
            for (s32 k = 0; k < g_spfx_count; ++k) {
                if (g_spfx_ids[static_cast<size_t>(k)] == id) {
                    mask |= 1u << k;
                }
            }
            node = Read<u8*>(node + OffsetEffectNext);
        }
        return mask;
    };
    for (SpfxSlot& s : g_spfx) {
        s.seen = false;
    }
    const B::Vec3 me = ChrPos(player);
    const auto visit = [&](const u8* chr, u8* ai) {
        SpfxSlot* slot = nullptr;
        for (SpfxSlot& s : g_spfx) {
            if (s.chr == chr) {
                slot = &s;
                break;
            }
        }
        if (slot == nullptr) {
            for (SpfxSlot& s : g_spfx) {
                if (s.chr == nullptr) {
                    slot = &s;
                    *slot = {};
                    slot->chr = chr;
                    break;
                }
            }
        }
        if (slot == nullptr) {
            return;
        }
        slot->seen = true;
        const bool hunter = chr == player;
        const float dist = hunter ? 0.0f : B::Length(ChrPos(chr) - me);
        const u32 mask = mask_of(chr);
        for (s32 k = 0; k < g_spfx_count; ++k) {
            const u32 bit = 1u << k;
            if ((mask & bit) == (slot->mask & bit)) {
                continue;
            }
            const s32 id = g_spfx_ids[static_cast<size_t>(k)];
            if ((mask & bit) != 0) {
                slot->since[static_cast<size_t>(k)] = now;
                LOG_INFO(Core, "VR melee: SPFX {} ON {} {} ({:.1f} m)", id,
                         hunter ? "the hunter" : "AI chr", fmt::ptr(chr), dist);
            } else {
                LOG_INFO(Core, "VR melee: SPFX {} OFF {} {} ({:.1f} m) after {:.0f} ms", id,
                         hunter ? "the hunter" : "AI chr", fmt::ptr(chr), dist,
                         static_cast<double>(now - slot->since[static_cast<size_t>(k)]) * 1e-6);
            }
        }
        slot->mask = mask;
        u8* const obs = ai != nullptr ? Read<u8*>(ai + OffsetAiObserver) : nullptr;
        if (Plausible(obs)) {
            const u16 flags = Read<u16>(obs + 0xB8) & 0x01C1;
            if (flags != slot->flags && dist < 30.0f) {
                LOG_INFO(Core, "VR melee: AI chr {} ({:.1f} m) observer message bits {:#x} -> {:#x}",
                         fmt::ptr(chr), dist, slot->flags, flags);
            }
            slot->flags = flags;
        }
    };
    visit(player, nullptr);
    for (const AiWatch& a : g_ai) {
        if (a.ai != nullptr && a.chr != nullptr && a.chr != player) {
            visit(a.chr, a.ai);
        }
    }
    for (SpfxSlot& s : g_spfx) {
        if (s.chr != nullptr && !s.seen) {
            s = {};
        }
    }
}

// VR_VISCERAL_TEST=1 (tests: the mock cannot stagger anyone): the AI character with the most HP
// within VisceralTestM (a boss: Father Gascoigne) is the target. VR_VISCERAL_TEST_HP=<0..1> sets
// its HP to that share of its maximum once (Gascoigne turns into the beast at half). Within
// VisceralTestReachM it gets the visceral stagger's SpEffects (52, 53: the gun parry's), and while
// the visceral is open the game's R1 visceral check runs as a thrust would; VR_VISCERAL_TEST_COUNT
// viscerals (2 by default), VisceralTestGapNs apart. Logs `VR visceral test:`.
constexpr float VisceralTestM = 80.0f;
constexpr float VisceralTestReachM = 2.5f;
constexpr float VisceralTestPlaceM = 1.0f; // where the target is put: this far ahead
constexpr float VisceralTestCloseM = 1.2f; // ... and once staggered, for the visceral
constexpr s64 VisceralTestGapNs = 8'000'000'000;
constexpr u64 VisceralTestAddSpEffectRva = 0x18C6DB0; // ChrIns::AddSpEffect (bloodborne_pose.cpp)
constexpr u32 VisceralTestOffsetMaxHp = 0xFC;          // ChrDataModule (bloodborne_tuning.cpp)
using VisceralTestAddFn = u8(PS4_SYSV_ABI*)(void* chr, s32 id, void* source, u32 a3,
                                            u32 local_only, s32 a5, float f0, float f1, float f2,
                                            float f3, float f4, s32 stack0);
struct VisceralTest {
    bool on{false};
    float hp_share{-1.0f};
    int count{2};
    s32 min_hp{1000};   // VR_VISCERAL_TEST_MINHP: a target needs this much max HP (a boss)
    s32 max_hp{1 << 30}; // VR_VISCERAL_TEST_MAXHP: ... and at most this (a big non-boss enemy)
    bool spfx{false};   // VR_VISCERAL_TEST_SPFX=1: the stagger SpEffects added (else a real
                        // stagger: VR_GUN_PARRY_PROBE's shot into its attack)
    s64 placed_ns{0};
    u8* target{nullptr};
    bool hp_set{false};
    bool placed{false}; // put in front for this visceral
    bool closed{false}; // put near again for this stagger
    float place_m{VisceralTestPlaceM};
    float back_m{3.0f}; // VR_VISCERAL_TEST_BACK_M: put back in front once it is this far off (a
                        // knock-back test sets it high: the put-back would cut the knock-back short)
    int done{0};
    s64 next_ns{0};      // no stagger before this
    s64 staggered_ns{0}; // the SpEffects added (0: not yet for this visceral)
    s64 tried_ns{0};
    s64 angle_log_ns{0};
    s64 log_ns{0};
};
VisceralTest g_vtest = [] {
    VisceralTest t{};
    const char* on = std::getenv("VR_VISCERAL_TEST");
    t.on = on != nullptr && on[0] == '1';
    if (const char* hp = std::getenv("VR_VISCERAL_TEST_HP"); hp != nullptr && *hp) {
        t.hp_share = std::clamp(std::strtof(hp, nullptr), 0.01f, 1.0f);
    }
    if (const char* n = std::getenv("VR_VISCERAL_TEST_COUNT"); n != nullptr && *n) {
        t.count = std::clamp(std::atoi(n), 1, 20);
    }
    if (const char* n = std::getenv("VR_VISCERAL_TEST_MINHP"); n != nullptr && *n) {
        t.min_hp = std::max(std::atoi(n), 1);
    }
    if (const char* n = std::getenv("VR_VISCERAL_TEST_MAXHP"); n != nullptr && *n) {
        t.max_hp = std::max(std::atoi(n), 1);
    }
    if (const char* n = std::getenv("VR_VISCERAL_TEST_BACK_M"); n != nullptr && *n) {
        t.back_m = std::clamp(std::strtof(n, nullptr), 1.5f, 100.0f);
    }
    // VR_VISCERAL_TEST_PLACE_M: where it is put (a long weapon's point: the Rifle Spear's impale).
    if (const char* n = std::getenv("VR_VISCERAL_TEST_PLACE_M"); n != nullptr && *n) {
        t.place_m = std::clamp(std::strtof(n, nullptr), 0.5f, 3.0f);
    }
    const char* spfx = std::getenv("VR_VISCERAL_TEST_SPFX");
    t.spfx = spfx != nullptr && spfx[0] == '1';
    return t;
}();

s32 TryVisceralNow(u8* player, bool fresh, const char*& skipped);
void ReportVisceral(u8* player, u32 serial, bool thrust, s32 result, const char* skipped,
                    s64 now);

void VisceralTestTick(u8* player, bool open, s64 now) {
    auto& t = g_vtest;
    if (!t.on || t.done >= t.count) {
        return;
    }
    if (static const u8* hunter = nullptr; hunter != player) {
        hunter = player; // a load made him anew: the target went with the old map
        t.target = nullptr;
    }
    const B::Vec3 me = ChrPos(player);
    const auto data_of = [](u8* chr) { return Module(chr, L::OffsetDataModule); };
    // The target: the most HP within VisceralTestM, chosen afresh while none is alive.
    u8* const old_data = t.target != nullptr ? data_of(t.target) : nullptr;
    if (t.target == nullptr || !IsChr(t.target) || old_data == nullptr ||
        Read<s32>(old_data + L::OffsetHp) <= 0) {
        t.target = nullptr;
        u8* const mgrs = Read<u8*>(g_base + AiManagersRva);
        const s32 count = Plausible(mgrs) ? std::min(Read<s32>(mgrs + OffsetAiManagerCount), 8) : 0;
        u8* const array = count > 0 ? Read<u8*>(mgrs + OffsetAiManagerArray) : nullptr;
        s32 best_max = 0;
        std::string seen; // every 5 s without a target: the AI characters and their distance
        int seen_count = 0;
        const bool report = now - t.log_ns > 5'000'000'000;
        for (s32 m = 0; m < count && Plausible(array); ++m) {
            u8* const mgr = array + static_cast<size_t>(m) * AiManagerSize;
            u8* p = Read<u8*>(mgr + OffsetAiListBegin);
            u8* const end = Read<u8*>(mgr + OffsetAiListEnd);
            for (int k = 0; k < 256 && Plausible(p) && p < end; ++k, p += 8) {
                u8* const entry = Read<u8*>(p);
                u8* const think = Plausible(entry) ? Read<u8*>(entry + OffsetAiEntryThink) : nullptr;
                u8* const ai = Plausible(think) ? Read<u8*>(think) : nullptr;
                u8* const chr = Plausible(ai) ? AiChr(ai) : nullptr;
                u8* const data = chr != nullptr && chr != player ? data_of(chr) : nullptr;
                if (report && data != nullptr && seen_count++ < 12) {
                    seen += fmt::format(" [{:.0f} m, HP {}/{}]", B::Length(ChrPos(chr) - me),
                                        Read<s32>(data + L::OffsetHp),
                                        Read<s32>(data + VisceralTestOffsetMaxHp));
                }
                if (data == nullptr || Read<s32>(data + L::OffsetHp) <= 0 ||
                    B::Length(ChrPos(chr) - me) > VisceralTestM) {
                    continue;
                }
                const s32 max_hp = Read<s32>(data + VisceralTestOffsetMaxHp);
                if (max_hp >= t.min_hp && max_hp <= t.max_hp && max_hp > best_max) {
                    best_max = max_hp;
                    t.target = chr;
                }
            }
        }
        if (t.target != nullptr) {
            t.hp_set = false;
            t.placed = false; // a new target (after a warp, a death): put this one in front too
            LOG_INFO(Core, "VR visceral test: target {} (max HP {}) {:.1f} m away",
                     fmt::ptr(t.target), best_max, B::Length(ChrPos(t.target) - me));
        } else if (report) {
            t.log_ns = now;
            LOG_INFO(Core, "VR visceral test: no target within {:.0f} m; {} AI managers, AI "
                           "characters:{}",
                     VisceralTestM, count, seen.empty() ? " none" : seen);
        }
    }
    if (t.target == nullptr) {
        return;
    }
    u8* const data = data_of(t.target);
    const s32 hp = Read<s32>(data + L::OffsetHp);
    const s32 max_hp = Read<s32>(data + VisceralTestOffsetMaxHp);
    if (t.hp_share > 0.0f && !t.hp_set && max_hp > 0) {
        const s32 set = std::max(1, static_cast<s32>(max_hp * t.hp_share));
        std::memcpy(data + L::OffsetHp, &set, sizeof(set));
        t.hp_set = true;
        LOG_INFO(Core, "VR visceral test: target HP {} -> {} of {}", hp, set, max_hp);
    }
    // Placed in front of the hunter, the game's own in-map warp (bbport's join teleport:
    // chr->vtable[0x5F8](chr, &position, &rotation, 1), then chr+0x1E1 |= 2), its rotation kept;
    // VisceralTestPlaceM ahead along the hunter's yaw (his physics rotation at +0x1D0).
    if (t.placed && !open && now - t.placed_ns > 6'000'000'000 &&
        B::Length(ChrPos(t.target) - me) > t.back_m) {
        t.placed = false; // it wandered off: put it back
    }
    using WarpFn = void(PS4_SYSV_ABI*)(u8* chr, float* position, float* rotation, u32);
    const auto warp_of = [](u8* chr) -> WarpFn {
        u8* const vtable = Read<u8*>(chr);
        u8* const warp = Plausible(vtable) ? Read<u8*>(vtable + 0x5F8) : nullptr;
        return Plausible(warp) && warp > g_base && warp < g_base + ChrInsVtableRva
                   ? reinterpret_cast<WarpFn>(warp)
                   : nullptr;
    };
    // A real stagger knocks it back (1.9 - 2.9 m): the visceral wants it near. Once per stagger
    // the hunter steps in to VisceralTestCloseM, facing it, as you would (a warped victim is no
    // longer one the game's check takes).
    // VR_VISCERAL_TEST_STEP=1 only: across the mock runs of 2026-10-27 the game took a visceral
    // only in staggers where neither was warped.
    static const bool step = std::getenv("VR_VISCERAL_TEST_STEP") != nullptr;
    if (step && open && !t.spfx && !t.closed && t.staggered_ns != 0 &&
        now - t.staggered_ns > 400'000'000) { // after the knock-back
        t.closed = true;
        const B::Vec3 at = ChrPos(t.target);
        const float gap = std::hypot(at.x - me.x, at.z - me.z);
        u8* const own_physics = Module(player, 0x68);
        if (const WarpFn warp = warp_of(player);
            warp && Plausible(own_physics) && gap > VisceralTestCloseM + 0.2f) {
            // Straight in along the line to it, turned to face it (yaw atan2(dx, dz) + pi).
            const float dx = (at.x - me.x) / gap, dz = (at.z - me.z) / gap;
            const float a = std::atan2(dx, dz) + 3.14159265f;
            alignas(16) std::array<float, 4> position{at.x - dx * VisceralTestCloseM, me.y,
                                                      at.z - dz * VisceralTestCloseM, 1.0f};
            alignas(16) std::array<float, 4> rotation{};
            std::memcpy(rotation.data(), own_physics + 0x1D0, sizeof(rotation));
            warp(player, position.data(), rotation.data(), 1);
            player[0x1E1] = static_cast<u8>(player[0x1E1] | 0x02);
            std::memcpy(own_physics + 0x1D4, &a, sizeof(a));
            LOG_INFO(Core, "VR visceral test: the hunter stepped in from {:.2f} to {:.1f} m",
                     gap, VisceralTestCloseM);
        }
    }
    if (!open) {
        t.closed = false;
    }
    if (t.staggered_ns == 0 && now >= t.next_ns && !t.placed) {
        u8* const own_physics = Module(player, 0x68);
        u8* const physics = Module(t.target, 0x68);
        if (const WarpFn warp = warp_of(t.target); Plausible(own_physics) && Plausible(physics) && warp) {
            // Physics +0x1D0 holds Euler angles; facing (dx, dz) is a yaw (+0x1D4) of
            // atan2(dx, dz) + pi (the game's own turn, 0x1526D08; bloodborne_facing.cpp).
            const float yaw = Read<float>(own_physics + 0x1D4);
            alignas(16) std::array<float, 4> position{me.x - std::sin(yaw) * t.place_m,
                                                      me.y,
                                                      me.z - std::cos(yaw) * t.place_m,
                                                      1.0f};
            // Facing the hunter (a front visceral wants the victim to face him): his yaw + 180.
            alignas(16) std::array<float, 4> rotation{};
            std::memcpy(rotation.data(), physics + 0x1D0, sizeof(rotation));
            warp(t.target, position.data(), rotation.data(), 1);
            t.target[0x1E1] = static_cast<u8>(t.target[0x1E1] | 0x02);
            const float facing = yaw + 3.14159265f;
            std::memcpy(physics + 0x1D4, &facing, sizeof(facing));
            t.placed = true;
            t.placed_ns = now;
            LOG_INFO(Core, "VR visceral test: target placed {:.1f} m in front (yaw {:.0f} deg) at "
                           "({:.2f}, {:.2f}, {:.2f})",
                     t.place_m, yaw * 57.29578f, position[0], position[1], position[2]);
        }
    }
    const B::Vec3 at = ChrPos(t.target);
    const float distance = std::hypot(at.x - me.x, at.z - me.z);
    if (now - t.log_ns > 2'000'000'000) {
        t.log_ns = now;
        LOG_INFO(Core, "VR visceral test: target {:.2f} m away, HP {} of {}, visceral {}open",
                 distance, hp, max_hp, open ? "" : "not ");
    }
    if (open && t.staggered_ns == 0 && !t.spfx) {
        t.staggered_ns = now; // a real stagger opened it
        LOG_INFO(Core, "VR visceral test: the target is staggered at {:.2f} m", distance);
    }
    if (t.spfx && t.staggered_ns == 0 && now >= t.next_ns && distance <= VisceralTestReachM) {
        const auto add = reinterpret_cast<VisceralTestAddFn>(g_base + VisceralTestAddSpEffectRva);
        const u8 a = add(t.target, 52, player, 0, 1, 0, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0);
        const u8 b = add(t.target, 53, player, 0, 1, 0, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0);
        t.staggered_ns = now;
        LOG_INFO(Core, "VR visceral test: stagger SpEffects 52 / 53 added ({} / {}) at {:.2f} m",
                 a, b, distance);
    }
    if (t.staggered_ns != 0 && open && now - t.tried_ns > 100'000'000) {
        t.tried_ns = now;
        // VR_VISCERAL_TEST_FACE=1: the hunter turned to face it first (his yaw and W only).
        static const bool face = std::getenv("VR_VISCERAL_TEST_FACE") != nullptr;
        u8* const own_physics = Module(player, 0x68);
        u8* const physics = Module(t.target, 0x68);
        if (Plausible(own_physics) && Plausible(physics)) {
            const float to = std::atan2(at.x - me.x, at.z - me.z);
            u8* const ctrl = Read<u8*>(player + L::OffsetChrCtrl);
            if (face && Plausible(ctrl)) {
                // His yaw (+0x1D4, Euler: atan2(dx, dz) + pi faces (dx, dz)) and his W, which the
                // game's check may read before it is rebuilt: rows (cos s, 0, sin s), (0, 1, 0),
                // (-sin s, 0, cos s) (as the game builds it, 2026-10-27 log).
                auto* const w = reinterpret_cast<float*>(ctrl + 0x90);
                const float old = Read<float>(own_physics + 0x1D4);
                if (now - t.angle_log_ns > 500'000'000)
                    LOG_INFO(Core, "VR visceral test: his W rows 0/2 ({:.2f} {:.2f}) ({:.2f} "
                                   "{:.2f}); from his yaw ({:.2f} {:.2f}) ({:.2f} {:.2f})",
                             w[0], w[2], w[8], w[10], std::cos(old), std::sin(old),
                             -std::sin(old), std::cos(old));
                const float y = to + 3.14159265f;
                std::memcpy(own_physics + 0x1D4, &y, sizeof(y));
                w[0] = std::cos(y); w[1] = 0.0f; w[2] = std::sin(y);
                w[4] = 0.0f; w[5] = 1.0f; w[6] = 0.0f;
                w[8] = -std::sin(y); w[9] = 0.0f; w[10] = std::cos(y);
            }
            const float mine = Read<float>(own_physics + 0x1D4) - 3.14159265f;
            const float its = Read<float>(physics + 0x1D4) - 3.14159265f;
            const auto wrap = [](float a) { return std::remainder(a, 6.2831853f) * 57.29578f; };
            if (now - t.angle_log_ns > 500'000'000) {
                t.angle_log_ns = now;
                LOG_INFO(Core, "VR visceral test: try at {:.2f} m, it is {:.0f} deg off his "
                               "facing, it faces {:.0f} deg off him",
                         distance, wrap(to - mine), wrap(its - (to + 3.14159265f)));
            }
        }
        const char* skipped = nullptr;
        const s32 result = TryVisceralNow(player, true, skipped);
        ReportVisceral(player, 9000 + static_cast<u32>(t.done), true, result, skipped, now);
        if (result >= 0) {
            ++t.done;
            t.staggered_ns = 0;
            t.placed = false;
            t.next_ns = now + VisceralTestGapNs;
            LOG_INFO(Core, "VR visceral test: visceral {} of {} started (throw {})", t.done,
                     t.count, result);
        }
    } else if (t.spfx && t.staggered_ns != 0 && now - t.staggered_ns > 4'000'000'000) {
        t.staggered_ns = 0; // the stagger ran out without a visceral: placed and again
        t.placed = false;
        LOG_INFO(Core, "VR visceral test: no visceral within 4 s of the stagger; again");
    }
    if (!t.spfx && !open && t.staggered_ns != 0) {
        t.staggered_ns = 0; // the real stagger ended without a visceral: in front again, facing
        t.placed = false;   // him, before its next attack (it parried at an angle)
    }
}

u8* VisceralTestTarget() {
    return g_vtest.on ? g_vtest.target : nullptr;
}

// Whether a visceral is open: the character the hunter last hit (within VisceralTargetNs; the
// gun's parry shot or a charged swing) is alive within VisceralOpenM and carries a visceral
// SpEffect, the hunter not in a throw himself. Published for the presenter's heartbeat cue.
// VR_VISCERAL_TEST follows its target instead.
bool VisceralOpenTick(u8* player, s64 now) {
    VR::FeatureCost::Scope cost{VR::FeatureCost::VisceralOpen};
    auto& v = g_vwatch;
    s64 hit_ns = 0;
    u8* const target = LastPlayerHitTarget(hit_ns);
    // (Never the hunter himself: his own Molotov's blast is a hit of his on him.)
    u8* const followed = g_vtest.on && g_vtest.target != nullptr && IsChr(g_vtest.target)
                             ? g_vtest.target
                         : target != nullptr && target != player &&
                                 now - hit_ns < VisceralTargetNs && IsChr(target)
                             ? target
                             : nullptr;
    s32 effect = -1;
    float distance = 0.0f;
    s32 hp = -1;
    if (followed != nullptr) {
        u64 hash = 0;
        std::string ids;
        effect = VisceralEffectOf(followed, g_log >= 1 ? &hash : nullptr,
                                  g_log >= 1 ? &ids : nullptr);
        const B::Vec3 a = ChrPos(player);
        const B::Vec3 b = ChrPos(followed);
        distance = std::hypot(b.x - a.x, b.z - a.z);
        u8* const data = Module(followed, L::OffsetDataModule);
        hp = data != nullptr ? Read<s32>(data + L::OffsetHp) : -1;
        if (g_log >= 1 && (hash != v.effects_hash || followed != v.target)) {
            v.effects_hash = hash;
            LOG_INFO(Core, "VR melee: visceral watch: target {} hp {} {:.2f} m, SpEffects:{}",
                     fmt::ptr(followed), hp, distance, ids.empty() ? " none" : ids);
        }
    }
    const bool changed_target = followed != v.target;
    v.target = followed;
    u8* const throws = Module(player, L::OffsetThrowModule);
    u8* const node = throws != nullptr ? Read<u8*>(throws + L::OffsetThrowNode) : nullptr;
    const bool in_throw = Plausible(node) && Read<u8>(node + L::OffsetThrowState) != 0;
    const bool eligible = followed != nullptr && hp > 0 && distance <= VisceralOpenM && !in_throw;
    v.hit_ns = eligible && followed == target ? hit_ns : 0;
    const bool open = eligible && effect >= 0;
    if (open && (!v.open || changed_target)) {
        ++v.serial;
        v.open_ns = now;
        v.effect = effect;
        LOG_INFO(Core,
                 "VR melee: a visceral is open: target {} (SpEffect {}) {:.2f} m away, hp {}",
                 fmt::ptr(followed), effect, distance, hp);
    } else if (!open && v.open) {
        LOG_INFO(Core, "VR melee: the visceral closed after {:.2f} s ({})",
                 static_cast<double>(now - v.open_ns) * 1e-9,
                 in_throw          ? "the hunter's throw"
                 : followed == nullptr ? "no target"
                 : hp <= 0         ? "the target died"
                 : effect < 0      ? "the stagger ended"
                                   : "out of reach");
    }
    v.open = open;
    Combat::VisceralOpen pub{};
    pub.serial = v.serial;
    pub.open = open;
    pub.distance = distance;
    pub.target = open ? followed : nullptr;
    pub.ns = now;
    Combat::VisceralOpenChannel().Store(pub);
    return open;
}

// The game's R1 visceral check now (TryThrowAll, pad type R1): the ThrowParam id started or -1
// (`skipped`: why it was not called).
s32 TryVisceralNow(u8* player, bool fresh, const char*& skipped) {
    s32 result = -1;
    if (!VR::Melee::GetMeleeSettings().visceral) {
        skipped = "melee_visceral=0";
    } else if (!fresh) {
        skipped = "stale";
    } else if (VR::IsGameMenuOpen() || VR::CinematicActive()) {
        skipped = "menu or cinematic";
    } else {
        u8* const throws = Module(player, L::OffsetThrowModule);
        if (throws == nullptr || Read<u8*>(throws) != g_base + L::ThrowVtableRva ||
            Read<const u8*>(throws + L::OffsetOwner) != player) {
            skipped = "no throw module";
        } else {
            u8* const node = Read<u8*>(throws + L::OffsetThrowNode);
            if (Plausible(node) && Read<u8>(node + L::OffsetThrowState) != 0) {
                skipped = "already in a throw";
            } else if (!g_dry_run) {
                const u64 stage = BeginVisceralStage(player);
                result = g_try_throw(throws, PadTypeR1, 0);
                ConfirmVisceralStage(stage, result >= 0);
            }
        }
    }
    return result;
}

// The visceral reach (core/vr/visceral_intent.h PullMetres): a stab the game refused at an open
// visceral slides its target in to where the game takes it, when it is in front of the hunter and
// within his blade's reach. True: it slides (ask the check again while it comes).
bool StartVisceralPull(u8* player, const void* aimed, u32 reclaim = 0, s64 now = 0) {
    namespace T = M::Thrust;
    u8* const target = g_vwatch.target;
    // The stab's own target when the presenter knows it (another enemy stabbed: not this one);
    // never another hunter (co-op: the same class as ours, as HitPush), never a boss: the game's
    // own boss slots, as the spears' pins (its bar, asked until 2026-12-21, can be hidden in the
    // settings; and an ordinary enemy beside a boss may be pulled).
    if (!g_vwatch.open || target == nullptr || target == player || !IsChr(target) ||
        !PushInstalled() || (aimed != nullptr && aimed != target) ||
        Read<u8*>(target) == Read<u8*>(player) || !OrdinarySpearTarget(Read<u32>(target + 8)) ||
        RifleSpear::SpecialBossRow(Read<s32>(target + 0x70))) {
        return false;
    }
    // Too big for the push to move it (push_policy.h NoPushBelow: Amelia, the Cleric Beast).
    float radius = 0.0f;
    if (PushSizeOf(target, radius) < VR::Push::NoPushBelow) {
        return false;
    }
    u8* const own_physics = Module(player, 0x68);
    if (!Plausible(own_physics)) {
        return false;
    }
    const B::Vec3 me = ChrPos(player);
    const B::Vec3 at = ChrPos(target);
    const float dx = at.x - me.x, dz = at.z - me.z;
    const float distance = std::hypot(dx, dz);
    // His facing: physics yaw +0x1D4 faces (-sin yaw, -cos yaw) (VisceralTestTick's "in front").
    const float yaw = Read<float>(own_physics + 0x1D4);
    const float facing = std::atan2(-std::sin(yaw), -std::cos(yaw));
    const float off_deg = std::remainder(std::atan2(dx, dz) - facing, 6.2831853f) * 57.29578f;
    B::Vec3 base{}, tip{}, grip{};
    const char* how = nullptr;
    const float blade = MeleeBladeSegment(player, base, tip, how, &grip, nullptr)
                            ? B::Length(tip - grip)
                            : 0.0f;
    const float metres = T::PullMetres(distance, off_deg, at.y - me.y, blade, radius);
    if (!(metres > 0.0f) || !(distance > 0.0f)) {
        LOG_INFO(Core, "VR melee: visceral reach: no pull ({:.2f} m away, {:.0f} deg off his "
                       "facing, {:+.2f} m up; reach {:.2f} m for a {:.2f} m blade)",
                 distance, off_deg, at.y - me.y, T::PullReach(blade), blade);
        return false;
    }
    // Only the late opening may need to take back a checked, still unspent stab.
    if (reclaim && !g_reach_claim.TryPull(reclaim, now, g_thrust_retry_hold)) {
        return false;
    }
    if (!PushChr(target, -dx / distance, -dz / distance, metres, T::PullSeconds)) {
        if (reclaim) {
            g_thrust_retry_hold.Store({});
        }
        return false;
    }
    LOG_INFO(Core, "VR melee: visceral reach: the target slides in {:.2f} m (from {:.2f} m, {:.0f} "
                   "deg off his facing; reach {:.2f} m for a {:.2f} m blade, its radius {:.2f} m) "
                   "over {:.0f} ms",
             metres, distance, off_deg, T::PullReach(blade), blade, radius,
             T::PullSeconds * 1000.0f);
    return true;
}

void ReportVisceral(u8* player, u32 serial, bool thrust, s32 result, const char* skipped,
                    s64 now) {
    if (result >= 0) {
        g_stats.viscerals.fetch_add(1, std::memory_order_relaxed);
        Combat::PushMeleeEvent({Combat::MeleeEventKind::Visceral, serial,
                                static_cast<float>(result), thrust ? 1.0f : 0.0f, now, ""});
        LOG_INFO(Core, "VR melee: #{} VISCERAL{}: the game's throw {} started (thread '{}')",
                 serial, thrust ? " (a thrust)" : "", result, Common::GetCurrentThreadName());
    } else if (g_log >= 1 || thrust) {
        // The HKS's throw-attack type ([[chr+0x58]+0x38]+0x64: 1 in idle, walk, run, dash and
        // guard; the visceral rows want 1) tells a refused check apart from no target.
        const u8* hks = HksState(player);
        LOG_INFO(Core, "VR melee: #{} {}visceral check: {} (throw-attack type {})", serial,
                 thrust ? "thrust: " : "",
                 skipped != nullptr ? skipped : "TryThrowAll -1 (none possible)",
                 hks != nullptr ? static_cast<int>(Read<u8>(hks + OffsetThrowAttackType)) : -1);
    }
}

void MeleeSiteA(u8* player) {
    if (player == nullptr || g_base == nullptr) {
        g_early_thrust.Reset();
        return;
    }
    const s64 now = NowNs();
    if (g_blood_blast_cost) {
        g_blood_blast_cost = false;
        const bool added = AddPlayerEffect(player, VR::BloodBlast::SelfSpEffect);
        LOG_INFO(Core, "VR bloodletter: the blast's cost on the hunter (SpEffect {}) {}",
                 VR::BloodBlast::SelfSpEffect, added ? "added" : "NOT added");
    }
    ChikageDashTick(player, now); // the Chikage draw's dash (chikage.h DashM)
    if (g_installed) {
        TelegraphTick(player, now); // a swing the enemies may read: the game's attack notice
    }
    if (g_ai_log) {
        AiWatchTick(player, now);
        SpfxWatchTick(player, now); // VR_MELEE_AI_SPFX (tests)
    }
    if (!g_installed || !g_visceral) {
        g_thrust_wait.store(false, std::memory_order_relaxed);
        g_early_thrust.Reset();
        g_thrust_retry.Reset();
        g_thrust_retry_hold.Store({});
        return;
    }
    const auto& ms = VR::Melee::GetMeleeSettings();
    // Physical viscerals: the presenter's thrusts (visceral_thrust=1). A swing never starts one
    // then (visceral_swing=0): a new window waits for its verdict while a visceral is open.
    const bool open = ms.visceral_thrust && VisceralOpenTick(player, now);
    VisceralTestTick(player, open, now); // VR_VISCERAL_TEST (tests)
    Combat::ThrustState th{};
    const bool thrust_mode = ms.visceral_thrust && Combat::ThrustChannel().Load(th) &&
                             th.enabled && th.ns > 0 && now >= th.ns &&
                             now - th.ns < ThrustStateMaxAgeNs;
    const bool swing_only_thrust = thrust_mode && !ms.visceral_swing;
    g_thrust_wait.store(swing_only_thrust && open, std::memory_order_relaxed);
    Combat::MeleeWindow w{};
    const bool have_w = Combat::LatestMeleeWindow(w) && w.serial != 0;
    namespace T = M::Thrust;
    const bool fresh = have_w && now >= w.ns && now - w.ns < WindowMaxAgeNs &&
                       (w.open || (w.close_ns != 0 && now - w.close_ns <= StaleCloseNs));
    const bool this_thrust =
        have_w && (th.thrust_window == w.serial ||
                   (w.open && th.verdict_window == w.serial &&
                    th.verdict == static_cast<u8>(T::Verdict::Thrust)));
    Combat::VisceralOpen opening{};
    opening.serial = g_vwatch.serial;
    opening.open = open;
    opening.target = open ? g_vwatch.target : nullptr;
    opening.ns = now;
    const auto finish_retry = [&](bool taken = false) {
        if (g_thrust_retry.Pulling() && !taken) {
            LOG_INFO(Core, "VR melee: visceral reach: the pulled target was not taken");
        }
        if (g_thrust_retry.hold.window != 0) {
            g_visceral_checked.store(g_thrust_retry.hold.window, std::memory_order_release);
        }
        g_thrust_retry.Reset();
        g_thrust_retry_hold.Store({});
    };
    if (g_thrust_retry.Active()) {
        // A thrust can precede its ordinary melee window. Bind only that thrust's window;
        // a replacement/closed window cancels the retry instead of delaying another attack.
        const bool window_ok =
            g_thrust_retry.Pulling()
                ? g_thrust_retry.AcceptPullWindow(
                      w.serial,
                      fresh && !w.aborted && (w.open || g_thrust_retry.NewSince(w.serial)),
                      this_thrust, T::StrokeVerdict(th, w.serial))
                : g_thrust_retry.AcceptWindow(w.serial, fresh && w.open && !w.aborted, this_thrust);
        if (!swing_only_thrust || !ms.visceral || !window_ok ||
            !g_thrust_retry.Keep(player, th, opening, now)) {
            finish_retry();
        } else {
            if (g_thrust_retry.Due(now)) {
                const char* skipped = nullptr;
                const s32 result = TryVisceralNow(player, true, skipped);
                if (result >= 0 || skipped != nullptr || g_dry_run) {
                    ReportVisceral(player, g_thrust_retry.hold.window, true, result, skipped, now);
                    finish_retry(result >= 0);
                }
            }
            if (g_thrust_retry.Active()) {
                g_thrust_retry_hold.Store(g_thrust_retry.hold);
                return;
            }
        }
    }
    // A normal hit is never delayed for a possible future opening. Reconsider only the
    // same rejected stab, while it is still moving forward and no other stroke took over.
    const auto early_window_ok = [&] {
        if (!this_thrust) {
            return T::EarlyThrust::AwaitingWindow(th, have_w, w.close_ns);
        }
        return fresh && w.open && !w.aborted && !w.stroke_interrupted &&
               !w.hand_tracking_lost && !w.armed;
    };
    bool reconsider = false;
    if (g_early_thrust.Active()) {
        if (!swing_only_thrust || !ms.visceral || !early_window_ok()) {
            g_early_thrust.Reset();
        } else {
            reconsider = g_early_thrust.Take(player, g_vwatch.target, g_vwatch.hit_ns, th,
                                             this_thrust ? w.serial : 0, open, now);
        }
    }
    if (thrust_mode && (th.thrust_serial != g_thrust_handled || reconsider)) {
        const bool first = g_thrust_handled == 0 && now - th.thrust_ns >= ThrustMaxAgeNs;
        g_thrust_handled = th.thrust_serial;
        if (!first) {
            const char* skipped = nullptr;
            const s32 result = TryVisceralNow(player, now - th.thrust_ns < ThrustMaxAgeNs, skipped);
            ReportVisceral(player, th.thrust_window, true, result, skipped, now);
            LOG_INFO(Core,
                     "VR melee: thrust {} ({:.2f} m/s, {:.0f} cm, window #{}, a "
                     "visceral {}open): {}",
                     th.thrust_serial, th.peak, th.travel * 100.0f, th.thrust_window,
                     open ? "" : "not ", result >= 0 ? "the visceral" : "none");
            if (!open && result < 0 && skipped == nullptr && !g_dry_run && swing_only_thrust &&
                early_window_ok()) {
                g_early_thrust.Remember(player, g_vwatch.target, g_vwatch.hit_ns, th,
                                        this_thrust ? w.serial : 0, now);
            }
            // Too far for the game: the target slides in and the check is asked again.
            const bool retry_window =
                (!this_thrust && (!have_w || !w.open)) ||
                (this_thrust && fresh && w.open && !w.aborted &&
                 w.serial != g_visceral_checked.load(std::memory_order_relaxed));
            if (result < 0 && skipped == nullptr && !g_dry_run && swing_only_thrust && open &&
                (retry_window || reconsider) && g_pulls.Allows(opening.serial) &&
                StartVisceralPull(player, th.target, reconsider && this_thrust ? w.serial : 0, now)) {
                g_pulls.Count(opening.serial);
                g_thrust_retry.BeginPull(player, opening, this_thrust ? w.serial : 0, now, w.serial);
                g_thrust_retry_hold.Store(g_thrust_retry.hold);
                return;
            }
            // A failed *native* check may simply have been early. Keep it bounded and
            // tied to this forward motion/opening; do not reopen a window already checked.
            if (result < 0 && skipped == nullptr && !g_dry_run && swing_only_thrust &&
                T::ForwardIntent(th, opening, now) &&
                th.motion_verdict == static_cast<u8>(T::Verdict::Thrust) &&
                ((!this_thrust && (!have_w || !w.open)) ||
                 (this_thrust && fresh && w.open && !w.aborted &&
                  w.serial != g_visceral_checked.load(std::memory_order_relaxed)))) {
                g_thrust_retry.Begin(player, th, opening, this_thrust ? w.serial : 0, now);
                g_thrust_retry_hold.Store(g_thrust_retry.hold);
                return;
            }
            if (this_thrust) {
                g_visceral_checked.store(w.serial, std::memory_order_release); // checked now
            }
        }
    }
    if (!have_w || w.serial == g_visceral_checked.load(std::memory_order_relaxed)) {
        return;
    }
    if (swing_only_thrust) {
        const T::Verdict verdict = th.verdict_window == w.serial
                                       ? static_cast<T::Verdict>(th.verdict)
                                       : T::Verdict::Pending;
        if (verdict == T::Verdict::Pending && open && fresh && w.open) {
            return; // the thrust verdict first (the pose tick waits ThrustWaitFrames for it)
        }
        if (verdict != T::Verdict::Thrust) {
            g_visceral_checked.store(w.serial, std::memory_order_release);
            if (open) {
                LOG_INFO(Core,
                         "VR melee: #{} a swing at an open visceral: it hits as a swing "
                         "(visceral_thrust=1: a thrust starts the visceral; {} {})",
                         w.serial, T::VerdictName(verdict),
                         th.verdict_window == w.serial && th.why != nullptr ? th.why : "");
            }
            return;
        }
        if (th.thrust_serial != 0 && th.thrust_serial == g_thrust_handled) {
            // The event (including its bounded retry) owns this thrust. A window published
            // after the event must not start a second, unbounded native attempt.
            g_visceral_checked.store(w.serial, std::memory_order_release);
            return;
        }
    }
    const char* skipped = nullptr;
    const s32 result = TryVisceralNow(player, fresh, skipped);
    ReportVisceral(player, w.serial, swing_only_thrust, result, skipped, now);
    // A thrust's window the game refused, too far: the target slides in, asked again.
    if (result < 0 && skipped == nullptr && !g_dry_run && swing_only_thrust && open && fresh &&
        w.open && !w.aborted && g_pulls.Allows(opening.serial) &&
        StartVisceralPull(player, th.verdict_window == w.serial ? th.target : nullptr)) {
        g_pulls.Count(opening.serial);
        g_thrust_retry.BeginPull(player, opening, w.serial, now, w.serial);
        g_thrust_retry_hold.Store(g_thrust_retry.hold);
        return;
    }
    g_visceral_checked.store(w.serial, std::memory_order_release);
}

// Game:Main final-damage callback. Every capsule on a swing shares its roll and one launch.
static void TryFreeArmFling(u32 serial, u8* res, u8* target, u32 handle, s32 bid,
                            float damage, s64 now) {
    namespace H = AmygdalanHook;
    static u32 last_fling{};
    if (g_dry_run || !g_stake_geometry || !H::Active() || !H::WildStrike(serial) ||
        last_fling == serial || !Plausible(target))
        return;
    const auto intent = VR::Whip::LatestSwingInput(now, H::MaxAgeNs);
    if (intent.arm_trigger != VR::Whip::ArmTrigger::Open || intent.arm_speed < 3.f) return;
    const auto arm = ArmLashNow(now);
    ArmStroke s{};
    if (!arm.lashing || !g_arm_stroke.Load(s) || s.player != reinterpret_cast<u64>(MainPlayer()) ||
        now < s.sample || now - s.sample > H::MaxAgeNs) return;
    const u8* entry = HitEntry(handle, bid);
    if (!entry) return;
    const auto section = H::Section(Read<s32>(entry + 0x188), Read<s32>(entry + 0x18C));
    const auto* enemy_data = Module(target, L::OffsetDataModule);
    if (section == H::LashSection::None || !enemy_data ||
        static_cast<float>(Read<s32>(enemy_data + OffsetHp)) <= damage) return;
    const B::Vec3 hit{Read<float>(res + ResPosition), Read<float>(res + ResPosition + 4),
                      Read<float>(res + ResPosition + 8)};
    if (!B::IsFinite(hit)) return;
    const bool outer = section == H::LashSection::Outer;
    const auto velocity = H::ContactVelocity(hit, s.middle, outer ? s.tip : s.root,
                                             s.old_middle, outer ? s.old_tip : s.old_root, s.dt);
    ArmHookInput flight{};
    flight.ns = now;
    flight.player = s.player;
    flight.space = s.space;
    flight.target = Read<u32>(target + 8);
    flight.scale = s.scale;
    flight.grip = arm.grip;
    flight.clear = true;
    const float kg = CapsuleKg(target, flight.target, s.scale);
    const auto launch = H::ThrowVelocity(velocity * (1.f / s.scale), kg);
    if (B::LengthSq(launch) <= 0.f || !BeginArmHook(target, flight, hit, -1.f, launch, true)) return;
    last_fling = serial;
    // Physics owns this flight; preserve the damage while suppressing the row's flinch.
    const s32 no_level{};
    const float no_knock{};
    std::memcpy(res + ResDamageLevel, &no_level, sizeof(no_level));
    std::memcpy(res + ResKnockback, &no_knock, sizeof(no_knock));
}

// A cast reserves both flexible sections. On a swing the inner section deals
// ordinary damage. Unknown capsules remain catch-only.
static bool ArmCatchOnly(const ArmLashState& arm, u32 handle, s32 bid, s64 now) {
    namespace H = AmygdalanHook;
    if (VR::Whip::LatestSwingInput(now, H::MaxAgeNs).arm_trigger != VR::Whip::ArmTrigger::Held) {
        return false;
    }
    const u8* const entry = g_stake_geometry ? HitEntry(handle, bid) : nullptr;
    const s32 first = entry ? Read<s32>(entry + 0x188) : -1;
    const s32 second = entry ? Read<s32>(entry + 0x18C) : -1;
    const bool ordinary = arm.refused || now < H::recovery_until.load(std::memory_order_relaxed) ||
                          H::ClubHit(first, second) ||
                          (arm.lashing && !arm.casting &&
                           H::Section(first, second) == H::LashSection::Inner);
    if (g_log >= 1) {
        LOG_INFO(Core, "VR Arm hook impact: {} (native dummies {} / {})",
                 ordinary ? "ordinary damage" : "catch only", first, second);
    }
    return !ordinary;
}

bool MeleeDamage(u8* res, u8* target, float* damage, DualBlades::LeanHit& blade_hit, s64& saif_swing_ns) {
    if (!g_physical || res == nullptr || damage == nullptr) {
        return false;
    }
    if (Read<s32>(res + ResBullet) == -1 && LeftMeleeHit(res, *damage, NowNs(), blade_hit)) {
        return true; // a left swing's hit (reported; its damage the game's, x a split blade's)
    }
    if (Read<s32>(res + ResHand) != HandRight || Read<s32>(res + ResBullet) != -1) {
        return false;
    }
    const s64 now = NowNs();
    const s32 bid = Read<s32>(res + ResBid);
    const u32 handle = Read<u32>(res + ResHandle);
    // The behavior id identifies the weapon, including upgrade levels.
    const s32 attack_variation = bid >= 100000000 ? (bid - 100000000) / 1000 : -1;
    ArmLashState arm{};
    bool arm_range = false;
    Attack a{};
    {
        std::scoped_lock lock{g_attack_mutex};
        Attack* found = FindAttack(bid, handle, now);
        if (found == nullptr) {
            // A whip's row has four capsules down its chain (core/vr/whip_moves.h); a hit by one
            // after the first comes with another handle: the attack is matched by its row. So is
            // the Kirkhammer's hammer form: its head is an attack of its own with another handle
            // (bloodborne_melee.h MeleeHitInfoByRowOf); unmatched, the head's hits had no impact
            // buzz, none of the swing's damage rules and counted as a miss, its stamina refunded
            // (the user's 2026-12-13 logs: 13 of 18 hammer hits).
            found = FindAttack(bid, 0, now);
            if (found != nullptr && !IsWhipRow(found->row) && !VR::Push::HammerAttackRow(bid) &&
                !(found->weapon_variation == 2500 && found->form_b)) {
                found = nullptr;
            }
        }
        if (found == nullptr) {
            if (BoomBlastBidLocked(bid, now)) {
                // The lit Boom Hammer's charged blast (core/vr/boom_blast.h): the game's damage.
                const u8* data = Plausible(target) ? Module(target, L::OffsetDataModule) : nullptr;
                LOG_INFO(Core, "VR melee: #{} Boom Hammer blast HIT tgt={} tgtHp={} dmg {:.2f} "
                               "(the game's), {:.0f} ms after the explosion",
                         g_boom.serial, fmt::ptr(target),
                         data != nullptr ? Read<s32>(data + OffsetHp) : -1, *damage,
                         static_cast<double>(now - g_boom.hit_ns) * 1e-6);
            }
            if (g_ai_log) {
                // TEST (VR_MELEE_AI_LOG): a right-hand hit that is no swing's, beside the swings
                // of the last seconds.
                std::string known;
                for (const Attack& k : g_attacks) {
                    if (k.serial != 0 && now - k.created_ns < 3'000'000'000) {
                        known += fmt::format(
                            " [#{} bid {} handle {:#x} made {} ms ago, {}]", k.serial, k.bid,
                            k.handle, (now - k.created_ns) / 1'000'000,
                            k.ended_ns == 0 ? std::string{"live"}
                                            : fmt::format("ended {} ms ago",
                                                          (now - k.ended_ns) / 1'000'000));
                    }
                }
                LOG_INFO(Core, "VR melee: TEST a right-hand hit matched no swing: bid {} handle "
                               "{:#x} atk {}; swings:{}",
                         bid, handle, Read<s32>(res + ResAtkParam),
                         known.empty() ? " none" : known);
            }
            return false;
        }
        // A wound-up swing that lands before its verdict: this hit is a heavy's only once the
        // hand has reached its weapon's own heavy speed in the stroke so far (M::HitIsLight);
        // slower, this hit is a light's. Nothing of that is kept: a later hit of the same swing
        // asks again with the peak by then, and the classifier's verdict stays the swing's own
        // (the window's heavy wait and charges follow that alone).
        bool early_light = false;
        if (!found->transform && !found->verdict_light && found->kind == M::MoveKind::Heavy) {
            Combat::MeleeWindow live{};
            const bool same = Combat::LatestMeleeWindow(live) && live.serial == found->serial;
            if (same && live.verdict_known) {
                // (The verdict can be a frame ahead of the game's update, which syncs it.)
                found->verdict_known = true;
                found->verdict_light = live.verdict == 0;
            }
            const float peak = std::max(found->force_peak, same ? live.force_peak : 0.0f);
            early_light = !found->verdict_light &&
                          M::HitIsLight(found->kind, found->verdict_known, peak,
                                        found->heavy_speed, found->armed,
                                        static_cast<float>(now - found->created_ns) * 1e-9f);
            if (early_light) {
                LOG_INFO(Core, "VR melee: #{} lands before its verdict, the hand at {:.2f} m/s of "
                               "the {:.2f} its heavy takes: this hit is a light's",
                         found->serial, peak, found->heavy_speed);
            }
        }
        if (found->sense_saw_contact && !found->ended_ns && Plausible(target) &&
            std::isfinite(*damage) && *damage > 0.0f) {
            const u32 victim = Read<u32>(target + 0x08);
            if (VR::ShamanBlade::CharacterHandle(victim))
                g_saw_hit_receipt.store(VR::Tricks::SawHitReceipt(found->serial, victim),
                                        std::memory_order_relaxed);
        }
        found->hit_light = early_light;
        // A whip form's move (whip_pace, core/vr/whip_damage.h PaceMeter): the window's share of a
        // full hit at the game's own pace (less the share of its move's recovery it came early by);
        // set by its first hit that deals damage, the same for every enemy and capsule after it.
        if (found->whip_variation >= 0 && found->pace < 0.0f && VR::Whip::GetWhipSettings().pace &&
            std::isfinite(*damage) && *damage > 0.0f) {
            // (The attack's own kind: one pace for all its hits, so not this hit's early light.)
            const M::MoveKind kind = found->verdict_light ? M::MoveKind::Light : found->kind;
            found->pace = g_whip_pace.Pay(
                VR::Whip::PaceTime(found->contact_hold, found->created_ns, now),
                VR::Whip::WhipPaceRecover(found->whip_variation, static_cast<std::size_t>(kind)));
        }
        a = *found;
        a.verdict_light = a.verdict_light || early_light; // (this hit's own copy)
        // A grab can touch an enemy without dealing a hit. Reject it before recording
        // strong contact, using the same lash sample as the distance check below.
        arm_range = !a.transform && ArmWhipForm(attack_variation, a.form_b);
        const bool arm_attack = !a.transform && a.form_b && a.weapon_variation == 2500;
        if (arm_range || arm_attack) {
            arm = ArmLashNow(now);
            if (arm_attack && ArmCatchOnly(arm, handle, bid, now)) {
                *damage = 0.0f;
                return true;
            }
        }
        // Record strong contact under the same lock as the hit verdict. Finalize can
        // run before the damage totals are published under the second lock below.
        if (a.kind != M::MoveKind::Light && !a.verdict_light) {
            found->strong_contact = true;
        }
    }
    if (a.form_b && !a.transform && DualBlades::IsDualBlades(a.weapon_variation)) {
        blade_hit = {a.created_ns, a.weapon_variation, false};
    }
    // The first enemy a lit heavy or charged swing hits arms its explosion (core/vr/boom_blast.h).
    ArmBoomBlast(a,
                 {Read<float>(res + ResPosition), Read<float>(res + ResPosition + 4),
                  Read<float>(res + ResPosition + 8)},
                 "an enemy", now);
    const auto& ms = VR::Melee::GetMeleeSettings();
    Combat::MeleeWindow w{};
    const bool have_w = Combat::LatestMeleeWindow(w) && w.serial == a.serial;
    // (A whip's chain still lashes after its window closed: its hits take the speed of the chain's
    // own tip, mapped onto a blade's scale: core/vr/whip_spin.h BladeEquivalentTip.)
    const WhipChainState chain = IsWhipRow(a.row) ? WhipChainNow(now) : WhipChainState{};
    const float tip =
        chain.applies && chain.tip > 0.0f ? VR::Whip::BladeEquivalentTip(chain.tip)
                      : std::max(have_w ? (IsWhipRow(a.row) ? std::max(w.tip_speed, w.tip_peak)
                                                            : w.tip_speed)
                                        : 0.0f,
                                 a.tip);
    // The two-handed grip's swing (core/vr/two_hand_grip.h): in the HIT line's factor.
    const float two_hand = VR::TwoHand::CombineSwingFactor(
        a.two_hand, have_w ? std::clamp(w.two_hand, 0.5f, 2.0f) : 1.0f);
    // The speed scale of this kind of swing (melee_window.h SwingDamageConfig).
    const bool two_handed = a.two_handed || (have_w && w.two_handed);
    const bool hand_tracking_lost = have_w ? w.hand_tracking_lost : a.hand_tracking_lost;
    M::DamageConfig cfg = M::SwingDamageConfig(IsWhipRow(a.row), two_handed,
                                               hand_tracking_lost ? 0.0f : ms.weak_arm_speed);
    cfg.speed =
        !a.saw && !a.powered && !a.blood_blast && ms.speed_damage &&
        (have_w || a.tip > 0.0f || (chain.applies && chain.tip > 0.0f));
    // The combo budget sets the rate instead; a whip form's own moves: their pace (whip_pace).
    const bool whip_paced = a.pace >= 0.0f;
    const float whip_pace = whip_paced ? a.pace : 1.0f;
    cfg.cadence = !a.saw && !whip_paced && (!ms.budget || a.flick);
    // The bonus's arm: the swing's peak hand speed (no window: the blade's alone).
    const float hand_peak = have_w ? w.hand_peak : a.hand_peak;
    float factor = M::DamageFactor(tip, a.since_counted_s, a.kind, cfg, hand_peak);
    if (two_hand != 1.0f && a.support_damage == 1.0f) {
        factor *= two_hand;
        LOG_INFO(Core, "VR melee: #{} two-handed swing: x{:.2f} (in the HIT line's factor)",
                 a.serial, two_hand);
    }
    float row_factor = 1.0f;
    if (!a.transform && a.verdict_light && a.light != nullptr && a.row != nullptr &&
        a.row->mv > 0) {
        // A wound-up swing the classifier judged light: the light row's motion value.
        row_factor = static_cast<float>(a.light->mv) / static_cast<float>(a.row->mv);
    }
    // A plunge after a deep enough fall (core/vr/plunge.h): the fall is its speed.
    const float plunge_factor =
        a.plunge ? VR::Melee::Plunge::DamageFactor(a.drop_m, PlungeConfig()) : 1.0f;
    if (plunge_factor > 1.0f) {
        factor = std::max(factor, 1.0f);
        LOG_INFO(Core, "VR melee: #{} PLUNGE hit after a {:.2f} m fall: x{:.2f}", a.serial,
                 a.drop_m, plunge_factor);
    }
    float contact_distance = -1.0f;
    float range_factor = 1.0f;
    // Use each enemy's actual collision point. Two enemies hit by the same sweep
    // can therefore take different damage, even with the tip fully extended.
    // The Beast Cutter's chain: 10 points a metre beyond 1.5 m. A heavy or charged hit of the
    // Cutter's or the Threaded Cane's whip: 20 points a metre, floor 40% (whip_damage.h; the
    // user, 2026-12-01: a whip's heavies come easily, so they pay more for reach; the 40% floor
    // and the charged attacks counting as heavies approved the same day; 16% was tried on paper
    // and 20% kept). The Cane's lights have no falloff, so they never enter here.
    const bool whip_heavy = !a.verdict_light &&
                            (a.kind == M::MoveKind::Heavy || a.kind == M::MoveKind::Charged);
    if (chain.applies && chain.variation == attack_variation &&
        (attack_variation == 2400 || (attack_variation == 2200 && whip_heavy))) {
        const B::Vec3 contact{Read<float>(res + ResPosition), Read<float>(res + ResPosition + 4),
                              Read<float>(res + ResPosition + 8)};
        if (B::IsFinite(contact) && B::IsFinite(chain.grip)) {
            contact_distance = B::Length(contact - chain.grip);
            range_factor = VR::Whip::ContactDamageFactor(attack_variation, true, contact_distance,
                                                         whip_heavy);
        }
    } else if (arm_range) {
        // The Arm's whip form: the same falloff, from its hand (ArmWhipForm).
        const B::Vec3 contact{Read<float>(res + ResPosition), Read<float>(res + ResPosition + 4),
                              Read<float>(res + ResPosition + 8)};
        if (arm.valid && B::IsFinite(contact)) {
            contact_distance = B::Length(contact - arm.grip);
            range_factor = VR::Whip::ContactDamageFactor(attack_variation, true, contact_distance);
        }
    }
    const float before = *damage;
    // Apply after plunge minimums. A late grab cannot upgrade an attack begun unsupported.
    factor *= a.support_damage;
    factor *= a.damage_scale; // the split blades' (a honed one's: core/vr/dual_blades.h)
    factor *= a.row_scale;    // a row of ours (the Bowblade's charged swing, its arrow)
    if (a.grind) {
        // The wheel's grind: a little harder than the row's own (VR::WheelRev::GrindDamageScale),
        // in the factor so the felt hit, the tally and the HIT line carry it too.
        factor *= VR::WheelRev::GrindDamageScale;
    }
    float after = before;
    // The hit's feel (the presenter's impact: its strength from the damage, a knock under 1): the
    // damage before a whip's pace, so every lash that lands feels as it did before whip_pace (the
    // pace is the game's damage per second, not a weaker blow on the hand).
    float felt = before;
    if (std::isfinite(before) && before > 0.0f) {
        felt = before * factor * row_factor * plunge_factor * range_factor;
        after = felt * whip_pace;
        if (a.chikage_coat && Combat::ChikageBloodBonus(a.chikage_coat, now, after, a.serial)) {
            // The first swing that lands after the draw (the user, 2026-12-02: "the first attack
            // after the scabbard pull, do 10% more dmg, but only once and without losing the
            // blood visual effect").
            const float pct = VR::Tricks::GetTrickSettings().chikage_first_hit_pct;
            const float bonus = VR::Chikage::BloodScale(pct);
            after *= bonus;
            felt *= bonus;
            if (g_log >= 1)
                LOG_INFO(Core, "VR chikage: #{} the first hit after the draw: +{:.0f}% ({:.0f} -> {:.0f})",
                         a.serial, pct, after / bonus, after);
        }
        *damage = after;
    }
    // A weak arm's light hit (melee_weak_arm_speed: a wrist flick, M::WeakArm) never staggers:
    // its hit reaction and knock-back off, the enemy's own move carries on (as the wheel's grind,
    // the Arm's fling and the spear's impale do). Its damage cut is in `factor` already.
    const bool light_hit = a.kind == M::MoveKind::Light || a.verdict_light;
    const bool weak_arm = cfg.speed && light_hit && !a.transform && !a.flick && !a.plunge &&
                          M::WeakArm(hand_peak, cfg);
    // Even a fast rear cut deals no poise damage. Keep weak-arm scoring independent
    // so a deliberate short-blade attack still gets its normal health damage.
    const bool rear = M::Rakuyo::IsRear(a.weapon_variation, a.form_b, a.row);
    s32 weak_level = 0;
    if (weak_arm || rear) {
        weak_level = Read<s32>(res + ResDamageLevel);
        const s32 no_level = 0;
        const float no_knock = 0.0f;
        std::memcpy(res + ResDamageLevel, &no_level, sizeof(no_level));
        std::memcpy(res + ResKnockback, &no_knock, sizeof(no_knock));
    }
    const float hitstop = a.row != nullptr ? a.row->hitstop : 0.09f;
    const bool score = cfg.speed && !a.saw && !a.grind && !a.blood_blast;
    const auto profile = score ? M::StreakFor(a.weapon_variation, a.form_b) : M::StreakProfile{};
    const bool large = profile.size == M::StreakSize::Large;
    const bool charged = M::FullyChargedHit(a.kind, a.transform, a.verdict_light);
    M::StreakEffect effect{};
    {
        std::scoped_lock lock{g_attack_mutex};
        for (Attack& r : g_attacks) {
            if (r.serial == a.serial && r.created_ns == a.created_ns) {
                // Same lock and attack as the tally, including the hammer head's second handle.
                if (score) {
                    r.streak.Record(g_right_weak, weak_arm, after, now, profile.large_recovery_s);
                    effect = r.streak.Effect(profile.size, charged, weak_arm, hand_peak, cfg);
                }
                if (effect.damage < 1.0f && after > 0.0f && std::isfinite(after)) {
                    factor *= effect.damage;
                    felt *= effect.damage;
                    after *= effect.damage;
                    *damage = after;
                }
                if (a.weapon_variation == 2500 && !a.transform && !a.plunge &&
                    !g_dry_run && Plausible(target) && Read<const u8*>(target) == g_base + EnemyInsVtableRva) {
                    const auto* hp = Module(target, L::OffsetDataModule);
                    if (hp && std::isfinite(after) && after >= 1.f)
                        ArmHunger::outgoing.Store({now, reinterpret_cast<u64>(MainPlayer()),
                            reinterpret_cast<u64>(target), Read<u32>(target + 0x08),
                            Read<s32>(hp + OffsetHp), light_hit ? ArmHunger::Chip(after) : 0});
                }
                ++r.hits;
                r.damage += after;
                break;
            }
        }
    }
    if (rear) {
        constexpr float no_poise = 0.f;
        std::memcpy(res + ResSuperArmorDamage, &no_poise, sizeof(no_poise));
    } else if (effect.poise < 1.0f) {
        const float poise = Read<float>(res + ResSuperArmorDamage);
        if (std::isfinite(poise) && poise > 0.0f) {
            const float less = poise * effect.poise;
            std::memcpy(res + ResSuperArmorDamage, &less, sizeof(less));
        }
    }
    if (!weak_arm && !rear && effect.reaction_position > 0) {
        // Deep in a streak the hit staggers less (M::StreakReaction) and knocks back less.
        const s32 level = Read<s32>(res + ResDamageLevel);
        const s32 lighter = M::StreakReaction(level, effect.reaction_position, large);
        if (lighter != level)
            std::memcpy(res + ResDamageLevel, &lighter, sizeof(lighter));
        const float knock = Read<float>(res + ResKnockback);
        if (effect.knockback < 1.0f && std::isfinite(knock) && knock > 0.0f) {
            const float less = knock * effect.knockback;
            std::memcpy(res + ResKnockback, &less, sizeof(less));
        }
        if (effect.damage < 1.0f || lighter != level)
            LOG_INFO(Core, "VR melee: #{} streak {}{}: damage x{:.2f}, poise x{:.2f}, reaction {} -> {}",
                     a.serial, effect.reaction_position, large ? " (large weapon)" : "",
                     effect.damage, effect.poise, level, lighter);
    }
    g_stats.hits.fetch_add(1, std::memory_order_relaxed);
    if (g_ai_god_lives) {
        // TEST (VR_MELEE_AI_GOD=2): the enemy lives through this hit, whatever it deals.
        if (u8* const cd = Module(target, L::OffsetDataModule); cd != nullptr) {
            const s32 hp = Read<s32>(cd + OffsetHp);
            if (hp > 1 && std::isfinite(*damage) && *damage >= static_cast<float>(hp)) {
                *damage = static_cast<float>(hp - 1);
            }
        }
    }
    if (a.spear_charge && !a.plunge && !a.flick && !a.transform)
        TrySpearHit(a, target, res, *damage, now);
    // DamageStep checks the final whole-HP damage after the remaining modifiers.
    if (a.weapon_variation == VR::SaifHaste::Variation && !g_dry_run && IsChr(target))
        saif_swing_ns = a.window_open_ns;
    if (a.weapon_variation == 2500 && a.form_b && !a.transform && *damage > 0.f)
        TryFreeArmFling(a.serial, res, target, handle, bid, *damage, now);
    if (a.grind) {
        // The spinning wheel drives it back a little (the final-damage detour's HitPush, after
        // this: core/vr/bloodborne_push.h). The hit's own reaction off (the user, 2026-11-29: "I
        // do not want to stagger just to push them back a bit"): the record carries the row's
        // damage level and knock-back; both 0, the enemy's own clip carries on and only our push
        // moves it. Only when the record reads as the row (else left as the game made it, said
        // once).
        // Now and then (VR::WheelRev::GrindFlinch) a small flinch (FlinchLevel).
        static VR::WheelRev::GrindFlinch flinch; // (Game:Main, as this detour)
        const s32 level = Read<s32>(res + ResDamageLevel);
        const float knock = Read<float>(res + ResKnockback);
        if (level == VR::WheelRev::GrindRowLevel &&
            std::abs(knock - VR::WheelRev::GrindRowKnockbackM) < 1e-4f) {
            const s32 no_level = flinch.Hit(reinterpret_cast<u64>(target), now)
                                     ? VR::WheelRev::FlinchLevel
                                     : 0;
            const float no_knock = 0.0f;
            std::memcpy(res + ResDamageLevel, &no_level, sizeof(no_level));
            std::memcpy(res + ResKnockback, &no_knock, sizeof(no_knock));
        } else {
            static std::atomic<bool> said{false};
            if (!said.exchange(true)) {
                LOG_WARNING(Core, "VR wheel grind: the hit record does not read as the grinding "
                                  "row (level {} knock-back {:.2f}): its reaction left as it is",
                            level, knock);
            }
        }
    }
    // The Chikage's blood off the blade in the enemy (chikage.h NoteHit).
    if (a.weapon_variation == 200 && !a.transform) {
        VR::Chikage::NoteHit(now, a.kind == M::MoveKind::Charged ? 3
                                  : a.kind == M::MoveKind::Heavy ? 2
                                                                 : 1);
        if (a.chikage_draw) {
            VR::Chikage::g_draw_hit_ns.store(now, std::memory_order_release);
        }
    }
    g_bite_wall.store(false, std::memory_order_relaxed);
    g_bite_hold.store(std::clamp(hitstop * 0.8f, 0.05f, 0.1f), std::memory_order_relaxed);
    g_bite_ns.store(now, std::memory_order_release);
    const auto event = a.saw ? Combat::MeleeEventKind::GrindHit : Combat::MeleeEventKind::Hit;
    Combat::PushMeleeEvent({event, a.serial, felt, hitstop, now, "",
                            a.damage_scale,
                            !a.verdict_light && a.kind != M::MoveKind::Light});
    const u8* data = Plausible(target) ? Module(target, L::OffsetDataModule) : nullptr;
    LOG_INFO(Core,
             "VR melee: #{} HIT {}{} bid={} atk={} tgt={} tgtHp={} dmg {:.2f}->{:.2f} x{:.3f} (tip "
             "{:.1f} m/s, hand {:.1f} -> speed x{:.2f}, cadence {:.2f} s -> x{:.2f}{}) {:.0f} ms "
             "after the open, t={:.3f}",
             a.serial, a.transform ? "TRANSFORM ATTACK " : "", M::MoveKindName(a.kind), bid,
             Read<s32>(res + ResAtkParam), fmt::ptr(target),
             data != nullptr ? Read<s32>(data + OffsetHp) : -1, before, after,
             factor * row_factor * range_factor * whip_pace,
             tip, hand_peak, cfg.speed ? M::SpeedFactor(tip, cfg, hand_peak) : 1.0f,
             a.since_counted_s,
             cfg.speed && cfg.cadence
                 ? M::CadenceFactor(a.since_counted_s, M::RecoverSeconds(a.kind))
                 : 1.0f,
             (row_factor != 1.0f ? fmt::format(", judged light x{:.2f}", row_factor)
                                 : std::string{}) +
                 (chain.applies && chain.tip > 0.0f
                      ? fmt::format(", the whip's tip {:.1f} m/s", chain.tip)
                                : std::string{}) +
                 (contact_distance >= 0.0f
                      ? fmt::format(", contact {:.2f} m -> range x{:.2f}", contact_distance, range_factor)
                      : std::string{}) +
                 (whip_paced ? fmt::format(", whip pace x{:.2f}", whip_pace) : std::string{}) +
                 (weak_arm ? fmt::format(", weak arm {:.1f} m/s: no stagger (reaction {} -> 0)",
                                         hand_peak, weak_level)
                           : std::string{}) +
                 (a.damage_scale != 1.0f
                      ? fmt::format(", split blades x{:.2f}", a.damage_scale)
                      : std::string{}) +
                 (a.row_scale != 1.0f
                      ? fmt::format(", {} x{:.2f}",
                                    M::Bowblade::IsArrowAttack(a.weapon_variation, a.form_b,
                                                               a.row ? a.row->judge : -1)
                                        ? "the Bowblade's arrow"
                                        : "the Bowblade's charged swing",
                                    a.row_scale)
                      : std::string{}),
             static_cast<double>(now - a.created_ns) * 1e-6, static_cast<double>(now) * 1e-9);
    return true;
}

bool MeleeLeftHitInfoOf(u8* res, MeleeHitInfo& out) {
    out = {};
    if (res == nullptr || Read<s32>(res + ResBullet) != -1) {
        return false;
    }
    const s32 bid = Read<s32>(res + ResBid);
    const u32 handle = Read<u32>(res + ResHandle);
    const s64 now = NowNs();
    u32 serial = 0;
    s32 variation = -1;
    float tip_peak = 0.0f, arc_peak = 0.0f;
    {
        std::scoped_lock lock{g_attack_mutex};
        const LeftTick& l = g_left;
        if (l.bid < 0 || bid != l.bid || handle != l.handle ||
            (!l.live && now - l.ended_ns > HitGraceNs) || !l.sure) {
            return false; // (a row still being tried: maybe the right claw's side)
        }
        serial = l.serial;
        if (!l.source.IsWeaponPart()) return false;
        variation = l.source.variation;
        tip_peak = l.tip_peak;
        arc_peak = l.arc_peak;
    }
    out.weapon_variation = variation;
    out.form_b = true; // Only the transformed right weapon has a left part.
    out.swing = true;
    out.serial = serial;
    out.kind = "light"; // (the left hand's swings are lights)
    out.left = true;
    // Its own swing's (kept for the attack), with its window's latest (a hit before an update
    // synced them).
    out.tip_peak = tip_peak;
    out.arc_deg = arc_peak / M::Deg;
    Combat::MeleeWindow w{};
    if (Combat::LatestMeleeWindowLeft(w) && w.serial == serial) {
        out.tip_speed = w.tip_speed;
        out.tip_peak = std::max({out.tip_peak, w.tip_peak, w.tip_speed});
        out.arc_deg = std::max(out.arc_deg, w.arc_peak / M::Deg);
    }
    return true;
}

void MeleeBiteAtLeast(float seconds) {
    if (!std::isfinite(seconds) || seconds <= 0.0f) {
        return;
    }
    float now = g_bite_hold.load(std::memory_order_relaxed);
    while (now < seconds &&
           !g_bite_hold.compare_exchange_weak(now, seconds, std::memory_order_relaxed)) {
    }
}

namespace {
bool HitInfoOf(u8* res, MeleeHitInfo& out, bool by_row);
} // namespace

bool ShieldBashHitOf(const u8* res, ShieldBashHit& out) {
    const BashMark mark = std::exchange(t_bash, BashMark{}); // once: never a later hit's
    if (res == nullptr || res != mark.res || Read<s32>(res + ResBid) != mark.bid ||
        Read<u32>(res + ResHandle) != mark.handle) {
        return false;
    }
    out = mark.hit;
    return true;
}

bool MeleeHitInfoOf(u8* res, MeleeHitInfo& out) {
    return HitInfoOf(res, out, false);
}

bool MeleeHitInfoByRowOf(u8* res, MeleeHitInfo& out) {
    return HitInfoOf(res, out, true);
}

namespace {
bool HitInfoOf(u8* res, MeleeHitInfo& out, bool by_row) {
    out = {};
    if (!g_installed || res == nullptr) {
        return false;
    }
    if (Read<s32>(res + ResHand) != HandRight || Read<s32>(res + ResBullet) != -1) {
        return false;
    }
    const s64 now = NowNs();
    {
        std::scoped_lock lock{g_attack_mutex};
        if (g_blade.valid && now >= g_blade.ns && now - g_blade.ns <= BladeTickMaxNs) {
            out.blade = true;
            out.base = g_blade.base;
            out.tip = g_blade.tip;
            out.base_vel = g_blade.base_vel;
            out.tip_vel = g_blade.tip_vel;
            out.blade_ns = g_blade.ns;
        }
    }
    if (!g_physical) {
        return false;
    }
    const s32 bid = Read<s32>(res + ResBid);
    const u32 handle = Read<u32>(res + ResHandle);
    Attack a{};
    {
        std::scoped_lock lock{g_attack_mutex};
        Attack* found = FindAttack(bid, handle, now);
        if (found == nullptr) {
            // A whip's capsules down the chain, the hammer's head (as MeleeDamage).
            found = FindAttack(bid, 0, now);
            if (found != nullptr && !by_row && !IsWhipRow(found->row) &&
                !VR::Push::HammerAttackRow(bid) &&
                !(found->weapon_variation == 2500 && found->form_b)) {
                found = nullptr;
            }
        }
        if (found == nullptr) {
            return false;
        }
        a = *found;
    }
    Combat::MeleeWindow w{};
    const bool have_w = Combat::LatestMeleeWindow(w) && w.serial == a.serial;
    out.weapon_variation = a.weapon_variation;
    out.form_b = a.form_b;
    out.two_handed = a.two_handed || (have_w && w.two_handed);
    out.swing = true;
    out.serial = a.serial;
    out.kind = M::MoveKindName(a.kind);
    out.transform = a.transform;
    // (A charged window the classifier judged light deals the light row: no charged kill. A hit
    // that landed before the verdict without the force was paid as a light's: its push, its sever
    // and its kill are a light's too.)
    const bool light = a.verdict_light || a.hit_light;
    out.charged = M::FullyChargedHit(a.kind, a.transform, light);
    out.knockdown_scale = a.streak.large.poise;
    out.heavy = a.kind == M::MoveKind::Heavy || a.kind == M::MoveKind::Charged;
    out.judged_light = light;
    out.chikage_draw = a.chikage_draw;
    out.ludwig_scrape = a.ludwig_scrape && !light;
    out.grind = a.grind;
    out.tip_speed = std::max(have_w ? w.tip_speed : 0.0f, a.tip);
    out.tip_peak = std::max({out.tip_speed, have_w ? w.tip_peak : 0.0f, a.tip_peak});
    out.arc_deg = std::max(have_w ? w.arc_peak : 0.0f, a.arc_peak) / M::Deg;
    return true;
}
} // namespace

void MeleeBite(VR::Body::ModelTarget& right_target, s64 now_ns) {
    static s64 anchor_for = 0;
    static B::ModelTarget anchor{};
    const s64 at = g_bite_ns.load(std::memory_order_acquire);
    if (at == 0 || !VR::Melee::GetMeleeSettings().bite || now_ns < at || now_ns - at > 400 * Ms) {
        return;
    }
    if (at != anchor_for) {
        anchor_for = at;
        anchor = right_target; // where the blade was when it bit
    }
    const bool wall = g_bite_wall.load(std::memory_order_relaxed);
    const float since = static_cast<float>(now_ns - at) * 1e-9f;
    const float follow =
        wall ? M::BiteFollow(since, 0.06f, 0.12f, 0.25f)
             : M::BiteFollow(since, g_bite_hold.load(std::memory_order_relaxed), 0.08f, 0.5f);
    if (follow >= 1.0f) {
        return;
    }
    right_target.p = B::Lerp(anchor.p, right_target.p, follow);
    right_target.q = B::Slerp(anchor.q, right_target.q, follow);
}


// quick_use_wipe (core/vr/bloodborne_quickitems.cpp): the right weapon's blade as its own hit
// capsule has it, for the paper wiped along it: the first move of the form in the hand (the light
// one; dmy1 -> dmy2, its end nearer the grip the base; a sphere row: from its blade trail's other
// end, else from the grip, to dmy1; a whip's row on the chain: the grip to the chain's handle end),
// both ends on the weapon in the hand (within BladeNearM of its grip). World; false (`how` says
// why) when the weapon or its dummies are not known. Game:Main, as the pose tick that reads it.
bool MeleeBladeSegment(u8* chr, B::Vec3& base, B::Vec3& tip, const char*& how,
                       B::Vec3* grip_out, float* strike_near) {
    const TickState& t = g_tick;
    const float BladeNearM = AmygdalanArm::MarkerLimit(t.variation, t.form_b, 2.0f);
    if (!g_installed || chr == nullptr || chr != t.chr || t.moves == nullptr) {
        how = "the right weapon not read";
        return false;
    }
    const M::MoveRow* row = FormBladeRow(t);
    if (row == nullptr) {
        how = t.form_b ? "no hit capsule in form B" : "no hit capsule in form A";
        return false;
    }
    B::Vec3 grip{};
    if (!DummyAt(chr, RightWeaponDummy, grip)) {
        how = "no right grip dummy";
        return false;
    }
    if (grip_out != nullptr) {
        *grip_out = grip;
    }
    const auto on_weapon = [&](s32 id, B::Vec3& p) {
        return id >= 0 && DummyAt(chr, id, p) && B::Length(p - grip) <= BladeNearM;
    };
    if (IsWhipRow(row)) {
        base = grip;
        how = "the whip: the grip to the chain's handle end";
        if (strike_near != nullptr) {
            *strike_near = 0.0f;
        }
        return on_weapon(WhipHandleDummy, tip);
    }
    B::Vec3 a{};
    if (!on_weapon(row->dmy1, a)) {
        how = "the hit capsule's dummy not on the weapon shown";
        return false;
    }
    B::Vec3 b{};
    if (row->dmy2 >= 0 && on_weapon(row->dmy2, b)) {
        const bool a_first = B::Length(a - grip) <= B::Length(b - grip);
        base = a_first ? a : b;
        tip = a_first ? b : a;
        how = "the hit capsule";
        if (strike_near != nullptr) {
            *strike_near = B::Length(base - grip); // the capsule's own near end, not the haft
        }
        // A capsule out at the end of a long haft (the Hunter Axe's form B: its 26 cm head 1.1 m
        // from the grip, out of the left hand's reach; the 2026-10-08 mock measure): from the
        // grip side of the blade trail the game draws along the weapon (the haft) to the
        // capsule's far end, so the paper can be wiped where the hand reaches.
        constexpr float HaftFarM = 0.6f;
        B::Vec3 t0{};
        B::Vec3 t1{};
        if (B::Length(base - grip) > HaftFarM && row->trail_base >= 0 && row->trail_tip >= 0 &&
            on_weapon(row->trail_base, t0) && on_weapon(row->trail_tip, t1)) {
            const B::Vec3 near_end = B::Length(t0 - grip) <= B::Length(t1 - grip) ? t0 : t1;
            if (B::Length(near_end - grip) < B::Length(base - grip) - 0.2f) {
                base = near_end;
                how = "the haft (the blade trail) to the hit capsule";
            }
        }
        return true;
    }
    // A sphere (an axe's head, the wheel): from the trail's other end, else the grip, to it.
    const s32 other = row->trail_base == row->dmy1 ? row->trail_tip : row->trail_base;
    if (other != row->dmy1 && on_weapon(other, b) && B::Length(b - a) >= 0.1f) {
        base = b;
        how = "the hit sphere and its trail";
    } else {
        base = grip;
        how = "the grip to the hit sphere";
    }
    tip = a;
    if (strike_near != nullptr) {
        // A head round the hit sphere: its model reach off dmy1, else a typical 15 cm head.
        *strike_near = std::max(B::Length(a - grip) - (row->blade > 0.0f ? row->blade : 0.15f),
                                0.0f);
    }
    return true;
}

bool MeleeFittedShape(VR::WeaponFit::Fit& out, bool left) {
    const u64 key = g_shape_key[left ? 0 : 1].load(std::memory_order_relaxed);
    return key != 0 && WeaponShape::Get(key, out) && out.count > 0;
}

bool MeleeBladeReach(float& base, float& tip) {
    if (!g_blade_reach.valid) {
        return false;
    }
    base = g_blade_reach.base;
    tip = g_blade_reach.tip;
    return true;
}

bool MeleeBowGeometry(const u8* chr, VR::Bow::NativeGeometry& out, bool arrow_present) {
    if (!g_installed || chr != g_tick.chr || g_tick.bow_hand < 0 ||
        g_tick.bow_part < 0 || (arrow_present && g_tick.bow_arrow_part < 0)) return false;
    const auto* parts = Read<const u8*>(chr + OffsetChrAsm);
    if (!Plausible(parts)) return false;
    // WeaponPart +0x158 -> animation state -> player +0x20 -> pose node;
    // the same checked layout used by the physical whip's native part hook.
    const auto bone = [&](int slot, std::string_view wanted, B::QsTransform& result) {
        const auto* part = Read<const u8*>(parts + OffsetAsmParts + 8 * (RightPartSlot + slot));
        if (!Plausible(part) || Read<const u8*>(part) != g_base + WeaponPartVtableRva) return false;
        const auto* anim = Read<const u8*>(part + 0x158);
        const auto* state = Plausible(anim) ? Read<const u8*>(anim) : nullptr;
        const auto* player = Plausible(state) ? Read<const u8*>(state) : nullptr;
        const auto* node = Plausible(player) ? Read<const u8*>(player + 0x20) : nullptr;
        if (!Plausible(node)) return false;
        const auto* pose = node + 0x38;
        const auto* skel = Read<const u8*>(pose);
        if (!Plausible(skel)) return false;
        const int count = Read<s32>(skel + 0x30);
        const auto* names = Read<const u8*>(skel + 0x28);
        const auto* parents = Read<const s16*>(skel + 0x18);
        const auto* locals = Read<const B::HkQsTransform*>(pose + 0x08);
        if (count < 1 || count > 64 || Read<s32>(pose + 0x10) != count ||
            Read<s32>(skel + 0x20) != count || !Plausible(names) ||
            !Plausible(reinterpret_cast<const u8*>(parents), 2) || !Plausible(reinterpret_cast<const u8*>(locals), 16)) return false;
        std::array<B::QsTransform, 64> model{};
        for (int i = 0; i < count; ++i) {
            const int parent = parents[i];
            if (parent < -1 || parent >= i) return false;
            const auto local = B::FromHavok(locals[i]);
            if (!B::IsFinite(local) || B::Dot(local.q, local.q) < 0.5f) return false;
            model[i] = parent >= 0 ? B::Compose(model[parent], local) : local;
            const auto raw = Read<uintptr_t>(names + 16 * i) & ~uintptr_t{1};
            const auto* name = reinterpret_cast<const char*>(raw);
            if (!Plausible(reinterpret_cast<const u8*>(name), 1)) continue;
            std::size_t len = 0;
            while (len < 48 && name[len] != 0) ++len;
            if (std::string_view{name, len} == wanted) {
                if (wanted == "B_String") g_bow_string_rig = {node, skel, count, i};
                result = model[i];
                return true;
            }
        }
        return false;
    };
    B::QsTransform grip{}, string{};
    if (!bone(g_tick.bow_part, "B_Grip", out.bow_root) ||
        !bone(g_tick.bow_part, "B_Bowgrip", grip)) return false;
    out.bow_grip = grip.t;
    // The empty bow must not depend on the arrow part or an active string rig.
    return !arrow_present || (bone(g_tick.bow_part, "B_String", string) &&
                              bone(g_tick.bow_arrow_part, "B_Body", out.arrow_root));
}

void MeleeBowString(B::Vec3 target, s64 ns) {
    g_bow_string_request.Store({g_bow_string_rig, target, ns});
    if (ns > 0) {
        Combat::BowPartNode().store(reinterpret_cast<uintptr_t>(g_bow_string_rig.node),
                                    std::memory_order_release);
    }
}

void MeleeBowPartPose(u8* node) {
    BowStringRequest req{};
    if (!g_bow_string_request.Load(req) || req.rig.node != node) return;
    const auto& r = req.rig;
    auto* const pose = node + 0x38;
    if (Read<const u8*>(pose) != r.skeleton || r.count < 1 || r.count > 64 ||
        r.bone < 0 || r.bone >= r.count || Read<s32>(pose + 0x10) != r.count) return;
    auto* const locals = Read<B::HkQsTransform*>(pose + 0x08);
    const auto* parents = Read<const s16*>(r.skeleton + 0x18);
    auto* const flags = Read<u32*>(pose + 0x28);
    if (!Plausible(reinterpret_cast<const u8*>(locals), 16) || !Plausible(reinterpret_cast<const u8*>(parents), 2) || !Plausible(reinterpret_cast<const u8*>(flags), 4) ||
        Read<s32>(pose + 0x30) != r.count) return;
    const s64 now = NowNs();
    const bool active = req.ns > 0 && now >= req.ns && now - req.ns < 250 * Ms &&
                        VR::Bow::GetBowSettings().enabled;
    // Restore the original translation if animation throttling reused our last write.
    static const u8* last_node{};
    static const u8* last_skeleton{};
    static B::Vec3 original{}, written{};
    static bool edited{};
    auto current = B::FromHavok(locals[r.bone]);
    if (last_node != node || last_skeleton != r.skeleton) {
        last_node = node;
        last_skeleton = r.skeleton;
        edited = false;
    }
    const bool reused = edited && B::LengthSq(current.t - written) < 1e-12f;
    if (!active) {
        if (reused) { current.t = original; B::ToHavok(current, locals[r.bone]); }
        edited = false;
        Combat::BowPartNode().store(0, std::memory_order_release);
        if (!reused) return;
    } else {
        if (!reused) original = current.t;
        std::array<B::QsTransform, 64> local{};
        for (int i = 0; i < r.count; ++i) local[i] = B::FromHavok(locals[i]);
        if (!VR::Bow::MoveString(local.data(), parents, r.count, r.bone, req.target)) return;
        current.t = local[r.bone].t;
        B::ToHavok(current, locals[r.bone]);
        written = current.t;
        edited = true;
        if (g_tick.bow_part >= 0 && g_tick.bow_part <= 3) {
            // Co-op: the drawn string on the other players' copy of the bow.
            WhipCoopPublishBones(g_tick.variation, g_tick.bow_part, r.bone, 1, &current);
        }
    }
    // Same local-authoritative state as hkaPose::setPoseLocalSpace. The original
    // hook tail calls syncModelSpace immediately after this callback.
    for (int i = 0; i < r.count; ++i) flags[i] = 2;
    const u16 dirty = 0x0100;
    std::memcpy(pose + 0x38, &dirty, sizeof(dirty));
}

template <int Family>
static bool TransformedRightWeapon(const u8* chr) {
    if (!g_installed || !chr || chr != MainPlayer()) return false;
    const auto* equip = Read<const u8*>(chr + OffsetEquip);
    if (!Plausible(equip, 4)) return false;
    const s32 style = Read<s32>(equip + OffsetEquipStyle);
    if constexpr (Family == VR::BurialDash::Family) {
        if (style != VR::TwoHand::StyleTwoHanded) return false;
    } else if (!VR::Tricks::PhysicalMeleeFormB(Family * 10, style)) {
        return false;
    }
    const int slot = Read<s32>(equip + OffsetEquipRightSlot);
    if (slot < 0 || slot > 2) return false;
    const int equipped = Read<s32>(equip + OffsetEquipIds + 4 * (slot * 2 + 1)) / 100000;
    if constexpr (Family == VR::BeastClaw::Family) return VR::BeastClaw::IsFamily(equipped);
    return equipped == Family;
}

bool TransformedBeastClaw(const u8* chr) {
    return TransformedRightWeapon<VR::BeastClaw::Family>(chr);
}

// Game:Main only, called after checking the live equipped slot. The rune can
// change the moveset without changing the saved weapon ID.
float BeastClawStride(const u8* chr) {
    return g_tick.chr == chr && g_tick.form_b && g_tick.variation == VR::BeastClaw::Embrace
               ? VR::BeastClaw::EmbraceStrideScale
               : VR::BeastClaw::StrideScale;
}

bool TransformedBurialBlade(const u8* chr) {
    return TransformedRightWeapon<VR::BurialDash::Family>(chr);
}

bool MeleeLeftClawShape(u8* chr, float scale, VR::Solid::Shape& out) {
    namespace C = VR::BeastClawHand;
    namespace W = VR::WeaponMesh;
    if (!TransformedBeastClaw(chr) || HeldLeftHidden()) return false;
    // Only wp_a_1001_2, visibly attached to the left hand. Reacquire all native
    // objects on the game thread; the cache keeps only identities and indices,
    // never a pose to dereference on a later update.
    const auto* parts = Read<const u8*>(chr + OffsetChrAsm);
    const auto* part = Plausible(parts)
        ? Read<const u8*>(parts + OffsetAsmParts + 8*(RightPartSlot+2)) : nullptr;
    if (!Plausible(part) || Read<const u8*>(part) != g_base + WeaponPartVtableRva ||
        Read<s32>(part + OffsetPartMode) != 2) return false;
    const int attach = Read<s32>(part + OffsetPartDummy);
    if (attach < 340 || attach > 359) return false;
    const auto* anim = Read<const u8*>(part + 0x158);
    const auto* state = Plausible(anim) ? Read<const u8*>(anim) : nullptr;
    const auto* player = Plausible(state) ? Read<const u8*>(state) : nullptr;
    const auto* node = Plausible(player) ? Read<const u8*>(player + 0x20) : nullptr;
    if (!Plausible(node)) return false;
    const auto* pose = node + 0x38;
    const auto* skel = Read<const u8*>(pose);
    if (!Plausible(skel)) return false;
    const int count = Read<s32>(skel + 0x30);
    const auto* names = Read<const u8*>(skel + 0x28);
    if (count < static_cast<int>(C::Names.size()) || count > C::MaxBones ||
        !Plausible(names)) return false;
    struct Binding {
        const u8 *chr{}, *part{}, *node{}, *skel{}, *names{};
        int count{};
        C::Indices indices{};
        bool valid{};
    };
    static Binding binding; // identities + indices only, never dereference stored pointers
    if (binding.chr != chr || binding.part != part || binding.node != node ||
        binding.skel != skel || binding.names != names || binding.count != count) {
        binding = {chr, part, node, skel, names, count};
        binding.indices.fill(-1);
        for (int i = 0; i < count; ++i) {
            const auto raw = Read<uintptr_t>(names + 16*i) & ~uintptr_t{1};
            const auto* name = reinterpret_cast<const char*>(raw);
            if (!Plausible(reinterpret_cast<const u8*>(name), 1)) return false;
            size_t len = 0;
            while (len < 32 && name[len] != 0) ++len;
            const std::string_view label{name, len};
            for (size_t k = 0; k < C::Names.size(); ++k) {
                if (label != C::Names[k]) continue;
                if (binding.indices[k] >= 0) return false;
                binding.indices[k] = i;
            }
        }
        binding.valid = std::all_of(binding.indices.begin(), binding.indices.end(),
                                    [](int i) { return i >= 0; });
    }
    if (!binding.valid) return false;
    std::array<B::QsTransform, C::MaxBones> model{};
    auto model_span = std::span{model}.first(static_cast<size_t>(count));
    // Prefer synchronized model transforms. If the animation just dirtied model
    // space, compose its authoritative locals on our stack; never synchronize or
    // write the game's pose merely for collision.
    if (Read<u8>(pose + 0x39) == 0) {
        const auto* native = Read<const B::HkQsTransform*>(pose + 0x18);
        if (Read<s32>(pose + 0x20) != count ||
            !Plausible(reinterpret_cast<const u8*>(native),16)) return false;
        for (int i = 0; i < count; ++i) model[i] = B::FromHavok(native[i]);
    } else {
        const auto* native = Read<const B::HkQsTransform*>(pose + 0x08);
        const auto* parents = Read<const s16*>(skel + 0x18);
        if (Read<u8>(pose + 0x38) != 0 || Read<s32>(pose + 0x10) != count ||
            Read<s32>(skel + 0x20) != count ||
            !Plausible(reinterpret_cast<const u8*>(native),16) ||
            !Plausible(reinterpret_cast<const u8*>(parents),2) ||
            !C::ModelPose({native,static_cast<size_t>(count)},
                          {parents,static_cast<size_t>(count)},model_span)) return false;
    }
    W::Mat34 grip{}, marker{};
    B::Vec3 check{};
    if (!DummyMtx(chr, LeftWeaponDummy, grip) || !DummyMtx(chr, 12110, marker) ||
        !DummyAt(chr, 12100, check)) return false;
    W::Mat34 master_to_grip{};
    // Independent root marker rejects a different asset/layout rather than
    // putting finger capsules somewhere the rendered hand isn't.
    if (!C::RootFrame(grip,marker,check,scale,master_to_grip)) return false;
    return C::Build(model_span,binding.indices,master_to_grip,scale,out);
}

s32 MeleePartLine(int hand, B::Vec3& base, B::Vec3& tip, bool& seen) {
    seen = false;
    if (hand < 0 || hand > 1) {
        return -1;
    }
    const PartBlade& blade = g_part_blade[hand];
    seen = blade.seen;
    base = blade.base;
    tip = blade.tip;
    return blade.key;
}

// quick_use_wipe's measurement (the wipe's log at the take): the light move's blade trail (its
// SpawnFFX_Blade dummies: the game draws the swing's trail between them, along the blade you
// see), both on the weapon in the hand. False when the row has none or they are not shown.
bool MeleeBladeTrail(u8* chr, B::Vec3& a, B::Vec3& b, s32& id_a, s32& id_b) {
    const TickState& t = g_tick;
    const float BladeNearM = AmygdalanArm::MarkerLimit(t.variation, t.form_b, 2.0f);
    if (!g_installed || chr == nullptr || chr != t.chr || t.moves == nullptr) {
        return false;
    }
    const M::MoveRow* row = FormBladeRow(t);
    B::Vec3 grip{};
    if (row == nullptr || row->trail_base < 0 || row->trail_tip < 0 ||
        !DummyAt(chr, RightWeaponDummy, grip)) {
        return false;
    }
    id_a = row->trail_base;
    id_b = row->trail_tip;
    return DummyAt(chr, id_a, a) && DummyAt(chr, id_b, b) && B::Length(a - grip) <= BladeNearM &&
           B::Length(b - grip) <= BladeNearM;
}

} // namespace VR::Bloodborne
