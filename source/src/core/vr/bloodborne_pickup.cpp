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
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <xbyak/xbyak.h>

#include "common/elf_info.h"
#include "common/logging/log.h"
#include "common/render_diagnostic.h"
#include "common/singleton.h"
#include "core/file_format/psf.h"
#include "common/thread.h"
#include "core/libraries/network/sockets.h"
#include "core/libraries/np/friends/friends_coop.h"
#include "core/memory.h"
#include "core/vr/bloodborne_givekit.h"
#include "core/vr/bloodborne_menu.h"
#include "core/vr/bloodborne_pickup.h"
#include "core/vr/coop_cleric.h"
#include "core/vr/coop_loot.h"
#include "core/vr/coop_personal.h"
#include "core/vr/coop_personal_armor.h"
#include "core/vr/coop_personal_hooks.h"
#include "core/vr/game_area.h"
#include "core/vr/hook_util.h"
#include "core/vr/pickup_gate.h"
#include "core/vr/soft_save.h"
#include "core/vr/vr_session.h"

namespace VR::Bloodborne {

namespace {

namespace P = VR::Pickup;
namespace Shared = VR::CoopPickup;
namespace Loot = Shared::Loot;
namespace Personal = Shared::Personal;
namespace Armor = Personal::Armor;
using Libraries::Np::NpMatching2::CurrentRoomAuthority;
using Hook::Plausible;
using Hook::Read;

// Module-relative addresses in the 1.09 eboot (patch file address - 0x400000); byte-identical in
// the original and the -mods eboot, untouched by the bb-vr patch presets.
//
// The item checker (the ActionButton checker for items, vtable slot 0x531CC70), once per frame:
// enemy drops (uid 9, ItemDropMan list 2), world items (uid 8, list 1), treasure (uid 10, list 3).
constexpr u64 CheckerRva = 0x12FD880;
constexpr std::array<u8, 40> CheckerSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48,
    0x83, 0xEC, 0x58, 0x48, 0x89, 0x75, 0xA0, 0x48, 0x8B, 0x1D, 0x44, 0x63, 0x0E, 0x04,
    0x48, 0x8B, 0x03, 0x48, 0x89, 0x45, 0xD0, 0x48, 0x8D, 0x05, 0xCE, 0x0F,
};
constexpr size_t CheckerPrologueLen = 17; // push rbp .. sub rsp, 0x58 (position independent)
// Its `lea rax, [ItemDropMan]` (0x553D6E0) and `lea rax, [WorldChrMan]` (0x553E878).
constexpr u64 IdmLeaRva = 0x12FD8C3;
constexpr std::array<u8, 7> IdmLeaSig = {0x48, 0x8D, 0x05, 0x16, 0xFE, 0x23, 0x04};
constexpr u64 WorldLeaRva = 0x12FD8A3;
constexpr std::array<u8, 7> WorldLeaSig = {0x48, 0x8D, 0x05, 0xCE, 0x0F, 0x24, 0x04};
constexpr u64 ItemDropManRva = 0x553D6E0;
constexpr u64 WorldChrManRva = 0x553E878;
constexpr u64 GameDataManRva = 0x553B130; // +0x08: PlayerGameData
constexpr u64 GameManRva = 0x5556678;
constexpr u64 SessionRva = 0x5540290;
// The native split between local collection and an online request, the local
// removal + grant calls, the guest save gate, and the treasure's flag lookup.
constexpr std::array<u8, 17> PickupModeSig{
    0x41, 0x0F, 0xB7, 0x45, 0x48, 0xA8, 0x40, 0x0F, 0x84, 0x07, 0x04, 0x00, 0x00, 0xA8, 0x80, 0x74, 0x7E};
constexpr std::array<u8, 20> LocalPickupSig{
    0xE8, 0x37, 0xE0, 0xFF, 0xFF, 0x48, 0x8D, 0xB5, 0x68, 0xFF,
    0xFF, 0xFF, 0x4C, 0x89, 0xF7, 0xE8, 0x98, 0x02, 0x00, 0x00};
constexpr std::array<u8, 20> PickupSaveGateSig{
    0x48, 0x8B, 0x05, 0x89, 0xFB, 0xD7, 0x03, 0x80, 0xB8, 0x92,
    0x15, 0x00, 0x00, 0x00, 0x0F, 0x84, 0x5C, 0x05, 0x00, 0x00};
constexpr std::array<u8, 11> PickupFlagSig{
    0x45, 0x8B, 0x74, 0x24, 0x28, 0x4C, 0x8D, 0x2D, 0x18, 0x45, 0xD6};
// ItemDropMan::PickUp(idm, const s32* handle): the whole pickup (removal, event flag, the lot
// into the inventory or storage, the pop-up and its sound); no animation.
constexpr u64 PickUpRva = 0x17D8570;
constexpr std::array<u8, 40> PickUpSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48,
    0x81, 0xEC, 0xA8, 0x00, 0x00, 0x00, 0x49, 0x89, 0xF4, 0x49, 0x89, 0xFE, 0x48, 0x8B,
    0x05, 0x4F, 0xB6, 0xC0, 0x03, 0x48, 0x8B, 0x00, 0x48, 0x89, 0x45, 0xD0,
};
// The event pushes (ctx, 4010, n) and (ctx, 4010, 1001 + n, animation): to the event system
// (OnEvent_4010_1 / _2 / _1001_PlayAnim / _1002_ForcePlayAnim: the crouch) and, online, to the
// other players.
constexpr u64 EventRva = 0x132E960;
constexpr std::array<u8, 24> EventSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x53, 0x48, 0x83, 0xEC, 0x48, 0x41, 0x89, 0xD7, 0x41, 0x89, 0xF4, 0x48,
};
constexpr u64 EventAnimRva = 0x132EAD0;
constexpr std::array<u8, 24> EventAnimSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x53, 0x48, 0x83, 0xEC, 0x48, 0x41, 0x89, 0xCF, 0x41, 0x89, 0xD4, 0x41,
};
// FindItemIndex(inventory, const u32* item): hash lookup, the index or -1. Pure.
constexpr u64 FindRva = 0x14D9F60;
constexpr std::array<u8, 32> FindSig = {
    0x8B, 0x06, 0x83, 0xF8, 0xFF, 0x0F, 0x84, 0xA6, 0x00, 0x00, 0x00, 0x89, 0xC1, 0x48, 0x69, 0xC9,
    0x15, 0x3F, 0xEF, 0x03, 0x48, 0xC1, 0xE9, 0x20, 0x89, 0xC2, 0x29, 0xCA, 0xD1, 0xEA, 0x01, 0xCA,
};

// pickup_reach: how far an item on the ground offers its prompt. The checker asks for the nearest
// item whose ActionButtonParam region holds the hunter (0x17D9FB0 for enemy drops and world
// items, 0x17DA500 for treasure), through ActionButtonMan's region test (0x1CDE850): the row's
// regionType (+0x00) picks the test, 0 a cylinder (0x1CDBB40): the level distance under radius
// (+0x0C, metres) plus the item's own +0x44, height +0x1C above +0x20, angle +0x10 / +0x28. The
// rows: 4000 for world items (0x12FDADE), 4100 or 4110 for enemy drops (0x12FD8D1, 0x12FD915) and
// each treasure's own (its entry's +0x4C, read at 0x17DA5E1); a treasure without one (-1, most of
// them) takes 4300 with its flag 0x100, else 4200 (0x17DA5F5, 0x17DA60F). A row comes from 0x1F128A0
// (Out{const void* 0x531CBF0; s32 -1; u8* row}*, s32 id), as the region test asks for it. The
// rows are the game's, read on this same thread: their radius is scaled in place, once.
constexpr u64 AbRowRva = 0x1F128A0;
constexpr std::array<u8, 28> AbRowSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x41, 0x89, 0xF4,
    0x49, 0x89, 0xFE, 0x31, 0xC9, 0x45, 0x85, 0xE4, 0x0F, 0x88, 0xF2, 0x00, 0x00, 0x00,
};
constexpr u64 AbRowOutRva = 0x531CBF0;
// The region test's lookup (lea of the Out's first word ... call 0x1F128A0) and its dispatch on
// the row's first byte; the cylinder test's reads of radius, angle, height, base, angle check.
constexpr u64 AbLookupRva = 0x1CDE889;
constexpr std::array<u8, 37> AbLookupSig = {
    0x48, 0x8D, 0x05, 0x60, 0xE3, 0x63, 0x03, 0x48, 0x89, 0x45, 0xB8, 0xC7, 0x45,
    0xC0, 0xFF, 0xFF, 0xFF, 0xFF, 0x48, 0xC7, 0x45, 0xC8, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x8D, 0x7D, 0xB8, 0x89, 0xCE, 0xE8, 0xF2, 0x3F, 0x23, 0x00,
};
constexpr u64 AbDispatchRva = 0x1CDE8B7;
constexpr std::array<u8, 11> AbDispatchSig = {0x0F, 0xB6, 0x00, 0x83, 0xF8, 0x02,
                                              0x74, 0x30, 0x83, 0xF8, 0x01};
constexpr u64 AbCylinderRva = 0x1CDBC16;
constexpr std::array<u8, 23> AbCylinderSig = {
    0xC5, 0x7A, 0x10, 0x79, 0x0C, 0x44, 0x8B, 0x71, 0x10, 0xC5, 0x7A, 0x10,
    0x69, 0x1C, 0xC5, 0xFA, 0x10, 0x71, 0x20, 0x0F, 0xB6, 0x41, 0x24,
};
constexpr u64 DropRowRva = 0x12FD8D1; // mov r12d, 4100; mov edx, 2; mov ecx, 4100
constexpr std::array<u8, 16> DropRowSig = {0x41, 0xBC, 0x04, 0x10, 0x00, 0x00, 0xBA, 0x02,
                                           0x00, 0x00, 0x00, 0xB9, 0x04, 0x10, 0x00, 0x00};
constexpr u64 DropRowFlaggedRva = 0x12FD915; // mov eax, 4110
constexpr std::array<u8, 5> DropRowFlaggedSig = {0xB8, 0x0E, 0x10, 0x00, 0x00};
constexpr u64 WorldRowRva = 0x12FDADE; // mov ecx, 4000
constexpr std::array<u8, 5> WorldRowSig = {0xB9, 0xA0, 0x0F, 0x00, 0x00};
// mov r12d, [r14+0x4C]; cmp r12d, -1; jnz; mov eax, [r14+0x48]; bt eax, 8; jnb; mov r12d, 4300;
// jmp; mov ecx, 0x108; bextr eax, eax, ecx; mov r12d, -1; jnz; mov r12d, 4200
constexpr u64 TreasureRowRva = 0x17DA5E1;
constexpr std::array<u8, 52> TreasureRowSig = {
    0x45, 0x8B, 0x66, 0x4C, 0x41, 0x83, 0xFC, 0xFF, 0x75, 0x35, 0x41, 0x8B, 0x46,
    0x48, 0x0F, 0xBA, 0xE0, 0x08, 0x73, 0x08, 0x41, 0xBC, 0xCC, 0x10, 0x00, 0x00,
    0xEB, 0x23, 0xB9, 0x08, 0x01, 0x00, 0x00, 0xC4, 0xE2, 0x70, 0xF7, 0xC0, 0x41,
    0xBC, 0xFF, 0xFF, 0xFF, 0xFF, 0x75, 0x11, 0x41, 0xBC, 0x68, 0x10, 0x00, 0x00,
};
constexpr std::array<s32, 5> FixedItemRows = {4000, 4100, 4110, 4200, 4300};
constexpr u32 OffsetAbRadius = 0x0C;
constexpr u32 OffsetAbHeight = 0x1C;
constexpr u32 OffsetAbBase = 0x20;
constexpr u32 OffsetAbText = 0x30;

// The three pickups: `call PickUp` (its arguments rdi = ItemDropMan, rsi = &handle and the handle
// at [rbp-0x38] are set just before), the event's argument setup (only callee-saved registers and
// constants: rbx / r15 / [rbp-0x60] = the checker's context), `call` the event push. No branch
// lands inside any of them (the whole code segment was scanned); the next instruction is the
// common continuation.
constexpr size_t CallLen = 5;
struct Site {
    u64 rva;
    P::Kind kind;
    std::array<u8, 31> bytes;
    size_t setup; // bytes between the two calls
    u64 event_rva;
};
constexpr std::array<Site, 3> Sites = {{
    {0x12FDAB6,
     P::Kind::Drop,
     {
         0xE8, 0xB5, 0xAA, 0x4D, 0x00, // call 0x17D8570 (PickUp)
         0xBE, 0xAA, 0x0F, 0x00, 0x00, // mov esi, 4010
         0x48, 0x8B, 0x7D, 0xA0,       // mov rdi, [rbp-0x60]
         0x89, 0xDA,                   // mov edx, ebx (1, or 2 in an event animation)
         0xE8, 0x95, 0x0E, 0x03, 0x00, // call 0x132E960
     },
     11,
     EventRva},
    {0x12FDBD6,
     P::Kind::World,
     {
         0xE8, 0x95, 0xA9, 0x4D, 0x00, // call 0x17D8570 (PickUp)
         0xBE, 0xAA, 0x0F, 0x00, 0x00, // mov esi, 4010
         0xBA, 0x01, 0x00, 0x00, 0x00, // mov edx, 1
         0x48, 0x8B, 0x7D, 0xA0,       // mov rdi, [rbp-0x60]
         0xE8, 0x72, 0x0D, 0x03, 0x00, // call 0x132E960
     },
     14,
     EventRva},
    {0x12FDDEF,
     P::Kind::Treasure,
     {
         0xE8, 0x7C, 0xA7, 0x4D, 0x00, // call 0x17D8570 (PickUp)
         0x0F, 0xB6, 0xD3,             // movzx edx, bl
         0x81, 0xC2, 0xE9, 0x03, 0x00, 0x00, // add edx, 1001
         0xBE, 0xAA, 0x0F, 0x00, 0x00,       // mov esi, 4010
         0x48, 0x8B, 0x7D, 0xA0,             // mov rdi, [rbp-0x60]
         0x44, 0x89, 0xF9,                   // mov ecx, r15d (the treasure's animation)
         0xE8, 0xC2, 0x0C, 0x03, 0x00,       // call 0x132EAD0
     },
     21,
     EventAnimRva},
}};
constexpr size_t SiteLen(const Site& site) {
    return CallLen + site.setup + CallLen;
}
static_assert(SiteLen(Sites[0]) >= 14 && SiteLen(Sites[1]) >= 14 && SiteLen(Sites[2]) >= 14);
static_assert(SiteLen(Sites[2]) <= Sites[2].bytes.size());

// ItemDropMan: list heads by handle & 0xF (1 world items +0x18, 2 enemy drops +0x38, 3 treasure
// +0x28; 0x17D81A0). Entry: +0x00 next, +0x20 handle, +0x30 position (float3), +0x48 u16 flags
// (0x40 can be picked up, 0x80 online), +0x4C ActionButton param, +0x50 animation (treasure),
// +0x54 item count, +0x58 + 16k: {lot ref, item, quantity, -} for k < 6.
constexpr u32 OffsetNext = 0x00;
constexpr u32 OffsetHandle = 0x20;
constexpr u32 OffsetLuaEvent = 0x24;
constexpr u32 OffsetPickupFlag = 0x28; // treasure branch of ItemDropMan removal, 0x17D6BDC
constexpr u32 OffsetPos = 0x30;
constexpr u32 OffsetFlags = 0x48;
constexpr u32 OffsetParam = 0x4C;
constexpr u32 OffsetAnim = 0x50;
constexpr u32 OffsetCount = 0x54;
constexpr u32 OffsetSlots = 0x58;
constexpr u32 SlotItem = 0x04;
constexpr u32 SlotQty = 0x08;
constexpr u16 FlagPickable = 0x40;
constexpr u16 FlagOnline = 0x80;
constexpr s32 MaxSlots = 6;
constexpr int MaxWalk = 1024;
// PlayerGameData -> EquipGameData (+0x1D0) -> inventory (+0x158): 16-byte entries {handle (0 =
// gone), item, quantity, sort}, key items first (core/vr/bloodborne_givekit.cpp).
constexpr u32 OffsetEgd = 0x1D0;
constexpr u32 OffsetInventory = 0x158;
constexpr u32 OffsetInvCapacity = 0x10;
constexpr u32 OffsetInvNormalCap = 0x14;
constexpr u32 OffsetInvNormalUsed = 0x20;
constexpr u32 OffsetInvKeyCap = 0x24;
constexpr u32 OffsetInvNormalList = 0x48;
constexpr u32 OffsetInvKeyList = 0x58;
constexpr u32 OffsetInvHighest = 0x88;
// WorldChrMan +0x60 = the main PlayerIns; its ChrCtrl (+0x58) +0x90 = its world matrix
// (position at +0x0C / +0x1C / +0x2C).
constexpr u32 OffsetMainPlayer = 0x60;
constexpr u32 OffsetChrCtrl = 0x58;
constexpr u32 OffsetChrFrame = 0x90;

using FindFn = s32(PS4_SYSV_ABI*)(u8* inventory, const u32* item);

u8* g_base = nullptr;
u64 g_module_size{};
FindFn g_find = nullptr;
std::unique_ptr<Xbyak::CodeGenerator> g_code;
bool g_installed = false;
int g_env_setting = -1; // VR_PICKUP_INSTANT: -1 = vr.ini
std::atomic<u32> g_instant{0};
u32 g_pickups = 0; // the checker's thread only

bool SettingOn() {
    return g_env_setting >= 0 ? g_env_setting != 0 : VR::GetSettings().pickup_instant;
}

// ---- Reading the game's data (the checker's own thread, where the game reads it too) ---------

u8* FindEntry(u8* idm, s32 handle) {
    u32 head = 0;
    switch (handle & 0xF) {
    case 1:
        head = 0x18;
        break;
    case 2:
        head = 0x38;
        break;
    case 3:
        head = 0x28;
        break;
    default:
        return nullptr;
    }
    u8* e = Read<u8*>(idm + head);
    for (int i = 0; i < MaxWalk && Plausible(e); ++i) {
        if (Read<s32>(e + OffsetHandle) == handle) {
            return e;
        }
        e = Read<u8*>(e + OffsetNext);
    }
    return nullptr;
}

u8* Inventory() {
    u8* const game_data = Read<u8*>(g_base + GameDataManRva);
    u8* const pgd = Plausible(game_data) ? Read<u8*>(game_data + 0x08) : nullptr;
    if (!Plausible(pgd)) {
        return nullptr;
    }
    u8* const inventory = pgd + OffsetEgd + OffsetInventory;
    return Read<u32>(inventory + OffsetInvCapacity) != 0 ? inventory : nullptr;
}

// The quantity of `item` in the inventory (weapons and armour: 1 if one is owned), -1 = unknown.
s32 InventoryCount(u8* inventory, u32 item, bool personal = false) {
    if (inventory == nullptr || g_find == nullptr || P::IsNoItem(item)) {
        return -1;
    }
    if (personal && (item >> 28) == 8) {
        const auto* list = Read<u8*>(inventory + OffsetInvNormalList);
        const auto used = Read<u32>(inventory + OffsetInvNormalUsed);
        if (!Plausible(list) || list != Read<u8*>(inventory + 0x18) ||
            Read<u8*>(inventory + 0x50) != inventory + OffsetInvNormalUsed ||
            !Loot::GemLayout(Read<u32>(inventory + OffsetInvCapacity),
                             Read<u32>(inventory + OffsetInvNormalCap),
                             Read<u32>(inventory + OffsetInvKeyCap)))
            return -1;
        s32 count = -1;
        Core::Memory::Instance()->InspectReadableRange(
            reinterpret_cast<u64>(list), Loot::NormalSlots * 16, [&](std::span<const u8> entries) {
                count = Loot::CountGems(entries, used, item);
                return true;
            });
        return count;
    }
    const s32 index = g_find(inventory, &item);
    if (index < 0) {
        return 0;
    }
    if (static_cast<u32>(index) > Read<u32>(inventory + OffsetInvHighest)) {
        return -1;
    }
    const u32 key_cap = Read<u32>(inventory + OffsetInvKeyCap);
    const u32 i = static_cast<u32>(index);
    // Reject a stale hash hit before following it into either section.
    if (key_cap != 64 || i >= key_cap + Loot::NormalSlots)
        return -1;
    u8* const list = Read<u8*>(inventory + (i < key_cap ? OffsetInvKeyList : OffsetInvNormalList));
    if (!Plausible(list)) {
        return -1;
    }
    const u8* const entry = list + static_cast<size_t>(i < key_cap ? i : i - key_cap) * 16;
    if (!Read<u32>(entry) || Read<u32>(entry + 4) != item)
        return -1;
    return Read<s32>(entry + 8);
}

struct Lot {
    s32 count{0};
    std::array<u32, MaxSlots> item{};
    std::array<s32, MaxSlots> qty{};
};

Lot ReadLotData(const u8* count) {
    Lot lot{};
    lot.count = std::clamp(Read<s32>(count), 0, MaxSlots);
    for (s32 k = 0; k < lot.count; ++k) {
        const u8* const slot = count + sizeof(s32) + 16 * k;
        lot.item[k] = Read<u32>(slot + SlotItem);
        lot.qty[k] = Read<s32>(slot + SlotQty);
    }
    return lot;
}

Lot ReadLot(const u8* entry) {
    return ReadLotData(entry + OffsetCount);
}

std::array<float, 3> Position(const u8* entry) {
    return {Read<float>(entry + OffsetPos), Read<float>(entry + OffsetPos + 4),
            Read<float>(entry + OffsetPos + 8)};
}

// ---- Shared fixed treasures. The item checker owns all state except the bounded inbox.
struct Notice {
    Shared::Message message{};
    u64 endpoint{};
    s64 at{};
    u64 mount{};
    Loot::Receipt extra{};
};
struct ReadyGuest {
    CoopVial::Peer peer{};
    s64 admission{}, at{};
};
// Keep legacy receipt handling unreachable, including with old INIs and peers.
constexpr bool LegacySharedPickups = false;
bool g_independent{}; // fixed at startup, before enabling the receive path
bool g_personal{};
// Only consumed by the Game:Main save dispatcher for this exact hunter.
Personal::SaveRequest g_save_pickup{};
CoopVial::Queue<Notice, 16> g_notices;
std::array<ReadyGuest, 8> g_guests{};
Shared::Claims g_claims;
std::array<ReadyGuest, 8> g_extra_guests{};
Loot::EquipmentClaims g_equipment;
Loot::Drops g_drops;
s64 SteadyNs();

Shared::Character Character(u8* player) {
    auto* const game = Read<u8*>(g_base + GameManRva);
    auto* const inventory = Inventory();
    if (!Plausible(game) || !Plausible(player) || !inventory ||
        Read<u8*>(player + 0x3C0) != inventory - OffsetEgd - OffsetInventory)
        return {};
    return {inventory, Read<s32>(game + 0x1490), Libraries::Np::Friends::LogoutCount(),
            Shared::trial_mount.Current()};
}

bool SharingAllowed(const Shared::Character& who) {
    return Shared::trial.AllowsSharing(who, Shared::trial_mount.Current());
}

u8* Hunter() {
    auto* const world = Read<u8*>(g_base + WorldChrManRva);
    return Plausible(world) ? Read<u8*>(world + OffsetMainPlayer) : nullptr;
}

u32 PickupMap(const u8* player) {
    return Plausible(player) ? Read<u32>(player + 0x3F8) & 0xFFFF0000u : 0;
}

const Shared::Treasure* FixedTreasure(const u8* entry, u32 map) {
    const u32 flag = Read<u32>(entry + OffsetPickupFlag);
    const auto* item = Shared::Find(flag);
    if (!item || !item->Matches(map, Read<s32>(entry + OffsetHandle),
        Read<u16>(entry + OffsetFlags), flag, Read<s32>(entry + OffsetCount),
        Read<u32>(entry + OffsetSlots + SlotItem), Read<s32>(entry + OffsetSlots + SlotQty),
        Position(entry)))
        return nullptr;
    return item;
}

void SendNotice(const Shared::Message& message) {
    const auto wire = message.Encode();
    Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
}

void HostCollected(const Shared::Treasure& item, u64 room_id) {
    std::array<u16, 8> ids{};
    const auto room = CurrentRoomAuthority(&ids);
    if (!room.local_owner || room.room != room_id || SharedPickupWorld(room_id) != PickupWorld::Host)
        return;
    const s64 now = SteadyNs();
    for (const auto& guest : g_guests) {
        if (!guest.at || now < guest.at || now - guest.at > 3 * Shared::Second ||
            CoopVial::Find(room, ids, guest.peer.endpoint, now) != guest.peer)
            continue;
        const Shared::Message receipt{room_id, room.local_member, guest.peer.member,
                                      item.Flag(), guest.admission};
        SendNotice(receipt);
        SendNotice(receipt);
        Common::RenderDiagnostic::WriteCoop(fmt::format(
            "shared pickup: host confirmed lot {}, flag {}, +{} goods {} for member {}",
            item.lot, item.Flag(), item.quantity, item.goods, guest.peer.member));
    }
}

bool EquipmentEntry(const u8* entry, u32 map, const Lot& lot) {
    return Loot::EquipmentFlag(map, Read<u32>(entry + OffsetPickupFlag)) &&
           Loot::Equipment(lot, Read<s32>(entry + OffsetCount), Read<s32>(entry + OffsetHandle),
                           Read<u16>(entry + OffsetFlags), Read<u32>(entry + OffsetLuaEvent)) &&
           Loot::ValidPosition(Position(entry));
}

void HostLoot(u64 room_id, Loot::Receipt r) {
    std::array<u16, 8> ids{};
    const auto room = CurrentRoomAuthority(&ids);
    if (!room.local_owner || room.room != room_id || SharedPickupWorld(room_id) != PickupWorld::Host)
        return;
    const s64 now = SteadyNs();
    for (const auto& guest : g_extra_guests) {
        if (!guest.at || now < guest.at || now - guest.at > 3 * Shared::Second ||
            CoopVial::Find(room, ids, guest.peer.endpoint, now) != guest.peer)
            continue;
        r.route = {room_id, room.local_member, guest.peer.member, r.route.flag, guest.admission};
        if (!r.Valid())
            continue;
        const auto wire = r.Encode();
        for (int i = 0; i < 2; ++i)
            Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
        Common::RenderDiagnostic::WriteCoop(fmt::format(
            "shared loot: host confirmed {} reference {} sequence {} for member {}",
            r.sequence ? "enemy drop" : "equipment", r.route.flag, r.sequence, guest.peer.member));
    }
}

// ---- The pickup (the checker's thread, inside its own pickup) ---------------------------------

struct Pending {
    u32 personal_flag{};
    bool valid{false};
    P::Kind kind{};
    s32 handle{0};
    u16 flags{0};
    s32 param{-1};
    s32 anim{-1};
    std::array<float, 3> pos{};
    Lot lot{};
    std::array<s32, MaxSlots> before{};
    const Shared::Treasure* shared{};
    u32 loot{}, map{};
    Shared::Character character{};
    u64 room{};
};
Pending g_pending; // the item checker runs on one thread at a time

bool RoomForEquipment(Lot& lot, Armor::Plan* plan = nullptr);
bool OwnsEquipment(const Lot& lot);

// Armed only around the checker's immediately following local PickUp.
// No live treasure record is edited or retained past the native call.
thread_local Armor::Plan t_armor;
bool PS4_SYSV_ABI FilterArmor(const u8* record, u8* copy) {
    if (!t_armor.keep)
        return true;
    const auto plan = std::exchange(t_armor, {});
    return Read<s32>(record + OffsetHandle) == g_pending.handle &&
           Read<u32>(record + OffsetPickupFlag) == UINT32_MAX &&
           Personal::FlagForLot(Read<u32>(record + OffsetHandle + 0x9c)) == g_pending.personal_flag &&
           Armor::Filter({copy, Armor::CopyBytes}, plan);
}

// After all six copy constructors and before either Remove or Give. The
// cleanup tail destroys six fixed offsets, regardless of the item count.
constexpr u64 ArmorSite = 0x17D872B;
constexpr std::array<u8, 17> ArmorSetup{
    0x41,0x8b,0x04,0x24,0x89,0x85,0x50,0xff,0xff,0xff,0x48,0x8d,0xb5,0x50,0xff,0xff,0xff};
constexpr std::array<u8, 10> ArmorCount{
    0x41,0x8b,0x45,0x54,0x89,0x85,0x68,0xff,0xff,0xff};
constexpr std::array<u8, 8> ArmorRemoveArgs{0xba,1,0,0,0,0x4c,0x89,0xf7};
constexpr std::array<u8, 16> ArmorCleanup{
    0x48,0x89,0xdf,0xe8,0xa0,0x34,0x2b,0,0x4c,0x89,0xff,0xe9,0x78,1,0,0};
constexpr std::array<u8, 47> ArmorCleanupTail{
    0xe8,0x1b,0x33,0x2b,0,0x48,0x8d,0x7d,0x9c,0xe8,0x12,0x33,0x2b,0,
    0x48,0x8d,0x7d,0x8c,0xe8,0x09,0x33,0x2b,0,0x48,0x8d,0xbd,0x7c,0xff,0xff,0xff,
    0xe8,0xfd,0x32,0x2b,0,0x48,0x8d,0xbd,0x6c,0xff,0xff,0xff,0xe8,0xf1,0x32,0x2b,0};

void* EmitArmor(Xbyak::CodeGenerator& c, u8* module) {
    using namespace Xbyak::util;
    c.align(16);
    void* stub = const_cast<u8*>(c.getCurr());
    Xbyak::Label skip;
    c.mov(rdi, r13);
    c.lea(rsi, ptr[rbp - 0x98]);
    c.mov(rax, reinterpret_cast<u64>(&FilterArmor));
    c.call(rax);
    c.test(al, al);
    c.jz(skip);
    c.db(ArmorSetup.data(), ArmorSetup.size());
    c.mov(rax, reinterpret_cast<u64>(module + ArmorSite + ArmorSetup.size()));
    c.jmp(rax);
    c.L(skip);
    c.mov(rax, reinterpret_cast<u64>(module + 0x17D8758));
    c.jmp(rax);
    return stub;
}
bool PersonalAccess(u32 flag, Personal::Action op) {
    const auto visible = reinterpret_cast<u64>(GuestTreasureBlock(flag));
    if (!visible)
        return false;
    const auto man = Read<u64>(g_base + 0x553B100);
    return Core::Memory::Instance()->TryVisitCpuRanges([&](auto read, auto write) {
        const auto manager = read(man, 0x84);
        if (manager.empty() || Read<u32>(manager.data() + 0x1c) != 1000 ||
            Read<u32>(manager.data() + 0x20) != 125 || Read<u32>(manager.data() + 0x24) != 1200 ||
            Read<u32>(manager.data() + 0x80) != 1)
            return false;
        const auto base = Read<u64>(manager.data() + 0x28);
        return Personal::Apply(write(base, Shared::PoolBytes), read(visible, 125), flag, op);
    });
}

// The MSB loader runs before there is necessarily a live PlayerIns. Require
// the game's actual client role, guest world and prepared mount and slot.
bool ClientRole() {
    const auto* session = Read<u8*>(g_base + SessionRva);
    return Plausible(session) && Read<s32>(session + 0x124) == 6;
}

bool PS4_SYSV_ABI PreparedGuest() {
    const auto* game = Read<u8*>(g_base + GameManRva);
    return Plausible(game) && !game[0x1592] && ClientRole() &&
           Shared::trial.CanCollectPersonal(Read<s32>(game + 0x1490), Shared::trial_mount.Current());
}

bool Available(u32 flag) {
    const auto* game = Read<u8*>(g_base + GameManRva);
    return Plausible(game) && !Shared::trial.Blocked(Read<s32>(game + 0x1490), flag) &&
           PersonalAccess(flag, Personal::Action::Check);
}

// Only the MSB treasure caller reaches this wrapper. Never touch a quest
// award, an enemy roll, or the host's world on behalf of the guest.
void PS4_SYSV_ABI RollTreasure(u8* request) {
    using RollFn = void(PS4_SYSV_ABI*)(u8*);
    const auto roll = reinterpret_cast<RollFn>(g_base + Personal::Roll);
    if (PreparedGuest())
        Personal::RollGuest(request, Available, roll);
    else
        roll(request);
}

// The native insert copies payload+0x00..0xab to entry+0x20..0xcb.
// +0x9c is the exact MSB lot (0x17dcf58), including map aliases.
u32 GuestTreasure(const u8* payload, Lot& lot, Armor::Plan* plan) {
    const Personal::Record record{
        Read<s32>(payload), Read<u32>(payload + 4), Read<u32>(payload + 8),
        Read<u16>(payload + 0x28), Read<s32>(payload + 0x2c), Read<s32>(payload + 0x34),
        Read<u32>(payload + 0x9c)};
    const auto flag = record.MatchingFlag(lot, plan ? Personal::Phase::Pickup : Personal::Phase::Insert);
    if (!flag || !Available(flag))
        return 0;
    if ((lot.item[0] >> 28) > 1 && !Armor::SingleGood(lot.item[0]))
        return flag;
    // Only established ownership suppresses a glow. Capacity and uncertain
    // inventory reads can be retried at the actual interaction.
    return (plan ? RoomForEquipment(lot, plan) : !OwnsEquipment(lot)) ? flag : 0;
}

bool PS4_SYSV_ABI ShowTreasure(const u8* payload) {
    if (!ClientRole())
        return true; // original host / home insert, even during loading
    if (!PreparedGuest())
        return false;
    auto lot = ReadLotData(payload + 0x34);
    return GuestTreasure(payload, lot, nullptr) != 0;
}

// Right before PickUp: what the glow holds and how many of each the inventory has.
bool PS4_SYSV_ABI BeforePickUp(u8* idm, const s32* handle, s32 kind) {
    Armor::Plan armor{};
    g_pending = {};
    g_pending.kind = static_cast<P::Kind>(kind);
    if (!Plausible(idm) || handle == nullptr) {
        return true;
    }
    g_pending.handle = *handle;
    const u8* const entry = FindEntry(idm, g_pending.handle);
    if (entry == nullptr) {
        if (g_independent && g_pending.kind == P::Kind::Drop && ClientRole())
            return false; // No verified contents for this visiting hunter.
        if (g_personal && g_pending.kind == P::Kind::Treasure && PreparedGuest())
            return false;
        g_pending.valid = true; // logged as "glow not found" (PickUp then does nothing either)
        g_pending.flags = 0;
        return true;
    }
    // An interrupted trial may have added the goods without saving the bit.
    // Do not let a manual pickup repeat it, even after sharing is switched off.
    if (Shared::trial.Active() && g_pending.kind == P::Kind::Treasure) {
        const auto who = Character(Hunter());
        const auto flag = Read<u32>(entry + OffsetPickupFlag);
        if (Shared::trial.Blocked(who.slot, flag))
            return false;
        if (Shared::trial.ForSlot(who.slot)) {
            if (const auto* item = Shared::Find(flag)) {
                g_claims.Retire(who, item - Shared::Catalog.data());
            } else if (Loot::ValidPieces(ReadLot(entry).item)) {
                g_equipment.Manual(who, PickupMap(Hunter()), flag);
            }
        }
    }
    g_pending.valid = true;
    g_pending.flags = Read<u16>(entry + OffsetFlags);
    g_pending.param = Read<s32>(entry + OffsetParam);
    g_pending.anim = Read<s32>(entry + OffsetAnim);
    g_pending.pos = Position(entry);
    g_pending.lot = ReadLot(entry);
    if (g_independent && g_pending.kind == P::Kind::Drop) {
        const auto* game = Read<u8*>(g_base + GameManRva);
        if ((!Plausible(game) || !game[0x1592]) &&
            !Loot::GuestDrop(g_pending.lot, Read<s32>(entry + OffsetCount),
                             Read<u32>(entry + OffsetPickupFlag), Read<u32>(entry + OffsetLuaEvent)))
            return false;
    }
    if (g_personal && g_pending.kind == P::Kind::Treasure && ClientRole()) {
        const auto* game = Read<u8*>(g_base + GameManRva);
        if (!Plausible(game))
            return false;
        if (!game[0x1592]) {
            const auto room = CurrentRoomAuthority();
            const auto who = Character(Hunter());
            if (!PreparedGuest() || !SharingAllowed(who) ||
                SharedPickupWorld(room.room, true) != PickupWorld::Guest)
                return false;
            g_pending.personal_flag = GuestTreasure(entry + OffsetHandle, g_pending.lot, &armor);
            if (!g_pending.personal_flag)
                return false;
            g_pending.character = who;
            g_pending.room = room.room;
        }
    }
    u8* const inventory = Inventory();
    for (s32 k = 0; k < g_pending.lot.count; ++k) {
        g_pending.before[k] =
            InventoryCount(inventory, g_pending.lot.item[k], g_pending.personal_flag != 0);
        if (g_pending.personal_flag) {
            const auto item = g_pending.lot.item[k];
            if (g_pending.before[k] < 0 || ((item >> 28) <= 1 && g_pending.before[k] != 0) ||
                g_pending.lot.qty[k] <= 0 ||
                std::find(g_pending.lot.item.begin(), g_pending.lot.item.begin() + k, item) !=
                    g_pending.lot.item.begin() + k ||
                ((item >> 28) == 8 &&
                 !Loot::GemFits(Read<u32>(inventory + OffsetInvCapacity),
                                Read<u32>(inventory + OffsetInvNormalCap),
                                Read<u32>(inventory + OffsetInvKeyCap),
                                Read<u32>(inventory + OffsetInvNormalUsed), g_pending.lot.qty[k])) ||
                ((item >> 28) == 4 && !PersonalGoodsFit(g_base, g_module_size, item,
                                                        g_pending.before[k], g_pending.lot.qty[k])))
                return false;
        }
    }
    if (LegacySharedPickups && g_pending.kind == P::Kind::Treasure &&
        Libraries::Np::NpMatching2::AnyRoomHasPartner()) {
        const auto* item = FixedTreasure(entry, PickupMap(Hunter()));
        // The host's own stack does not matter (a full one sends the rest to storage); the
        // guest's room is checked on the guest's side, where the claim waits for it.
        if (item && g_pending.before[0] >= 0 && SharedPickupFlag(item->Flag()) == false) {
            const auto room = CurrentRoomAuthority();
            if (room.local_owner && SharedPickupWorld(room.room) == PickupWorld::Host) {
                g_pending.shared = item;
                g_pending.character = Character(Hunter());
                g_pending.room = room.room;
            }
        }
    }
    // New peers explicitly advertise a prepared trial. Old peers continue to
    // receive only the original fixed supply receipts.
    if (LegacySharedPickups && !g_pending.shared &&
        std::any_of(g_extra_guests.begin(), g_extra_guests.end(), [](const ReadyGuest& guest) {
            return guest.at > 0;
        }) &&
        (g_pending.kind == P::Kind::Drop || g_pending.kind == P::Kind::Treasure) &&
        Libraries::Np::NpMatching2::AnyRoomHasPartner()) {
        auto* player = Hunter();
        const u32 map = PickupMap(player);
        const auto& lot = g_pending.lot;
        const u32 flag = Read<u32>(entry + OffsetPickupFlag);
        const u32 event = Read<u32>(entry + OffsetLuaEvent);
        u32 reference = 0;
        if (g_pending.kind == P::Kind::Treasure && EquipmentEntry(entry, map, lot) &&
            EquipmentPickupFlag(map, flag) == false) {
            reference = flag;
        } else if (g_pending.kind == P::Kind::Drop && (g_pending.handle & 15) == 2 &&
                   (g_pending.flags & (FlagPickable | FlagOnline)) == FlagPickable &&
                   Loot::Repeatable(flag, event) &&
                   Read<s32>(entry + OffsetCount) == 1 &&
                   Loot::OrdinaryMap(map) && Loot::ValidPosition(g_pending.pos)) {
            if (const auto* supply = Loot::Drop(lot.item[0], lot.qty[0]))
                reference = supply->Flag();
        }
        if (reference) {
            const auto room = CurrentRoomAuthority();
            if (room.local_owner && SharedPickupWorld(room.room) == PickupWorld::Host) {
                g_pending.loot = reference;
                g_pending.map = map;
                g_pending.room = room.room;
                g_pending.character = Character(player);
            }
        }
    }
    if (armor.Partial())
        t_armor = armor;
    return true;
}

// Right after PickUp: true = leave the animation event out (an instant pickup).
bool PS4_SYSV_ABI AfterPickUp(s32 kind) {
    if (g_personal)
        t_armor.keep = 0;
    const P::GateInputs in{
        .setting = SettingOn(),
        .vr_enabled = VR::IsEnabled(),
        .display_auto = VR::GetDisplayMode() == VR::DisplayMode::Auto,
        .immersive = VR::IsImmersive(),
        .first_person = VR::IsFirstPerson(),
        .flat = VR::CinematicFlat(),
    };
    const P::Reason reason = P::Decide(in);
    const bool instant = reason == P::Reason::Instant;
    ++g_pickups;
    if (instant) {
        g_instant.fetch_add(1, std::memory_order_relaxed);
    }
    const Pending& p = g_pending;
    std::string items;
    const char* glow = "";
    if (!p.valid || p.flags == 0) {
        glow = "glow not found (nothing given)";
    } else {
        u8* const inventory = Inventory();
        if constexpr (Common::Log::Enabled) {
            for (s32 k = 0; k < p.lot.count; ++k) {
                const s32 after = InventoryCount(inventory, p.lot.item[k], p.personal_flag != 0);
                items += fmt::format("{}{} x{} [inventory {} -> {}{}]", k == 0 ? "" : ", ",
                                     P::ItemText(p.lot.item[k]), p.lot.qty[k], p.before[k], after,
                                     after >= 0 && p.before[k] >= 0 && after == p.before[k]
                                         ? ": not added (storage, or its maximum)"
                                         : "");
            }
        }
        u8* const idm = Read<u8*>(g_base + ItemDropManRva);
        const u8* const still = Plausible(idm) ? FindEntry(idm, p.handle) : nullptr;
        const bool pickable = still != nullptr && (Read<u16>(still + OffsetFlags) & FlagPickable);
        if (p.personal_flag && !still && p.character == Character(Hunter()) &&
            SharedPickupWorld(p.room, true) == PickupWorld::Guest && SharingAllowed(p.character)) {
            bool confirmed = true;
            for (s32 i = 0; i < p.lot.count; ++i) {
                const auto after = InventoryCount(inventory, p.lot.item[i], p.personal_flag != 0);
                confirmed &= p.before[i] >= 0 && p.lot.qty[i] > 0 &&
                             static_cast<s64>(after) - p.before[i] == p.lot.qty[i];
            }
            const bool marked = confirmed && PersonalAccess(p.personal_flag, Personal::Action::Collect);
            if (marked)
                g_save_pickup.owner = p.character;
            Common::RenderDiagnostic::WriteCoop(fmt::format("personal treasure {}: {}",
                p.personal_flag, marked ? "confirmed" : "unconfirmed, check disposable save"));
        }
        if (p.loot && Plausible(idm) && !still && p.character.Valid() && p.character == Character(Hunter()) &&
            PickupMap(Hunter()) == p.map) {
            Loot::Receipt r{};
            r.map = p.map;
            r.pos = p.pos;
            r.route.flag = p.loot;
            if (p.kind == P::Kind::Treasure) {
                bool complete = EquipmentPickupFlag(p.map, p.loot) == true;
                for (s32 i = 0; complete && i < p.lot.count; ++i)
                    complete = p.before[i] == 0 && InventoryCount(inventory, p.lot.item[i]) == 1;
                if (complete) {
                    r.pieces = p.lot.item;
                    HostLoot(p.room, r);
                }
            } else if (const auto* supply = Loot::Drop(p.lot.item[0], p.lot.qty[0])) {
                // A full stack can re-drop from storage. Require the whole
                // stack to have arrived in the host inventory before sending.
                const auto before = p.before[0], count = p.lot.qty[0];
                if (before >= 0 && before <= supply->capacity - count &&
                    InventoryCount(inventory, p.lot.item[0]) == before + count) {
                    static u32 sequence{};
                    if (sequence < INT32_MAX) {
                        r.sequence = ++sequence;
                        r.quantity = count;
                        HostLoot(p.room, r);
                    }
                }
            }
        }
        if (p.shared && p.character.Valid() && p.character == Character(Hunter()) &&
            PickupMap(Hunter()) == p.shared->map) {
            const auto& item = *p.shared;
            if (item.HostConfirmed(p.before[0], InventoryCount(inventory, item.Item()), !pickable,
                                   SharedPickupFlag(item.Flag()))) {
                HostCollected(item, p.room);
            } else {
                Common::RenderDiagnostic::WriteCoop(fmt::format(
                    "shared pickup: host lot {} unconfirmed, no receipt sent", item.lot));
            }
        }
        if ((p.flags & FlagPickable) != 0 && !pickable) {
            // Publish on the pickup's own frame; waiting for the next MenuUpdate
            // lets the first faint confirmation reach the large rest quad.
            VR::PublishItemPickup(true);
        }
        glow = (p.flags & FlagOnline) != 0 ? "online: asked the host (granted when it answers)"
               : !(p.flags & FlagPickable) ? "glow not pickable (nothing given)"
               : pickable                  ? "glow STILL THERE"
                                           : "glow removed";
    }
    LOG_INFO(Core,
             "VR pickup: {} #{} handle {:#x} at ({:.2f},{:.2f},{:.2f}) param {}{}: {} item{}: "
             "{}; {}; {}{} (thread '{}')",
             P::KindName(static_cast<P::Kind>(kind)), g_pickups, static_cast<u32>(p.handle),
             p.pos[0], p.pos[1], p.pos[2], p.param,
             static_cast<P::Kind>(kind) == P::Kind::Treasure ? fmt::format(" anim {}", p.anim)
                                                             : std::string{},
             p.lot.count, p.lot.count == 1 ? "" : "s", items.empty() ? "-" : items, glow,
             P::ReasonText(reason), instant ? " (event 4010 left out)" : "",
             Common::GetCurrentThreadName());
    return instant;
}

// call PickUp exactly as the game does (its arguments are set), then the gate; the event push
// (the original setup, the call made absolute) only when the gate keeps the animation. At the site
// rsp is 16-byte aligned for a call (reached by a jump), and stays so (two pushes) for each call;
// only callee-saved registers and the frame are live after PickUp in the game's own code.
void* EmitSite(Xbyak::CodeGenerator& c, const Site& site, u8* module, bool guard_treasures) {
    using namespace Xbyak::util;
    c.align(16);
    void* const entry = const_cast<u8*>(c.getCurr());
    Xbyak::Label skip;
    c.push(rdi);
    c.push(rsi);
    c.mov(edx, static_cast<u32>(site.kind));
    c.mov(rax, reinterpret_cast<u64>(&BeforePickUp));
    c.call(rax);
    c.pop(rsi);
    c.pop(rdi);
    if ((guard_treasures && site.kind == P::Kind::Treasure) ||
        (g_independent && site.kind == P::Kind::Drop)) {
        c.test(al, al);
        c.jz(skip, Xbyak::CodeGenerator::T_NEAR);
    }
    c.mov(rax, reinterpret_cast<u64>(module + PickUpRva));
    c.call(rax);
    c.mov(edi, static_cast<u32>(site.kind));
    c.mov(rax, reinterpret_cast<u64>(&AfterPickUp));
    c.call(rax);
    c.test(al, al);
    c.jnz(skip, Xbyak::CodeGenerator::T_NEAR);
    for (size_t i = 0; i < site.setup; ++i) {
        c.db(site.bytes[CallLen + i]);
    }
    c.mov(rax, reinterpret_cast<u64>(module + site.event_rva));
    c.call(rax);
    c.L(skip);
    c.db(0xFF); // jmp qword [rip+0]; dq back
    c.db(0x25);
    c.dd(0);
    c.dq(reinterpret_cast<u64>(module + site.rva + SiteLen(site)));
    return entry;
}

// ---- VR_PICKUP_SCAN (tests): the active glows near the hunter, at the checker's entry ---------

std::vector<u64> g_scan_last; // handle << 16 | flags, sorted
s64 g_scan_ns = 0;
u64 g_scan_calls = 0;
bool g_scan_logged = false;

s64 SteadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// ---- pickup_reach: the items' rows, scaled at the checker's entry ------------------------------

struct AbRowOut {
    const void* first; // the region test's own first word (AbRowOutRva)
    s32 id;
    u32 pad;
    u8* row;
};
static_assert(sizeof(AbRowOut) == 0x18 && offsetof(AbRowOut, row) == 0x10);
using AbRowFn = void(PS4_SYSV_ABI*)(AbRowOut*, s32 id);

bool g_reach = false; // the rows can be found and scaled (every signature matched)
bool g_scan = false;  // VR_PICKUP_SCAN
s64 g_reach_ns = 0;
// The rows scaled (the checker's thread only): the radius written, so a row is scaled once, and
// again from its new value if the game ever loads its params anew. `skip`: left as it is (not a
// cylinder, or an implausible radius; logged once).
struct Reached {
    s32 id;
    const u8* row;
    float written;
    bool skip;
};
std::vector<Reached> g_reached;

void Reach(s32 id, float scale) {
    AbRowOut out{g_base + AbRowOutRva, -1, 0, nullptr};
    reinterpret_cast<AbRowFn>(g_base + AbRowRva)(&out, id);
    u8* const row = out.row;
    if (!Plausible(row, 4)) {
        return;
    }
    auto it = std::find_if(g_reached.begin(), g_reached.end(),
                           [&](const Reached& r) { return r.id == id && r.row == row; });
    const float radius = Read<float>(row + OffsetAbRadius);
    if (it != g_reached.end() && (it->skip || radius == it->written)) {
        return;
    }
    const u8 region = Read<u8>(row);
    if (region != 0 || !(radius > 0.05f && radius < 20.0f)) {
        LOG_INFO(Core, "VR pickup: reach row {}: region type {}, radius {:.2f}: left as it is", id,
                 region, radius);
        if (it == g_reached.end()) {
            g_reached.push_back({id, row, radius, true});
        } else {
            it->skip = true;
        }
        return;
    }
    const float scaled = radius * scale;
    std::memcpy(row + OffsetAbRadius, &scaled, sizeof(scaled));
    LOG_INFO(Core,
             "VR pickup: reach row {} radius {:.2f} -> {:.2f} m (x{:.2f}; height {:.2f} from "
             "{:+.2f}, text {}){}",
             id, radius, scaled, scale, Read<float>(row + OffsetAbHeight),
             Read<float>(row + OffsetAbBase), Read<s32>(row + OffsetAbText),
             it != g_reached.end() ? " again (the row was loaded anew)" : "");
    if (it == g_reached.end()) {
        g_reached.push_back({id, row, scaled, false});
    } else {
        it->written = scaled;
    }
}

// Twice a second: the fixed rows, and every treasure's own row (a new map's treasure is scaled
// within half a second of its list filling, before the hunter can walk to it).
void ReachTick() {
    const float scale = VR::GetSettings().pickup_reach;
    if (!g_reach || std::abs(scale - 1.0f) < 1e-3f) {
        return;
    }
    const s64 now = SteadyNs();
    if (now - g_reach_ns < 500'000'000) {
        return;
    }
    g_reach_ns = now;
    for (const s32 id : FixedItemRows) {
        Reach(id, scale);
    }
    u8* const idm = Read<u8*>(g_base + ItemDropManRva);
    if (!Plausible(idm)) {
        return;
    }
    std::array<s32, 16> seen{};
    size_t seen_count = 0;
    u8* e = Read<u8*>(idm + 0x28); // the treasure list
    for (int i = 0; i < MaxWalk && Plausible(e); ++i, e = Read<u8*>(e + OffsetNext)) {
        const s32 id = Read<s32>(e + OffsetParam);
        if (id <= 0 || std::find(seen.begin(), seen.begin() + seen_count, id) !=
                           seen.begin() + seen_count) {
            continue;
        }
        if (seen_count < seen.size()) {
            seen[seen_count++] = id;
        }
        Reach(id, scale);
    }
}

// A guest's native removal skips writing the treasure flag (0x17D6AE8).
// Learn each catalogue block from the local tree while solo. In another
// world the same key resolves to the host overlay. Never write that overlay,
// a saved pointer, a host-provided ID or a guessed offset.
Shared::Pool g_home_pool{};
std::optional<bool> PersonalFlag(const Shared::Treasure& item, bool guest, bool mark = false) {
    constexpr u64 EventFlags = 0x553B100;
    const auto visible = reinterpret_cast<u64>(SharedPickupBlock(item.Flag()));
    if (!visible || (mark && !guest))
        return {};
    const auto man = Read<u64>(g_base + EventFlags);
    std::optional<bool> result;
    Core::Memory::Instance()->TryVisitCpuRanges([&](auto read, auto write) {
        const auto manager = read(man, 0x84);
        if (manager.empty() || Read<u32>(manager.data() + 0x1c) != 1000 ||
            Read<u32>(manager.data() + 0x20) != 125 || Read<u32>(manager.data() + 0x24) != 1200 ||
            Read<u32>(manager.data() + 0x80) != (guest ? 1u : 0u))
            return false;
        const Shared::Pool pool{man, Read<u64>(manager.data() + 0x28)};
        if (!pool.Matches(item.Flag(), visible, guest) || (guest && pool != g_home_pool))
            return false;
        const auto bytes = read(pool.base, Shared::PoolBytes);
        if (bytes.empty())
            return false;
        if (!guest)
            g_home_pool = pool;
        const u32 bit = item.Flag() % 1000;
        const auto index = Shared::PoolOffset(item.Flag()) + bit / 8;
        if (guest) {
            const auto writable = write(pool.base, Shared::PoolBytes);
            if (writable.empty())
                return false;
            if (mark) {
                result = Shared::ClaimBit(writable, item.Flag());
                return true;
            }
        }
        result = (bytes[index] & (0x80u >> (bit % 8))) != 0;
        return true;
    });
    return result;
}

void ObserveHome(const Shared::Character& who) {
    if (!Shared::trial.ObserveSlot(who.slot) || !SharingAllowed(who))
        return;
    size_t verified = 0, missing = 0;
    g_home_pool = {};
    for (size_t i = 0; i < Shared::Catalog.size(); ++i) {
        const auto& item = Shared::Catalog[i];
        const auto taken = PersonalFlag(item, false);
        Shared::trial.Observe(i, taken);
        if (Shared::trial.Blocked(who.slot, item.Flag())) {
            verified += taken == true;
            missing += taken == false;
        }
    }
    Common::RenderDiagnostic::WriteCoop(fmt::format(
        "shared pickup trial: solo flag check for slot {}, {} eligible, {} reserved",
        who.slot, Shared::trial.Eligible(), Shared::trial.Reserved()));
    if (Shared::trial.Reserved())
        Common::RenderDiagnostic::WriteCoop(fmt::format(
            "shared pickup trial: personal flags {} verified, {} missing, {} unreadable, no repair",
            verified, missing, Shared::trial.Reserved() - verified - missing));
}

bool TrialCharacter(const Shared::Character& who) {
    if (!Shared::trial.ForSlot(who.slot) || !SharingAllowed(who))
        return false;
    const auto* data = Read<u8*>(g_base + GameDataManRva);
    return Plausible(data) && Read<u32>(data + 0x68) == 0;
}

void TryImmediate(const Shared::Character& who, const Shared::Message& receipt, u64 endpoint,
                  const Loot::Receipt* drop = nullptr) {
    const auto* item = Shared::Find(receipt.flag);
    if (!item)
        return;
    const size_t i = item - Shared::Catalog.data();
    if (drop ? !Shared::trial.ForSlot(who.slot) : !Shared::trial.Ready(who, i))
        return;
    const auto amount = drop ? drop->quantity : item->quantity;
    const auto map = drop ? drop->map : item->map;
    const s32 before = InventoryCount(Inventory(), item->Item());
    auto visiting = [&] {
        const auto room = CurrentRoomAuthority();
        auto* player = Hunter();
        auto* game = Read<u8*>(g_base + GameManRva);
        if (!TrialCharacter(who) || !Plausible(game) || !game[0x1578] ||
            game[0x1547] || game[0x1548] || Read<s32>(game + 0x1554) != 0 ||
            Read<s32>(game + 0x154c) != -1 ||
            ReturningToTitle() || !FlatGameplayMenuClosed() ||
            room.local_owner || room.room != receipt.room || room.owner_member != receipt.sender ||
            room.local_member != receipt.recipient || room.local_since != receipt.admission ||
            endpoint != ((static_cast<u64>(room.addr) << 16) | room.port) ||
            SharedPickupWorld(room.room) != PickupWorld::Guest || Character(player) != who ||
            PickupMap(player) != map || Read<s32>(player + 0x490) != 0 ||
            before < 0 || amount <= 0 || amount > item->quantity || before > item->capacity - amount)
            return false;
        const auto* ctrl = Read<u8*>(player + OffsetChrCtrl);
        if (!Plausible(ctrl))
            return false;
        const auto* frame = ctrl + OffsetChrFrame;
        const Shared::Position pos{Read<float>(frame + 0x0c), Read<float>(frame + 0x1c),
                                   Read<float>(frame + 0x2c)};
        return Loot::Near(drop ? drop->pos : item->pos, pos, 24.f);
    };
    if (drop) {
        // Replay consumed by Drops::Take. A repeatable enemy drop never
        // consumes the fixed treasure that described its allowed stack.
        const bool ok = visiting() && InventoryCount(Inventory(), item->Item()) == before &&
            SharedEnemyDrop(g_base, g_module_size, Hunter(), Inventory(), *item, amount) &&
            Character(Hunter()) == who && InventoryCount(Inventory(), item->Item()) == before + amount;
        Common::RenderDiagnostic::WriteCoop(fmt::format(
            "shared enemy drop: sequence {} goods {} x{} {}", drop->sequence, item->goods,
            amount, ok ? "confirmed" : "skipped or uncertain, no retry"));
        return;
    }
    auto ready = [&] {
        return visiting() && PersonalFlag(*item, true) == false &&
               InventoryCount(Inventory(), item->Item()) == before &&
               SharedGoods(g_base, g_module_size, Hunter(), Inventory(), *item, false);
    };
    const auto result = Shared::trial.Deliver(who, i, ready, [&] {
        return SharedGoods(g_base, g_module_size, Hunter(), Inventory(), *item, true);
    }, [&] {
        // An ambiguous add must never consume the personal flag or be issued again.
        return visiting() && InventoryCount(Inventory(), item->Item()) == before + item->quantity &&
               PersonalFlag(*item, true, true) == true;
    });
    if (result == Shared::Trial::Result::Deferred)
        return;
    g_claims.Retire(who, i);
    Common::RenderDiagnostic::WriteCoop(fmt::format(
        "shared pickup trial: flag {} goods {} x{} {}",
        item->Flag(), item->goods, item->quantity,
        result == Shared::Trial::Result::Delivered ? "confirmed in guest inventory and personal flags"
                                                   : "uncertain, quarantined without retry"));
}

// Wait for the hunter's own world and call PickUp on a real local handle.
// Never change a flag, turn off the online bit or fabricate a lot.
bool CollectAtHome(u8* player, const Shared::Character& who, u32 map) {
    auto* const game = Read<u8*>(g_base + GameManRva);
    auto* const idm = Read<u8*>(g_base + ItemDropManRva);
    if (!Plausible(idm) || !Plausible(game) || !game[0x1578] || !FlatGameplayMenuClosed() ||
        game[0x1547] || game[0x1548] || Read<s32>(game + 0x1554) != 0 ||
        Read<s32>(game + 0x154c) != -1 || ReturningToTitle() ||
        Read<s32>(player + 0x490) != 0 || std::memcmp(g_base + PickUpRva, PickUpSig.data(), PickUpSig.size()))
        return false;
    const u8* found = nullptr;
    const Shared::Treasure* item = nullptr;
    s32 before = -1;
    Shared::LocalEntries<Shared::Catalog.size()> entries;
    const u8* entry = Read<u8*>(idm + 0x28);
    for (int n = 0; n < MaxWalk && Plausible(entry); ++n, entry = Read<u8*>(entry + OffsetNext)) {
        const auto* record = Shared::Find(Read<u32>(entry + OffsetPickupFlag));
        if (record && record->map == map)
            entries.Record(record - Shared::Catalog.data(), entry);
    }
    if (entry)
        return false; // incomplete or cyclic list
    for (size_t i = 0; i < Shared::Catalog.size(); ++i) {
        const auto* local = entries.Unique(i);
        const auto& candidate = Shared::Catalog[i];
        if (!local || !g_claims.Waiting(i) || Shared::trial.Blocked(who.slot, candidate.Flag()) ||
            (Read<u16>(local + OffsetFlags) & FlagOnline) || FixedTreasure(local, map) != &candidate ||
            SharedPickupFlag(candidate.Flag()) != false)
            continue;
        before = InventoryCount(Inventory(), candidate.Item());
        if (!candidate.Fits(before))
            continue;
        item = &candidate;
        found = local;
        break;
    }
    if (!found)
        return false;
    const s32 handle = Read<s32>(found + OffsetHandle);
    if (FindEntry(idm, handle) != found || Character(Hunter()) != who || PickupMap(Hunter()) != map ||
        !SharingAllowed(who) || Shared::trial.Blocked(who.slot, item->Flag()) ||
        !g_claims.Take(who, map, item - Shared::Catalog.data(),
                       SharedPickupWorld(0) == PickupWorld::Home, true, before,
                       SharedPickupFlag(item->Flag())))
        return false;
    using PickUpFn = void(PS4_SYSV_ABI*)(u8*, const s32*);
    reinterpret_cast<PickUpFn>(g_base + PickUpRva)(idm, &handle);
    const auto after = InventoryCount(Inventory(), item->Item());
    const bool confirmed = Character(Hunter()) == who && PickupMap(Hunter()) == map &&
        Read<u8*>(g_base + ItemDropManRva) == idm &&
        item->Confirmed(before, after, !FindEntry(idm, handle), SharedPickupFlag(item->Flag()));
    if (confirmed)
        g_claims.Confirm(who, item - Shared::Catalog.data());
    Common::RenderDiagnostic::WriteCoop(fmt::format(
        "shared pickup: own world lot {} flag {} goods {} inventory {} -> {} ({})",
        item->lot, item->Flag(), item->goods, before, after,
        confirmed ? "confirmed" : "uncertain, no retry"));
    return true;
}

template <class F>
bool InspectEquipment(u8* inv, F inspect) {
    return Core::Memory::Instance()->TryVisitCpuRanges([&](auto read, auto) {
        const auto view = read(reinterpret_cast<u64>(inv), 0x90);
        if (view.empty() || Read<u32>(view.data() + OffsetInvKeyCap) != 64 ||
            Read<u64>(view.data() + 0x50) != reinterpret_cast<u64>(inv + 0x20))
            return false;
        const auto normal = Read<u64>(view.data() + 0x18);
        const auto capacity = Read<u32>(view.data() + OffsetInvNormalCap);
        if (!normal || normal != Read<u64>(view.data() + OffsetInvNormalList) ||
            capacity != Loot::NormalSlots ||
            !Loot::ValidSection(Read<u32>(view.data() + OffsetInvCapacity), capacity, 64))
            return false;
        const auto carried = read(normal, Loot::NormalSlots * 16);
        const auto used = Read<u32>(view.data() + OffsetInvNormalUsed);
        // Storage is another inventory. A full box is fine, but it must not
        // already contain the reward, including a reinforced weapon.
        const auto pgd = reinterpret_cast<u64>(inv) - OffsetEgd - OffsetInventory;
        const auto pointer = read(pgd + 0x5b0, sizeof(u64));
        if (pointer.empty())
            return false;
        const auto box = read(Read<u64>(pointer.data()), 0x50);
        if (box.empty())
            return false;
        const auto slots = Read<u32>(box.data() + OffsetInvNormalCap);
        const auto list = Read<u64>(box.data() + OffsetInvNormalList);
        if (!list || !Loot::ValidSection(Read<u32>(box.data() + OffsetInvCapacity), slots,
                                        Read<u32>(box.data() + OffsetInvKeyCap)))
            return false;
        const auto stored = read(list, slots * 16);
        const auto occupied = Read<u32>(box.data() + 0x20);
        return inspect(Armor::Section{carried, Loot::NormalSlots, used},
                       Armor::Section{stored, slots, occupied});
    });
}

bool OwnsEquipment(const Lot& lot) {
    auto* inv = Inventory();
    return inv && InspectEquipment(inv, [&](auto carried, auto storage) {
        return Armor::Missing(lot, carried, storage) == 0u;
    });
}

bool RoomForEquipment(Lot& lot, Armor::Plan* plan) {
    auto* inv = Inventory();
    if (!inv)
        return false;
    const bool armor = plan && std::all_of(lot.item.begin(), lot.item.begin() + lot.count,
                                          [](u32 item) { return (item >> 28) == 1; });
    if (!armor)
        for (s32 i = 0; i < lot.count; ++i)
            if (InventoryCount(inv, lot.item[i]) != 0)
                return false;
    return InspectEquipment(inv, [&](auto carried, auto storage) {
        if (armor)
            return Armor::Prepare(lot, carried, storage, *plan);
        if (plan && Armor::SingleGood(lot.item[0]))
            return carried.used < carried.capacity && Armor::Missing(lot, carried, storage) == 1u;
        return Loot::RoomForSet(carried.entries, carried.used, lot) &&
               Loot::MissingSet(storage.entries, storage.capacity, storage.used, lot);
    });
}

// A receipt can select only a real, still-uncollected local equipment
// treasure. Do not create weapon handles, grant IDs or write equipment flags.
void CollectEquipment(const Shared::Character& who, u32 map) {
    const auto safe = [&] {
        auto* game = Read<u8*>(g_base + GameManRva);
        auto* player = Hunter();
        return TrialCharacter(who) &&
               Plausible(game) && game[0x1578] && !game[0x1547] && !game[0x1548] &&
               !Read<s32>(game + 0x1554) && Read<s32>(game + 0x154c) == -1 &&
               Character(player) == who && PickupMap(player) == map && !Read<s32>(player + 0x490) &&
               FlatGameplayMenuClosed() && !ReturningToTitle() && !CurrentRoomAuthority().room &&
               !Libraries::Np::NpMatching2::AnyRoomHasPartner() &&
               SharedPickupWorld(0) == PickupWorld::Home &&
               !std::memcmp(g_base + PickUpRva, PickUpSig.data(), PickUpSig.size());
    };
    if (!safe())
        return;
    Shared::Position original{};
    const auto locate = [&](u8* idm, u32 wanted) -> const u8* {
        if (!Plausible(idm))
            return nullptr;
        Shared::LocalEntries<Loot::MaxClaims> entries;
        const u8* entry = Read<u8*>(idm + 0x28);
        for (int n = 0; n < MaxWalk && Plausible(entry); ++n, entry = Read<u8*>(entry + OffsetNext)) {
            const u32 flag = Read<u32>(entry + OffsetPickupFlag);
            // After reservation the claim is retired. Recheck only its flag.
            if (!wanted)
                entries.Record(g_equipment.PendingIndex(flag), entry);
            else if (flag == wanted)
                entries.Record(0, entry);
        }
        if (entry)
            return nullptr;
        for (size_t i = 0; i < (wanted ? 1 : Loot::MaxClaims); ++i) {
            const auto* local = entries.Unique(i);
            if (!local)
                continue;
            const auto flag = Read<u32>(local + OffsetPickupFlag);
            auto lot = ReadLot(local);
            if (wanted ? flag != wanted || Position(local) != original
                       : !g_equipment.Matches(who, map, flag, Position(local), lot.item))
                continue;
            if (EquipmentEntry(local, map, lot) && EquipmentPickupFlag(map, flag) == false &&
                RoomForEquipment(lot))
                return local;
        }
        return nullptr;
    };
    const auto* first = locate(Read<u8*>(g_base + ItemDropManRva), 0);
    if (!first)
        return;
    const u32 flag = Read<u32>(first + OffsetPickupFlag);
    const Lot expected = ReadLot(first);
    original = Position(first);
    if (!g_equipment.Retire(who, flag) || !Shared::trial.ReserveEquipment(who.slot, flag)) {
        Common::RenderDiagnostic::WriteCoop(fmt::format(
            "shared equipment: flag {} reserved or unavailable, no retry", flag));
        return;
    }
    // Disk flush can take time. Resolve the entire drop again and never use
    // the previous pointer after it, even if the same handle number survives.
    if (!safe())
        return;
    auto* idm = Read<u8*>(g_base + ItemDropManRva);
    const auto* found = locate(idm, flag);
    if (!found)
        return;
    const auto lot = ReadLot(found);
    const auto handle = Read<s32>(found + OffsetHandle);
    if (lot.count != expected.count || lot.item != expected.item || lot.qty != expected.qty ||
        FindEntry(idm, handle) != found)
        return;
    using PickUpFn = void(PS4_SYSV_ABI*)(u8*, const s32*);
    reinterpret_cast<PickUpFn>(g_base + PickUpRva)(idm, &handle);
    bool confirmed = Character(Hunter()) == who && PickupMap(Hunter()) == map &&
        Read<u8*>(g_base + ItemDropManRva) == idm && !FindEntry(idm, handle) &&
        EquipmentPickupFlag(map, flag) == true;
    for (s32 i = 0; confirmed && i < lot.count; ++i)
        confirmed = InventoryCount(Inventory(), lot.item[i]) == 1;
    Common::RenderDiagnostic::WriteCoop(fmt::format(
        "shared equipment: flag {} native pickup of {} piece(s), {}",
        flag, lot.count, confirmed ? "inventory and pickup flag verified" : "unconfirmed, no retry"));
}

void SharedTick(s64 now) {
    static s64 next{}, hello{}, home_since{}, advertised{};
    static Shared::Character visitor{};
    if (now < next && !g_notices.Ready())
        return;
    next = now + Shared::Second / 4;
    const bool inspect = Shared::trial.Armed() || Shared::trial.AuditPickups();
    if (!inspect && !g_claims.Any() && !Libraries::Np::NpMatching2::AnyRoomHasPartner()) {
        g_notices.Clear();
        home_since = 0;
        return;
    }
    auto* const player = Hunter();
    const auto who = Character(player);
    // A slow return to the hunter's own world can leave no player for
    // more than 30 seconds. Use the actual title request and logout epoch.
    if (ReturningToTitle() || (who.Valid() && !SharingAllowed(who))) {
        visitor = {};
        hello = advertised = 0;
        g_claims.Check({});
        g_equipment.Check({});
        Shared::trial.Check({});
        g_notices.Clear();
        home_since = 0;
        return;
    }
    if (who.Valid()) {
        g_claims.Check(who);
        if (Shared::trial.Armed())
            g_equipment.Check(who);
        if (Shared::trial.Active())
            Shared::trial.Check(who);
    }
    const auto map = PickupMap(player);
    static u32 previous_map{};
    static Shared::Character previous{};
    if (map != previous_map || previous != who) {
        home_since = 0;
        previous_map = map;
        previous = who;
    }
    if (!who.Valid() || !map) {
        home_since = 0;
        g_notices.Clear();
        return;
    }
    std::array<u16, 8> ids{};
    const auto room = CurrentRoomAuthority(&ids);
    const auto world = SharedPickupWorld(room.room);
    static bool observed{};
    if (world != PickupWorld::Home || !home_since)
        observed = false;
    if (world == PickupWorld::Home && (g_claims.Any() || inspect)) {
        if (!home_since)
            home_since = now;
        if (now - home_since >= 2 * Shared::Second) {
            if (!observed && Shared::trial.ObserveSlot(who.slot) && SharingAllowed(who)) {
                ObserveHome(who);
                observed = true;
            }
            // A treasure already taken locally no longer has a list entry.
            const bool picked = g_claims.Any() && g_claims.Reconcile(map, SharedPickupFlag) &&
                                CollectAtHome(player, who, map);
            if (!picked && g_equipment.Any() && g_equipment.Reconcile(map, EquipmentPickupFlag))
                CollectEquipment(who, map);
            next = now + Shared::Second;
        }
    } else {
        home_since = 0;
    }
    if (world == PickupWorld::Guest && room.owner_member && room.local_member &&
        room.local_since > 0 && now >= hello) {
        hello = now + Shared::Second;
        const Shared::Message greeting{room.room, room.local_member, room.owner_member, 0, room.local_since};
        SendNotice(greeting);
        if (TrialCharacter(who)) {
            visitor = who;
            advertised = now;
            const auto wire = Loot::Receipt{greeting}.Encode();
            Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
        }
    }
    Notice notice{};
    for (int i = 0; i < 16 && g_notices.Pop(notice); ++i) {
        const auto& m = notice.message;
        const auto from = CoopVial::Find(room, ids, notice.endpoint, notice.at);
        if (notice.mount != who.mount || !SharingAllowed(who) || now < notice.at ||
            now - notice.at > 2 * Shared::Second || !m.ForUs(from, room.owner_member))
            continue;
        if (!m.flag && world == PickupWorld::Host && room.local_owner) {
            for (size_t j = 0; j < ids.size(); ++j)
                if (ids[j] == from.member)
                    (notice.extra.route.room ? g_extra_guests : g_guests)[j] = {from, m.admission, notice.at};
        } else if (m.flag && world == PickupWorld::Guest && !room.local_owner &&
                   notice.endpoint == ((static_cast<u64>(room.addr) << 16) | room.port)) {
            if (Hunter() != player || Character(player) != who || PickupMap(player) != map)
                break;
            auto* ctrl = Read<u8*>(player + OffsetChrCtrl);
            if (!Plausible(ctrl))
                continue;
            const u8* w = ctrl + OffsetChrFrame;
            const Shared::Position pos{Read<float>(w + 0x0C), Read<float>(w + 0x1C),
                                       Read<float>(w + 0x2C)};
            if (notice.extra.route.room) {
                const auto& r = notice.extra;
                if (visitor != who || advertised < room.local_since ||
                    now - advertised > 3 * Shared::Second ||
                    !TrialCharacter(who))
                    continue;
                if (r.sequence) {
                    if (g_drops.Take(r, from, room.owner_member, map, pos, now, g_independent))
                        TryImmediate(who, m, notice.endpoint, &r);
                } else if (!Shared::trial.Blocked(who.slot, m.flag) &&
                           g_equipment.Remember(who, map, r, pos)) {
                    Common::RenderDiagnostic::WriteCoop(fmt::format(
                        "shared equipment: flag {} queued for local pickup in own world", m.flag));
                }
                continue;
            }
            if (Shared::trial.Blocked(who.slot, m.flag))
                continue;
            const auto* supply = Shared::Find(m.flag);
            auto collected = SharedPickupFlag(m.flag);
            if (supply && Shared::trial.ForSlot(who.slot) && SharingAllowed(who)) {
                if (const auto own = PersonalFlag(*supply, true); own.has_value())
                    collected = own;
            }
            if (g_scan && collected == true)
                Common::RenderDiagnostic::WriteCoop(fmt::format(
                    "shared pickup: flag {} already collected locally", m.flag));
            if (g_claims.Remember(who, map, m.flag, pos, collected)) {
                if (Shared::trial.Armed())
                    TryImmediate(who, m, notice.endpoint);
                if (Shared::trial.Blocked(who.slot, m.flag))
                    continue;
                Common::RenderDiagnostic::WriteCoop(fmt::format(
                    "shared pickup: flag {} queued for this hunter's return to the area at home",
                    m.flag));
            }
        }
    }
}

namespace Cleric = Shared::Cleric;

// The inventory hash only covers the visible key section. The save also
// serializes the hidden section. Only award with the hunter's own section selected.
bool OwnKeyCount(u8* inventory, u32 item, int expected, bool summoned = false) {
    if (!inventory)
        return false;
    const bool consistent = Core::Memory::Instance()->TryVisitCpuRanges([&](auto read, auto) {
        const auto inv = read(reinterpret_cast<u64>(inventory), 0x90);
        if (inv.empty() || Read<u32>(inv.data() + 0x24) != 64 ||
            Read<u32>(inv.data() + 0x40) != 0)
            return false;
        const auto own = Read<u64>(inv.data() + 0x28);
        const auto away = Read<u64>(inv.data() + 0x38);
        if (!own || !away || std::max(own, away) - std::min(own, away) < Cleric::KeyBytes ||
            Read<u64>(inv.data() + 0x58) != (summoned ? away : own) ||
            Read<u64>(inv.data() + 0x60) != reinterpret_cast<u64>(inventory + (summoned ? 0x40 : 0x30)))
            return false;
        return Cleric::Badges(read(own, Cleric::KeyBytes), read(away, Cleric::KeyBytes),
                               Read<u32>(inv.data() + 0x30), item) == expected;
    });
    return consistent && InventoryCount(inventory, item) == (summoned ? 0 : expected);
}

// Runs only at the signature-checked Game:Main point before save dispatch.
bool ClericTick() {
    const s64 now = SteadyNs();
    static Cleric::Witness witness;
    static s64 next{};
    if (now < next)
        return false;
    next = now + Shared::Second / 4;
    auto* const player = Hunter();
    const auto who = Character(player);
    if (!VR::GetSettings().coop_shared_boss_progression || !VR::GetSettings().coop_seamless ||
        ReturningToTitle() || !Shared::trial_mount.Current() || !who.Valid() ||
        !SharingAllowed(who)) {
        witness = {};
        return false;
    }
    const auto room = CurrentRoomAuthority();
    if (!g_personal && Shared::trial.AuditSlot(who.slot)) {
        if (!room.room && SharedPickupWorld(0) == PickupWorld::Home &&
            GameArea::IsHuntersDream(PickupMap(player)) && FlatGameplayMenuClosed()) {
            Common::RenderDiagnostic::WriteCoop(OwnKeyCount(Inventory(), Cleric::BadgeItem, 1)
                ? "boss trial: verified one badge after reload"
                : "boss trial: badge unconfirmed after reload, no retry");
            Shared::boss_tick = nullptr;
        }
        return false;
    }
    if (!(g_personal ? Shared::trial.CanCollectPersonal(who.slot, who.mount)
                     : Shared::trial.CanReserveCleric(who.slot)))
        return false;
    const auto fight = GuestKeyFight(room.room, witness.Watching(now));
    const auto* key = fight ? Cleric::KeyFor(fight->event) : nullptr;
    if (!key || (!g_personal && key->event != Cleric::Dead) || room.local_owner ||
        !room.partner_count || PickupMap(player) != key->Map()) {
        witness = {};
        return false;
    }
    const Cleric::Visit visit{who, room.room, room.local_since, room.owner_member, room.local_member,
                              key->event};
    if (witness.Observe(visit, now, fight->clears, fight->fighting, fight->defeated))
        Common::RenderDiagnostic::WriteCoop(fmt::format("boss trial: witnessed clear {}", key->event));
    if (!witness.Earned(visit, now) || !fight->defeated)
        return false;

    // The native selector clears summoned keys. Only switch with an empty
    // summoned section, synchronously inside this one main-thread grant.
    // No gameplay tick, door check or save sees a substituted inventory.
    auto* const inv = Inventory();
    if (SharedPickupWorld(visit.room) != PickupWorld::Guest ||
        !OwnKeyCount(inv, key->Item(), 0, true))
        return false;
    using SelectFn = void(PS4_SYSV_ABI*)(u8*, int);
    const auto select = reinterpret_cast<SelectFn>(g_base + Personal::Select);
    select(inv + 0x10, 0);
    struct Restore {
        SelectFn select;
        u8* container;
        ~Restore() { select(container, 1); }
    } restore{select, inv + 0x10};
    const auto ready = [&] {
        const auto current = CurrentRoomAuthority();
        return current.room == visit.room && current.local_since == visit.joined &&
               current.owner_member == visit.host && current.local_member == visit.guest &&
               !current.local_owner && current.partner_count && !ReturningToTitle() &&
               SharedPickupWorld(visit.room) == PickupWorld::Guest && Character(Hunter()) == who &&
               PickupMap(Hunter()) == key->Map() && OwnKeyCount(Inventory(), key->Item(), 0) &&
               SharedBossKey(g_base, g_module_size, Hunter(), Inventory(), key->event, false);
    };
    const auto result = Cleric::Finish(
        ready, [&] { return g_personal ? witness.Consume(visit, SteadyNs())
                                       : Shared::trial.ReserveCleric(who.slot); },
        [&] { return SharedBossKey(g_base, g_module_size, Hunter(), Inventory(), key->event, true); },
        [&] { return Character(Hunter()) == who && OwnKeyCount(Inventory(), key->Item(), 1); });
    if (result == Cleric::Result::Waiting)
        return false;
    Common::RenderDiagnostic::WriteCoop(fmt::format("boss trial: key {} {}", key->goods,
        result == Cleric::Result::Applied ? "verified, campaign untouched" : "unconfirmed, no retry"));
    witness = {};
    return result == Cleric::Result::Applied;
}

bool RewardTick() {
    if (g_save_pickup.owner.inventory &&
        g_save_pickup.Take(Character(Hunter()), Libraries::Np::Friends::LogoutCount(),
                           Shared::trial_mount.Current(), ReturningToTitle()))
        return true;
    return VR::GetSettings().coop_shared_boss_progression && ClericTick();
}

void PS4_SYSV_ABI ScanHook(u8* /*checker*/, u8* /*saved_ymm*/) {
    if (LegacySharedPickups)
        SharedTick(SteadyNs());
    ReachTick();
    if (!g_scan) {
        return;
    }
    ++g_scan_calls;
    const s64 now = SteadyNs();
    if (now - g_scan_ns < 1'000'000'000) {
        return;
    }
    g_scan_ns = now;
    u8* const idm = Read<u8*>(g_base + ItemDropManRva);
    u8* const world = Read<u8*>(g_base + WorldChrManRva);
    u8* const player = Plausible(world) ? Read<u8*>(world + OffsetMainPlayer) : nullptr;
    u8* const ctrl = Plausible(player) ? Read<u8*>(player + OffsetChrCtrl) : nullptr;
    if (!Plausible(idm) || !Plausible(ctrl)) {
        return;
    }
    const u8* const w = ctrl + OffsetChrFrame;
    const std::array<float, 3> me = {Read<float>(w + 0x0C), Read<float>(w + 0x1C),
                                     Read<float>(w + 0x2C)};
    struct Glow {
        float dist;
        const char* list;
        const u8* e;
    };
    std::vector<Glow> glows;
    std::vector<u64> keys;
    static constexpr std::array<std::pair<u32, const char*>, 3> Lists = {
        {{0x38, "drop"}, {0x18, "world"}, {0x28, "treasure"}}};
    for (const auto& [head, name] : Lists) {
        u8* e = Read<u8*>(idm + head);
        for (int i = 0; i < MaxWalk && Plausible(e); ++i, e = Read<u8*>(e + OffsetNext)) {
            const u16 flags = Read<u16>(e + OffsetFlags);
            const auto at = Position(e);
            glows.push_back({std::hypot(at[0] - me[0], at[2] - me[2]), name, e});
            keys.push_back((static_cast<u64>(static_cast<u32>(Read<s32>(e + OffsetHandle))) << 16) |
                           flags);
        }
    }
    // Explicit private-save regression trigger. Uses the actual pickup path (and
    // hence its real Scaleform confirmation), never a fabricated HUD overlay.
    if (const char* path = std::getenv("VR_PICKUP_TEST_FILE")) {
        std::ifstream input(path);
        std::string command;
        if (input >> command) {
            input.close();
            std::remove(path);
            const s32 handle = static_cast<s32>(std::strtol(command.c_str(), nullptr, 0));
            const auto found = std::find_if(glows.begin(), glows.end(), [&](const Glow& g) {
                return Read<s32>(g.e + OffsetHandle) == handle &&
                       (Read<u16>(g.e + OffsetFlags) & FlagPickable) != 0;
            });
            if (found != glows.end() &&
                std::memcmp(g_base + PickUpRva, PickUpSig.data(), PickUpSig.size()) == 0) {
                const s32 kind = std::strcmp(found->list, "treasure") == 0 ? 2 :
                                 std::strcmp(found->list, "world") == 0 ? 1 : 0;
                if (!BeforePickUp(idm, &handle, kind))
                    return;
                using PickUpFn = void(PS4_SYSV_ABI*)(u8*, const s32*);
                reinterpret_cast<PickUpFn>(g_base + PickUpRva)(idm, &handle);
                AfterPickUp(kind);
                return; // PickUp removed the entry: do not reuse the scanned pointers.
            }
            LOG_WARNING(Core, "VR pickup: test handle {:#x} not pickable", handle);
        }
    }
    std::sort(keys.begin(), keys.end());
    if (g_scan_logged && keys == g_scan_last) {
        return;
    }
    g_scan_logged = true;
    g_scan_last = keys;
    std::sort(glows.begin(), glows.end(),
              [](const Glow& a, const Glow& b) { return a.dist < b.dist; });
    const auto pickable = std::count_if(glows.begin(), glows.end(), [](const Glow& g) {
        return (Read<u16>(g.e + OffsetFlags) & FlagPickable) != 0;
    });
    LOG_INFO(Core,
             "VR pickup: SCAN hunter ({:.2f},{:.2f},{:.2f}): {} glow(s), {} pickable (checker call "
             "{}, thread '{}')",
             me[0], me[1], me[2], glows.size(), pickable, g_scan_calls,
             Common::GetCurrentThreadName());
    for (size_t i = 0; i < glows.size() && i < 40; ++i) {
        const u8* const e = glows[i].e;
        const auto at = Position(e);
        const Lot lot = ReadLot(e);
        std::string items;
        for (s32 k = 0; k < lot.count; ++k) {
            items += fmt::format("{}{} x{}", k == 0 ? "" : ", ", P::ItemText(lot.item[k]),
                                 lot.qty[k]);
        }
        LOG_INFO(Core,
                 "VR pickup: SCAN   {} handle {:#x} flags {:#x} param {} anim {} at "
                 "({:.2f},{:.2f},{:.2f}) {:.1f} m (dy {:+.1f}): {}",
                 glows[i].list, static_cast<u32>(Read<s32>(e + OffsetHandle)),
                 Read<u16>(e + OffsetFlags), Read<s32>(e + OffsetParam), Read<s32>(e + OffsetAnim),
                 at[0], at[1], at[2], glows[i].dist, at[1] - me[1], items.empty() ? "-" : items);
    }
}

bool EnvFlag(const char* name, int& out) {
    const char* const value = std::getenv(name);
    if (value == nullptr || value[0] == 0) {
        return false;
    }
    out = (value[0] == '0' || value[0] == 'n' || value[0] == 'N' || value[0] == 'f' ||
           value[0] == 'F')
              ? 0
              : 1;
    return true;
}

} // Anonymous namespace

bool PickupTrialActive() {
    return Shared::trial.Active();
}

bool SharedPickupPacket(u32 addr, u16 port, const u8* data, std::size_t size) {
    if (!LegacySharedPickups)
        return false;
    const auto mount = Shared::trial_mount.Current();
    if (size == Loot::Wire{}.size()) {
        const auto r = Loot::Decode(data, size);
        if (!r)
            return false;
        // Leave the bounded queue for real treasure and handshakes.
        if (g_independent && r->sequence)
            return true;
        g_notices.Push({r->route, (static_cast<u64>(addr) << 16) | port, SteadyNs(), mount, *r});
        return true;
    }
    if (size != Shared::Wire{}.size())
        return false;
    const auto m = Shared::Decode(data, size);
    if (!m)
        return false;
    g_notices.Push({*m, (static_cast<u64>(addr) << 16) | port, SteadyNs(), mount});
    return true;
}

void InstallPickup(VAddr base, u64 size) {
    if (g_installed || base == 0) {
        return;
    }
    auto* const module = reinterpret_cast<u8*>(base);
    g_base = module;
    g_module_size = size;
    const auto& info = Common::ElfInfo::Instance();
    const auto app = info.AppVer();
    const auto version = Shared::PickupVersion(
        app, Common::Singleton<PSF>::Instance()->GetString("VERSION").value_or(""));
    if (Shared::trial.Active()) {
        Shared::trial.CheckBuild(info.GameSerial(), version);
        Common::RenderDiagnostic::WriteCoop(fmt::format(
            "shared pickup trial: {} reserved, immediate grants {}", Shared::trial.Reserved(),
            Shared::trial.Armed() ? "armed with verified backup" : "off"));
    }
    EnvFlag("VR_PICKUP_INSTANT", g_env_setting);
    if (size < GameManRva + sizeof(u64)) {
        LOG_INFO(Core, "VR pickup: eboot too small for Bloodborne 1.09; the game's own pickups");
        return;
    }
    const auto matches = [module](u64 rva, const auto& sig, size_t length) {
        return std::memcmp(module + rva, sig.data(), length) == 0;
    };
    std::string bad;
    if (!matches(CheckerRva, CheckerSig, CheckerSig.size())) {
        bad += " item checker";
    }
    if (!matches(IdmLeaRva, IdmLeaSig, IdmLeaSig.size()) ||
        !matches(WorldLeaRva, WorldLeaSig, WorldLeaSig.size())) {
        bad += " globals";
    }
    if (!matches(PickUpRva, PickUpSig, PickUpSig.size())) {
        bad += " PickUp";
    }
    if (!matches(EventRva, EventSig, EventSig.size()) ||
        !matches(EventAnimRva, EventAnimSig, EventAnimSig.size())) {
        bad += " event push";
    }
    if (!matches(FindRva, FindSig, FindSig.size())) {
        bad += " inventory lookup";
    }
    for (const Site& site : Sites) {
        if (!matches(site.rva, site.bytes, SiteLen(site))) {
            bad += fmt::format(" site {:#x} ({})", site.rva,
                               Hook::HexBytes(module + site.rva, SiteLen(site)));
        }
    }
    if (!bad.empty()) {
        LOG_WARNING(Core,
                    "VR pickup: signature MISMATCH ({}); items are picked up with the game's own "
                    "animation",
                    bad.substr(1));
        return;
    }
    g_find = reinterpret_cast<FindFn>(module + FindRva);
    const bool scan = VR::IsEnabled() && std::getenv("VR_PICKUP_SCAN") != nullptr;
    const bool share_filter = matches(0x17D85B0, PickupModeSig, PickupModeSig.size()) &&
                              matches(0x17D8744, LocalPickupSig, LocalPickupSig.size()) &&
                              matches(0x17D6AE8, PickupSaveGateSig, PickupSaveGateSig.size()) &&
                              matches(0x17D6BDC, PickupFlagSig, PickupFlagSig.size());
    const bool want_personal = VR::GetSettings().coop_seamless &&
        VR::GetSettings().coop_independent_drops &&
        (Shared::trial.Armed() || VR::GetSettings().coop_personal_treasures);
    const bool personal = want_personal && (Shared::trial.Armed() ||
        (info.GameSerial() == "CUSA03173" && (version == "01.09" || version == "1.09") &&
         SoftSave::PreparePersonalTreasures()));
    if (want_personal && !personal)
        Common::RenderDiagnostic::WriteCoop("personal treasures off: unsupported game or missing verified backup");
    const bool cleric = (personal || Shared::trial.Armed() || Shared::trial.AuditCleric()) &&
                        VR::GetSettings().coop_seamless && VR::GetSettings().coop_shared_boss_progression;
    const bool need_keys = personal || (cleric && Shared::trial.Armed());
    const bool keys = need_keys && share_filter && Personal::Compatible({module, size});
    if (cleric && !Shared::trial.LauncherBacked() && (keys || Shared::trial.AuditCleric()))
        Shared::boss_tick = &RewardTick;
    if (VR::GetSettings().coop_shared_boss_progression && !Shared::trial.LauncherBacked())
        Common::RenderDiagnostic::WriteCoop(!Shared::boss_tick
            ? "boss trial: disabled, requires verified test home and seamless"
            : !personal && Shared::trial.AuditCleric() ? "boss trial: reserved, read-only check in own Hunter's Dream"
            : personal ? "boss trial: observing supported key rewards for the prepared test slot"
                       : "boss trial: observing Cleric Beast for the prepared test slot");
    const bool independent = VR::GetSettings().coop_independent_drops &&
                             VR::GetSettings().coop_seamless;
    g_independent = independent && share_filter && info.GameSerial() == "CUSA03173" &&
                    (version == "01.09" || version == "1.09") &&
                    Loot::VanillaFilter(module, size) &&
                    matches(Personal::DropInsert, Personal::DropFrame, Personal::DropFrame.size()) &&
                    matches(Personal::DropCall, Personal::DropCallBytes, Personal::DropCallBytes.size()) &&
                    matches(Personal::DropSite, Personal::HandleBytes, Personal::HandleBytes.size()) &&
                    Hook::MakeWritable(module + Personal::DropSite, Personal::HandleBytes.size()) &&
                    Hook::MakeWritable(module + Loot::FilterRva, Loot::KeepRoll.size());
    if (independent && !g_independent)
        Common::RenderDiagnostic::WriteCoop("independent drops off: unsupported game or filter");
    const bool treasures = personal && keys && g_independent &&
        matches(0x17D8721, ArmorCount, ArmorCount.size()) &&
        matches(ArmorSite, ArmorSetup, ArmorSetup.size()) &&
        matches(0x17D873C, ArmorRemoveArgs, ArmorRemoveArgs.size()) &&
        matches(0x17D8758, ArmorCleanup, ArmorCleanup.size()) &&
        matches(0x17D88E0, ArmorCleanupTail, ArmorCleanupTail.size()) &&
        Hook::MakeWritable(module + ArmorSite, ArmorSetup.size()) &&
        Hook::MakeWritable(module + Personal::RollSite, Personal::RollBytes.size()) &&
        Hook::MakeWritable(module + Personal::SpawnSite, Personal::SpawnBytes.size()) &&
        Hook::MakeWritable(module + Personal::InsertSite, Personal::InsertBytes.size()) &&
        Hook::MakeWritable(module + Personal::HandleSite, Personal::HandleBytes.size()) &&
        Hook::MakeWritable(module + Personal::ClearSite, Personal::ClearBytes.size());
    if (!VR::IsEnabled() && !g_independent && !keys && !Shared::trial.NeedsPickupGuard())
        return;
    g_scan = scan;
    // pickup_reach: the row lookup, the region test and the rows the checker passes, all as read
    // above; otherwise the game's own radius.
    std::string reach_bad;
    const auto need = [&](u64 rva, const auto& sig, const char* what) {
        if (!matches(rva, sig, sig.size())) {
            reach_bad += fmt::format(" {} {:#x} ({})", what, rva,
                                     Hook::HexBytes(module + rva, sig.size()));
        }
    };
    need(AbRowRva, AbRowSig, "row lookup");
    need(AbLookupRva, AbLookupSig, "region test");
    need(AbDispatchRva, AbDispatchSig, "region type");
    need(AbCylinderRva, AbCylinderSig, "cylinder");
    need(DropRowRva, DropRowSig, "drop row");
    need(DropRowFlaggedRva, DropRowFlaggedSig, "drop row 4110");
    need(WorldRowRva, WorldRowSig, "world row");
    need(TreasureRowRva, TreasureRowSig, "treasure row");
    const float reach = VR::GetSettings().pickup_reach;
    if (!reach_bad.empty()) {
        LOG_WARNING(Core, "VR pickup: reach signature MISMATCH ({}); the game's pickup radius",
                    reach_bad.substr(1));
    }
    g_reach = VR::IsEnabled() && reach_bad.empty() && std::abs(reach - 1.0f) >= 1e-3f;
    const bool entry = scan || g_reach;
    for (const Site& site : Sites) {
        if (!Hook::MakeWritable(module + site.rva, SiteLen(site))) {
            LOG_ERROR(Core, "VR pickup: could not make {:#x} writable; the game's own pickups",
                      site.rva);
            return;
        }
    }
    const bool hook_entry = entry && Hook::MakeWritable(module + CheckerRva, CheckerPrologueLen);
    if (entry && !hook_entry) {
        LOG_ERROR(Core, "VR pickup: could not make the checker writable; no scan, the game's "
                        "pickup radius");
        g_reach = false;
    }
    try {
        g_code = std::make_unique<Xbyak::CodeGenerator>(treasures ? 2048 : 1024);
        std::array<void*, Sites.size()> stubs{};
        for (size_t i = 0; i < Sites.size(); ++i) {
            stubs[i] = EmitSite(*g_code, Sites[i], module, treasures || Shared::trial.Active());
        }
        void* scan_stub = nullptr;
        if (hook_entry) {
            using Xbyak::util::rdi;
            scan_stub = Hook::EmitHostCallStub(
                *g_code, reinterpret_cast<void*>(&ScanHook), CheckerSig.data(), CheckerPrologueLen,
                reinterpret_cast<u64>(module + CheckerRva + CheckerPrologueLen), rdi);
        }
        // Replace only the original call, replaying the whole instructions
        // on either side. Both native sites already have aligned SysV frames.
        const auto wrap = [&](size_t at, const auto& bytes, size_t prefix, auto fn) {
            auto& c = *g_code;
            c.align(16);
            auto* address = const_cast<u8*>(c.getCurr());
            c.db(bytes.data(), prefix);
            c.mov(Xbyak::util::rax, reinterpret_cast<u64>(fn));
            c.call(Xbyak::util::rax);
            if (prefix + CallLen < bytes.size())
                c.db(bytes.data() + prefix + CallLen, bytes.size() - prefix - CallLen);
            c.db(0xff);
            c.db(0x25);
            c.dd(0);
            c.dq(reinterpret_cast<u64>(module + at + bytes.size()));
            return address;
        };
        auto* roll_stub = treasures ? wrap(Personal::RollSite, Personal::RollBytes, 7, &RollTreasure) : nullptr;
        auto* armor_stub = treasures ? EmitArmor(*g_code, module) : nullptr;
        const auto hooks = treasures ? Personal::EmitHooks(*g_code, module, PreparedGuest, ShowTreasure)
                                     : Personal::Hooks{};
        const auto drop_stub = g_independent ? Personal::EmitNumbering(
            *g_code, module, reinterpret_cast<u64>(module + Personal::DropCall + Personal::DropCallBytes.size()),
            Personal::DropSite, Personal::DropSkip) : nullptr;
        if (drop_stub)
            Hook::WriteJump(module + Personal::DropSite, Personal::HandleBytes.size(), drop_stub);
        for (size_t i = 0; i < Sites.size(); ++i)
            Hook::WriteJump(module + Sites[i].rva, SiteLen(Sites[i]), stubs[i]);
        if (roll_stub) {
            Hook::WriteJump(module + ArmorSite, ArmorSetup.size(), armor_stub);
            Hook::WriteJump(module + Personal::RollSite, Personal::RollBytes.size(), roll_stub);
            Hook::WriteJump(module + Personal::InsertSite, Personal::InsertBytes.size(), hooks.insert);
            Hook::WriteJump(module + Personal::HandleSite, Personal::HandleBytes.size(), hooks.handle);
            Hook::WriteJump(module + Personal::ClearSite, Personal::ClearBytes.size(), hooks.clear);
            Hook::WriteJump(module + Personal::SpawnSite, Personal::SpawnBytes.size(), hooks.spawn);
            g_personal = true;
            Shared::boss_tick = &RewardTick;
            Common::RenderDiagnostic::WriteCoop(Shared::trial.LauncherBacked()
                ? "personal treasures: verified launcher backup, guest only"
                : "personal treasures: prepared guest copy only");
        }
        if (scan_stub != nullptr) {
            Hook::WriteJump(module + CheckerRva, CheckerPrologueLen, scan_stub);
        }
    } catch (const Xbyak::Error& e) {
        LOG_ERROR(Core, "VR pickup: failed to generate the stubs ({}); the game's own pickups",
                  e.what());
        return;
    }
    g_installed = true;
    if (g_independent) {
        // 1.09 enemy roll only. Leave non-client filtering unchanged.
        auto* filter = module + Loot::FilterRva;
        std::copy(Loot::KeepRoll.begin(), Loot::KeepRoll.end(), filter);
        Hook::FlushCode(filter, Loot::KeepRoll.size());
        Common::RenderDiagnostic::WriteCoop("independent enemy rolls on, host drop receipts ignored");
    }
    LOG_INFO(Core,
             "VR pickup: installed at {:#x} / {:#x} / {:#x} (enemy drops, world items, treasure): "
             "pickup_instant {}{} - in first-person VR an item is granted with the game's pop-up "
             "and no pickup animation; pickup_reach x{:.2f}{}{}",
             Sites[0].rva, Sites[1].rva, Sites[2].rva, SettingOn() ? 1 : 0,
             g_env_setting >= 0 ? " (VR_PICKUP_INSTANT)" : "", reach,
             g_reach ? " (the radius of item rows 4000 / 4100 / 4110 / 4200 / 4300 and each "
                       "treasure's own)"
                     : " (the game's radius)",
             scan ? "; VR_PICKUP_SCAN: the item glows near the hunter are logged" : "");
}

u32 InstantPickups() {
    return g_instant.load(std::memory_order_relaxed);
}

} // namespace VR::Bloodborne
