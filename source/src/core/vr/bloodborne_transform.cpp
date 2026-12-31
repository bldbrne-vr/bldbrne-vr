// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <xbyak/xbyak.h>

#include "common/logging/log.h"
#include "common/thread.h"
#include "core/vr/bb_weapons.h"
#include "core/vr/bloodborne_heal.h"
#include "core/vr/bloodborne_layout.h"
#include "core/vr/bloodborne_melee.h"
#include "core/vr/bloodborne_transform.h"
#include "core/vr/chikage.h"
#include "core/vr/body_channel.h"
#include "core/vr/combat_channel.h"
#include "core/vr/coop_moon.h"
#include "core/vr/coop_pose.h"
#include "core/vr/fog_impulse.h"
#include "core/vr/game_area.h"
#include "core/libraries/network/sockets.h"
#include "core/vr/hook_util.h"
#include "core/vr/seqlock.h"
#include "core/vr/transform.h"
#include "core/vr/transform_settings.h"
#include "core/vr/trick_weapons.h"
#include "core/vr/vr_session.h"
#include "core/vr/wheel_rev.h"
#include "core/vr/stake_driver.h"

namespace VR::Bloodborne {

namespace {

namespace B = VR::Body;
namespace L = VR::Bloodborne::Layout;
namespace T = VR::Transform;
using Hook::Plausible;
using Hook::Read;

// Module-relative addresses in the 1.09 eboot (patch file address - 0x400000). Every signature is
// unique in the eboot (offline analysis).

// PlayerIns vt+0x118 (0x18F84F0, Game:Main): after the ChrAsm model update it picks the first
// non-locomotion TimeAct entry (id in r14d, its clip time stored at [rbp-0x58]) and updates every
// weapon part with `0x1CA6E30(part, id, force_default, time, dt)`. The 15 patched bytes choose
// the part loop by the attack type [r15+0x1C4] (`mov ecx, [r15+0x1C4]; cmp ecx, 6; vmovss xmm1,
// [rbp-0x54]`); every branch into the window lands on its first byte (three `jmp 0x18F894D`) and
// rax is dead there. Our stub calls WeaponAnimOverride(r15, rbp, r14d): >= 0 is the clip for the
// parts (its time already written to [rbp-0x58]) and the stub goes to loop 3 (0x18F8A80: parts
// 6-28, none forced to its default; it needs only r14d, [rbp-0x58] and xmm1 = dt); < 0 replays
// the 15 bytes and returns to 0x18F895C (the `ja` on their flags).
constexpr u64 WeaponAnimSiteRva = 0x18F894D;
constexpr size_t WeaponAnimLen = 15;
constexpr std::array<u8, WeaponAnimLen> WeaponAnimSig = {
    0x41, 0x8B, 0x8F, 0xC4, 0x01, 0x00, 0x00, // mov ecx, [r15+0x1C4]
    0x83, 0xF9, 0x06,                         // cmp ecx, 6
    0xC5, 0xFA, 0x10, 0x4D, 0xAC,             // vmovss xmm1, [rbp-0x54]
};
// The bytes before (the entry's time stored at [rbp-0x58]) and after (the loop choice).
constexpr u64 WeaponAnimCtxRva = 0x18F8942;
constexpr std::array<u8, 11> WeaponAnimCtxSig = {
    0xC5, 0xFA, 0x10, 0x44, 0x39, 0x28, // vmovss xmm0, [rcx+rdi+0x28]
    0xC5, 0xFA, 0x11, 0x45, 0xA8,       // vmovss [rbp-0x58], xmm0
};
constexpr u64 WeaponAnimNextRva = 0x18F895C;
constexpr std::array<u8, 14> WeaponAnimNextSig = {
    0x0F, 0x87, 0x95, 0x00, 0x00, 0x00, // ja 0x18F89F7
    0xB8, 0x63, 0x00, 0x00, 0x00,       // mov eax, 0x63
    0x0F, 0xA3, 0xC8,                   // bt eax, ecx
};
constexpr u64 Loop3Rva = 0x18F8A80;
constexpr std::array<u8, 26> Loop3Sig = {
    0x4D, 0x8B, 0xAF, 0xD0, 0x04, 0x00, 0x00, // mov r13, [r15+0x4D0]
    0xBB, 0x06, 0x00, 0x00, 0x00,             // mov ebx, 6
    0x49, 0x8B, 0x7C, 0xDD, 0x00,             // mov rdi, [r13+rbx*8]
    0x48, 0x85, 0xFF, 0x74, 0x14,             // test rdi, rdi; je
    0x31, 0xD2,                               // xor edx, edx (no part forced)
    0x44, 0x89,                               // mov esi, r14d ...
};
constexpr s32 FrameClipTime = -0x58; // f32 [rbp-0x58]
constexpr s32 FrameDt = -0x54;       // f32 [rbp-0x54]

// The TAE event listener (0x18 bytes, vtable 0x5335150, +0x10 = its character) the character's
// constructor stores at chr+0x68 (0x18BB7ED: `lea rdx, [vtable]; mov [rax], rdx; mov [rax+0x10],
// r14; ...; mov [r14+0x68], rax`). Its vt+0x18 (0x1A216B0) handles the TAE events of type 32 (and
// 96, 128, ...): it reads only the event's type [ev+0] and its params pointer [ev+8]. Case 32 (the
// dispatch `cmp eax, 0x20` at 0x1A21B2E) checks IsMainPlayer, writes the style into the equip
// data (+0x08) and the HKS mirror [[chr+0xF0]], calls the ChrCtrl's vt+0x70, drops the other
// hand's buffs for styles 2 / 3, syncs the PlayerGameData (0x1894F60) and, when the style changed,
// the game's own telemetry: what L1's clip does.
constexpr u64 ListenerCtorRva = 0x18BB7ED;
constexpr std::array<u8, 26> ListenerCtorSig = {
    0x48, 0x8D, 0x15, 0x5C, 0x99, 0xA7, 0x03, // lea rdx, [rip+...] (the vtable)
    0x48, 0x89, 0x10,                         // mov [rax], rdx
    0x4C, 0x89, 0x70, 0x10,                   // mov [rax+0x10], r14
    0xEB, 0x06, 0x49, 0x8B, 0x4E, 0x58, 0x31, 0xC0, 0x49, 0x89, 0x46, 0x68, // mov [r14+0x68], rax
};
constexpr u64 ListenerVtableRva = 0x5335150;
constexpr u64 TaeHandlerRva = 0x1A216B0;
// (Its prologue up to `mov r12, [rbx+8]; test r12, r12`: the params pointer, null = no event.)
constexpr std::array<u8, 48> TaeHandlerSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81, 0xEC,
    0x28, 0x02, 0x00, 0x00, 0x48, 0x89, 0xF3, 0x49, 0x89, 0xFE, 0x4C, 0x8B, 0x3D, 0x0F, 0x25, 0x9C,
    0x03, 0x49, 0x8B, 0x07, 0x48, 0x89, 0x45, 0xD0, 0x4C, 0x8B, 0x63, 0x08, 0x4D, 0x85, 0xE4, 0x0F,
};
constexpr u64 Case32HeadRva = 0x1A21B2E;
constexpr std::array<u8, 25> Case32HeadSig = {
    0x83, 0xF8, 0x20, 0x0F, 0x85, 0xE5, 0x0A, 0x00, 0x00, // cmp eax, 0x20; jne
    0x4D, 0x8B, 0x76, 0x10,                               // mov r14, [r14+0x10] (the chr)
    0x49, 0x8B, 0x06, 0x4C, 0x89, 0xF7,                   // IsMainPlayer ...
    0xFF, 0x90, 0xB8, 0x01, 0x00, 0x00,
};
constexpr u64 Case32BodyRva = 0x1A229A7;
constexpr std::array<u8, 56> Case32BodySig = {
    0x48, 0x8B, 0x5B, 0x08, 0x49, 0x8B, 0x06, 0x4C, 0x89, 0xF7, 0xFF, 0x90, 0xE8, 0x02,
    0x00, 0x00, 0x44, 0x8B, 0x60, 0x08, 0x49, 0x8B, 0x06, 0x4C, 0x89, 0xF7, 0xFF, 0x90,
    0xE8, 0x02, 0x00, 0x00, 0x8B, 0x33, 0x89, 0x70, 0x08, 0x49, 0x8B, 0x86, 0xF0, 0x00,
    0x00, 0x00, 0x89, 0x30, 0x49, 0x8B, 0x7E, 0x58, 0x48, 0x8B, 0x07, 0xFF, 0x50, 0x70,
};
constexpr u64 Case32SyncRva = 0x1A22AF0;
constexpr std::array<u8, 30> Case32SyncSig = {
    0x4D, 0x8B, 0xAE, 0xB8, 0x04, 0x00, 0x00, 0x49, 0x8B, 0x06, 0x4C, 0x89, 0xF7, 0xFF, 0x90,
    0xC8, 0x01, 0x00, 0x00, 0x4C, 0x89, 0xEF, 0x48, 0x89, 0xC6, 0xE8, 0x52, 0x24, 0xE7, 0xFF,
};
constexpr u32 OffsetListener = 0x68;
constexpr u32 OffsetListenerOwner = 0x10;
constexpr u32 SlotTaeEvent = 0x18;
constexpr s32 EventSetWeaponStyle = 32;

// PlayerIns vt+0x388 GetWeaponId (read directly, never called; the whole function holds the
// layout): equip data E = [chr+0x4B8], the right hand's active slot [E+0x10], its id at [E + 0x64
// + 4 * (slot * 2 + 1)].
constexpr u64 WeaponIdRva = 0x18FB090;
constexpr std::array<u8, 85> WeaponIdSig = {
    0x48, 0x8B, 0x87, 0xB8, 0x04, 0x00, 0x00, 0x8D, 0x4E, 0x06, 0x83, 0xF9, 0x05, 0x77, 0x3E,
    0x48, 0x8D, 0x15, 0x42, 0x00, 0x00, 0x00, 0x48, 0x63, 0x0C, 0x8A, 0x48, 0x01, 0xD1, 0xFF,
    0xE1, 0x8B, 0x48, 0x14, 0x8D, 0x74, 0x09, 0x04, 0xEB, 0x25, 0x8B, 0x48, 0x18, 0x8D, 0x74,
    0x09, 0x04, 0xEB, 0x1C, 0x8B, 0x48, 0x1C, 0xEB, 0x03, 0x8B, 0x48, 0x20, 0x8D, 0x74, 0x09,
    0x05, 0xEB, 0x0E, 0x8B, 0x70, 0x0C, 0x01, 0xF6, 0xEB, 0x07, 0x8B, 0x48, 0x10, 0x8D, 0x74,
    0x09, 0x01, 0x48, 0x63, 0xCE, 0x8B, 0x44, 0x88, 0x64, 0xC3,
};
constexpr u32 OffsetEquip = 0x4B8;
constexpr u32 OffsetEquipStyle = 0x08;
constexpr u32 OffsetEquipRightSlot = 0x10;
constexpr u32 OffsetEquipIds = 0x64;
constexpr u32 OffsetPlayerGameData = 0x3C0;
constexpr u32 OffsetPgdStyle = 0x248;   // the style the save keeps (copied into E every update)
constexpr u32 OffsetStyleMirror = 0xF0; // -> s32: the style HKS reads (env 46)

// ChrIns::IsMainPlayer: its lea proves the WorldChrMan global.
constexpr u64 IsMainPlayerRva = 0x18C2D00;
constexpr std::array<u8, 24> IsMainPlayerSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xFB, 0x4C, 0x8D,
    0x35, 0x67, 0xBB, 0xC7, 0x03, 0x49, 0x8B, 0x06, 0x48, 0x85, 0xC0, 0x75,
};
constexpr u64 WorldChrManRva = 0x553E878;
constexpr u32 OffsetMainPlayer = 0x60;

// PlaySound, `void(u64* handle_out, const float pos[3], s32 type, s32 id)` (TAE event 128's call),
// and that event's sound type: 1, or 0xA when its table byte +3 is set.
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
// SfxSlotRequest (bloodborne_held.cpp has the full story): `void(SfxCtl*, s32 slot, s32 ffx,
// const s32* dummy, u8 repeat)`, TAE event 96's call: slot -1 = a one-shot effect (event 96 asks
// for it on the event's first frame only), slot >= 0 lives while asked for every update.
constexpr u64 SfxSlotRequestRva = 0x1896DB0;
constexpr std::array<u8, 106> SfxSlotRequestSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x50, 0x41, 0x89,
    0xF5, 0x49, 0x89, 0xFC, 0x45, 0x85, 0xED, 0x78, 0x43, 0x49, 0x8B, 0x5C, 0x24, 0x08, 0xEB, 0x04,
    0x48, 0x8B, 0x5B, 0x10, 0x48, 0x85, 0xDB, 0x74, 0x33, 0x44, 0x39, 0x6B, 0x08, 0x75, 0xF1, 0x0F,
    0xB7, 0x43, 0x0C, 0x89, 0xC6, 0x81, 0xE6, 0xFF, 0x7F, 0x00, 0x00, 0x66, 0x81, 0xFE, 0x02, 0x40,
    0x75, 0xDE, 0x48, 0x85, 0xDB, 0x74, 0x15, 0x48, 0x89, 0x4D, 0xD0, 0x45, 0x89, 0xC7, 0x41, 0x89,
    0xD6, 0x0D, 0x00, 0x80, 0x00, 0x00, 0x66, 0x89, 0x43, 0x0C, 0xEB, 0x5C, 0x48, 0x89, 0x4D, 0xD0,
    0x45, 0x89, 0xC7, 0x41, 0x89, 0xD6, 0x48, 0x8D, 0x05, 0x03,
};
// ChrIns constructor (0x18B9F05): the effect controller's vtable stored at chr+0x2A0.
constexpr u64 CtlCtorRva = 0x18B9F05;
constexpr std::array<u8, 14> CtlCtorSig = {
    0x48, 0x8D, 0x05, 0x84, 0x50, 0xA7, 0x03, 0x49, 0x89, 0x85, 0xA0, 0x02, 0x00, 0x00,
};
constexpr u64 SfxCtlVtableRva = 0x532EF90;
constexpr u32 OffsetSfxCtl = 0x2A0;
// ChrIns::GetDmyPolyMtx, `s32(ChrIns*, Mtx34* out, const s32* id, u32 max)`.
constexpr u64 DmyPolyRva = 0x18C3BF0;
constexpr std::array<u8, 32> DmyPolySig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC,
    0x28, 0x41, 0x89, 0xCF, 0x48, 0x89, 0xD3, 0x48, 0x89, 0x75, 0xB0, 0x4C, 0x8B, 0x35, 0xCE, 0xFF,
};
constexpr s32 RightWeaponDummy = 300; // R_Weapon's origin (the grip)
// a148_052910's event 96: sustained saw sparks on the transformed blade. Use a private slot
// so refreshing the spin cannot replace the game's transform or other weapon effects.
constexpr s32 SawSpinFfx = 252071;
constexpr s32 SawSpinDummy = 12130;
constexpr s32 SawSpinSlot = 30300;
// Logarius' Wheel's spin steps (core/vr/wheel_rev.h): its sparks in a private slot too.
constexpr s32 WheelFamily = 120;
constexpr s32 WheelSparkSlot = 30310;
constexpr s64 WheelSpinStaleNs = 500'000'000; // a step older than this when the game sees it
// The right weapon's dummies the logs trace (part 0 = form A, part 2 = form B; 100-120 along the
// blade on most weapons): the clip's motion relative to the grip.
constexpr std::array<s32, 6> TraceDummies = {10100, 10110, 10120, 12100, 12110, 12120};

using TaeEventFn = void(PS4_SYSV_ABI*)(void* listener, void* event);
using PlaySoundFn = void(PS4_SYSV_ABI*)(u64* handle, const float* pos, s32 type, s32 id);
using SfxSlotRequestFn = void(PS4_SYSV_ABI*)(void* ctl, s32 slot, s32 ffx, const s32* dummy,
                                             u8 repeat);
using DmyPolyFn = s32(PS4_SYSV_ABI*)(void* chr, void* out, const s32* ids, u32 max);

constexpr s64 Ms = 1'000'000;
constexpr float TraceFarM = 3.0f; // a dummy this far from the grip: its part is not shown (logs)
constexpr s64 StatusFreshNs = 250 * Ms; // a melee window older than this is not open any more
constexpr s64 SwitchWaitNs = 500 * Ms;  // site A must answer a switch within this
constexpr s64 EndGraceNs = 300 * Ms;    // the clip's end waits this long for a late switch
constexpr float SwingSettleS = 0.1f;    // swings wait this long after the switch
// A squeeze while the game's own attack has the right arm (a swing on R1 / R2: a form without
// physical moves such as a whip with whip=canned, or melee=vanilla) waits this long for its
// cancel window (the game buffers L1 through its attacks the same way), then transforms.
constexpr s64 GameAttackWaitNs = 1500 * Ms;
constexpr const char* GameAttackBlock = "the game's own attack has the right arm";

// ---- Install state ------------------------------------------------------------------------------

u8* g_base = nullptr;
bool g_installed = false; // the detour and the form switch (a native transform can run)
bool g_hooked = false;    // the detour is written
bool g_native = false;    // ... and transform=native
bool g_vanilla = false;   // transform=vanilla (the status says so instead of "not installed")
bool g_sound = false;
bool g_ffx = false;
TaeEventFn g_tae_event = nullptr;
// ChrIns::AddSpEffect (PlayerIns vt+0x3F0; bloodborne_pose.cpp's): a clip's SpEffect added at the
// switch (T::Clip::speffect). Null: its signature did not match (that clip stays on L1).
constexpr u64 AddSpEffectRva = 0x18C6DB0;
constexpr std::array<u8, 32> AddSpEffectSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC,
    0x28, 0x45, 0x89, 0xCC, 0x44, 0x89, 0xC3, 0xC5, 0xFA, 0x11, 0x65, 0xD4, 0xC5, 0xFA, 0x11, 0x5D,
};
constexpr u64 PlayerVtableRva = 0x538F310;
constexpr u64 PlayerVtableRva2 = 0x538FA80;
constexpr u32 OffsetVtableAddSpEffect = 0x3F0;
using AddSpEffectFn = u8(PS4_SYSV_ABI*)(void* chr, s32 id, void* source, u32 a3, u32 local_only,
                                       s32 a5, float f0, float f1, float f2, float f3, float f4,
                                       s32 stack0);
AddSpEffectFn g_add_speffect = nullptr;
PlaySoundFn g_play_sound = nullptr;
SfxSlotRequestFn g_sfx_slot = nullptr;
DmyPolyFn g_dmy_poly = nullptr;
const u8* g_sound_table = nullptr;
std::unique_ptr<Xbyak::CodeGenerator> g_code;
// VR_TRANSFORM_LOG: 1 = + the weapon's dummies relative to the grip through each transform, 2 = +
// every change of the id the game hands its weapon parts (also with transform=vanilla).
int g_log = 0;
bool g_dry_run = false; // VR_TRANSFORM_DRYRUN: decided and logged, the game untouched

s64 NowNs() {
    return B::SteadyNowNs();
}

u8* MainPlayer() {
    if (g_base == nullptr) {
        return nullptr;
    }
    u8* const world = Read<u8*>(g_base + WorldChrManRva);
    u8* const chr = Plausible(world) ? Read<u8*>(world + OffsetMainPlayer) : nullptr;
    return Plausible(chr) ? chr : nullptr;
}

u8* Equip(const u8* chr) {
    u8* const equip = Read<u8*>(chr + OffsetEquip);
    return Plausible(equip) ? equip : nullptr;
}

s32 WeaponStyle(const u8* chr) {
    const u8* equip = Equip(chr);
    return equip != nullptr ? Read<s32>(equip + OffsetEquipStyle) : -1;
}

// The right hand's weapon (EquipParamWeapon id) and its slot; -1 unreadable.
s32 RightWeapon(const u8* chr, s32* slot_out = nullptr) {
    const u8* equip = Equip(chr);
    if (equip == nullptr) {
        return -1;
    }
    const s32 slot = Read<s32>(equip + OffsetEquipRightSlot);
    if (slot_out != nullptr) {
        *slot_out = slot;
    }
    if (slot < 0 || slot > 2) {
        return -1;
    }
    return Read<s32>(equip + OffsetEquipIds + 4 * (slot * 2 + 1));
}

s32 PgdStyle(const u8* chr) {
    const u8* pgd = Read<u8*>(chr + OffsetPlayerGameData);
    return Plausible(pgd) ? Read<s32>(pgd + OffsetPgdStyle) : -1;
}

s32 MirrorStyle(const u8* chr) {
    const u8* mirror = Read<u8*>(chr + OffsetStyleMirror);
    return Plausible(mirror, 4) ? Read<s32>(mirror) : -1;
}

s32 Hp(const u8* chr) {
    u8* const modules = Read<u8*>(chr + L::OffsetChrModules);
    u8* const data = Plausible(modules) ? Read<u8*>(modules + L::OffsetDataModule) : nullptr;
    return Plausible(data) ? Read<s32>(data + L::OffsetHp) : -1;
}

// A dummy poly's world matrix (3x4 rows [R | t]).
bool DummyMtx(u8* chr, s32 id, std::array<float, 12>& out) {
    if (g_dmy_poly == nullptr || id < 0) {
        return false;
    }
    alignas(16) std::array<float, 8 * 12> m{};
    if (g_dmy_poly(chr, m.data(), &id, 1) < 1) {
        return false;
    }
    std::copy_n(m.begin(), 12, out.begin());
    return std::isfinite(out[3]) && std::isfinite(out[7]) && std::isfinite(out[11]);
}

// The game's own SpEffect add, as a clip's TAE would add it: on the player class only
// (bloodborne_pose.cpp ApplyMarker's check). Site A only (outside any SpEffect-list walk).
bool AddPlayerSpEffect(u8* player, s32 id) {
    u8* const vtable = Read<u8*>(player);
    const bool player_class =
        vtable == g_base + PlayerVtableRva || vtable == g_base + PlayerVtableRva2;
    return g_add_speffect != nullptr && player_class &&
           Read<u8*>(vtable + OffsetVtableAddSpEffect) == g_base + AddSpEffectRva &&
           g_add_speffect(player, id, player, 0, 1, 0, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0) != 0;
}

std::string FamilyName(s32 family) {
    const auto* f = B::Weapons::FindFamily(family);
    return f != nullptr ? std::string{f->name} : fmt::format("family {}", family);
}

// ---- Shared state -------------------------------------------------------------------------------

// The running transform as the weapon-animation detour needs it (the pose tick writes it at the
// start and the end; the detour reads it every frame on Game:Main).
struct HookRun {
    u8* chr{nullptr};
    std::int64_t base_ns{0}; // the clock's base instant (the start, or a flick re-basing it)
    std::int32_t clip{-1};
    std::int32_t index{-1}; // into T::Clips
    T::Clock clock{};
    std::uint32_t run{0};
    bool active{false};
};
struct SawWeaponPose {
    u8* chr{nullptr};
    s64 ns{0};
    float time{0.0f};
    bool active{false};
};
SeqLock<SawWeaponPose> g_saw_pose;
// Logarius' Wheel's running spin step for the detour (the pose tick writes it every update while
// the step runs; stale or inactive: the game's own choice).
struct WheelSpinPose {
    u8* chr{nullptr};
    s64 ns{0};
    s32 clip{-1};
    float time{0.0f};
    bool active{false};
};
SeqLock<WheelSpinPose> g_wheel_pose;
// The spin steps' buffs, handed from the pose tick to site A (in order; the presenter lets at most
// one step wait, so two at once is the most).
struct WheelBuff {
    u8* chr{nullptr};
    s32 id{0};
    s32 step{0};
};
std::mutex g_wheel_buff_mutex;
std::array<WheelBuff, 4> g_wheel_buffs{};
u32 g_wheel_buff_count{0};
std::atomic<bool> g_wheel_buff_due{false};
SeqLock<HookRun> g_hook_run;
std::atomic<bool> g_hook_active{false};
std::atomic<u64> g_hook_frames{0}; // frames the detour handed the clip (logs)

// The form switch, handed from the pose tick to site A and answered back.
struct SwitchRequest {
    u32 run{0};
    u8* chr{nullptr};
    s32 style{-1};  // the style to set
    s32 from{-1};   // the style it must still be
    s32 weapon{-1}; // the weapon it must still be
    s64 due_ns{0};
    s32 speffect{0}; // the clip's SpEffect, added with the switch (T::Clip::speffect; 0: none)
};
struct SwitchResult {
    u32 run{0};
    bool ok{false};
    bool dry{false};
    s32 e{-1};
    s32 pgd{-1};
    s32 mirror{-1};
    s64 ns{0};
    const char* why{""};
};
std::mutex g_switch_mutex;
SwitchRequest g_switch_req{};
SwitchResult g_switch_res{};
std::atomic<u32> g_switch_due{0};

// Physical melee's gate (the pose tick writes, MeleePoseTick reads on the same thread).
const char* g_swing_block = nullptr;

// ---- The weapon-animation detour (Game:Main) ---------------------------------------------------

// VR_TRANSFORM_LOG=2: what the game hands the main player's weapon parts (the detour writes, the
// pose tick traces the blade while it is a transform clip: vanilla L1 for comparison).
struct HookObserve {
    s32 id{-2};
    s64 last_ns{0};
};
HookObserve g_observe{};
std::atomic<s32> g_seen_id{-1};
std::atomic<float> g_seen_t{0.0f};

// ---- Co-op (TRIAL): the weapon parts' clip on the other players' screens -----------------------
// What the detour hands our own weapon parts (a transform, the saw's loop, the wheel's step) goes
// to the other players on the side channel; their detour hands it to their copy of our hunter's
// parts, the time run on between packets.
struct CoopClipOwn {
    s64 ns{0};
    s32 clip{-1};
    float time{0.0f};
};
SeqLock<CoopClipOwn> g_coop_clip_own;
struct CoopClipSlot {
    u32 addr{0};
    u16 port{0};
    bool have{false};
    u8 seq{0};
    s32 clip{-1};
    float time{0.0f};
    float rate{1.0f}; // clip seconds a second, from his last two packets (the saw's speed)
    s64 at_ns{0};
    const u8* chr{nullptr};
    bool logged{false};
};
std::mutex g_coop_clip_mutex;
std::array<CoopClipSlot, 4> g_coop_clip_slots{};
std::atomic<s64> g_coop_clip_newest_ns{0}; // the last packet from anyone (the detour's only look)
constexpr s64 CoopClipStaleNs = 200 * Ms;

void CoopClipPublish(s32 clip, float time) {
    CoopClipOwn own{};
    own.ns = NowNs();
    own.clip = clip;
    own.time = time;
    g_coop_clip_own.Store(own);
}

// Another player's weapon parts (the detour): his clip and its time now; -1: the game's own.
s64 CoopClipFor(const u8* chr, u8* frame) {
    const s64 now = NowNs();
    if (now - g_coop_clip_newest_ns.load(std::memory_order_relaxed) > CoopClipStaleNs) {
        return -1;
    }
    std::lock_guard lock(g_coop_clip_mutex);
    for (CoopClipSlot& c : g_coop_clip_slots) {
        if (!c.have || c.chr != chr || now - c.at_ns > CoopClipStaleNs || c.clip < 0) {
            continue;
        }
        // Run on between his packets at his own rate, never far past the last one (a clip that
        // ended must not play on here); the saw's loop wraps as his does.
        const float ahead = std::min(static_cast<float>(now - c.at_ns) * 1e-9f, 0.07f);
        float t = c.time + c.rate * ahead;
        if (c.clip == VR::Tricks::SawLoopClip) {
            t = std::fmod(t, VR::Tricks::SawLoopS);
        }
        std::memcpy(frame + FrameClipTime, &t, sizeof(t));
        if (!c.logged) {
            c.logged = true;
            LOG_INFO(Core, "VR coop: another player's weapon parts play his clip {} (t {:.2f} s; his weapon's form here: style {})",
                     c.clip, t, WeaponStyle(const_cast<u8*>(chr)));
        }
        return c.clip;
    }
    return -1;
}

s64 PS4_SYSV_ABI WeaponAnimOverride(u8* chr, u8* frame, s32 game_id) {
    if (chr != nullptr && g_coop_clip_newest_ns.load(std::memory_order_relaxed) != 0 && chr != MainPlayer()) {
        return CoopClipFor(chr, frame);
    }
    if (g_log >= 2 && chr != nullptr && chr == MainPlayer()) {
        // What the game hands the weapon parts (vanilla L1: a000_19xxx with its clip time).
        const s64 now = NowNs();
        g_seen_id.store(game_id, std::memory_order_relaxed);
        g_seen_t.store(Read<float>(frame + FrameClipTime), std::memory_order_relaxed);
        if (game_id != g_observe.id || (game_id >= 0 && now - g_observe.last_ns > 100 * Ms)) {
            g_observe.id = game_id;
            g_observe.last_ns = now;
            u8* const modules = Read<u8*>(chr + L::OffsetChrModules);
            u8* const flags =
                Plausible(modules) ? Read<u8*>(modules + L::OffsetActionFlagModule) : nullptr;
            LOG_INFO(Core,
                     "VR transform: parts get id {} t={:.3f} (attack type {}, flag {}) style {} "
                     "pgd {} mirror {}",
                     game_id, Read<float>(frame + FrameClipTime), Read<s32>(chr + 0x1C4),
                     Plausible(flags) ? Read<s32>(flags + 0x1C) : -99, WeaponStyle(chr),
                     PgdStyle(chr), MirrorStyle(chr));
        }
    }
    if (!g_hook_active.load(std::memory_order_acquire)) {
        // Logarius' Wheel's spin step: the wheel model's own clip, the hunter's left alone. No
        // step running (nearly always): one seqlock read, no game memory.
        WheelSpinPose spin{};
        if (g_wheel_pose.Load(spin) && spin.active && spin.chr == chr && chr != nullptr &&
            chr == MainPlayer() && NowNs() - spin.ns < VR::Tricks::SawFreshNs &&
            WeaponStyle(chr) == T::StyleFormBTwoHanded &&
            B::Weapons::FamilyOf(RightWeapon(chr)) == WheelFamily) {
            std::memcpy(frame + FrameClipTime, &spin.time, sizeof(spin.time));
            CoopClipPublish(spin.clip, spin.time);
            return spin.clip;
        }
        SawWeaponPose saw{};
        if (chr == nullptr || chr != MainPlayer() || !g_saw_pose.Load(saw) ||
            !saw.active || saw.chr != chr || !VR::Tricks::SawFresh(saw.ns, NowNs()) ||
            WeaponStyle(chr) != 3 || B::Weapons::FamilyOf(RightWeapon(chr)) != VR::Tricks::SawFamily) {
            return -1;
        }
        std::memcpy(frame + FrameClipTime, &saw.time, sizeof(saw.time));
        // The weapon clip does not run the hunter's TAE, so sustain its native sparks here.
        // One slot follows the blade through spin-up and coast; it expires when this pose stops
        // being accepted (including stale requests, weapon changes and native transforms).
        u8* const ctl = chr + OffsetSfxCtl;
        if (g_ffx && Read<u8*>(ctl) == g_base + SfxCtlVtableRva) {
            g_sfx_slot(ctl, SawSpinSlot, SawSpinFfx, &SawSpinDummy, 0);
        }
        CoopClipPublish(VR::Tricks::SawLoopClip, saw.time);
        return VR::Tricks::SawLoopClip;
    }
    HookRun r{};
    if (!g_hook_run.Load(r) || !r.active || r.chr != chr || r.index < 0 ||
        r.index >= static_cast<s32>(T::Clips.size())) {
        return -1;
    }
    if (chr != MainPlayer()) {
        return -1;
    }
    const T::Clip& c = T::Clips[static_cast<size_t>(r.index)];
    const float elapsed = static_cast<float>(NowNs() - r.base_ns) * 1e-9f;
    if (elapsed > T::ClockSecondsTo(r.clock, c.length, c) + 1.0f) {
        return -1; // a run the pose tick never ended (a load): the game's own choice
    }
    const float t = T::ClockTime(r.clock, elapsed, c);
    std::memcpy(frame + FrameClipTime, &t, sizeof(t));
    g_hook_frames.fetch_add(1, std::memory_order_relaxed);
    CoopClipPublish(r.clip, t);
    return r.clip;
}

bool InstallHook(u8* module) {
    using namespace Xbyak::util;
    auto& c = *g_code;
    c.align(16);
    auto* const entry = const_cast<u8*>(c.getCurr());
    c.lea(rsp, ptr[rsp - 128]); // keep the guest red zone intact
    c.pushf();
    for (const auto& reg : {rax, rcx, rdx, rbx, rsi, rdi, r8, r9, r10, r11, rbp}) {
        c.push(reg);
    }
    c.mov(rdi, r15); // the PlayerIns
    c.mov(rsi, rbp); // its frame
    c.mov(edx, r14d);
    c.mov(rbp, rsp);
    c.and_(rsp, -32);
    c.sub(rsp, 32 * 16);
    for (int i = 0; i < 16; ++i) {
        c.vmovdqu(ptr[rsp + 32 * i], Xbyak::Ymm(i));
    }
    c.mov(rax, reinterpret_cast<u64>(&WeaponAnimOverride));
    c.call(rax);
    c.mov(ptr[rbp + 10 * 8], rax); // into the saved rax (pushed first): popped with the rest
    for (int i = 0; i < 16; ++i) {
        c.vmovdqu(Xbyak::Ymm(i), ptr[rsp + 32 * i]);
    }
    c.mov(rsp, rbp);
    for (const auto& reg : {rbp, r11, r10, r9, r8, rdi, rsi, rbx, rdx, rcx, rax}) {
        c.pop(reg);
    }
    c.popf();
    c.lea(rsp, ptr[rsp + 128]);
    Xbyak::Label vanilla;
    c.test(rax, rax);
    c.js(vanilla, Xbyak::CodeGenerator::T_NEAR);
    c.mov(r14d, eax); // the transform clip for every part
    c.vmovss(xmm1, ptr[rbp + FrameDt]);
    c.db(0xFF); // jmp qword [rip+0]; dq loop 3
    c.db(0x25);
    c.dd(0);
    c.dq(reinterpret_cast<u64>(module + Loop3Rva));
    c.L(vanilla);
    for (const u8 b : WeaponAnimSig) {
        c.db(b);
    }
    c.db(0xFF); // jmp qword [rip+0]; dq the loop choice's ja
    c.db(0x25);
    c.dd(0);
    c.dq(reinterpret_cast<u64>(module + WeaponAnimNextRva));
    c.ready();
    u8* const site = module + WeaponAnimSiteRva;
    if (!Hook::MakeWritable(site, WeaponAnimLen)) {
        LOG_ERROR(Core, "VR transform: could not make {:#x} writable", WeaponAnimSiteRva);
        return false;
    }
    Hook::WriteJump(site, WeaponAnimLen, entry);
    return true;
}

// ---- The pose tick ------------------------------------------------------------------------------

struct Run {
    bool active{false};
    u32 id{0};     // +1 per run
    u32 serial{0}; // the squeeze
    const T::Clip* clip{nullptr};
    s32 index{-1};
    T::Timing timing{};
    T::Clock clock{}; // the clip time from base_ns (a flick may re-base it)
    s64 base_ns{0};
    bool flick{false};
    bool no_join{false}; // a hand transform's: no swing joins it
    u32 window{0}; // the swing the flick happened in (logs)
    s64 switched_ns{0};
    s64 press_ns{0}; // the squeeze (presenter clock = ours)
    float start_t{0.0f};
    s64 start_ns{0};
    s32 weapon{-1};
    s32 slot{-1};
    s32 from{-1};
    u32 fired{0};
    bool switch_asked{false};
    bool switched{false};
    bool blade_seated{false};
    s64 switch_asked_ns{0};
    float t{0.0f};
    float last_trace_t{-1.0f};
    u32 sounds{0};
    u32 effects{0};
};

struct TickState {
    const u8* chr{nullptr};
    T::PullLatch latch{};
    Run run{};
    u32 runs{0};
    s32 weapon{-1};
    s32 slot{-1};
    s32 style{-1};
    T::Choice choice{};
    s32 logged_weapon{-2};
    s32 logged_style{-2};
    const char* logged_why{nullptr};
    bool first_logged{false};
    const char* last_wait{nullptr};
    u32 quench_seen{0}; // the newest FurnaceQuench handled
};
TickState g_tick{};
VR::Tricks::StakeReturn g_stake_return; // pose thread only, like g_tick
s64 g_stake_wait_logged{};              // the discharge whose waiting was logged

// The Boom Hammer's fire spent (Combat::FurnaceQuench): its form B (style 5) back to A (1) with
// the game's own SetWeaponStyle at site A, as a run's switch (its B->A has no clip: the parts
// change at the switch), once the game's attack lets go of the arm (at most QuenchWaitNs after the
// hit); older than QuenchStaleNs (a load, a pause), dropped.
constexpr s32 BoomHammerFamily = 280;
constexpr s32 BoomLitStyle = 5, BoomColdStyle = 1;
constexpr s64 QuenchWaitNs = 1'500'000'000;
constexpr s64 QuenchStaleNs = 4'000'000'000;
constexpr u32 QuenchRunBit = 0x80000000u; // its switch's run id (never a run's)

// The newest run for physical melee (TransformRun; the pose tick's thread only).
TransformRunInfo g_info{};

T::Timing CurrentTiming() {
    const auto& s = T::GetTransformSettings();
    return {s.speed, s.skip_s, s.retract_speed};
}

T::FlickTiming CurrentFlick() {
    const auto& s = T::GetTransformSettings();
    return {s.flick_speed, s.flick_lead_ms * 1e-3f};
}

void PublishHook(const Run& r, u8* chr) {
    HookRun h{};
    h.chr = chr;
    h.base_ns = r.base_ns;
    h.clip = r.clip != nullptr ? r.clip->clip : -1;
    h.index = r.index;
    h.clock = r.clock;
    h.run = r.id;
    h.active = r.active && !g_dry_run;
    g_hook_run.Store(h);
    g_hook_active.store(h.active, std::memory_order_release);
}

void PublishInfo(const Run& r) {
    TransformRunInfo& i = g_info;
    i.id = r.id;
    i.serial = r.serial;
    i.active = r.active;
    i.flick = r.flick;
    i.no_join = r.no_join;
    i.to_b = r.clip != nullptr && r.clip->to_b;
    i.from = r.from;
    i.style = r.clip != nullptr ? r.clip->style : -1;
    i.weapon = r.weapon;
    i.switch_asked = r.switch_asked;
    i.switched = r.switched;
    i.aborted = !r.active && !r.switched;
    i.start_ns = r.press_ns != 0 ? std::min(r.press_ns, r.start_ns) : r.start_ns;
    i.switched_ns = r.switched_ns;
    i.t = r.t;
}

// The game has the right arm for a dodge (roll, quickstep, backstep), an unverified clip or the
// game's own transform clip (L1, a000_019xxx: a weapon left on L1, e.g. the Boom Hammer's closing):
// the weapon may still transform (its clip is the weapon's own; vanilla only waits because the
// hunter's arms are busy). A weapon switch under way ends a transform anyway (the weapon id
// changes).
bool ArmFreeForWeapon(const MeleeBody& body) {
    if (!body.held || body.owner_id < 0) {
        return false;
    }
    const B::AnimClass c = B::ClassifyAnim(body.owner_id);
    return c == B::AnimClass::Dodge || c == B::AnimClass::Unverified ||
           c == B::AnimClass::Transform;
}

// The game animates the right arm for something else (an attack, a hit, an item, a gesture).
bool GameHasArm(const MeleeBody& body) {
    return !body.right_ik && !ArmFreeForWeapon(body);
}

// ... for its own attack (R1 / R2: no physical moves in this form, or melee=vanilla).
bool GameAttackHasArm(const MeleeBody& body) {
    if (!body.held || body.owner_id < 0) {
        return false;
    }
    const B::AnimClass c = B::ClassifyAnim(body.owner_id);
    return c == B::AnimClass::AttackRight || c == B::AnimClass::AttackBoth;
}

// Why a transform cannot start now (nullptr: it can).
const char* StartBlock(u8* chr, const MeleeBody& body, const TickState& t, s64 now) {
    if (t.choice.clip == nullptr) {
        return t.choice.why != nullptr ? t.choice.why : "no clip";
    }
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
    if (GameHasArm(body)) {
        // (A kept hit: your arm, but the game takes no transform before its cancel window.)
        return GameAttackHasArm(body) ? GameAttackBlock
               : body.attack_wait     ? "the game takes no attack yet"
                                      : "the game has the right arm";
    }
    if (Hp(chr) <= 0) {
        return "dead";
    }
    // A squeeze during a swing is a flick (transform_flick): the weapon changes form within the
    // stroke and physical melee makes it the transform attack. Without the flick it waits.
    Combat::MeleeWindow w{};
    if (!T::GetTransformSettings().flick && Combat::LatestMeleeWindow(w) && w.open &&
        now - w.ns < StatusFreshNs) {
        return "a swing is open";
    }
    if (t.run.active && !T::Interruptible(*t.run.clip, t.run.t, t.run.switched)) {
        return "the transform before is still locking";
    }
    return nullptr;
}

void Event(Combat::TransformEventKind kind, u32 serial, float a, float b, s64 now,
           const char* why = "", bool saif = false) {
    Combat::PushTransformEvent({kind, saif, serial, a, b, now, why});
}

void StartRun(u8* chr, TickState& t, u32 serial, s64 now, bool flick, u32 window,
              s64 press_ns, bool no_join, bool kick = false) {
    const T::Clip& c = *t.choice.clip;
    Run& r = t.run;
    if (r.active) {
        LOG_INFO(Core, "VR transform: run {} cut short at t={:.3f} by a new squeeze", r.id, r.t);
    }
    r = {};
    r.active = true;
    r.id = ++t.runs;
    r.serial = serial;
    r.clip = &c;
    r.index = static_cast<s32>(&c - T::Clips.data());
    r.timing = CurrentTiming();
    // A flick (a squeeze in motion) starts at the clip's flick start at the flick's pace: the form
    // switches within the stroke; a plain squeeze from the skipped still lead-in.
    r.flick = flick;
    r.no_join = no_join;
    r.window = window;
    r.clock = kick    ? T::KickClock(c)
              : flick ? T::FlickClock(c, CurrentFlick())
                      : T::NormalClock(c, r.timing);
    r.base_ns = now;
    r.start_t = r.clock.base_t;
    r.t = r.start_t;
    r.start_ns = now;
    r.press_ns = press_ns;
    r.weapon = t.weapon;
    r.slot = t.slot;
    r.from = t.style;
    PublishHook(r, chr);
    const float to_switch = T::ClockSecondsTo(r.clock, c.t_style, c);
    Event(Combat::TransformEventKind::Started, serial, static_cast<float>(c.clip), to_switch, now);
    LOG_INFO(Core,
             "VR transform: #{} start {} {} a000_{} (style {} -> {} at t={:.3f}; clip {:.3f} s "
             "from t={:.3f} at x{:.2f}{}: switch in {:.3f} s){}{} | E {} PGD {} mirror {} | thread "
             "'{}'",
             serial, FamilyName(c.family), c.to_b ? "A->B" : "B->A", c.clip, t.style, c.style,
             c.t_style, c.length, r.start_t, r.clock.speed,
             T::ClockLeadSeconds(r.clock) > 0.0f
                 ? fmt::format(" (x{:.2f} to the switch: transform_retract_speed)",
                               r.clock.lead_speed)
                 : std::string{},
             to_switch,
             flick ? fmt::format(" FLICK{} {:.0f} ms after the squeeze",
                                 window != 0 ? fmt::format(" in swing #{}", window) : std::string{},
                                 static_cast<double>(now - press_ns) * 1e-6)
                   : std::string{},
             c.weapon_anim ? "" : " (no weapon clip: the parts change at the switch)",
             WeaponStyle(chr), PgdStyle(chr), MirrorStyle(chr), Common::GetCurrentThreadName());
}

// Ends the run (the detour lets the game's own choice through again).
void EndRun(u8* chr, TickState& t, const char* why, bool done, s64 now) {
    Run& r = t.run;
    if (!r.active) {
        return;
    }
    r.active = false;
    PublishHook(r, chr);
    PublishInfo(r);
    {
        std::scoped_lock lock{g_switch_mutex};
        if (g_switch_req.run == r.id) {
            g_switch_due.store(0, std::memory_order_release); // a switch not done any more
        }
    }
    const float elapsed = static_cast<float>(now - r.start_ns) * 1e-9f;
    if (done) {
        Event(Combat::TransformEventKind::Done, r.serial, 0.0f, 0.0f, now);
    } else {
        Event(Combat::TransformEventKind::Aborted, r.serial, r.switched ? 1.0f : 0.0f, 0.0f, now,
              why);
    }
    LOG_INFO(Core,
             "VR transform: #{} {}{} after {:.3f} s (t={:.3f}{}): style now E {} PGD {} mirror {}; "
             "{} sounds, {} effects, the detour {} frames",
             r.serial, r.flick ? "flick " : "", done ? "done" : fmt::format("ABORTED ({})", why),
             elapsed, r.t, r.switched ? ", switched" : ", no form change", WeaponStyle(chr),
             PgdStyle(chr),
             MirrorStyle(chr), r.sounds, r.effects,
             g_hook_frames.exchange(0, std::memory_order_relaxed));
}

// The game's own sound, effect and dummy calls (each by its signature; null: not used).
void FindEffects(u8* module) {
    g_sound = std::memcmp(module + PlaySoundRva, PlaySoundSig.data(), PlaySoundSig.size()) == 0 &&
              std::memcmp(module + SoundTypeRva, SoundTypeSig.data(), SoundTypeSig.size()) == 0;
    if (g_sound) {
        g_play_sound = reinterpret_cast<PlaySoundFn>(module + PlaySoundRva);
        s32 disp{};
        std::memcpy(&disp, module + SoundTypeRva + 3, sizeof(disp));
        g_sound_table = module + SoundTypeRva + 7 + disp;
    }
    g_ffx = std::memcmp(module + SfxSlotRequestRva, SfxSlotRequestSig.data(),
                        SfxSlotRequestSig.size()) == 0 &&
            std::memcmp(module + CtlCtorRva, CtlCtorSig.data(), CtlCtorSig.size()) == 0;
    if (g_ffx) {
        g_sfx_slot = reinterpret_cast<SfxSlotRequestFn>(module + SfxSlotRequestRva);
    }
    if (std::memcmp(module + DmyPolyRva, DmyPolySig.data(), DmyPolySig.size()) == 0) {
        g_dmy_poly = reinterpret_cast<DmyPolyFn>(module + DmyPolyRva);
    }
}

} // namespace

bool AddPlayerEffect(u8* chr, s32 id) {
    return chr != nullptr && g_base != nullptr && !g_dry_run && AddPlayerSpEffect(chr, id);
}

bool SpawnWeaponFfx(u8* chr, s32 slot, s32 ffx, s32 dummy) {
    if (chr == nullptr || g_sfx_slot == nullptr || g_dry_run) {
        return false;
    }
    u8* const ctl = chr + OffsetSfxCtl;
    if (Read<u8*>(ctl) != g_base + SfxCtlVtableRva) {
        return false;
    }
    g_sfx_slot(ctl, slot, ffx, &dummy, 0);
    return true;
}

bool PlayWeaponSound(u8* chr, s32 id, bool effect) {
    std::array<float, 12> grip{};
    if (chr == nullptr || !g_sound || !T::GetTransformSettings().cues || g_dry_run ||
        !DummyMtx(chr, RightWeaponDummy, grip)) {
        return false;
    }
    alignas(16) std::array<float, 4> p{grip[3], grip[7], grip[11], 1.0f};
    const bool flip = g_sound_table != nullptr && Read<u8>(g_sound_table + 3) != 0;
    u64 handle = 0;
    g_play_sound(&handle, p.data(), effect ? T::SoundS : flip ? 0xA : 1, id);
    return true;
}

namespace {

void PlayCues(u8* chr, Run& r, const T::CueStep& step, s64 now) {
    const T::Clip& c = *r.clip;
    const bool cues = T::GetTransformSettings().cues && !g_dry_run;
    std::array<float, 12> grip{};
    const bool have_grip = DummyMtx(chr, RightWeaponDummy, grip);
    u8* const ctl = chr + OffsetSfxCtl;
    const bool ctl_ok = g_ffx && Read<u8*>(ctl) == g_base + SfxCtlVtableRva;
    for (u32 i = 0; i < c.cue_count; ++i) {
        const u32 bit = 1u << i;
        const T::Cue& q = c.cues[i];
        if ((step.fire & bit) != 0) {
            u64 handle = 0;
            if (q.kind == T::CueKind::Sound) {
                ++r.sounds;
                const bool effect_sound = q.b == T::SoundS;
                if (cues && g_sound && have_grip) {
                    alignas(16) std::array<float, 4> p{grip[3], grip[7], grip[11], 1.0f};
                    // An s<id> as event 128 plays it (type 5); a c<id> with that event's flip.
                    const bool flip = g_sound_table != nullptr && Read<u8>(g_sound_table + 3) != 0;
                    const s32 type = effect_sound ? T::SoundS : (flip ? 0xA : 1);
                    g_play_sound(&handle, p.data(), type, q.a);
                }
                // On the Saif, feel the blade move on the first sound and the actual form lock.
                // Its remaining closely spaced sounds still play in full.
                if (!effect_sound && (c.family != 230 || q.a == 4800)) {
                    Event(Combat::TransformEventKind::Detent, r.serial, static_cast<float>(q.a),
                          r.t, now, "", c.family == 230);
                }
            } else {
                ++r.effects;
                if (cues && ctl_ok) {
                    const s32 dummy = q.b;
                    g_sfx_slot(ctl, q.c, q.a, &dummy, 0);
                }
            }
            if (g_log >= 1) {
                LOG_INFO(Core, "VR transform: #{} t={:.3f} {} {} (event at {:.3f})", r.serial, r.t,
                         q.kind != T::CueKind::Sound ? "effect"
                         : q.b == T::SoundS          ? "sound s"
                                                     : "sound c",
                         q.kind == T::CueKind::Sound
                             ? fmt::format("{} handle {:#x}", q.a, handle)
                             : fmt::format("{} on dummy {} slot {}", q.a, q.b, q.c),
                         q.t0);
            }
        }
        if ((step.held & bit) != 0 && cues && ctl_ok) {
            const s32 dummy = q.b;
            g_sfx_slot(ctl, q.c, q.a, &dummy, 0);
            if ((r.fired & bit) == 0) {
                r.fired |= bit; // counted once
                ++r.effects;
            }
        }
    }
}

// VR_TRANSFORM_LOG: the weapon's dummies in the grip's frame (cm: x right, y up, z forward of the
// R_Weapon dummy), every ~0.05 s of clip time: the clip moving the blade in the hand.
void TraceBlade(u8* chr, u32 serial, float t, float& last_t) {
    if (g_log < 1 || (t - last_t < 0.05f && t >= last_t)) {
        return;
    }
    last_t = t;
    std::array<float, 12> g{};
    if (!DummyMtx(chr, RightWeaponDummy, g)) {
        return;
    }
    std::string text;
    for (const s32 id : TraceDummies) {
        std::array<float, 12> m{};
        if (!DummyMtx(chr, id, m)) {
            continue;
        }
        const float dx = m[3] - g[3];
        const float dy = m[7] - g[7];
        const float dz = m[11] - g[11];
        if (dx * dx + dy * dy + dz * dz > TraceFarM * TraceFarM) {
            continue; // the part is not shown (its dummies answer far away)
        }
        // Rows of [R | t]: the grip's axes are R's columns.
        const float lx = g[0] * dx + g[4] * dy + g[8] * dz;
        const float ly = g[1] * dx + g[5] * dy + g[9] * dz;
        const float lz = g[2] * dx + g[6] * dy + g[10] * dz;
        text +=
            fmt::format(" {}:({:.1f},{:.1f},{:.1f})", id, lx * 100.0f, ly * 100.0f, lz * 100.0f);
    }
    LOG_INFO(Core, "VR transform: #{} trace t={:.3f} style {}{}", serial, t, WeaponStyle(chr),
             text.empty() ? " (no weapon dummies)" : text);
}

void StepRun(u8* chr, TickState& t, const MeleeBody& body, s64 now) {
    Run& r = t.run;
    if (!r.active) {
        return;
    }
    const T::Clip& c = *r.clip;
    r.t = T::ClockTime(r.clock, static_cast<float>(now - r.base_ns) * 1e-9f, c);
    // Hard aborts (any time) and the game taking the arm before the switch (a cancel: no change).
    s32 slot = -1;
    const s32 weapon = RightWeapon(chr, &slot);
    if (weapon != r.weapon || slot != r.slot) {
        EndRun(chr, t, "the right weapon changed", false, now);
        return;
    }
    if (Hp(chr) <= 0 || body.reason == B::GateReason::Dead) {
        EndRun(chr, t, "dead", false, now);
        return;
    }
    if (!r.switched && !r.switch_asked) {
        const char* cancel = nullptr;
        if (GameHasArm(body)) {
            cancel = "the game took the right arm";
        } else if (body.reason == B::GateReason::Throw) {
            cancel = "visceral or grab";
        } else if (body.reason == B::GateReason::Event) {
            cancel = "event";
        } else if (body.reason == B::GateReason::Ladder) {
            cancel = "ladder";
        } else if (VR::CinematicActive()) {
            cancel = "cinematic";
        }
        if (cancel != nullptr) {
            EndRun(chr, t, cancel, false, now);
            return;
        }
    }
    const T::CueStep step = T::StepCues(c, r.start_t, r.t, r.fired);
    PlayCues(chr, r, step, now);
    TraceBlade(chr, r.serial, r.t, r.last_trace_t);
    // The form switch: site A calls the game's own event 32 on the next update.
    if (!r.switch_asked && r.t >= c.t_style) {
        r.switch_asked = true;
        r.switch_asked_ns = now;
        if (g_dry_run) {
            r.switched = true;
            r.switched_ns = now;
            LOG_INFO(Core, "VR transform: #{} DRY RUN: style {} -> {} at t={:.3f} not written",
                     r.serial, r.from, c.style, r.t);
        } else {
            std::scoped_lock lock{g_switch_mutex};
            g_switch_req = {r.id, chr, c.style, r.from, r.weapon, now, c.speffect};
            g_switch_due.store(r.id, std::memory_order_release);
        }
    }
    if (r.switch_asked && !r.switched) {
        SwitchResult res{};
        {
            std::scoped_lock lock{g_switch_mutex};
            res = g_switch_res;
        }
        if (res.run == r.id) {
            if (!res.ok) {
                EndRun(chr, t, res.why, false, now);
                return;
            }
            r.switched = true;
            r.switched_ns = now;
            Event(Combat::TransformEventKind::Locked, r.serial, static_cast<float>(c.style), r.t,
                  now, "", c.family == 230);
            if (r.flick) {
                LOG_INFO(Core, "VR transform: #{} flick switched {:.0f} ms after the squeeze",
                         r.serial, static_cast<double>(now - r.start_ns) * 1e-6);
            }
        } else if (now - r.switch_asked_ns > SwitchWaitNs) {
            EndRun(chr, t, "site A did not switch the form", false, now);
            return;
        }
    }
    // The Saif keeps moving after SetWeaponStyle. Use clip time so a flick or a
    // faster return seats on the same animation frame as an ordinary squeeze.
    if (c.family == 230 && r.switched && !r.blade_seated && !g_dry_run &&
        r.t >= (c.to_b ? 0.700f : 0.733f)) {
        r.blade_seated = true;
        Event(Combat::TransformEventKind::BladeSeated, r.serial, static_cast<float>(c.style),
              r.t, now, "", true);
    }
    if (r.t >= c.length) {
        if (r.switched) {
            EndRun(chr, t, "", true, now);
        } else if (now - r.base_ns >
                   static_cast<s64>(T::ClockSecondsTo(r.clock, c.length, c) * 1e9f) + EndGraceNs) {
            EndRun(chr, t, "the form never switched", false, now);
        }
    }
}

// A swing joined the run before its switch (physical melee): the rest at the flick's pace.
void MakeFlick(u8* chr, TickState& t, u32 window, s64 now) {
    Run& r = t.run;
    if (!r.active || r.flick || r.switch_asked) {
        return;
    }
    const T::Clip& c = *r.clip;
    r.t = T::ClockTime(r.clock, static_cast<float>(now - r.base_ns) * 1e-9f, c);
    const float speed_was = T::ClockSpeedAt(r.clock, r.t);
    r.clock = T::FlickFrom(c, r.t, speed_was, CurrentFlick());
    r.base_ns = now;
    r.flick = true;
    r.window = window;
    PublishHook(r, chr);
    PublishInfo(r);
    LOG_INFO(Core,
             "VR transform: #{} swing #{} joined at t={:.3f}: a FLICK from here, x{:.2f} -> x{:.2f} "
             "(switch in {:.3f} s)",
             r.serial, window, r.t, speed_was, r.clock.speed,
             T::ClockSecondsTo(r.clock, c.t_style, c));
}

void LogWeapon(TickState& t) {
    if (t.weapon == t.logged_weapon && t.style == t.logged_style && t.choice.why == t.logged_why) {
        return;
    }
    t.logged_weapon = t.weapon;
    t.logged_style = t.style;
    t.logged_why = t.choice.why;
    const T::Clip* c = t.choice.clip;
    LOG_INFO(Core, "VR transform: right weapon {} ({}) style {}: {}",
             FamilyName(B::Weapons::FamilyOf(t.weapon)), t.weapon, t.style,
             c != nullptr ? fmt::format("native a000_{} ({:.3f} s, style {} at t={:.3f}{}{})",
                                        c->clip, c->length, c->style, c->t_style,
                                        c->weapon_anim ? "" : ", no weapon clip",
                                        c->support == T::Support::Untested ? ", untested" : "")
                          : fmt::format("L1 ({})", t.choice.why != nullptr ? t.choice.why : "?"));
}

// ---- Logarius' Wheel's spin steps (core/vr/wheel_rev.h) -----------------------------------------

namespace W = VR::WheelRev;

struct WheelSpinRun {
    u8* chr{nullptr};
    u32 seen{0}; // the newest WheelSpin handled
    s32 step{0}; // the running step (0: none)
    s64 start_ns{0};
    u32 sounds{0}; // bit i: W::SpinSounds[i] played
    bool buff_asked{false};
    s32 hp_start{-1};
};
WheelSpinRun g_spin{};

// The running step's buff, to site A (once; the step before's goes before the next starts).
void AskWheelBuff(u8* chr, WheelSpinRun& s) {
    if (s.buff_asked || s.step <= 0) {
        return;
    }
    s.buff_asked = true;
    std::scoped_lock lock{g_wheel_buff_mutex};
    if (g_wheel_buff_count < g_wheel_buffs.size()) {
        g_wheel_buffs[g_wheel_buff_count++] = {chr, W::ClipOf(s.step).speffect, s.step};
        g_wheel_buff_due.store(true, std::memory_order_release);
    }
}

void EndWheelSpin(u8* chr, WheelSpinRun& s, s64 now, const char* how) {
    if (s.step <= 0) {
        return;
    }
    g_wheel_pose.Store({chr, now, -1, 0.0f, false});
    LOG_INFO(Core, "VR wheel spin: step {} {} after {:.2f} s (HP {} -> {})", s.step, how,
             static_cast<double>(now - s.start_ns) * 1e-9, s.hp_start, Hp(chr));
    s.step = 0;
}

// Every main-player update: starts the step the presenter asked for (Combat::WheelSpin), then runs
// it: the wheel model's clip for the detour, the clip's sounds at the hand and its sparks on the
// wheel, and its buff at the step's time (to site A). The hunter's own animation is untouched.
void WheelSpinTick(u8* chr, s64 now) {
    WheelSpinRun& s = g_spin;
    if (chr != s.chr) {
        // A new character object (a load): a step of the old one is over.
        if (s.step > 0) {
            g_wheel_pose.Store({});
        }
        const u32 seen = s.seen;
        s = {};
        s.chr = chr;
        s.seen = seen;
    }
    // Read from the game only with a new step or one running (nothing on an idle update).
    const auto wheel_b = [chr] {
        return WeaponStyle(chr) == T::StyleFormBTwoHanded &&
               B::Weapons::FamilyOf(RightWeapon(chr)) == WheelFamily;
    };
    const bool available = g_installed && g_hooked && !g_dry_run;
    Combat::WheelSpin req{};
    if (Combat::LatestWheelSpin(req) && req.serial != s.seen) {
        s.seen = req.serial;
        const char* refuse = !available                   ? "the weapon hook is not in"
                             : g_add_speffect == nullptr  ? "no AddSpEffect (its signature)"
                             : !wheel_b()                 ? "not Logarius' Wheel in both hands"
                             : now - req.ns > WheelSpinStaleNs ? "stale"
                             : Hp(chr) <= 0               ? "dead"
                             : g_info.active              ? "transforming"
                                                          : nullptr;
        if (refuse != nullptr) {
            LOG_INFO(Core, "VR wheel spin: step {} refused ({})", req.step, refuse);
        } else {
            AskWheelBuff(chr, s); // the step before's buff first (the game's order)
            const W::StepClip& c = W::ClipOf(req.step);
            s.step = std::clamp(req.step, 1, W::Steps);
            s.start_ns = now;
            s.sounds = 0;
            s.buff_asked = false;
            s.hp_start = Hp(chr);
            LOG_INFO(Core,
                     "VR wheel spin: step {} (weapon clip {}, {:.2f} s; SpEffect {} at {:.2f} s) "
                     "{:.0f} ms after the pull, HP {}",
                     s.step, c.clip, c.length, c.speffect, c.buff_s,
                     static_cast<double>(now - req.ns) * 1e-6, s.hp_start);
        }
    }
    if (s.step <= 0) {
        return;
    }
    if (const bool held = wheel_b(); !available || !held || Hp(chr) <= 0) {
        EndWheelSpin(chr, s, now, !held ? "STOPPED (the wheel left both hands)" : "STOPPED");
        return;
    }
    const W::StepClip& c = W::ClipOf(s.step);
    const float t = static_cast<float>(now - s.start_ns) * 1e-9f;
    if (t >= c.buff_s) {
        AskWheelBuff(chr, s);
    }
    if (t >= c.length) {
        EndWheelSpin(chr, s, now, "done");
        return;
    }
    g_wheel_pose.Store({chr, now, c.clip, t, true});
    const bool cues = T::GetTransformSettings().cues;
    std::array<float, 12> grip{};
    bool have_grip = false, tried_grip = false;
    for (u32 i = 0; i < W::SpinSounds.size(); ++i) {
        const u32 bit = 1u << i;
        if ((s.sounds & bit) != 0 || t < W::SpinSounds[i].t) {
            continue;
        }
        s.sounds |= bit;
        if (!tried_grip) {
            tried_grip = true;
            have_grip = DummyMtx(chr, RightWeaponDummy, grip);
        }
        if (cues && g_sound && have_grip) {
            u64 handle = 0;
            alignas(16) std::array<float, 4> p{grip[3], grip[7], grip[11], 1.0f};
            const s32 type = g_sound_table != nullptr && Read<u8>(g_sound_table + 3) != 0 ? 0xA : 1;
            g_play_sound(&handle, p.data(), type, W::SpinSounds[i].id);
        }
    }
    u8* const ctl = chr + OffsetSfxCtl;
    if (cues && g_ffx && t >= W::SparkFromS && t < W::SparkToS &&
        Read<u8*>(ctl) == g_base + SfxCtlVtableRva) {
        const s32 dummy = W::SparkDummy;
        g_sfx_slot(ctl, WheelSparkSlot, W::SparkFfx, &dummy, 0);
    }
}

// Site A: the spin steps' buffs the pose tick asked for, in order (the game's own add).
void WheelBuffSiteA(u8* player) {
    if (!g_wheel_buff_due.load(std::memory_order_acquire)) {
        return;
    }
    std::array<WheelBuff, 4> buffs{};
    u32 n = 0;
    {
        std::scoped_lock lock{g_wheel_buff_mutex};
        buffs = g_wheel_buffs;
        n = g_wheel_buff_count;
        g_wheel_buff_count = 0;
        g_wheel_buff_due.store(false, std::memory_order_release);
    }
    for (u32 i = 0; i < n; ++i) {
        const WheelBuff& b = buffs[i];
        const char* refuse =
            b.chr != player ? "not the main player any more"
            : WeaponStyle(player) != T::StyleFormBTwoHanded ||
                    B::Weapons::FamilyOf(RightWeapon(player)) != WheelFamily
                ? "the wheel left both hands"
            : Hp(player) <= 0 ? "dead"
                              : nullptr;
        const bool added = refuse == nullptr && AddPlayerSpEffect(player, b.id);
        LOG_INFO(Core, "VR wheel spin: step {}: SpEffect {} {} (HP {})", b.step, b.id,
                 added ? std::string{"added"}
                       : fmt::format("NOT added ({})", refuse != nullptr ? refuse : "the add"),
                 Hp(player));
    }
}

} // Anonymous namespace

bool WheelSpinNow(const u8* chr, float& time) {
    WheelSpinPose spin{};
    if (chr == nullptr || !g_wheel_pose.Load(spin) || !spin.active || spin.chr != chr ||
        NowNs() - spin.ns >= VR::Tricks::SawFreshNs) {
        return false;
    }
    time = spin.time;
    return true;
}

void InstallTransform(VAddr base, u64 size) {
    if (g_base != nullptr) {
        return;
    }
    auto* const module = reinterpret_cast<u8*>(base);
    const auto& ts = T::GetTransformSettings();
    bool native = ts.native;
    if (const char* env = std::getenv("VR_TRANSFORM"); env != nullptr) {
        native = std::string_view{env} != "vanilla" && std::string_view{env} != "0";
    }
    if (const char* value = std::getenv("VR_TRANSFORM_LOG"); value != nullptr) {
        g_log = std::max(std::atoi(value), 1);
    }
    g_dry_run = std::getenv("VR_TRANSFORM_DRYRUN") != nullptr;
    if (size <= WorldChrManRva + 8) {
        LOG_INFO(Core,
                 "VR transform: eboot too small ({:#x}) for Bloodborne 1.09; the right grip "
                 "is L1",
                 size);
        return;
    }
    if (!native && g_log < 2) {
        g_vanilla = true;
        LOG_INFO(Core, "VR transform: transform=vanilla: the right grip is L1 (the game's "
                       "transform animation)");
        return;
    }
    struct Site {
        const char* name;
        u64 rva;
        const u8* sig;
        size_t length;
    };
    const std::array<Site, 10> sites = {{
        {"weapon-animation site", WeaponAnimSiteRva, WeaponAnimSig.data(), WeaponAnimSig.size()},
        {"its context", WeaponAnimCtxRva, WeaponAnimCtxSig.data(), WeaponAnimCtxSig.size()},
        {"its loop choice", WeaponAnimNextRva, WeaponAnimNextSig.data(), WeaponAnimNextSig.size()},
        {"loop 3", Loop3Rva, Loop3Sig.data(), Loop3Sig.size()},
        {"TAE listener ctor", ListenerCtorRva, ListenerCtorSig.data(), ListenerCtorSig.size()},
        {"TAE handler", TaeHandlerRva, TaeHandlerSig.data(), TaeHandlerSig.size()},
        {"event 32 dispatch", Case32HeadRva, Case32HeadSig.data(), Case32HeadSig.size()},
        {"event 32 write", Case32BodyRva, Case32BodySig.data(), Case32BodySig.size()},
        {"event 32 save sync", Case32SyncRva, Case32SyncSig.data(), Case32SyncSig.size()},
        {"GetWeaponId", WeaponIdRva, WeaponIdSig.data(), WeaponIdSig.size()},
    }};
    bool ok =
        std::memcmp(module + IsMainPlayerRva, IsMainPlayerSig.data(), IsMainPlayerSig.size()) == 0;
    std::string bad = ok ? "" : " IsMainPlayer";
    if (ok) {
        s32 disp{};
        std::memcpy(&disp, module + IsMainPlayerRva + 13, sizeof(disp));
        if (IsMainPlayerRva + 17 + static_cast<s64>(disp) != WorldChrManRva) {
            ok = false;
            bad += " WorldChrMan proof";
        }
    }
    for (const Site& s : sites) {
        if (std::memcmp(module + s.rva, s.sig, s.length) != 0) {
            ok = false;
            bad += fmt::format(" {} at {:#x} (live {})", s.name, s.rva,
                               Hook::HexBytes(module + s.rva, std::min<size_t>(s.length, 24)));
        }
    }
    if (ok) {
        s32 disp{};
        std::memcpy(&disp, module + ListenerCtorRva + 3, sizeof(disp));
        if (ListenerCtorRva + 7 + static_cast<s64>(disp) != ListenerVtableRva) {
            ok = false;
            bad += " listener vtable proof";
        }
    }
    const bool site_a = IsPlayerHookInstalled();
    if (ok && !site_a) {
        ok = false;
        bad += " (the player update hook, site A, is not installed)";
    }
    if (!ok) {
        LOG_WARNING(Core,
                    "VR transform: weapon-only transform NOT installed:{}; the right grip is "
                    "L1",
                    bad);
        return;
    }
    g_base = module;
    g_tae_event = reinterpret_cast<TaeEventFn>(module + TaeHandlerRva);
    if (std::memcmp(module + AddSpEffectRva, AddSpEffectSig.data(), AddSpEffectSig.size()) == 0) {
        g_add_speffect = reinterpret_cast<AddSpEffectFn>(module + AddSpEffectRva);
    }
    FindEffects(module);
    try {
        g_code = std::make_unique<Xbyak::CodeGenerator>(1024);
        g_hooked = InstallHook(module);
    } catch (const Xbyak::Error& error) {
        LOG_ERROR(Core, "VR transform: code emission failed ({}); the right grip is L1",
                  error.what());
        g_hooked = false;
    }
    if (!g_hooked) {
        g_base = nullptr;
        return;
    }
    g_installed = true;
    g_native = native;
    u32 tested = 0;
    u32 untested = 0;
    u32 vanilla = 0;
    for (const T::Clip& c : T::Clips) {
        (c.support == T::Support::Tested     ? tested
         : c.support == T::Support::Untested ? untested
                                             : vanilla) += 1;
    }
    LOG_INFO(Core,
             "VR transform: weapon-only transform {} (detour at {:#x}, TAE listener and event 32 "
             "ok, GetWeaponId ok, WorldChrMan ok, site A ok; sounds {}, effects {}, dummies {}): "
             "{} clips ({} tested, {} untested, {} kept on L1) | {}{}{}",
             native ? "installed" : "OBSERVING ONLY (transform=vanilla)", WeaponAnimSiteRva,
             g_sound ? "ok" : "MISMATCH (none)", g_ffx ? "ok" : "MISMATCH (none)",
             g_dmy_poly != nullptr ? "ok" : "MISMATCH (no sound position)", T::Clips.size(), tested,
             untested, vanilla, T::TransformSettingsText(),
             g_log > 0 ? fmt::format(" log={}", g_log) : std::string{},
             g_dry_run ? " DRY RUN (the game untouched)" : "");
}

bool SetSawWeaponPose(u8* chr, float time, bool active) {
    const bool available = g_installed && g_hooked && !g_dry_run;
    // The melee pose tick is the sole writer. Refresh while spinning and clear
    // once on stop, including a lost player or a disabled hook.
    static bool published = false;
    if (available && active) {
        g_saw_pose.Store({chr, NowNs(), time, true});
        published = true;
    } else if (published) {
        g_saw_pose.Store({});
        published = false;
    }
    return available;
}

void ArmStakeReturn(u8* chr, s64 attack_ns) {
    if (!g_installed || !g_native || g_dry_run || chr == nullptr || attack_ns <= 0) {
        return;
    }
    s32 slot = -1;
    const s32 weapon = RightWeapon(chr, &slot);
    if (B::Weapons::FamilyOf(weapon) == 110 && WeaponStyle(chr) == 5) {
        g_stake_return.Arm(reinterpret_cast<std::uintptr_t>(chr), weapon, slot, attack_ns,
                           VR::Tricks::StakeKickOut());
    }
}

void TransformPoseTick(u8* chr, const MeleeBody& body) {
    if (chr == nullptr) {
        return;
    }
    const s64 now = NowNs();
    WheelSpinTick(chr, now);
    auto& t = g_tick;
    Combat::TransformStatus status{};
    status.ns = now;
    status.installed = g_installed;
    if (!g_installed || !g_native) {
        status.why = g_vanilla || g_installed ? "transform=vanilla" : "not installed";
        g_swing_block = nullptr;
        Combat::PublishTransformStatus(status);
        if (g_installed && g_log >= 2) {
            // Observing vanilla L1: the blade through the game's own clip (serial 0).
            static float last_t = -1.0f;
            const s32 seen = g_seen_id.load(std::memory_order_relaxed);
            if (seen >= 0 && seen % 1'000'000 >= 19000 && seen % 1'000'000 <= 19999) {
                TraceBlade(chr, 0, g_seen_t.load(std::memory_order_relaxed), last_t);
            }
        }
        return;
    }
    status.native = true; // (from here on a FurnaceQuench is carried out)
    if (chr != t.chr) {
        // A new character object (a load): a run of the old one is over without a switch.
        if (t.run.active) {
            t.run.active = false;
            PublishHook(t.run, nullptr);
        }
        const T::PullLatch latch = t.latch;
        const u32 runs = t.runs;
        t = {};
        t.chr = chr;
        t.latch = latch;
        t.latch.pending = 0;
        t.runs = runs;
    }
    if (!t.first_logged) {
        t.first_logged = true;
        LOG_INFO(Core, "VR transform: first pose tick on thread '{}'",
                 Common::GetCurrentThreadName());
    }
    t.weapon = RightWeapon(chr, &t.slot);
    t.style = WeaponStyle(chr);
    t.choice =
        T::Choose(B::Weapons::FamilyOf(t.weapon), t.style, T::GetTransformSettings().untested,
                  VR::Tricks::GetTrickSettings().chikage_scabbard);
    if (t.choice.clip != nullptr && t.choice.clip->speffect > 0 && g_add_speffect == nullptr) {
        t.choice = {nullptr, "its SpEffect cannot be added (AddSpEffect's signature)"};
    }
    LogWeapon(t);
    // The scabbard's blood on the clean Chikage (core/vr/chikage.h): the game's own effect on the
    // blade, kept alive while it lasts.
    // ... and every hit that lands, again for a moment (chikage.h NoteHit).
    const bool draw_gush =
        body.scabbard_burst_ns > 0 && now >= body.scabbard_burst_ns &&
        now - body.scabbard_burst_ns < static_cast<s64>(VR::Chikage::BloodBurstS * 1e9f) &&
        body.scabbard_burst_ns > VR::Chikage::last_wave_ns.load(std::memory_order_relaxed);
    const s64 hit_ns = VR::Chikage::g_hit_ns.load(std::memory_order_acquire);
    const int hit_level = VR::Chikage::g_hit_level.load(std::memory_order_relaxed);
    const bool hit_gush = hit_ns > 0 && now >= hit_ns &&
                          now - hit_ns < static_cast<s64>(VR::Chikage::HitGushFor(hit_level) * 1e9f);
    if ((draw_gush || hit_gush) && g_ffx && body.driven &&
        (t.style == T::StyleFormA || T::IsFormB(t.style)) &&
        VR::Tricks::Scabbard(B::Weapons::FamilyOf(t.weapon))) {
        u8* const ctl = chr + OffsetSfxCtl;
        if (Read<u8*>(ctl) == g_base + SfxCtlVtableRva) {
            const s32 form = t.style == T::StyleFormA ? 0 : 2000;
            // The draw's red flare: two, at mid-blade and the tip (chikage.h FlareAt), for its
            // first FlareS (chikage.h FlareS).
            if (draw_gush && now - body.scabbard_burst_ns < static_cast<s64>(VR::Chikage::FlareS * 1e9f)) {
                for (const std::size_t i : VR::Chikage::FlareAt) {
                    const s32 at = VR::Chikage::BloodDummies[i] + form;
                    g_sfx_slot(ctl, VR::Chikage::BloodSlots[i], VR::Chikage::BloodFfx, &at, 0);
                }
            }
            // The flying blood (FlingFfx): off the tip, and mid-blade too for the draw's first
            // DoubleGushS or a heavy or charged hit.
            const bool both = (draw_gush && now - body.scabbard_burst_ns <
                                                static_cast<s64>(VR::Chikage::DoubleGushS * 1e9f)) ||
                              (hit_gush && hit_level >= 2);
            // (A charged hit or the draw's own hit: the guard's end too, "a lot of blood".)
            const bool all = hit_gush && hit_level >= 3;
            for (std::size_t i : {std::size_t{2}, std::size_t{1}, std::size_t{0}}) {
                if ((i == 1 && !both) || (i == 0 && !all)) continue;
                const s32 dummy = VR::Chikage::BloodDummies[i] + form;
                g_sfx_slot(ctl, VR::Chikage::DoubleSlots[i], VR::Chikage::FlingFfx, &dummy, 0);
            }
        }
    }

    StepRun(chr, t, body, now);

    const char* block = StartBlock(chr, body, t, now);
    Combat::TransformPull pull{};
    const bool have = Combat::LatestTransformPull(pull);
    T::PullInput in{};
    in.have = have;
    in.serial = pull.serial;
    in.press_ns = pull.press_ns;
    in.now = now;
    in.buffer_ns = static_cast<s64>(T::GetTransformSettings().buffer_ms * 1e6f);
    if (block == GameAttackBlock) {
        in.buffer_ns = std::max(in.buffer_ns, GameAttackWaitNs); // until its cancel window
    }
    in.can_start = block == nullptr;
    // The squeeze this step is about (a new one replaces one still waiting).
    const u32 serial = have && pull.serial != t.latch.handled ? pull.serial : t.latch.pending;
    const T::PullStep step = T::StepPull(t.latch, in);
    switch (step) {
    case T::PullStep::Start:
        StartRun(chr, t, pull.serial, now, pull.flick && T::GetTransformSettings().flick,
                 pull.window, pull.press_ns != 0 ? pull.press_ns : now, pull.no_join);
        t.last_wait = nullptr;
        break;
    case T::PullStep::Deny:
        Event(Combat::TransformEventKind::Denied, serial, 0.0f, 0.0f, now,
              block != nullptr ? block : "stale");
        LOG_INFO(Core, "VR transform: #{} refused ({}) after {:.0f} ms", serial,
                 block != nullptr ? block : "stale",
                 static_cast<double>(now - t.latch.pending_ns) * 1e-6);
        t.last_wait = nullptr;
        break;
    case T::PullStep::Wait:
        if (block != t.last_wait) {
            t.last_wait = block;
            LOG_INFO(Core, "VR transform: #{} waits ({})", t.latch.pending,
                     block != nullptr ? block : "?");
        }
        break;
    case T::PullStep::Idle:
        break;
    }

    // A discharged powered stake recovers whether it hit or missed: use the existing
    // weapon-only B->A animation and native style switch as soon as its impulse ends.
    // Never cut off the blast's hit window or turn recovery into a transform attack.
    if (g_stake_return.opened != 0) {
        Combat::MeleeWindow window{};
        const bool open = Combat::LatestMeleeWindow(window) && window.open &&
                          now >= window.ns && now - window.ns < StatusFreshNs;
        const char* why = t.run.active ? "a transform runs"
                          : g_switch_due.load(std::memory_order_acquire) != 0
                              ? "a switch is due"
                              : StartBlock(chr, body, t, now);
        const bool closing = t.choice.clip != nullptr && !t.choice.clip->to_b &&
                             B::Weapons::FamilyOf(t.weapon) == 110 && t.style == 5;
        const s64 fired = g_stake_return.opened;
        const bool kick = g_stake_return.kick;
        if (g_stake_return.Update(reinterpret_cast<std::uintptr_t>(chr), t.weapon, t.slot,
                                  closing, now, why != nullptr, open) ==
            VR::Tricks::StakeReturn::Action::Start) {
            StartRun(chr, t, 0, now, false, 0, now, true, kick);
            LOG_INFO(Core, "VR stake: {} to form A {:.0f} ms after the blast{}",
                     kick ? "kicked back" : "retracts", static_cast<double>(now - fired) * 1e-6,
                     open ? " (its window still open)" : "");
        } else if (why != nullptr && g_stake_return.opened != 0 && fired != g_stake_wait_logged) {
            g_stake_wait_logged = fired; // once per discharge
            LOG_INFO(Core, "VR stake: return waits ({}) {:.0f} ms after the blast", why,
                     static_cast<double>(now - fired) * 1e-6);
        }
    }

    // The Boom Hammer's fire spent: back to form A once the swing is over (QuenchWaitNs).
    Combat::FurnaceQuench quench{};
    if (Combat::LatestFurnaceQuench(quench) && quench.serial != t.quench_seen) {
        const bool lit = t.style == BoomLitStyle &&
                         B::Weapons::FamilyOf(t.weapon) == BoomHammerFamily;
        const s64 age = now - quench.ns;
        if (!lit || age > QuenchStaleNs) {
            t.quench_seen = quench.serial;
            LOG_INFO(Core, "VR transform: the Boom Hammer's spent fire not put out ({})",
                     !lit ? "not lit any more" : "stale");
        } else if (!t.run.active && g_switch_due.load(std::memory_order_acquire) == 0 &&
                   (!GameAttackHasArm(body) || age >= QuenchWaitNs)) {
            t.quench_seen = quench.serial;
            const u32 id = QuenchRunBit | (quench.serial & ~QuenchRunBit);
            {
                std::scoped_lock lock{g_switch_mutex};
                g_switch_req = {id, chr, BoomColdStyle, BoomLitStyle, t.weapon, now};
            }
            g_switch_due.store(id, std::memory_order_release);
            LOG_INFO(Core, "VR transform: the Boom Hammer's fire out: back to form A {:.0f} ms "
                           "after it was asked{}",
                     static_cast<double>(age) * 1e-6,
                     GameAttackHasArm(body) ? " (the attack still has the arm)" : "");
        }
    }

    // Physical melee: with the flick a swing during a transform joins it (TransformRun: the
    // stroke becomes the transform attack); without it no swing before the switch has settled.
    g_swing_block = nullptr;
    if (t.run.active && !T::GetTransformSettings().flick) {
        const T::Clip& c = *t.run.clip;
        if (!t.run.switched || t.run.t < c.t_style + SwingSettleS) {
            g_swing_block = "transforming";
        }
    }
    if (t.run.active || t.run.id != g_info.id) {
        PublishInfo(t.run);
    }

    status.ok = body.body && body.driven && t.choice.clip != nullptr;
    status.busy = t.run.active;
    status.weapon_id = t.weapon;
    status.style = t.style;
    status.clip = t.choice.clip != nullptr ? t.choice.clip->clip : -1;
    status.handled = t.latch.handled;
    status.why = !body.body                 ? "body off"
                 : !body.driven             ? "not first person"
                 : t.choice.clip == nullptr ? (t.choice.why != nullptr ? t.choice.why : "no clip")
                                            : "";
    Combat::PublishTransformStatus(status);
}

// The hunter's SpEffect list (as bloodborne_held.cpp HasEffect walks it).
bool HasEffect(const u8* chr, s32 id) {
    u8* const list = Read<u8*>(chr + 0x1C8);
    if (!Plausible(list)) {
        return false;
    }
    u8* node = Read<u8*>(list + 0x08);
    for (u32 i = 0; i < 512 && Plausible(node); ++i) {
        if ((Read<u32>(node + 0x1C) & 0x800C0003u) == 0 && Read<s32>(node + 0x40) == id) {
            return true;
        }
        node = Read<u8*>(node + 0x58);
    }
    return false;
}

// The Chikage's blood from the scabbard: the game's blood coating on the blade while it lasts
// (chikage.h AuraSpEffect), the clean form only (the blooded form has its own).
void ChikageAuraSiteA(u8* player) {
    // ON unless VR_CHIKAGE_AURA=0 (off for one build, 2026-11-20 night, to tell it from the
    // blade's own flash; the tester: "but I want the blood coating aura").
    static const bool aura = [] {
        const char* const env = std::getenv("VR_CHIKAGE_AURA");
        return env == nullptr || env[0] != '0';
    }();
    bool pending{};
    const s64 coat = Combat::ChikageAuraCoat(pending);
    if (!coat || (!pending && (!aura || !g_add_speffect))) return;
    const s64 now = NowNs();
    // The presenter's "comes out bloodied" is only the asking: the coat is on once its HP is
    // taken here. A coat that cannot be put on says why, once (review, 2026-12-02: the log said
    // bloodied with no coat and no bonus behind it).
    static s64 told_refused = 0;
    const auto refused = [&](const char* why) {
        if (told_refused != coat) {
            told_refused = coat;
            LOG_INFO(Core, "VR chikage: the blood coat asked for is NOT on the blade yet: {}", why);
        }
    };
    if (now >= coat) return;
    if (WeaponStyle(player) != T::StyleFormA ||
        !VR::Tricks::Scabbard(B::Weapons::FamilyOf(RightWeapon(player)))) {
        if (pending) refused("the clean blade is not what the right hand holds");
        return;
    }
    if (pending) {
        constexpr s64 duration = static_cast<s64>(VR::Chikage::BloodS) * 1'000'000'000;
        if (coat - duration < VR::LastPlayerArrivalNs()) {
            refused("it was asked for before this arrival");
            return;
        }
        u8* const modules = Read<u8*>(player + L::OffsetChrModules);
        u8* const data = Plausible(modules) ? Read<u8*>(modules + L::OffsetDataModule) : nullptr;
        if (!Plausible(data)) {
            refused("the hunter's HP cannot be read");
            return;
        }
        const s32 hp = Read<s32>(data + L::OffsetHp);
        const s32 maximum = Read<s32>(data + L::OffsetHp + sizeof(s32));
        if (hp <= 0 || maximum < hp || maximum > 100'000) {
            refused("the hunter's HP reads out of range, or he is dead");
            return;
        }
        if (!Combat::ActivateChikageBlood(coat)) return; // (taken back, or another coat by now)
        const s32 after = hp - VR::Chikage::CoatingHpCost(hp, maximum);
        if (after != hp) std::memcpy(data + L::OffsetHp, &after, sizeof(after));
        LOG_INFO(Core, "VR chikage: the blood coat is on the blade: {} HP taken for it ({} -> {} "
                       "of {})",
                 hp - after, hp, after, maximum);
        if (!aura || !g_add_speffect) return;
    } else if (Hp(player) <= 0) {
        return;
    }
    if (HasEffect(player, VR::Chikage::AuraSpEffect)) return;
    const bool added = AddPlayerSpEffect(player, VR::Chikage::AuraSpEffect);
    static s64 told_until = 0;
    if (told_until != coat) {
        told_until = coat;
        LOG_INFO(Core, "VR chikage: the blood coating (SpEffect {}) {} for {:.1f} s",
                 VR::Chikage::AuraSpEffect, added ? "on" : "NOT added",
                 static_cast<float>(coat - now) * 1e-9f);
    }
}

void TransformSiteA(u8* player) {
    if (!g_installed || player == nullptr) {
        return;
    }
    WheelBuffSiteA(player);
    ChikageAuraSiteA(player);
    const u32 due = g_switch_due.load(std::memory_order_acquire);
    if (due == 0) {
        return;
    }
    SwitchRequest req{};
    {
        std::scoped_lock lock{g_switch_mutex};
        if (g_switch_res.run == due || g_switch_req.run != due) {
            return;
        }
        req = g_switch_req;
    }
    const s64 now = NowNs();
    SwitchResult res{};
    res.run = due;
    s32 slot = -1;
    const char* refuse = nullptr;
    u8* const listener = Read<u8*>(player + OffsetListener);
    if (player != req.chr) {
        refuse = "not the main player any more";
    } else if (WeaponStyle(player) != req.from) {
        refuse = "the form changed meanwhile";
    } else if (RightWeapon(player, &slot) != req.weapon) {
        refuse = "the right weapon changed";
    } else if (!Plausible(listener) || Read<u8*>(listener) != g_base + ListenerVtableRva ||
               Read<u8*>(listener + OffsetListenerOwner) != player) {
        refuse = "no TAE listener";
    } else if (Read<u8*>(Read<u8*>(listener) + SlotTaeEvent) != g_base + TaeHandlerRva) {
        refuse = "the TAE listener's handler moved";
    } else if (Hp(player) <= 0) {
        refuse = "dead";
    }
    if (refuse == nullptr) {
        // The game's own TAE event 32 SetWeaponStyle, as the transform clip would send it: the
        // handler reads the type and the params pointer only (first-frame byte set as for a real
        // event).
        alignas(16) std::array<s32, 4> params{req.style, 0, 0, 0};
        alignas(16) std::array<u8, 0x40> event{};
        const s32 type = EventSetWeaponStyle;
        std::memcpy(event.data(), &type, sizeof(type));
        const s32* params_ptr = params.data();
        std::memcpy(event.data() + 8, &params_ptr, sizeof(params_ptr));
        event[0x18] = 1;
        g_tae_event(listener, event.data());
        res.e = WeaponStyle(player);
        res.pgd = PgdStyle(player);
        res.mirror = MirrorStyle(player);
        res.ok = res.e == req.style && res.pgd == req.style && res.mirror == req.style;
        res.why = res.ok ? "" : "the style did not take";
        // The clip's SpEffect (Logarius' Wheel B->A: 6029), as its TAE would have added it.
        if (res.ok && req.speffect > 0) {
            const bool added = AddPlayerSpEffect(player, req.speffect);
            LOG_INFO(Core, "VR transform: run {}: SpEffect {} {}", due, req.speffect,
                     added ? "added with the switch" : "NOT added");
        }
    } else {
        res.why = refuse;
    }
    res.ns = NowNs();
    {
        std::scoped_lock lock{g_switch_mutex};
        g_switch_res = res;
    }
    g_switch_due.store(0, std::memory_order_release);
    LOG_INFO(Core,
             "VR transform: run {} style {} -> {}: {} (E {} PGD {} mirror {}) {:.1f} ms after "
             "due, in {:.0f} us (site A, thread '{}')",
             due, req.from, req.style, res.ok ? "SWITCHED" : fmt::format("FAILED ({})", res.why),
             res.e, res.pgd, res.mirror, static_cast<double>(now - req.due_ns) * 1e-6,
             static_cast<double>(res.ns - now) * 1e-3, Common::GetCurrentThreadName());
}

const char* TransformSwingBlock() {
    return g_swing_block;
}

const TransformRunInfo& TransformRun() {
    return g_info;
}

void TransformMakeFlick(u32 id, u32 window) {
    auto& t = g_tick;
    if (!g_installed || !g_native || t.chr == nullptr || t.run.id != id ||
        !T::GetTransformSettings().flick) {
        return;
    }
    MakeFlick(const_cast<u8*>(t.chr), t, window, NowNs());
}

// ---- Co-op: the weapon parts' clip (see CoopClipOwn) --------------------------------------------
void TransformCoopSend(s64) {
    CoopClipOwn own{};
    const s64 now = NowNs();
    if (!g_coop_clip_own.Load(own) || now - own.ns > 40 * Ms || own.clip < 0) {
        return;
    }
    static u8 seq = 0;
    VR::Coop::WeaponClip c{};
    c.seq = ++seq;
    c.clip = own.clip;
    c.time = own.time; // (as written: the receiver runs it on at the rate it sees)
    std::array<u8, VR::Coop::WeaponClipWire> wire{};
    if (VR::Coop::EncodeWeaponClip(c, wire.data(), wire.size()) == 0) {
        return;
    }
    const int reached = Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
    static s32 told = -1;
    if (reached > 0 && told != c.clip) {
        told = c.clip;
        LOG_INFO(Core, "VR coop: sending our weapon parts' clip {} to the other player(s)", c.clip);
    }
}

bool TransformCoopPacket(u32 addr, u16 port, const u8* data, size_t size) {
    if (size < 2 || data[0] != 'B' || data[1] != 'C') {
        return false;
    }
    VR::Coop::WeaponClip c{};
    if (!VR::Coop::DecodeWeaponClip(data, size, c)) {
        return true;
    }
    // Only a clip this build itself plays on weapon parts (never an id off the wire as it is).
    bool known = c.clip == VR::Tricks::SawLoopClip;
    for (const T::Clip& k : T::Clips) {
        known = known || k.clip == c.clip;
    }
    for (int step = 1; step <= 5 && !known; ++step) {
        known = W::ClipOf(step).clip == c.clip;
    }
    if (!known || !(c.time >= 0.0f && c.time < 120.0f)) {
        return true;
    }
    const s64 now = NowNs();
    std::lock_guard lock(g_coop_clip_mutex);
    CoopClipSlot* slot = nullptr;
    for (auto& s : g_coop_clip_slots) {
        if (s.have && s.addr == addr && s.port == port) {
            slot = &s;
            break;
        }
    }
    if (slot == nullptr) {
        slot = &g_coop_clip_slots[0];
        for (auto& s : g_coop_clip_slots) {
            if (!s.have || s.at_ns < slot->at_ns) {
                slot = &s;
            }
        }
        *slot = {};
        slot->addr = addr;
        slot->port = port;
        slot->have = true;
        LOG_INFO(Core, "VR coop: the first weapon parts' clip from another player ({})", c.clip);
    } else if (!VR::Coop::Newer(c.seq, slot->seq) && now - slot->at_ns < 1'000 * Ms) {
        return true;
    }
    if (slot->clip != c.clip) {
        slot->logged = false;
        slot->rate = c.clip == VR::Tricks::SawLoopClip ? 0.0f : 1.0f;
    } else if (const float dt = static_cast<float>(now - slot->at_ns) * 1e-9f; dt > 0.005f && dt < 0.25f) {
        float moved = c.time - slot->time;
        if (c.clip == VR::Tricks::SawLoopClip && moved < -0.5f * VR::Tricks::SawLoopS) {
            moved += VR::Tricks::SawLoopS; // (his loop wrapped)
        }
        const float seen = std::clamp(moved / dt, 0.0f, 2.0f);
        slot->rate += (seen - slot->rate) * 0.5f;
    }
    slot->seq = c.seq;
    slot->clip = c.clip;
    slot->time = c.time;
    slot->at_ns = now;
    g_coop_clip_newest_ns.store(now, std::memory_order_relaxed);
    return true;
}

void TransformCoopRemoteTick(u8* chr, u32 addr, u16 port) {
    // (Tests, VR_COOP_LOG: his weapon and its form as this game has them, on a change.)
    static const bool coop_log = std::getenv("VR_COOP_LOG") != nullptr;
    if (coop_log && g_base != nullptr) {
        static s32 told_style = -99, told_weapon = -99;
        const s32 style = WeaponStyle(chr), weapon = RightWeapon(chr);
        if (style != told_style || weapon != told_weapon) {
            told_style = style;
            told_weapon = weapon;
            LOG_INFO(Core, "VR coop: the other player's right weapon here is {} in style {}", weapon, style);
        }
    }
    if (g_coop_clip_newest_ns.load(std::memory_order_relaxed) == 0) {
        return;
    }
    std::lock_guard lock(g_coop_clip_mutex);
    for (auto& s : g_coop_clip_slots) {
        if (s.have && s.addr == addr && s.port == port) {
            s.chr = chr;
        } else if (s.chr == chr) {
            s.chr = nullptr;
        }
    }
}

// ---- Co-op: the lit Holy Moonlight Sword (core/vr/coop_moon.h) -----------------------------------
namespace {
using VR::Moonlight::MoonPeer;
std::mutex g_moon_mutex;
std::array<MoonPeer, 4> g_moon_peers{};
std::atomic<s64> g_moon_newest_ns{0};
} // namespace

// Our own sword, about 15 times a second while it is lit, at once on a hit, and twice when it goes
// out. Nothing else: one load when it is not.
void MoonCoopSend(s64) {
    namespace Ml = VR::Moonlight;
    static Ml::GlowSender sender{};
    if (!Ml::lit.load(std::memory_order_acquire) && !sender.remaining) {
        return;
    }
    static s64 hit_ns = 0;
    static u8 seq = 0, serial = 0;
    const s64 now = NowNs();
    Ml::Light light{};
    Ml::Charge charge{};
    Ml::Hits hits{};
    const bool lit = Ml::Latest(now, light) && Ml::ReadCharge(now, charge);
    Ml::hits.Load(hits, 3);
    const bool struck = hits.ns != hit_ns;
    if (!sender.Send(now, lit, struck)) {
        return;
    }
    if (struck) {
        hit_ns = hits.ns;
        ++serial;
    }
    Ml::Glow g = Ml::GlowOf(now, lit, charge, hits, Ml::last_kill.load(std::memory_order_relaxed));
    g.seq = ++seq;
    g.serial = serial;
    const auto wire = Ml::EncodeGlow(g);
    const int reached = Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
    static bool told = false;
    if (reached > 0 && !told) {
        told = true;
        LOG_INFO(Core, "VR coop: sending our Moonlight Sword's light to the other player(s)");
    }
}

void MoonCoopPacket(u32 addr, u16 port, s64 since, const u8* data, size_t size) {
    VR::Moonlight::Glow g{};
    if (!VR::Moonlight::DecodeGlow(data, size, g)) {
        return;
    }
    const s64 now = NowNs();
    std::lock_guard lock(g_moon_mutex);
    MoonPeer* peer = nullptr;
    for (auto& p : g_moon_peers) {
        if (p.at_ns != 0 && p.addr == addr && p.port == port) {
            peer = &p;
            break;
        }
    }
    if (peer == nullptr) {
        peer = &*std::min_element(g_moon_peers.begin(), g_moon_peers.end(),
                                  [](const MoonPeer& a, const MoonPeer& b) { return a.at_ns < b.at_ns; });
        *peer = {};
        peer->addr = addr;
        peer->port = port;
        LOG_INFO(Core, "VR coop: the first light of another player's Moonlight Sword");
    }
    if (peer->Receive(now, since, g)) {
        g_moon_newest_ns.store(now, std::memory_order_release);
    }
}

void MoonCoopRemoteTick(u8* chr, size_t slot, u32 addr, u16 port, s64 since) {
    namespace Ml = VR::Moonlight;
    if (g_base == nullptr || slot >= Ml::partners.size()) {
        return;
    }
    // His runes' model is made while he holds the sword unlit: the first glow then has it.
    struct Track {
        const u8* chr{nullptr};
        std::array<float, 3> axis{};
        s64 ns{0};
        float speed{0.0f};
        s64 burst_from{0};
        s64 since{};
        u32 addr{};
        u16 port{};
        bool held{false};
    };
    static std::array<Track, 4> tracks{}; // (the game thread only)
    Track& t = tracks[slot];
    if (RightWeapon(chr) / 100000 != Ml::Family || !VR::Tricks::PhysicalMeleeFormB(Ml::Variation, WeaponStyle(chr))) {
        if (t.held) {
            t = {};
            Ml::partners[slot].Store({});
            PartnerMoonSteel(nullptr, slot, 0);
        }
        return;
    }
    if (t.chr != chr || t.addr != addr || t.port != port || t.since != since) {
        if (t.held) Ml::partners[slot].Store({});
        t = {};
        t.chr = chr;
        t.addr = addr;
        t.port = port;
        t.since = since;
    }
    t.held = true;
    const s64 now = NowNs();
    const VR::DualBlades::Lines lines = PartnerMoonSteel(chr, slot, now);
    if (now - g_moon_newest_ns.load(std::memory_order_acquire) > 1'500 * Ms) {
        return;
    }
    std::array<float, 12> low{}, tip{};
    if (!DummyMtx(chr, 12100, low) || !DummyMtx(chr, 12120, tip)) {
        return;
    }
    const std::array<float, 3> axis{tip[3] - low[3], tip[7] - low[7], tip[11] - low[11]};
    if (t.ns != 0 && now - t.ns < 100 * Ms) {
        if (now > t.ns) {
            // (Eased: his hands come 30 times a second.)
            const float seen = std::hypot(axis[0] - t.axis[0], axis[1] - t.axis[1], axis[2] - t.axis[2]) *
                               (1e9f / static_cast<float>(now - t.ns));
            t.speed += (seen - t.speed) * 0.3f;
        }
    } else {
        t.speed = 0.0f;
    }
    t.axis = axis;
    t.ns = now;
    u8* const me = MainPlayer();
    const u32 map = me != nullptr ? Read<u32>(me + VR::GameArea::PlayerMapOffset) : 0;
    Ml::PartnerGlow glow{};
    bool burst = false;
    {
        std::lock_guard lock(g_moon_mutex);
        for (auto& p : g_moon_peers) {
            if (p.Matches(addr, port, since)) {
                burst = VR::GameArea::AreaOf(map) != 0 && p.glow.ConsumeBurst(now);
                glow = p.glow;
                break;
            }
        }
    }
    if (burst) {
        t.burst_from = now;
        const bool sound = PlayWeaponSound(chr, Ml::BurstSound, true);
        VR::FogImpulse::bursts.Publish(now, map, VR::FogImpulse::Burst({tip[3], tip[7], tip[11]}, 1.4f));
        LOG_INFO(Core, "VR coop: another player's Moonlight Sword bursts at {:.2f} {:.2f} {:.2f} (its sound {})",
                 tip[3], tip[7], tip[11], sound ? "played" : "not played");
    }
    if (t.burst_from != 0) {
        const s64 age_ms = (now - t.burst_from) / Ms;
        if (age_ms >= Ml::BurstPartsMs) {
            t.burst_from = 0;
        }
        for (const auto& p : Ml::BurstParts) {
            if (t.burst_from != 0 && age_ms < p.to_ms) {
                SpawnWeaponFfx(chr, p.slot, p.ffx, p.dummy);
            }
        }
    }
    const Ml::Light light = glow.At(now, {low[3] + axis[0] * .58f, low[7] + axis[1] * .58f, low[11] + axis[2] * .58f}, t.speed);
    if (!(light.strength > 0.0f)) {
        return; // (what was published goes stale: FreshNs)
    }
    // Only the pose tick owns this hunter. A missing grip hides the runes, not the light.
    Ml::Partner partner{light, glow.Struck().ns, glow.Struck().burst};
    if (lines.moon_ready_ns && lines.model[1] && DummyMtx(chr, RightWeaponDummy, partner.grip)) {
        partner.ready_ns = lines.moon_ready_ns;
        partner.model = lines.model[1];
        partner.base = lines.base[1];
        partner.tip = lines.tip[1];
    }
    Ml::partners[slot].Store(partner);
    Ml::partners_ns.store(now, std::memory_order_release);
}

// A flat copy (InstallTransform is the VR build's): the weapon-animation detour alone, for the
// other players' clips.
void InstallTransformForFlatCoop(VAddr base, u64 size) {
    if (g_base != nullptr || size <= WorldChrManRva + 8) {
        return;
    }
    auto* const module = reinterpret_cast<u8*>(base);
    bool ok = std::memcmp(module + IsMainPlayerRva, IsMainPlayerSig.data(), IsMainPlayerSig.size()) == 0 &&
              std::memcmp(module + WeaponAnimSiteRva, WeaponAnimSig.data(), WeaponAnimSig.size()) == 0 &&
              std::memcmp(module + WeaponAnimCtxRva, WeaponAnimCtxSig.data(), WeaponAnimCtxSig.size()) == 0 &&
              std::memcmp(module + WeaponAnimNextRva, WeaponAnimNextSig.data(), WeaponAnimNextSig.size()) == 0 &&
              std::memcmp(module + Loop3Rva, Loop3Sig.data(), Loop3Sig.size()) == 0;
    if (ok) {
        s32 disp{};
        std::memcpy(&disp, module + IsMainPlayerRva + 13, sizeof(disp));
        ok = IsMainPlayerRva + 17 + static_cast<s64>(disp) == WorldChrManRva;
    }
    if (!ok) {
        LOG_WARNING(Core, "VR coop: the weapon-animation site is not as expected: the other players' transforms stay the game's");
        return;
    }
    g_base = module;
    FindEffects(module); // (another player's Moonlight burst: its effects and sound)
    try {
        g_code = std::make_unique<Xbyak::CodeGenerator>(1024);
        g_hooked = InstallHook(module);
    } catch (const Xbyak::Error& error) {
        LOG_ERROR(Core, "VR coop: weapon clip hook not installed ({})", error.what());
        g_hooked = false;
    }
    if (!g_hooked) {
        g_base = nullptr;
        return;
    }
    LOG_INFO(Core, "VR coop: VR is off: the other players' weapon transforms still play from their clips");
}

s32 HunterRightWeapon(const u8* chr) {
    return chr != nullptr ? RightWeapon(chr) : -1;
}

} // namespace VR::Bloodborne
