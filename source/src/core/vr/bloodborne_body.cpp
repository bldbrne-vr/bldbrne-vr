// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#include <chrono>
#include <algorithm>
#include "common/sync_log.h"
#include <array>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <xbyak/xbyak.h>

#include "common/logging/log.h"
#include "common/thread.h"
#include "core/vr/anim_classes.h"
#include "core/vr/assist_settings.h"
#include "core/vr/arm_ik.h"
#include "core/vr/bb_weapons.h"
#include "core/vr/messenger_gift.h"
#include "core/vr/blade_sounds.h"
#include "core/vr/dual_blades.h"
#include "core/vr/game_area.h"
#include "core/vr/game_sounds.h"
#include "core/vr/grind_audio.h"
#include "core/vr/bloodborne_body.h"
#include "core/vr/bloodborne_corpse.h"
#include "core/vr/bloodborne_frame_rate.h"
#include "core/vr/bloodborne_shoulder.h"
#include "core/vr/grip_lab_pose.h"
#include "core/vr/bloodborne_visceral_pull.h"
#include "core/vr/bloodborne_woods_shadows.h"
#include "core/vr/bloodborne_cinematic.h"
#include "core/vr/bloodborne_deflect.h"
#include "core/vr/bloodborne_evasion.h"
#include "core/vr/bow.h"
#include "core/vr/bow_pose.h"
#include "core/vr/chikage.h"
#include "core/vr/weapon_voice.h"
#include "core/vr/bloodborne_weapon_shape.h"
#include "core/vr/bloodborne_whip.h"
#include "core/vr/holsters.h"
#include "core/vr/quick_channel.h"
#include "core/vr/combat_channel.h"
#include <fstream>
#include <thread>
#include "common/singleton.h"
#include "core/libraries/np/np_matching2/room_authority.h"
#include "core/libraries/network/sockets.h"
#include "core/libraries/pad/pad.h"
#include "input/controller.h"
#include "core/vr/bloodborne_coop.h"
#include "core/vr/bloodborne_seamless.h"
#include "core/vr/bloodborne_tuning.h"
#include "core/vr/bloodborne_push.h"
#include "core/vr/ragdoll_kill.h"
#include "core/vr/bloodborne_stagger.h"
#include "core/vr/bloodborne_ragdoll.h"
#include "core/vr/coop_pose.h"
#include "core/vr/coop_disconnect.h"
#include "core/vr/coop_touch.h"
#include "core/vr/seqlock.h"
#include "core/vr/coop_enemy_inbox.h"
#include "core/vr/bloodborne_gun.h"
#include "core/vr/bloodborne_held.h"
#include "core/vr/held_item.h"
#include "core/vr/coop_vial.h"
#include "core/vr/blood_draw_channel.h"
#include "core/vr/bloodborne_quickitems.h"
#include "core/vr/call_beyond.h"
#include "core/vr/augur.h"
#include "core/vr/bloodborne_layout.h"
#include "core/vr/bloodborne_facing.h"
#include "core/vr/bloodborne_melee.h"
#include "core/vr/pick_hook.h"
#include "core/vr/bloodborne_transform.h"
#include "core/vr/fog_impulse.h"
#include "core/vr/bloodborne_motion.h"
#include "core/vr/bloodborne_skeleton.h"
#include "core/vr/body_channel.h"
#include "core/vr/body_feedback.h"
#include "core/vr/body_frame.h"
#include "core/vr/body_posture.h"
#include "core/vr/body_settings.h"
#include "core/vr/body_solver.h"
#include "core/vr/c0000_skeleton.h"
#include "core/vr/cinematic_state.h"
#include "core/vr/daze.h"
#include "core/vr/feature_cost.h"
#include "core/vr/grip_adjust.h"
#include "core/vr/gun_aim.h"
#include "core/vr/gun_alignment.h"
#include "core/vr/gun_settings.h"
#include "core/vr/finger_touch.h"
#include "core/vr/vitals_channel.h"
#include "core/vr/hand_grip.h"
#include "core/vr/hunter_relics.h"
#include "core/vr/hand_rig.h"
#include "core/vr/lever_channel.h"
#include "core/vr/lever_grip.h"
#include "core/vr/lever_smack.h"
#include "core/vr/music_box_grip.h"
#include "core/vr/head_room.h"
#include "core/vr/hit_stun.h"
#include "core/vr/hook_util.h"
#include "core/vr/bloodborne_visceral_stage.h"
#include "core/vr/hook_wrap.h"
#include "core/vr/live_tune.h"
#include "core/vr/player_body.h"
#include "core/vr/pose_refresh.h"
#include "core/vr/quick_settings.h"
#include "core/vr/solid_weapon.h"
#include "core/vr/blood_blast.h"
#include "core/vr/torch_collision.h"
#include "core/vr/item_audio.h"
#include "core/vr/left_clash_data.h"
#include "core/vr/bloodborne_sever.h"
#include "core/vr/bloodborne_wheelchair.h"
#include "core/vr/trick_weapons.h"
#include "core/vr/two_hand_channel.h"
#include "core/vr/weapon_wall.h"
#include "core/vr/ludwig_scrape.h"
#include "core/vr/transform.h"
#include "core/vr/bloodborne_lamps.h"
#include "core/vr/lamp_channel.h"

namespace VR::Bloodborne {

static void FlatPoseTick(const u8* chr, const VR::Body::ChrFrame& at);

namespace {

namespace B = VR::Body;
namespace C = VR::Body::C0000;
namespace L = Layout;
using Hook::Plausible;
using Hook::Read;

// Module-relative addresses in the 1.09 eboot (patch file address - 0x400000).
// ChrIns pose copy, `void(ChrIns*)`: unless the behaviour module is idle it copies the behaviour
// graph's local pose into the character's hkaPose (setPoseLocalSpace 0x6C49B0 through 0x1DF0C60:
// every bone flag = 2, model out of sync, local in sync).
constexpr u64 PoseCopyRva = 0x18BE020;
constexpr std::array<u8, 23> PoseCopySig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x56, 0x53,       // push rbp; mov rbp, rsp; push r14; push rbx
    0x48, 0x8B, 0x87, 0xB0, 0x03, 0x00, 0x00,       // mov rax, [rdi+0x3B0]
    0x48, 0x8B, 0x58, 0x30, 0x48, 0x85, 0xDB, 0x74, // mov rbx, [rax+0x30]; test rbx, rbx; jz
    0x5C,
};
// Its vtable slot (+0xE0) in both PlayerIns vtables, 0x538F310 and the subclass 0x538FA80:
// R_X86_64_RELATIVE, 0 in the file, base + 0x18BE020 after relocation. The ChrIns base and the
// other characters' vtables (0x538E3B0, 0x538ECA0) are never touched.
constexpr std::array<u64, 2> PoseCopySlotRvas = {0x538F3F0, 0x538FB60};
// VR_BODY_HOOK=code: the function's tail, where every path ends: `add r14, 0x38; mov rdi,
// [rbx+0x10]; mov rsi, r14; pop rbx; pop r14; pop rbp; jmp 0x1DF0C60` (rbx = the behaviour module,
// [rbx+0x08] its character, r14 = the pose node, rsp 16-byte aligned). It runs for every character.
constexpr u64 PoseTailRva = 0x18BE07F;
constexpr std::array<u8, 20> PoseTailSig = {
    0x49, 0x83, 0xC6, 0x38,       // add r14, 0x38
    0x48, 0x8B, 0x7B, 0x10,       // mov rdi, [rbx+0x10]
    0x4C, 0x89, 0xF6,             // mov rsi, r14
    0x5B, 0x41, 0x5E, 0x5D,       // pop rbx; pop r14; pop rbp
    0xE9, 0xCD, 0x2B, 0x53, 0x00, // jmp 0x1DF0C60
};
constexpr u64 SetPoseRva = 0x1DF0C60;
// ChrIns::GetDmyPolyMtx, `s32 (ChrIns*, Mtx34* out, const s32* id, u32 max)`: world 3x4 rows of the
// dummy polys with that id. Log mode only (the FK and target checks), called from the render-camera
// hook.
constexpr u64 DmyPolyRva = 0x18C3BF0;
constexpr std::array<u8, 32> DmyPolySig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC,
    0x28, 0x41, 0x89, 0xCF, 0x48, 0x89, 0xD3, 0x48, 0x89, 0x75, 0xB0, 0x4C, 0x8B, 0x35, 0xCE, 0xFF,
};
// PlayerIns vt+0x388, `s32 GetWeaponId(PlayerIns*, s32 hand)` (GetBehaviorId's weapon): equip
// data E = [chr+0x4B8], hand -1 (right) -> slot [E+0x10] * 2 + 1, -2 (left) -> [E+0x0C] * 2, the
// id is s32 [E + 0x64 + 4 * slot]. Read directly (the whole function is the signature: it holds
// the layout), never called.
// blade_sounds (BladeSounds): the game's PlaySound, `void(u64* handle_out, const float pos[3], s32
// type, s32 id)` (TAE event 128's call), and event 128's sound type for SoundType 1 (`lea rcx,
// [table]; cmp byte [rcx+3], 0; mov ecx, 0xA; jnz; mov ecx, 1`), as core/vr/bloodborne_quickitems.cpp.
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
constexpr u64 WeaponIdRva = 0x18FB090;
constexpr std::array<u8, 85> WeaponIdSig = {
    0x48, 0x8B, 0x87, 0xB8, 0x04, 0x00, 0x00, 0x8D, 0x4E, 0x06, 0x83, 0xF9, 0x05, 0x77, 0x3E,
    0x48, 0x8D, 0x15, 0x42, 0x00, 0x00, 0x00, 0x48, 0x63, 0x0C, 0x8A, 0x48, 0x01, 0xD1, 0xFF,
    0xE1, 0x8B, 0x48, 0x14, 0x8D, 0x74, 0x09, 0x04, 0xEB, 0x25, 0x8B, 0x48, 0x18, 0x8D, 0x74,
    0x09, 0x04, 0xEB, 0x1C, 0x8B, 0x48, 0x1C, 0xEB, 0x03, 0x8B, 0x48, 0x20, 0x8D, 0x74, 0x09,
    0x05, 0xEB, 0x0E, 0x8B, 0x70, 0x0C, 0x01, 0xF6, 0xEB, 0x07, 0x8B, 0x48, 0x10, 0x8D, 0x74,
    0x09, 0x01, 0x48, 0x63, 0xCE, 0x8B, 0x44, 0x88, 0x64, 0xC3,
};
constexpr u32 OffsetChrEquip = 0x4B8;
constexpr u32 OffsetEquipLeftSlot = 0x0C;
constexpr u32 OffsetEquipRightSlot = 0x10;
constexpr u32 OffsetEquipIds = 0x64;
// The ChrAsm model set [chr+0x4D0] holds the weapon part objects at +0x28 + slot * 8
// (model slots 11-14: the right weapon's parts 0-3, vtable 0x539D100); a part attached to a body
// dummy has +0x138 = 2 and the dummy id at +0x13C (WeaponPart::AttachToDmy 0x1CA5760).
constexpr u32 OffsetChrAsm = 0x4D0;
constexpr u32 OffsetAsmParts = 0x28;
constexpr u64 WeaponPartVtableRva = 0x539D100;
constexpr u32 OffsetPartMode = 0x138;
constexpr u32 OffsetPartDummy = 0x13C;
constexpr s32 LeftPartSlot = 7;
constexpr s32 RightPartSlot = 11;
constexpr u64 WorldChrManRva = 0x553E878;
constexpr u32 OffsetMainPlayer = 0x60;
// Debug-menu byte "character update: multi-threaded" (1 in the data segment): while set,
// PlayerIns::Update (site A) and vt+0xE8 run as job-system jobs; the pose copy always runs inline
// on the loop thread, before the render-camera hook.
constexpr u64 ChrUpdateJobsRva = 0x5128342;

constexpr u32 OffsetChrModules = 0x3B0;
constexpr u32 OffsetBehaviorModule = 0x30;
constexpr u32 OffsetChrCtrl = 0x58;
constexpr u32 OffsetCtrlOwner = 0x08;
constexpr u32 OffsetCtrlWorld = 0x90;    // W: three float4 rows {R row i, t_i}
constexpr u32 OffsetCtrlBoneMap = 0x1B8; // {u32 FLVER bone count, +0x08 s16* Havok bone}
// SprjChrBehaviorModule: +0x10 the hkb wrapper (its +0x18 is set while the graph runs), +0x28 the
// pose node (hkaPose at +0x38), +0x384 the "update pose" byte.
constexpr u32 OffsetModWrapper = 0x10;
constexpr u32 OffsetWrapperGraph = 0x18;
constexpr u32 OffsetModNode = 0x28;
constexpr u32 OffsetModActive = 0x384;
constexpr u32 OffsetNodePose = 0x38;
// hkaPose: skeleton, local {data, size}, model, bone flags {data, size}, the two in-sync bytes.
constexpr u32 OffsetPoseSkeleton = 0x00;
constexpr u32 OffsetPoseLocal = 0x08;
constexpr u32 OffsetPoseLocalSize = 0x10;
constexpr u32 OffsetPoseFlags = 0x28;
constexpr u32 OffsetPoseFlagsSize = 0x30;
constexpr u32 OffsetPoseSync = 0x38; // u8 model in sync, u8 local in sync
constexpr u16 SyncLocalOnly = 0x0100;
constexpr u32 BoneFlagCopied = 2;
// hkaSkeleton: parents {s16*} +0x18, bones {16 bytes each, hkStringPtr name (bit 0 = owned)}
// +0x28, bone count +0x30.
constexpr u32 OffsetSkelParents = 0x18;
constexpr u32 OffsetSkelBones = 0x28;
constexpr u32 OffsetSkelCount = 0x30;

constexpr s64 Ms = 1'000'000;
// A valid anchor still drives the body this long (a hitch between the camera and the pose copy);
// an older one eases the body out.
constexpr s64 AnchorMaxAgeNs = 1000 * Ms;
constexpr s64 HandsMaxAgeNs = 100 * Ms; // an older sample: the XR frame thread stopped
constexpr s64 HoldNs = 300 * Ms;        // tracking lost: the last pose is held this long
// ... and this long for the left hand while the Monocular is at an eye: held against the
// headset the controller often loses its optical tracking (2026-10-30: "if I move the monocular
// TOO close to the eye, then the hand drops it"); the IMU still turns the wrist (the zoom).
constexpr s64 MonocularHoldNs = 10'000 * Ms;
constexpr float SlowBlendOutS = 0.4f;   // an arm going back after a tracking loss or death
constexpr s64 WindowNs = 500 * Ms;      // VR_BODY_LOG lines
constexpr s64 DetailNs = 2000 * Ms;     // VR_BODY_LOG=2: per-frame lines after a MARK
constexpr s64 SnapshotMaxAgeNs = 50 * Ms;
constexpr s64 FailLogNs = 5000 * Ms;  // solve failures are logged at most this often
constexpr s64 PerfLogNs = 60000 * Ms; // the always-on perf summary line
// body_back_down_m ramps in between these view pitches (radians, + = down).
constexpr float BackDownStart = 25.0f * B::Deg;
constexpr float BackDownFull = 60.0f * B::Deg;
constexpr u64 RecordMaxBytes = u64{2} << 30;

// ---- Environment switches (VR_ARM_* are accepted for VR_BODY_*) -------------------------------

const char* Env(const char* name, const char* alias) {
    const char* value = std::getenv(name);
    return value != nullptr ? value : std::getenv(alias);
}

// VR_BODY_DRYRUN: solve the whole body every fresh frame and log, never write.
bool DryRun() {
    static const bool enabled = Env("VR_BODY_DRYRUN", "VR_ARM_DRYRUN") != nullptr;
    return enabled;
}

// VR_BODY_LOG: 1 = a pose and a view line every 0.5 s and the arm owner edges; 2 = also one line
// per frame for 2 s after each MARK. The dry run logs at level 1 at least.
int LogLevel() {
    static const int level = [] {
        const char* value = Env("VR_BODY_LOG", "VR_ARM_LOG");
        const int requested = value != nullptr ? std::max(std::atoi(value), 1) : 0;
        return std::max(requested, DryRun() ? 1 : 0);
    }();
    return level;
}

// VR_BODY_POSTURE_LOG=<n>: every n-th fresh solve (1 = every one) a `VR posture:` line with the
// hunter's body shape before (the game's animation) and after the body's edits: eye, trunk lean
// and length, waist twist, the chest's offset from the hips, and what moved them (the eye goal,
// the upper body's shift, the torso yaw, the lean). 0 / unset = off.
int PostureLogEvery() {
    static const int every = [] {
        const char* value = std::getenv("VR_BODY_POSTURE_LOG");
        return value != nullptr ? std::max(std::atoi(value), 1) : 0;
    }();
    return every;
}

// VR_ANIM_LOG: every animation id the TimeAct ring receives, with its class, its entry's three
// floats and what it does to the arms.
bool AnimLog() {
    static const bool enabled = std::getenv("VR_ANIM_LOG") != nullptr;
    return enabled;
}

// VR_BODY_RECORD=<file>: one RecordFrame per fresh pose copy (core/vr/body_frame.h).
const std::string& RecordPath() {
    static const std::string path = [] {
        const char* value = Env("VR_BODY_RECORD", "VR_ARM_RECORD");
        return value != nullptr ? std::string{value} : std::string{};
    }();
    return path;
}

enum class HookMethod { Slot, Code, Off };

// VR_BODY_HOOK=slot (default) | code | off.
HookMethod Method() {
    static const HookMethod method = [] {
        const char* value = std::getenv("VR_BODY_HOOK");
        const std::string text = value != nullptr ? value : "slot";
        if (text == "code") {
            return HookMethod::Code;
        }
        if (text == "off") {
            return HookMethod::Off;
        }
        if (text != "slot") {
            LOG_WARNING(Core, "VR body: VR_BODY_HOOK={} is not slot, code or off; using slot",
                        text);
        }
        return HookMethod::Slot;
    }();
    return method;
}

const char* MethodName(HookMethod method) {
    switch (method) {
    case HookMethod::Slot:
        return "vtable slots";
    case HookMethod::Code:
        return "tail patch";
    case HookMethod::Off:
        return "off";
    }
    return "?";
}

// ---- Install state (set before the hook can run) ------------------------------------------------

using DmyPolyFn = s32(PS4_SYSV_ABI*)(void* chr, void* out, const s32* ids, u32 max);

u8* g_base = nullptr; // the eboot (BodyEbootLoaded)
u64 g_size = 0;
bool g_relocated = false; // OnEbootRelocated ran
bool g_tried = false;     // the install was decided (either path)
std::atomic_bool g_installed{false};
std::atomic_bool g_disabled{false};
std::unique_ptr<Xbyak::CodeGenerator> g_code;
DmyPolyFn g_dmy_poly = nullptr;
// The engine code behind each animation gate signal matched at install (compared, never patched):
// the TimeAct history push, HKS act 8 (event flag), IsInThrow, HKS act 26 (ladder state), the TAE
// JumpTable events behind the cancel windows.
bool g_gate_ring = false;
bool g_gate_event = false;
bool g_gate_throw = false;
bool g_gate_ladder = false;
bool g_gate_cancel = false;
bool g_weapon_ok = false; // PlayerIns vt+0x388 matched: the equipped weapon ids can be read
using PlaySoundFn = void(PS4_SYSV_ABI*)(u64* handle, const float* pos, s32 type, s32 id);
PlaySoundFn g_play_sound = nullptr; // blade_sounds (null: the signatures did not match)
const u8* g_sound_table = nullptr;

// VR_BLADE_SOUND_LOG (tests): every blade sound logged, not just the first 20.
bool BladeSoundLog() {
    static const bool on = std::getenv("VR_BLADE_SOUND_LOG") != nullptr;
    return on;
}
std::atomic<u64> g_other_calls{0}; // pose copies of other characters (phantoms; every NPC in the
                                   // tail patch)
std::atomic<u64> g_busy_calls{0};  // a main-player call while another one ran
std::atomic_flag g_busy;           // clear: no main-player call running

std::string Rva(const u8* pointer) {
    if (g_base != nullptr && pointer >= g_base && pointer < g_base + g_size) {
        return fmt::format("+{:#x}", static_cast<u64>(pointer - g_base));
    }
    return fmt::format("{}", fmt::ptr(pointer));
}

std::string Pos(B::Vec3 v) {
    return fmt::format("({:.3f},{:.3f},{:.3f})", v.x, v.y, v.z);
}

std::string Cm(B::Vec3 v) {
    return fmt::format("({:.1f},{:.1f},{:.1f})", v.x * 100.0f, v.y * 100.0f, v.z * 100.0f);
}

u8* MainPlayer() {
    u8* const world = Read<u8*>(g_base + WorldChrManRva);
    u8* const chr = Plausible(world) ? Read<u8*>(world + OffsetMainPlayer) : nullptr;
    return Plausible(chr) ? chr : nullptr;
}

// W of the character (ChrCtrl+0x90), when its ChrCtrl names it as the owner.
bool ReadWorld(const u8* chr, std::array<float, 12>& rows) {
    u8* const ctrl = Read<u8*>(chr + OffsetChrCtrl);
    if (!Plausible(ctrl) || Read<const u8*>(ctrl + OffsetCtrlOwner) != chr) {
        return false;
    }
    std::memcpy(rows.data(), ctrl + OffsetCtrlWorld, sizeof(rows));
    return true;
}

void Disable(const std::string& reason) {
    if (!g_disabled.exchange(true)) {
        LOG_WARNING(Core, "VR body: DISABLED ({}); the game's own pose stays as it is", reason);
        // The presenter plays the deny pattern on both hands (body_haptics).
        B::PushBodyEvent({B::BodyEventKind::Disabled, -1});
    }
}

B::HideMode HideModeOf(B::BodyMode mode) {
    switch (mode) {
    case B::BodyMode::NoHead:
        // body_head_shadow: the head keeps its size (it casts its shadow); the renderer leaves it
        // out of the first-person colour passes instead (vk_rasterizer_vr_draws.cpp).
        return B::HeadHiddenByRenderer() ? B::HideMode::None : B::HideMode::Head;
    case B::BodyMode::ArmsOnly:
        // The renderer draws only his hands and forearms in the first-person colour passes
        // (vk_rasterizer_vr_draws.cpp, vr_hands_table.h): nothing is scaled, the shadow maps keep
        // his whole body. VR_TUNE_FILE body.arms_draw=0: the old Spine scaling (A/B tests).
        return B::DrawnArmsNow() == B::DrawnArms::Forearms ? B::HideMode::None
                                                           : B::HideMode::ArmsOnly;
    case B::BodyMode::HandsOnly: // the renderer draws only his hands; nothing is scaled
    case B::BodyMode::Full:
        break;
    }
    return B::HideMode::None;
}

B::BodyParams Params(const B::BodySettings& b) {
    B::BodyParams p{};
    p.torso_follow = b.torso_follow;
    // VR_TUNE_FILE body.torso_rel=0: the old world-anchored torso follow (A/B tests only).
    p.torso_relative = VR::Tune::Get("body.torso_rel", 1.0f) != 0.0f;
    p.torso_deadzone = b.torso_deadzone_deg * B::Deg;
    p.torso_max = b.torso_max_deg * B::Deg;
    p.torso_tau = b.torso_follow_ms * 0.001f;
    p.align = b.body_align;
    p.lean_side_max = b.body_lean_side_deg * VR::Body::Deg;
    // VR_TUNE_FILE: live A/B (tests): body.posture 0 = shift, 1 = lean; body.vdead_m.
    p.posture = VR::Tune::Get("body.posture", b.body_posture_lean ? 1.0f : 0.0f) != 0.0f
                    ? B::PostureMode::Lean
                    : B::PostureMode::Shift;
    p.vertical_deadband = VR::Tune::Get("body.vdead_m", b.body_vertical_deadband_m);
    // body.duck_lean_deg / body.shoulder_reach_deg: live A/B of the duck's lean and the shoulder's
    // reach (tests).
    p.lean_fwd_low_max = VR::Tune::Get("body.duck_lean_deg", b.body_duck_lean_deg) * B::Deg;
    p.shoulder_reach = VR::Tune::Get("body.shoulder_reach_deg", b.body_shoulder_reach_deg) * B::Deg;
    // body.natural_arms 0/1, body.pronation_deg / body.supination_deg / body.twist_max_deg: live
    // A/B of the natural arms (tests).
    p.natural_arms =
        VR::Tune::Get("body.natural_arms", b.body_natural_arms ? 1.0f : 0.0f) != 0.0f;
    p.forearm_pronation =
        VR::Tune::Get("body.pronation_deg", b.body_forearm_pronation_deg) * B::Deg;
    p.forearm_supination =
        VR::Tune::Get("body.supination_deg", b.body_forearm_supination_deg) * B::Deg;
    p.wrist_twist_max = VR::Tune::Get("body.twist_max_deg", b.body_wrist_twist_max_deg) * B::Deg;
    p.align_max = b.body_align_max_m;
    p.back = VR::Tune::Get("body.back_m", b.body_back_m);
    // body.knee_share / body.knee_max_m / body.knee_back: live A/B of the bent knees (tests;
    // body.knee_share=0 is the duck before them).
    p.knee_share = VR::Tune::Get("body.knee_share", p.knee_share);
    p.knee_max_m = VR::Tune::Get("body.knee_max_m", p.knee_max_m);
    p.knee_hips_back = VR::Tune::Get("body.knee_back", p.knee_hips_back);
    p.align_tau = b.body_align_ms * 0.001f;
    p.hide = HideModeOf(B::EffectiveBodyMode());
    return p;
}

// ---- Main-player pose copy (loop thread; the busy flag keeps it to one call at a time) ----------

struct ArmWindow {
    u32 solved{0};
    u32 reached{0};
    u32 detached{0};
    u32 failed{0};
    u32 held{0};
    u32 lost{0};
    u32 detaches{0}; // new detaches (DetachWatch; each may tick the hand)
    float max_error{0.0f};
};

// One new TimeAct entry (VR_ANIM_LOG prints its floats).
struct NewAnim {
    s32 id{-1};
    std::array<float, 3> f{};
};

enum GateSignal : u32 { GateRing, GateEvent, GateThrow, GateLadder, GateCancel, GateSignalCount };

// Solid weapons (vr.ini weapon_wall, SolidWeapons): each hand's weapon against the walls, its
// contact's feel (core/vr/weapon_wall.h Contact), the two weapons' clash, what goes to the
// presenter.
struct SolidSide {
    std::array<VR::Solid::Weapon, 2> weapon{};
    std::array<VR::WeaponWall::Contact, 2> touch{};
    VR::WeaponWall::Contact clash{};
    std::array<VR::Solid::Pose, 2> last{}; // the controller's pose for each weapon, last felt
    std::array<bool, 2> have_last{};
    s64 last_ns{0};                        // ... then
    float yaw{0.0f};                       // base_yaw last update (a snap turn carries them)
    bool have_yaw{false};
    B::Vec3 clash_side{}; // the two weapons' touch normal last update (they keep to its side)
    float clash_share{0.5f}; // right hand's share of the separation
    bool clash_met{false};
    bool passing_logged{false}; // (the pass-through log line's last state)
    // Each weapon's pose as last solved (apart from the other, or just touching): where each pair
    // of the fitted capsules lay, the side it touches from (Solid::Separate).
    std::array<VR::Solid::Pose, 2> solved{};
    std::array<bool, 2> have_solved{};
    bool active{false}; // on last update (off: let go once, then nothing runs)
    std::array<int, 2> shape_logged{-1, -1}; // (logs) 0 the hand, 1 its line, 2+ fitted capsules
    std::array<bool, 2> touch_logged{};
    int give_logs{0};         // (logs) the presses whose give was told (3 at most)
    bool give_latched{false}; // ... this contact's was
    u8 meet_logged{0};        // (logs) what the two last met as: WeaponWall::Meet + 1 (0: never)
    VR::WeaponWall::State state{};
    // hand_touch (core/vr/finger_touch.h; ApplyFingerRig reads it the same update): each hand's
    // shape against the other where it was solved (world), whether it is a bare hand, and the wall
    // its ball touches.
    struct Fingers {
        std::array<std::array<VR::Body::FingerTouch::Capsule, VR::Solid::MaxMore + 1>, 2> caps{};
        std::array<int, 2> cap_count{};
        std::array<bool, 2> bare{};
        std::array<bool, 2> walled{};
        std::array<bool, 2> through{}; // not reached yet (a crevice): no walls looked for
        std::array<VR::Body::FingerTouch::Wall, 2> wall{};
        bool fresh_motion{};
        // The two are passing through each other (Solid::Separate past CrossM) and one is a bare
        // hand: its fingers go through with it, nothing of them solid, until it is out again.
        bool passing{};
        s64 ns{0};
    } fingers{};
};

// Blade sounds (vr.ini blade_sounds, BladeSounds): the two weapons meeting, whether they are solid
// or pass through each other.
struct BladeSide {
    VR::BladeSound::Director director{};
    std::array<VR::Solid::Pose, 2> last{}; // each hand's weapon pose, last heard
    bool have_last{false};
    s64 last_ns{0};
    float yaw{0.0f};
    bool have_yaw{false};
    B::Vec3 side{}; // from the left line toward the right one, last update
    bool have_side{false};
    // weapon_wall on: the solid clash of this update (SolidWeapons), heard in its place.
    bool solid_fresh{false};
    VR::BladeSound::Sample solid{};
    B::Vec3 solid_point{};
    u32 played{0};
    float grind_pan{0.0f}; // the grind's place (core/vr/grind_audio.h), last heard
};

struct PoseSide {
    int arm_style{-1}; // An empty left slot can still be holding a transformed weapon.
    B::Vec3 two_hand_handle{}; // the held weapon's round handle in R_Weapon's frame (0: none known)
    s64 watch_tip_since{};
    int lever_held{-1}; // The lever owns this palm, including on the outgoing pose.
    VR::GrabCamera::ThrowPlacementController throw_controller{};
    VR::GrabCamera::ThrowPlacement throw_placement{};
    const u8* throw_player{};
    VR::GrabCamera::Sample grab_eye{};
    bool throw_seen{false}; // an outgoing freehand throw was published (its camera holds)
    s32 throw_clip{-1};     // ... the throw's clip (the gate's owner while the throw holds)
    bool throw_over{false}; // another clip took over this throw: the camera lets go
    bool first_logged{false};
    const u8* checked_skeleton{nullptr};
    bool skeleton_wait_logged{false};
    bool map_checked{false};
    // The inputs of this fresh frame. `anchor.eye_rel` is the eye this frame is rendered from
    // (NextEyeRel: a pair-locked second eye stays where its first eye was).
    B::Anchor anchor{};
    B::ChrFrame frame{};
    B::HandsSample used{}; // the hand sample the arms use (reused for a pair's second eye)
    bool have_used{false};
    bool reused{false};
    s64 anchor_age_ns{-1};
    s64 hands_age_ns{-1};
    const char* inactive{"no frame yet"}; // why the body is not driven (nullptr = driven)
    // `inactive` is a change of the view (no first-person anchor, cinematic flat, the virtual
    // screen): everything resets at once. Otherwise (an anchor over 1 s old, W not a rotation, a
    // non-finite anchor) the weights ease out with the last inputs.
    bool view_off{true};
    // Stereo pairs (core/vr/body_frame.h EyeTracker, fed every pose copy): the eye of this frame,
    // the predicted W drift and a second eye's pair lock decision (published for the camera).
    B::EyeTracker eyes{};
    B::EyeSource eye_source{B::EyeSource::Anchor};
    B::Vec3 drift{};
    // The last driven frame's inputs, kept while the body eases out.
    bool have_inputs{false};
    B::Vec3 last_eye_m{};
    float stair_dy{0.0f};   // the camera's smoothing of his root's height his upper body rides
    B::Vec3 last_ahead_m{}; // the camera's lead over the hunter's eyes (fp_ahead_m), model space
    float last_head_yaw{0.0f};
    float last_view_pitch{0.0f};
    float last_chr_yaw{0.0f}; // W's heading at the last pose copy with a valid W
    // The body (core/vr/body_solver.h) on a host copy of the game's locals, and who owns the arms
    // (core/vr/anim_classes.h).
    std::array<B::QsTransform, C::BoneCount> locals{};
    B::BodySolver solver{};
    B::BodyOutput out{};
    bool solved{false}; // `out` is this frame's
    B::AnimGate gate{};
    B::GateOut gate_out{};
    s64 kos_ritual_start_ns{0};
    s64 kos_ritual_sample_ns{0};
    bool roomscale_idle{false};
    const char* roomscale_idle_why{""}; // why not (the room-scale walk's log)
    std::array<B::HandHold, 2> hold{};
    u32 hold_space{0}; // the tracking space `hold` is in (HandsSample::space_serial)
    std::array<B::HandUse, 2> use{B::HandUse::Lost, B::HandUse::Lost};
    std::array<B::ModelTarget, 2> target{}; // each arm's last target (kept while it blends out)
    SolidSide solid{};                      // weapon_wall: the weapons against the walls
    BladeSide blade{};                      // blade_sounds: the two weapons meeting
    std::array<bool, 2> have_target{};
    std::array<B::BlendWeight, 2> arm_w{};
    std::array<float, 2> arm_weight{};
    // hand_touch: each bare hand's fingers on what they meet, between updates (finger_touch.h Hug:
    // where each was drawn, the side it met its thing on, whether it is part of the hand's solid
    // shape; SolidWeapons reads it the next update for that shape).
    std::array<VR::Body::FingerTouch::Hug, 2> finger_hug{};
    std::array<bool, 2> finger_solid_logged{};
    s64 finger_touch_ns{0};
    // ... as drawn for the pair's first eye, for its second (the same hand sample: one hand).
    std::array<VR::Body::Grip::Shape, 2> finger_touch_shape{};
    std::array<bool, 2> finger_touch_drawn{};
    std::array<bool, 2> finger_touch_logged{};
    // ... and what the hand feels of it (SolidWeapons sends it with the next update's WeaponWall
    // state): the fingers' landings, and the hand's speed while they trail along a wall.
    std::array<VR::Body::FingerTouch::Feedback, 2> finger_feel{};
    std::array<bool, 2> finger_feel_logged{};
    // corpse_hands: how much each drawn hand sits on the corpse it holds (eased 0..1), and when.
    std::array<float, 2> corpse_grip_w{};
    std::array<B::Vec3, 2> corpse_palm{}; // model space, kept while it eases off
    s64 corpse_grip_ns{0};
    B::BlendWeight body_w{};
    float body_weight{0.0f};
    s64 last_solve_ns{0};
    // The game's pose: our edits written and not overwritten by a fresh copy since, where (the
    // character, its pose node and local array: RestoreGame writes only into that pose), and the
    // game's own locals of those bones (RestoreGame).
    bool edits_in_pose{false};
    const u8* edits_chr{nullptr};
    const u8* edits_pose{nullptr};
    const B::HkQsTransform* edits_local{nullptr};
    std::bitset<C::BoneCount> edited{};
    std::array<B::HkQsTransform, C::BoneCount> animated{};
    std::array<B::HkQsTransform, C::BoneCount> written_locals{};
    u32 held_refreshes{};
    s64 last_pose_call_ns{}, max_pose_gap_ns{};
    bool first_write_logged{false};
    // The held item's grip (core/vr/hand_grip.h): its kind and how far the fingers are closed.
    s32 grip_goods{-1};
    u8 grip_kind{0};
    float grip_weight{0.0f};
    float call_beyond_squeeze{0.0f};
    s64 grip_log_ns{0}; // VR_GRIP_LOG
    u64 writes{0};
    s64 last_fail_log_ns{0};
    // The right hand's weapon (read with PlayerIns vt+0x388's layout) and its grip (vr.ini
    // weapon_grip_*: fetched again when the weapon or the saved grips change).
    s32 weapon_id{-2}; // -2 = not read yet, -1 = unknown
    s32 weapon_slot{-1};
    s32 weapon_family{-1};
    s32 left_weapon_id{-2};
    s32 left_weapon_slot{-1};
    std::int16_t gun_mount{-1}; // off-hand gun attachment, or -1 for any other item
    VR::Gun::AlignmentCache gun_calibration{};
    VR::Gun::GunAngles gun_alignment{};
    VR::Gun::GunPose gun_angle{};
    VR::Gun::LeftGripCache left_grip{};
    u32 grip_generation{0};
    bool grip_fetched{false};
    B::GripTrim grip{};
    bool grip_custom{false};
    // Hands off the controller (the haptic tick; the ghost hand on the presenter).
    std::array<B::DetachWatch, 2> detach{};
    // The time budget (always on) and its 60 s summary line.
    B::BudgetGuard budget{};
    s64 perf_start{0};
    u64 perf_calls{0};
    s64 perf_sum_ns{0};
    s64 perf_max_ns{0};
    u64 perf_over{0}; // single calls over the budget
    u64 perf_writes{0};
    u64 perf_detaches{0};
    u32 status_seq{0};
    // TimeAct ring tracking (the entries pushed since the last fresh copy).
    const u8* ring_module{nullptr};
    s32 ring_write{-1};
    std::array<NewAnim, B::MaxNewIds> new_anims{};
    u32 new_count{0};
    u32 guard_serial{0}; // guard reactions seen (BodyStatus::guard_serial) ...
    s32 guard_clip{-1};  // ... and the newest one's clip
    std::array<bool, GateSignalCount> gate_warned{};
    // VR_ANIM_LOG: the cancel windows' last values (a line on every change).
    u64 last_allow{~u64{0}};
    bool last_move{false};
    std::array<s32, 64> seen_unknown{}; // ids of unknown or unverified classes logged once
    u32 seen_unknown_count{0};
    bool seen_unknown_full{false}; // the one "table full" line was logged
    // VR_BODY_LOG window.
    s64 window_start{0};
    u32 calls{0};
    u32 fresh{0};
    u32 stale{0};
    u32 active{0};
    u32 easing{0};
    u32 reuses{0};
    u32 eye_locked{0};
    u32 eye_pair{0};
    u32 glitches{0};
    u32 drawn_heading{0}; // pose copies placed in W turned to his physics heading (as drawn)
    u32 window_writes{0};
    u32 failures{0};
    const char* fail_why{""};
    const char* stale_why{""};
    float torso_max{0.0f};
    float shift_max{0.0f};
    float residual_max{0.0f};
    s64 time_sum_ns{0};
    s64 time_max_ns{0};
    std::array<ArmWindow, 2> arm{};
    u32 marks_seen{0};
    s64 detail_until_ns{0};
    // VR_BODY_POSTURE_LOG (scratch off the guest thread's stack).
    std::array<B::QsTransform, C::BoneCount> posture_model{};
    B::Posture posture_anim{};
    u64 posture_frames{0};
    // Your height's eye offset (model units) last logged (NaN: the first solve logs it), the body's
    // offset logged with it and when (As the player your head above the origin moves the body's).
    float logged_game_eye{std::numeric_limits<float>::quiet_NaN()};
    float logged_body_eye{std::numeric_limits<float>::quiet_NaN()};
    s64 logged_body_ns{0};
    std::array<B::QsTransform, C::BoneCount> standing_pose{};
    const u8* standing_player{};
    bool levelup_pose{};
    s32 posture_anim_id{-1}; // the newest animation id the ring gave
    B::Vec3 posture_last_t{};
    s64 posture_last_ns{0};
    // VR_BODY_RECORD (the frame is kept here, off the guest thread's stack).
    std::FILE* record{nullptr};
    bool record_failed{false};
    u64 record_bytes{0};
    u32 record_unflushed{0};
    B::RecordFrame record_frame{};
};

PoseSide& Pose() {
    static PoseSide side;
    return side;
}

// What the render-camera hook needs from this frame's pose copy (W-drift, FK and target checks).
// The copy and the hook run on the loop thread in that order; the mutex keeps a pose copy on
// another thread (the single-character update path) safe.
struct Snapshot {
    s64 ns{0};
    const u8* chr{nullptr};
    std::array<float, 12> w{};
    std::array<B::HkQsTransform, C::BoneCount> locals{}; // the game's locals after the copy (and
                                                         // after the body's write)
    bool wrote{false};
    std::array<float, 2> arm_weight{};
    std::array<bool, 2> arm_solved{};
    std::array<B::ModelTarget, 2> target{};
    s32 right_family{-1}; // the hands' weapon families (core/vr/bb_weapons.h)
    s32 left_family{-1};
};
std::mutex g_snapshot_mutex;
Snapshot g_snapshot{};

// The main player's pose node, structurally checked (not whether it is fresh), or nullptr and why.
u8* PoseNode(const u8* chr, const char*& why) {
    u8* const mods = Read<u8*>(chr + OffsetChrModules);
    u8* const mod = Plausible(mods) ? Read<u8*>(mods + OffsetBehaviorModule) : nullptr;
    if (!Plausible(mod)) {
        why = "no behaviour module";
        return nullptr;
    }
    u8* const node = Read<u8*>(mod + OffsetModNode);
    if (!Plausible(node)) {
        why = "no pose node";
        return nullptr;
    }
    u8* const pose = node + OffsetNodePose;
    if (Read<s32>(pose + OffsetPoseLocalSize) != C::BoneCount ||
        !Plausible(Read<u8*>(pose + OffsetPoseLocal), 16)) {
        why = "local array";
        return nullptr;
    }
    return pose;
}

// The pose node the original just copied into, or nullptr and the reason it did not: the guard of
// 0x18BE020 and 0x1DF0C60, then the state setPoseLocalSpace leaves (model out of sync, local in
// sync, bone flags 2) and the 108-bone arrays.
u8* FreshPose(const u8* chr, const char*& why) {
    u8* const mods = Read<u8*>(chr + OffsetChrModules);
    u8* const mod = Plausible(mods) ? Read<u8*>(mods + OffsetBehaviorModule) : nullptr;
    if (!Plausible(mod)) {
        why = "no behaviour module";
        return nullptr;
    }
    u8* const wrapper = Read<u8*>(mod + OffsetModWrapper);
    if (Read<u8>(mod + OffsetModActive) == 0 || !Plausible(wrapper) ||
        Read<u64>(wrapper + OffsetWrapperGraph) == 0) {
        why = "module idle";
        return nullptr;
    }
    u8* const pose = PoseNode(chr, why);
    if (pose == nullptr) {
        return nullptr;
    }
    if (Read<u16>(pose + OffsetPoseSync) != SyncLocalOnly) {
        why = "sync state";
        return nullptr;
    }
    u8* const flags = Read<u8*>(pose + OffsetPoseFlags);
    if (Read<s32>(pose + OffsetPoseFlagsSize) != C::BoneCount || !Plausible(flags, 4) ||
        Read<u32>(flags) != BoneFlagCopied ||
        Read<u32>(flags + 4 * C::R_UpperArm) != BoneFlagCopied ||
        Read<u32>(flags + 4 * (C::BoneCount - 1)) != BoneFlagCopied) {
        why = "bone flags";
        return nullptr;
    }
    return pose;
}

// The skeleton behind the pose must be c0000's (count, parents, names); checked whenever its
// pointer changes. A mismatch turns the body off.
bool ValidateSkeleton(PoseSide& s, const u8* pose) {
    const u8* const skeleton = Read<u8*>(pose + OffsetPoseSkeleton);
    if (skeleton != nullptr && skeleton == s.checked_skeleton) {
        return true;
    }
    std::string reason;
    if (!Plausible(skeleton)) {
        reason = "no skeleton";
    } else if (const u32 count = Read<u32>(skeleton + OffsetSkelCount); count != C::BoneCount) {
        reason = fmt::format("{} bones (expected {})", count, C::BoneCount);
    } else {
        const u8* const parents = Read<u8*>(skeleton + OffsetSkelParents);
        const u8* const bones = Read<u8*>(skeleton + OffsetSkelBones);
        if (!Plausible(parents, 2) || !Plausible(bones)) {
            reason = "no parent or bone array";
        }
        for (int i = 0; i < C::BoneCount && reason.empty(); ++i) {
            const s16 parent = Read<s16>(parents + 2 * i);
            if (parent != C::Parents[static_cast<size_t>(i)]) {
                reason = fmt::format("bone {} parent {} (expected {})", i, parent,
                                     C::Parents[static_cast<size_t>(i)]);
                break;
            }
            const auto* name = reinterpret_cast<const char*>(Read<u64>(bones + 16 * i) & ~u64{1});
            const std::string_view expected = C::BoneNames[static_cast<size_t>(i)];
            if (!Plausible(reinterpret_cast<const u8*>(name), 1) ||
                std::strncmp(name, expected.data(), expected.size()) != 0 ||
                name[expected.size()] != '\0') {
                reason = fmt::format("bone {} name differs (expected {})", i, expected);
            }
        }
    }
    if (!reason.empty()) {
        Disable(fmt::format("skeleton check: {}", reason));
        return false;
    }
    // The skeleton's numbers (reference pose, dummies, lengths), read from the game once
    // (core/vr/bloodborne_skeleton.cpp; usually already done by the render-camera tick).
    if (!EnsureSkeleton(skeleton)) {
        if (const char* failure = SkeletonFailure(); *failure != '\0') {
            Disable(fmt::format("skeleton: {}", failure));
        } else if (!s.skeleton_wait_logged) {
            s.skeleton_wait_logged = true;
            LOG_INFO(Core, "VR body: waiting for the skeleton's reference pose to be readable");
        }
        return false;
    }
    s.checked_skeleton = skeleton;
    LOG_INFO(Core, "VR body: skeleton ok at {} ({} bones; parents and names match c0000)",
             fmt::ptr(skeleton), C::BoneCount);
    return true;
}

// Log mode: ChrCtrl+0x1B8 maps FLVER bones to Havok bones; it must be the inverse of the
// skeleton's havok_to_flver (c0000.flver's bones by name; e.g. FLVER 41 -> R_UpperArm 80). Logged
// only.
void CheckBoneMap(const u8* chr) {
    const C::Skeleton* const sk = C::Active();
    if (sk == nullptr) {
        return;
    }
    u8* const ctrl = Read<u8*>(chr + OffsetChrCtrl);
    u8* const map = Plausible(ctrl) ? Read<u8*>(ctrl + OffsetCtrlBoneMap) : nullptr;
    u8* const havok = Plausible(map) ? Read<u8*>(map + 8) : nullptr;
    if (!Plausible(havok, 2)) {
        LOG_WARNING(Core, "VR body: bone map ChrCtrl+0x1B8 not readable (ChrCtrl {}, map {})",
                    fmt::ptr(ctrl), fmt::ptr(map));
        return;
    }
    const u32 count = Read<u32>(map);
    u32 mismatches = 0;
    std::string first;
    for (int i = 0; i < C::BoneCount; ++i) {
        const s32 flver = sk->havok_to_flver[static_cast<size_t>(i)];
        const s16 found = flver >= 0 && static_cast<u32>(flver) < count
                              ? Read<s16>(havok + 2 * flver)
                              : static_cast<s16>(-2);
        if (found != i) {
            ++mismatches;
            if (first.empty()) {
                first = fmt::format(", first: FLVER {} -> {} (expected {})", flver, found, i);
            }
        }
    }
    std::string arms;
    for (const int bone : {C::R_UpperArm, C::R_Forearm, C::R_Hand, C::R_Weapon, C::L_UpperArm,
                           C::L_Forearm, C::L_Hand, C::L_Weapon}) {
        const s32 flver = sk->havok_to_flver[static_cast<size_t>(bone)];
        arms += fmt::format(" {}->{}", flver,
                            static_cast<u32>(flver) < count ? Read<s16>(havok + 2 * flver) : -2);
    }
    LOG_INFO(Core, "VR body: bone map {} (FLVER bones {}, {} of {} differ{}) arms{}",
             mismatches == 0 ? "ok" : "MISMATCH", count, mismatches, C::BoneCount, first, arms);
}

// ---- The weapon in hand ----------------------------------------------------------------------

// A hand's equipped weapon (EquipParamWeapon id), read the way PlayerIns vt+0x388 does; -1 when
// it cannot be read (the function did not match at install, or an implausible slot).
s32 ReadWeaponId(const u8* chr, bool right, s32* selected_slot = nullptr) {
    if (selected_slot != nullptr) {
        *selected_slot = -1;
    }
    if (!g_weapon_ok) {
        return -1;
    }
    u8* const equip = Read<u8*>(chr + OffsetChrEquip);
    if (!Plausible(equip)) {
        return -1;
    }
    const s32 active = Read<s32>(equip + (right ? OffsetEquipRightSlot : OffsetEquipLeftSlot));
    if (active < 0 || active > 2) {
        return -1;
    }
    if (selected_slot != nullptr) {
        *selected_slot = active;
    }
    return Read<s32>(equip + OffsetEquipIds + 4 * (active * 2 + (right ? 1 : 0)));
}

std::string WeaponText(s32 id) {
    if (id < 0) {
        return "unknown";
    }
    const s32 family = B::Weapons::FamilyOf(id);
    const auto* f = B::Weapons::FindFamily(family);
    return f != nullptr ? fmt::format("{} ({}, {})", id, f->name, B::Weapons::HoldName(f->hold))
                        : fmt::format("{} (family {})", id, family);
}

// Log mode only [U]: how the right weapon's four parts are attached (`dmy300`: to that body
// dummy, the in-hand part is on 300 or 320-326; `-`: no part object).
std::string RightParts(const u8* chr) {
    u8* const parts = Read<u8*>(chr + OffsetChrAsm);
    if (!Plausible(parts)) {
        return " parts ?";
    }
    std::string text = " parts";
    for (s32 i = 0; i < 4; ++i) {
        u8* const part = Read<u8*>(parts + OffsetAsmParts + 8 * (RightPartSlot + i));
        if (!Plausible(part) || Read<u8*>(part) != g_base + WeaponPartVtableRva) {
            text += fmt::format(" {}:-", i);
            continue;
        }
        const s32 mode = Read<s32>(part + OffsetPartMode);
        text += mode == 2 ? fmt::format(" {}:dmy{}", i, Read<s32>(part + OffsetPartDummy))
                          : fmt::format(" {}:mode{}", i, mode);
    }
    return text;
}

// The hands' weapons and the right hand's grip: fetched again (and logged) when a weapon or the
// saved grips change. The left hand keeps the global weapon_grip_* trims.
void UpdateWeapon(PoseSide& s, const u8* chr) {
    const s32 id = ReadWeaponId(chr, true, &s.weapon_slot);
    const s32 left = ReadWeaponId(chr, false, &s.left_weapon_slot);
    const u32 generation = B::WeaponGripGeneration();
    if (id == s.weapon_id && left == s.left_weapon_id && s.grip_fetched &&
        generation == s.grip_generation) {
        return;
    }
    s.weapon_id = id;
    s.left_weapon_id = left;
    const auto* left_family = B::Weapons::FindFamily(B::Weapons::FamilyOf(left));
    const std::int16_t mount = left_family && left_family->hold == B::Weapons::Hold::Gun
                                   ? left_family->dmy_left : -1;
    if (s.gun_mount != mount) {
        s.gun_mount = mount;
        s.gun_alignment = {}; // no stale hidden-gun correction if tracking is lost during a swap
    }
    if (mount < 0) {
        s.gun_angle = {}; // even if tracking is lost and no new hand target is computed
    }
    s.weapon_family = B::Weapons::FamilyOf(id);
    s.grip_custom = false;
    s.grip = s.weapon_family >= 0 ? B::WeaponGrip(s.weapon_family, &s.grip_custom)
                                  : B::DefaultWeaponGrip();
    s.grip_generation = generation;
    s.grip_fetched = true;
    const B::GripTrim& g = s.grip;
    LOG_INFO(Core,
             "VR arm: weapon R {} L {} | right grip pitch {:.1f} yaw {:.1f} roll {:.1f} deg offset "
             "({:.1f},{:.1f},{:.1f}) cm from {}{}",
             WeaponText(id), WeaponText(left), g.pitch_deg, g.yaw_deg, g.roll_deg,
             g.offset_m[0] * 100.0f, g.offset_m[1] * 100.0f, g.offset_m[2] * 100.0f,
             s.grip_custom ? B::WeaponGripKey(s.weapon_family)
                           : std::string{"weapon_grip_pitch_deg/_yaw_deg/_roll_deg"},
             LogLevel() > 0 ? RightParts(chr) : std::string{});
}

// The anchor and the hands of this fresh frame, and whether the body is driven at all.
void Gather(PoseSide& s, s64 now, bool native_throw) {
    const auto& settings = B::GetBodySettings();
    B::Anchor anchor{};
    const bool have_anchor = B::LatestAnchor(anchor) && anchor.valid;
    // The pose sees paired positioning before the camera announces its first
    // hold. Prime the world lock from the preceding rendered frame immediately.
    VR::Combat::VisceralHold receipt{};
    const bool receipt_fresh = VR::Combat::VisceralHoldChannel().Load(receipt) &&
        now >= receipt.ns && now - receipt.ns <= 250'000'000;
    if (have_anchor && native_throw && VR::GetSettings().dodge_camera &&
        (!receipt_fresh || ((receipt.camera_valid ? receipt.camera_active : receipt.active) &&
                            !receipt.camera_cancelled)) &&
        now >= anchor.steady_ns && now - anchor.steady_ns <= 150'000'000)
        anchor.rig_held = true;
    s.anchor_age_ns = have_anchor ? now - anchor.steady_ns : -1;
    // Stereo pairs: the eye this frame is rendered from (core/vr/body_frame.h NextEyeRel). A
    // pair-locked second eye is the first eye's world position against W at the camera: W now plus
    // its move between the last pose copy and the camera after it (zero when W is final here). A
    // second eye's lock is decided here, once: the comfort camera follows this decision.
    const B::EyePlacement eye = s.eyes.Place(have_anchor ? &anchor : nullptr, s.frame, now);
    s.anchor = anchor;
    B::Vec3 turn_eye{}; // the eye's swing round the turn (added to eye_rel below)
    if (have_anchor) {
        // The heading this frame's camera will have: the turn queued since its last update is
        // claimed for it (VR::ClaimTurnForArms; a pair's second eye keeps the first's).
        const float turn = VR::ClaimTurnForArms(!B::ReuseHands(anchor));
        s.anchor.base_yaw = std::remainder(anchor.base_yaw + turn, 2.0f * 3.14159265f);
        if (turn != 0.0f) {
            // The eye swings round with the view: your head's offset from the 6DoF origin and the
            // first-person lead turn with it (MockXR 2026-10-18: a 30 deg snap left the hands 52
            // mm off for that frame, then they snapped back).
            const float c = std::cos(turn), sn = std::sin(turn);
            const B::Vec3 h = anchor.head_offset;
            s.anchor.head_offset = {c * h.x + sn * h.z, h.y, -sn * h.x + c * h.z};
            turn_eye = s.anchor.head_offset - h;
        }
    }
    s.eye_source = eye.source;
    s.drift = eye.drift;
    if (have_anchor) {
        s.anchor.eye_rel = eye.eye_rel + turn_eye;
        // Height: the camera's own next step, not the character root's (stairs). The anchor
        // keeps the eye's offset over the root, so the hands followed every step of the root
        // while the comfort camera smooths them away: the weapons jittered up and down against
        // the view (the tester's 2026-11-04 report). The comfort filter, stepped once more on a
        // copy, says where the eye goes next (bloodborne_motion.cpp ComfortNextDeltaY); x and z
        // stay the rigid follow. Only an unpaired anchor (a pair lock carries its own eye), and
        // only with a fresh comfort tick of that render tick.
        if (eye.source == B::EyeSource::Anchor && s.frame.valid) {
            // W at the frame's camera: now plus its move after this pose copy (eye.drift).
            const B::Vec3 at_camera = s.frame.t + eye.drift;
            const VR::Vec3 root_move{at_camera.x - anchor.chr_t.x, at_camera.y - anchor.chr_t.y,
                                     at_camera.z - anchor.chr_t.z};
            if (float dy = 0.0f; ComfortNextDeltaY(anchor.steady_ns, root_move, dy)) {
                s.anchor.eye_rel.y = anchor.eye_world.y + dy - at_camera.y + turn_eye.y;
                // ... and its smoothing of the root's height with it (camera_dip: the camera's
                // base moves by dy, the root's eye by the root's move), for this frame's camera.
                s.anchor.camera_dip = anchor.camera_dip + dy - root_move.y;
            }
        }
        s.anchor.rig_offset = eye.rig_offset;
        float phys_yaw = 99.0f;
        if (Common::SyncLog::On()) {
            PhysicsYawNow(phys_yaw);
        }
        Common::SyncLog::Line("arms rec=%llu t=(%.4f %.4f %.4f) yaw=%.5f eye_rel=(%.4f %.4f %.4f) "
                              "drift=(%.4f %.4f %.4f) base_yaw=%.5f scale=%.4f src=%d phys=%.5f",
                              static_cast<unsigned long long>(anchor.record), s.frame.t.x,
                              s.frame.t.y, s.frame.t.z, B::ChrYaw(s.frame), s.anchor.eye_rel.x,
                              s.anchor.eye_rel.y, s.anchor.eye_rel.z, eye.drift.x, eye.drift.y,
                              eye.drift.z, s.anchor.base_yaw, anchor.world_scale,
                              static_cast<int>(eye.source), phys_yaw);
        s.eye_locked += s.eye_source == B::EyeSource::Locked ? 1 : 0;
        s.eye_pair += s.eye_source == B::EyeSource::PairFirst ? 1 : 0;
    }
    if (eye.decided) {
        B::PublishPairLock(eye.lock);
    }
    B::HandsSample latest{};
    const bool have_hands = B::LatestHands(latest);
    // Arm pair sync: the second eye of a stereo pair takes the first eye's hand sample (while it
    // is fresh: after a hitch the pair is broken anyway).
    s.reused = settings.arm_pair_sync && s.have_used && have_anchor && B::ReuseHands(anchor) &&
               now - s.used.steady_ns <= HandsMaxAgeNs;
    if (s.reused) {
        ++s.reuses;
    } else if (have_hands) {
        s.used = latest;
        s.have_used = true;
    }
    s.hands_age_ns = s.have_used ? now - s.used.steady_ns : -1;
    Common::SyncLog::Line("pose seq=%llu hands_t=%lld anchor_rec=%llu reused=%d yaw=%.5f",
                          static_cast<unsigned long long>(s.used.seq),
                          static_cast<long long>(s.used.xr_time),
                          static_cast<unsigned long long>(anchor.record), s.reused ? 1 : 0,
                          s.anchor.base_yaw);

    const char* inactive = nullptr;
    bool view_off = true;
    if (!have_anchor) {
        inactive = "no anchor (not the first-person follow camera)";
    } else if (VR::CinematicFlat()) {
        inactive = "cinematic flat";
    } else if (VR::GetDisplayMode() != VR::DisplayMode::Auto) {
        inactive = "virtual screen";
    } else {
        view_off = false;
        if (s.anchor_age_ns > AnchorMaxAgeNs) {
            inactive = "anchor older than 1 s";
        } else if (!s.frame.valid) {
            inactive = "W is not a rotation";
        } else if (!B::IsFinite(s.anchor.eye_rel) || !std::isfinite(anchor.view_yaw)) {
            inactive = "anchor not finite";
        }
    }
    s.inactive = inactive;
    s.view_off = inactive != nullptr && view_off;
    if (inactive == nullptr) {
        ++s.active;
    }
}

// The first-person view is on now: a first-person anchor, not cinematic flat, not the virtual
// screen (the stale-copy path: no fresh inputs were gathered).
bool FirstPersonNow() {
    B::Anchor anchor{};
    return B::LatestAnchor(anchor) && anchor.valid && !VR::CinematicFlat() &&
           VR::GetDisplayMode() == VR::DisplayMode::Auto;
}

// The body is driven now (the stale-copy path).
bool DrivenNow(s64 now) {
    B::Anchor anchor{};
    return FirstPersonNow() && B::LatestAnchor(anchor) && now - anchor.steady_ns <= AnchorMaxAgeNs;
}

// ---- Animation gate (read at the pose copy: after this frame's behaviour step) -----------------

void WarnGate(PoseSide& s, GateSignal signal, const std::string& what) {
    if (!s.gate_warned[signal]) {
        s.gate_warned[signal] = true;
        LOG_WARNING(Core, "VR body: {}; that animation gate signal is off while it differs", what);
    }
}

// The TimeAct ring's entries pushed since the last fresh copy (the write index advanced). A new
// module (a new character object) starts over: its current entries are not new.
bool ReadRing(PoseSide& s, const u8* mods, B::GateSignals& g) {
    u8* const ta = Read<u8*>(mods + L::OffsetTimeActModule);
    if (!Plausible(ta)) {
        return false;
    }
    if (Read<u8*>(ta) != g_base + L::TimeActVtableRva) {
        WarnGate(s, GateRing,
                 fmt::format("TimeAct module {} has vtable {} (expected +{:#x})", fmt::ptr(ta),
                             Rva(Read<u8*>(ta)), L::TimeActVtableRva));
        return false;
    }
    const s32 write = Read<s32>(ta + L::OffsetTimeActWrite);
    if (write < 0 || write >= L::TimeActRingSize) {
        return false;
    }
    if (ta != s.ring_module || s.ring_write < 0) {
        s.ring_module = ta;
        s.ring_write = write;
        return true;
    }
    const s32 count = (write - s.ring_write + L::TimeActRingSize) % L::TimeActRingSize;
    for (s32 k = 0; k < count; ++k) {
        const s32 index = (s.ring_write + k) % L::TimeActRingSize;
        const u8* const entry = ta + L::OffsetTimeActRing + index * L::TimeActEntrySize;
        NewAnim& anim = s.new_anims[s.new_count];
        anim.id = Read<s32>(entry);
        anim.f = {Read<float>(entry + 4), Read<float>(entry + 8), Read<float>(entry + 12)};
        g.new_ids[g.new_count] = anim.id;
        g.new_from[g.new_count++] = anim.f[0];
        ++s.new_count;
    }
    s.ring_write = write;
    return true;
}

// The hard gates and the ring. Every module is checked (vtable, owner) before it is read; a
// mismatch turns that signal off while it lasts (logged once).
B::GateSignals ReadGate(PoseSide& s, const u8* chr) {
    B::GateSignals g{};
    g.visceral_recovery = VisceralPullRecoverArms(chr);
    g.visceral_freehand = VisceralPullFreehand();
    g.anim_gate = B::GetBodySettings().arm_anim_gate;
    g.keep_hit = B::GetBodySettings().arm_keep_on_hit;
    g.keep_dodge = B::GetBodySettings().arm_keep_on_dodge;
    // The Bowblade's bow clips (core/vr/bow.h): only while the bow is up, as the presenter sees it
    // (the melee update published its bow form and hand).
    {
        VR::Combat::MeleeStatus ms{};
        g.keep_bow = VR::Bow::GetBowSettings().enabled && VR::Combat::LatestMeleeStatus(ms) &&
                     ms.bow_hand >= 0 && B::SteadyNowNs() - ms.ns < 300'000'000;
    }
    // A shield held up (vr.ini shield_raise, core/vr/trick_weapons.h): a blow on it leaves the arms
    // where you hold them.
    g.keep_guard = VR::Tricks::GetTrickSettings().shield_raise &&
                   VR::Tricks::IsShieldFamily(B::Weapons::FamilyOf(s.left_weapon_id));
    // The game's transform animations (hand_transform): your hands did it, they stay yours.
    g.keep_transform = VR::Tricks::GetTrickSettings().hand_transform;
    // VR_TUNE_FILE body.keep_torso=0 (A/B tests): a kept clip's torso plays the game's animation.
    g.keep_torso = VR::Tune::Get("body.keep_torso", 1.0f) != 0.0f;
    g.dodge_attack = VR::GetSettings().dodge_attack;
    g.hit_shoot = VR::GetSettings().hit_shoot;
    {
        const auto& vs = VR::GetSettings(); // the grab's arms come back with the cinematic's VR
        g.throw_release = vs.cinematic_release;
        g.throw_release_ns =
            static_cast<std::int64_t>(std::max(vs.cinematic_exit_ms, 0.0f) * 1'000'000.0f);
    }
    s.new_count = 0;
    u8* const mods = Read<u8*>(chr + L::OffsetChrModules);
    if (!Plausible(mods)) {
        return g;
    }
    const auto module = [mods](u32 offset) -> u8* {
        u8* const pointer = Read<u8*>(mods + offset);
        return Plausible(pointer) ? pointer : nullptr;
    };
    if (g_gate_ring) {
        g.ring_valid = ReadRing(s, mods, g);
        // A blow on the shield: a guard reaction's start (the ring has a playing clip's later
        // steps too: their clip time before the step is past 0).
        for (u32 i = 0; i < g.new_count; ++i) {
            if (B::ClassifyAnim(g.new_ids[i]) == B::AnimClass::GuardReaction &&
                !(g.new_from[i] > 0.0f)) {
                ++s.guard_serial;
                s.guard_clip = g.new_ids[i];
            }
        }
    }
    if (g_gate_event) {
        u8* const flags = module(L::OffsetActionFlagModule);
        u8* const behavior = module(L::OffsetBehaviorModule);
        if (flags != nullptr && Read<u8*>(flags) != g_base + L::ActionFlagVtableRva) {
            WarnGate(s, GateEvent,
                     fmt::format("action-flag module {} has vtable {} (expected +{:#x})",
                                 fmt::ptr(flags), Rva(Read<u8*>(flags)), L::ActionFlagVtableRva));
        } else if (flags != nullptr && behavior != nullptr &&
                   Read<u8>(behavior + L::OffsetBehaviorReady) != 0) {
            g.event_valid = true;
            g.event = (Read<u8>(flags + L::OffsetActionFlags) & L::FlagEventAnim) != 0;
        }
    }
    if (g_gate_throw) {
        if (u8* const throws = module(L::OffsetThrowModule); throws != nullptr) {
            if (Read<u8*>(throws) != g_base + L::ThrowVtableRva ||
                Read<const u8*>(throws + L::OffsetOwner) != chr) {
                WarnGate(s, GateThrow,
                         fmt::format("throw module {} vtable {} (expected +{:#x}) owner {}",
                                     fmt::ptr(throws), Rva(Read<u8*>(throws)), L::ThrowVtableRva,
                                     fmt::ptr(Read<u8*>(throws + L::OffsetOwner))));
            } else {
                u8* const node = Read<u8*>(throws + L::OffsetThrowNode);
                g.throw_valid = true;
                g.throw_state = Plausible(node) && Read<const u8*>(node + L::OffsetOwner) == chr
                                    ? Read<u8>(node + L::OffsetThrowState)
                                    : u8{0};
            }
        }
    }
    if (g_gate_ladder) {
        u8* const ctrl = Read<u8*>(chr + L::OffsetChrCtrl);
        u8* const state = Plausible(ctrl) ? Read<u8*>(ctrl + L::OffsetActionState) : nullptr;
        if (Plausible(state)) {
            if (Read<u8*>(state) != g_base + L::ActionStateVtableRva ||
                Read<u8*>(state + L::OffsetOwner) != ctrl) {
                WarnGate(s, GateLadder,
                         fmt::format("HKS action state {} vtable {} (expected +{:#x}) owner {} "
                                     "(ChrCtrl {})",
                                     fmt::ptr(state), Rva(Read<u8*>(state)),
                                     L::ActionStateVtableRva,
                                     fmt::ptr(Read<u8*>(state + L::OffsetOwner)), fmt::ptr(ctrl)));
            } else {
                g.ladder_valid = true;
                g.ladder = Read<s8>(state + L::OffsetLadderState);
            }
        }
    }
    if (u8* const data = module(L::OffsetDataModule); data != nullptr) {
        g.hp_valid = true;
        g.hp = Read<s32>(data + L::OffsetHp);
    }
    if (g_gate_cancel) {
        if (u8* const requests = module(L::OffsetActionRequestModule); requests != nullptr) {
            if (Read<const u8*>(requests + L::OffsetOwner) != chr) {
                WarnGate(s, GateCancel,
                         fmt::format("action request module {} has owner {} (expected {})",
                                     fmt::ptr(requests),
                                     fmt::ptr(Read<u8*>(requests + L::OffsetOwner)),
                                     fmt::ptr(chr)));
            } else {
                g.cancel_valid = true;
                g.allow = Read<u64>(requests + L::OffsetRequestAllow);
                g.move_ok = (Read<u8>(requests + L::OffsetRequestMove) & L::RequestMoveBit) != 0;
                NoteCancelWindow(chr, g.allow, g.move_ok); // the cinematic's control back
            }
        }
    }
    return g;
}

const char* Owner(bool ik) {
    return ik ? "you" : "game";
}

// VR_ANIM_LOG: every new id. Ids of unknown or unverified classes are logged the first time
// they are seen even without it (they refine the class table).
void LogNewAnims(PoseSide& s, const B::GateOut& g) {
    if constexpr (!Common::Log::Enabled) {
        // The release scan needs proof of movement, not the per-frame animation trace.
        // Keep at most one locomotion record per second, and do no work in normal play.
        if (!Common::Log::BenchmarkEnabled()) return;
        static thread_local s64 last_recorded = 0;
        const s64 now = B::SteadyNowNs();
        if (now - last_recorded < 1'000'000'000LL) return;
        for (u32 i = 0; i < s.new_count; ++i) {
            const auto& a = s.new_anims[i];
            if (B::ClassifyAnim(a.id) == B::AnimClass::Locomotion) {
                LOG_BENCHMARK_INFO(Core, "VR anim: id {} class locomotion", a.id);
                last_recorded = now;
                break;
            }
        }
        return;
    }
    for (u32 i = 0; i < s.new_count; ++i) {
        const NewAnim& a = s.new_anims[i];
        const B::AnimClass c = B::ClassifyAnim(a.id);
        const bool unsure = c == B::AnimClass::Unknown || c == B::AnimClass::Unverified;
        bool first = false;
        if (unsure) {
            const auto end = s.seen_unknown.begin() + s.seen_unknown_count;
            if (std::find(s.seen_unknown.begin(), end, a.id) == end) {
                if (s.seen_unknown_count < s.seen_unknown.size()) {
                    s.seen_unknown[s.seen_unknown_count++] = a.id;
                    first = true;
                } else if (!s.seen_unknown_full) {
                    s.seen_unknown_full = true;
                    LOG_INFO(Core,
                             "VR anim: {} unknown or unverified ids logged; new ones are "
                             "only logged with VR_ANIM_LOG from here on",
                             s.seen_unknown.size());
                }
            }
        }
        if (!AnimLog() && !first) {
            continue;
        }
        const B::AnimPolicy p = B::PolicyOf(c);
        const float length = C::AnimLengthSeconds(a.id);
        const auto& bs = B::GetBodySettings();
        const bool keep = bs.arm_anim_gate &&
                          B::KeepsArms(a.id, bs.arm_keep_on_hit, bs.arm_keep_on_dodge,
                                       VR::Bow::GetBowSettings().enabled,
                                       VR::Tricks::GetTrickSettings().shield_raise,
                                       VR::Tricks::GetTrickSettings().hand_transform);
        LOG_INFO(Core,
                 "VR anim: id {} (a{:03}_{:06}) class {} floats ({:.3f}, {:.3f}, {:.3f}) len {} -> "
                 "R {} L {} torso {}{} | arms now R {} L {} ({}){}",
                 a.id, a.id / 1'000'000, a.id % 1'000'000, B::AnimClassName(c), a.f[0], a.f[1],
                 a.f[2], length > 0.0f ? fmt::format("{:.2f} s", length) : std::string{"-"},
                 keep ? "you (kept)" : Owner(p.right_ik), keep ? "you (kept)" : Owner(p.left_ik),
                 p.torso || keep ? "kept" : "off",
                 B::Animates(p) ? fmt::format(" hold {} ms{}", B::AnimHoldNs(a.id, p.cap_s) / Ms,
                                              p.release_on_next ? " or next id" : "")
                                : std::string{},
                 Owner(g.ik[C::Right]), Owner(g.ik[C::Left]), B::GateReasonName(g.reason),
                 first && !AnimLog() ? " (first sight, unverified class)" : "");
    }
}

// VR_BODY_LOG: every change of who owns the arms.
void LogGateEdge(const B::GateOut& g) {
    LOG_INFO(Core, "VR arm: own R={} L={} torso={} cat={} class={} id={} age {} ms{}{}{}",
             Owner(g.ik[C::Right]), Owner(g.ik[C::Left]), g.torso ? "on" : "off",
             B::GateReasonName(g.reason), g.held ? B::AnimClassName(g.owner) : "-", g.owner_id,
             g.owner_age_ns / Ms,
             g.kept || !g.attack_ok[C::Right] || !g.attack_ok[C::Left]
                 ? fmt::format(" | {}attack R {} L {}",
                               g.kept ? fmt::format("kept ({}): ",
                                                    B::KeepKindName(B::KeepKindOf(g.owner_id)))
                                      : std::string{},
                               g.attack_ok[C::Right] ? "ok" : "waits",
                               g.attack_ok[C::Left] ? "ok" : "waits")
                 : std::string{},
             g.released != nullptr ? fmt::format(" (released: {})", g.released) : std::string{},
             g.cancelled[C::Right] || g.cancelled[C::Left]
                 ? fmt::format(" (cancel window: R {} L {})", g.cancelled[C::Right] ? 1 : 0,
                               g.cancelled[C::Left] ? 1 : 0)
                 : std::string{});
}

// ---- The held item's grip ----------------------------------------------------------------------

namespace G = VR::Body::Grip;
constexpr float GripBlendS = 0.12f; // the fingers close / open over this long

// VR_GRIP_LOG=1: once a second, each hand's animated finger locals (before the grip) as the turn
// from the open hand of the reference pose (axis, degrees): what the game's own grips look like.
void LogFingers(PoseSide& s, const B::HkQsTransform* local, s64 now) {
    static const bool enabled = std::getenv("VR_GRIP_LOG") != nullptr;
    if (!enabled || now - s.grip_log_ns < 1000 * Ms) {
        return;
    }
    s.grip_log_ns = now;
    const C::Skeleton& sk = C::Ref(); // the body runs only with the skeleton read
    for (int side = 0; side < 2; ++side) {
        std::string text;
        const int first = side == 0 ? C::L_Finger0 : C::R_Finger0;
        for (int k = 0; k < 15; ++k) {
            const int bone = first + k;
            const auto& r = sk.local[static_cast<size_t>(bone)].q;
            const B::Quat q0{r[0], r[1], r[2], r[3]};
            const B::Quat q{local[bone].q[0], local[bone].q[1], local[bone].q[2], local[bone].q[3]};
            B::Quat d = B::Conjugate(q0) * q;
            if (d.w < 0.0f) {
                d = {-d.x, -d.y, -d.z, -d.w};
            }
            const float angle = B::AngleOf(d);
            const B::Vec3 axis = B::Normalize(B::Vec3{d.x, d.y, d.z}, {0.0f, 0.0f, 0.0f});
            text += fmt::format(" {}{}:({:.2f},{:.2f},{:.2f}){:.0f}", k / 3, k % 3, axis.x, axis.y,
                                axis.z, angle / B::Deg);
        }
        LOG_INFO(Core, "VR grip: {} fingers (grip {} w {:.2f}){}", side == 0 ? "L" : "R",
                 G::KindName(static_cast<G::Kind>(s.grip_kind)), s.grip_weight, text);
    }
}

// The shape of `kind`, with VR_TUNE_FILE's values over it (grip.<kind>.f<finger>.<joint> and
// .spread in degrees, grip.<kind>.oppose).
G::Shape TunedShape(G::Kind kind, s32 goods = -1) {
    G::Shape shape = G::ShapeForGoods(goods, kind);
    if (!VR::Tune::Active()) {
        return shape;
    }
    const std::string base = fmt::format("grip.{}.", G::KindName(kind));
    for (int f = 0; f < 5; ++f) {
        for (int j = 0; j < 3; ++j) {
            float& bend = shape.bend[static_cast<size_t>(f)][static_cast<size_t>(j)];
            bend =
                VR::Tune::Get(fmt::format("{}f{}.{}", base, f, j).c_str(), bend / G::Deg) * G::Deg;
        }
        float& spread = shape.spread[static_cast<size_t>(f)];
        spread =
            VR::Tune::Get(fmt::format("{}f{}.spread", base, f).c_str(), spread / G::Deg) * G::Deg;
    }
    shape.thumb_oppose =
        VR::Tune::Get((base + "oppose").c_str(), shape.thumb_oppose / G::Deg) * G::Deg;
    return shape;
}

// The left fingers closed round the held item (the vial, a quick item: the held tick's grip of
// the last update), eased in and out over GripBlendS, over whatever the animation does with them
// (vr.ini held_grip). Written after the arms, into the same pose; RestoreGame puts the game's back.
void ApplyGrip(PoseSide& s, B::HkQsTransform* local, float dt, const u8* player,
               HeldGripState held, bool on) {
    const u8 want = held.kind;
    if (on) {
        s.grip_kind = want;
        s.grip_goods = held.goods;
    }
    const float step = dt / GripBlendS;
    if (on && held.goods == VR::CallBeyond::Goods) {
        const float target = CallBeyondSqueeze(B::SteadyNowNs());
        const float squeeze_step = std::clamp(dt, 0.0f, .1f) / .14f;
        s.call_beyond_squeeze += std::clamp(target - s.call_beyond_squeeze,
                                          -squeeze_step, squeeze_step);
    } else {
        s.call_beyond_squeeze = 0.0f;
    }
    s.grip_weight = std::clamp(s.grip_weight + (on ? step : -step), 0.0f, 1.0f);
    if (s.grip_weight <= 0.0f || s.grip_kind == 0) {
        return;
    }
    const float w = s.grip_weight * s.grip_weight * (3.0f - 2.0f * s.grip_weight);
    G::Shape shape = TunedShape(static_cast<G::Kind>(s.grip_kind), s.grip_goods);
    // Let the Bone Ash little-finger claw clear the side of the Accursed Brew.
    if (s.grip_goods == 2130 && EquippedArmArmor(player) == 42000) {
        shape.bend[4][1] -= .26f;
        shape.bend[4][2] -= .25f;
    }
    if (s.grip_goods == VR::CallBeyond::Goods)
        VR::CallBeyond::Tighten(shape, s.call_beyond_squeeze);
    if (on && held.goods == VR::Augur::Goods)
        VR::Augur::Tighten(shape, AugurSqueeze(B::SteadyNowNs()));
    if (on && held.goods == VR::MessengerGift::Goods)
        VR::Augur::Tighten(shape, MessengerSqueeze(B::SteadyNowNs()));
    if (on && held.goods == VR::HunterRelics::Gloves)
        VR::HunterRelics::OpenGloveHand(shape, GloveHandOpen(B::SteadyNowNs()));
    const float bend_sign = VR::Tune::Get("grip.bend_sign", 1.0f);
    const float oppose_sign = VR::Tune::Get("grip.oppose_sign", 1.0f);
    for (int f = 0; f < 5; ++f) {
        for (int j = 0; j < 3; ++j) {
            const int bone = G::LeftFingers[static_cast<size_t>(f)][static_cast<size_t>(j)];
            if (!s.edited.test(static_cast<size_t>(bone))) {
                s.animated[static_cast<size_t>(bone)] = local[bone];
                s.edited.set(static_cast<size_t>(bone));
            }
            B::QsTransform x = B::FromHavok(local[bone]);
            x.q = B::Slerp(x.q, G::ShapeLocal(shape, f, j, bend_sign, oppose_sign), w);
            B::ToHavok(x, local[bone]);
            s.locals[static_cast<size_t>(bone)] = x; // contact/attachment sees the drawn fingers
        }
    }
}

// A static finger shape around the held lever, restored with the other pose edits.
// The hinge remains entirely hand-driven; this does not play a pull animation.
void ApplyLeverGrip(PoseSide& s, B::HkQsTransform* local, s64 now) {
    VR::Lever::HandPresentation held{};
    if (!VR::Lever::Channel().PresentedHand(held) || !VR::Lever::Fresh(held.ns, now) ||
        held.space != s.used.space_serial || held.hand < 0 || held.hand > 1 ||
        s.arm_weight[held.hand] < 0.9f || !B::IsTracked(s.used.hand[held.hand]))
        return;
    const auto side = static_cast<C::Side>(held.hand);
    const auto& fingers = side == C::Right ? G::RightFingers : G::LeftFingers;
    const auto shape = G::ShapeOf(G::Kind::Handle);
    for (int f = 0; f < 5; ++f) {
        for (int j = 0; j < 3; ++j) {
            const int bone = fingers[f][j];
            if (!s.edited.test(bone)) {
                s.animated[bone] = local[bone];
                s.edited.set(bone);
            }
            auto x = B::FromHavok(local[bone]);
            x.q = G::ShapeLocal(shape, f, j, 1.0f, 1.0f, C::Ref(), side);
            B::ToHavok(x, local[bone]);
            s.locals[bone] = x;
        }
    }
}

void ApplyMusicBoxGrip(PoseSide& s, B::HkQsTransform* local, s64 now) {
    const float w = std::clamp(s.used.music_box_weight, 0.0f, 1.0f);
    if (w <= 0 || now - s.used.steady_ns > 250'000'000 || s.arm_weight[C::Right] < .9f || !B::IsTracked(s.used.hand[C::Right])) return;
    const auto shape = VR::MusicBox::CrankPinch();
    for (int f = 0; f < 5; ++f) for (int j = 0; j < 3; ++j) {
        const int bone = G::RightFingers[f][j];
        if (!s.edited.test(bone)) {
            s.animated[bone] = local[bone];
            s.edited.set(bone);
        }
        auto x = B::FromHavok(local[bone]);
        x.q = B::Slerp(x.q, G::ShapeLocal(shape, f, j, 1, 1, C::Ref(), C::Right), w);
        B::ToHavok(x, local[bone]);
        s.locals[bone] = x;
    }
}

// The bare hands' fingers (core/vr/hand_rig.h; the presenter's ApplyFingerRig): in unarmed mode a
// hand's fingers follow its controller, over the game's own by the presenter's weight and the
// arm's (the game's own clips keep theirs). Before the other finger grips: a held item's grip, a
// lever or the music box then blends from these fingers (no jump back to the game's), and the
// game's own locals are what is kept for RestoreGame.
// hand_touch (core/vr/finger_touch.h): bare hand `h`'s shape with each finger fitted to what the
// hand meets this update: the other hand's weapon or palm where SolidWeapons solved it, the wall
// its ball touches, and the walls found ahead of its fingers and under its palm (two of the game's
// sphere casts from its grip, which the solid hand keeps out of the map). The fingers hug what
// they are on and never pass through it (HugStep); what is kept of them between updates
// (s.finger_hug) also tells the next update's SolidWeapons which of them are part of the hand's
// solid shape.
G::Shape FingerTouchShape(PoseSide& s, int h, const VR::Body::Rig::Curl& curl, float dt) {
    namespace FT = VR::Body::FingerTouch;
    const auto i = static_cast<size_t>(h);
    const auto side = static_cast<C::Side>(h);
    const auto& fingers = side == C::Right ? G::RightFingers : G::LeftFingers;
    const std::array<float, 5> want = FT::SharesOf(curl);
    std::array<FT::Joints, 5> joints{}; // each finger's joints to draw: the rig's until fitted
    for (int f = 0; f < 5; ++f) {
        joints[static_cast<size_t>(f)] = FT::JointsOf(f, want[static_cast<size_t>(f)]);
    }
    std::array<bool, 5> on{}; // each finger on something
    int on_wall = 0;          // ... those on a wall
    unsigned touched_walls = 0;
    FT::Near near_by{};
    const float scale = std::max(s.anchor.world_scale, 1e-3f);
    B::Vec3 from{};
    bool have_grip = false;
    const SolidSide::Fingers& in = s.solid.fingers;
    const C::Skeleton* const sk = C::Active();
    const auto root = B::ModelOf(s.locals.data(), C::Parents.data(), C::BoneCount,
                                 side == C::Right ? C::R_Hand : C::L_Hand);
    // A hand holding a corpse keeps its grip (CorpseGripPresent).
    if (sk != nullptr && root && !(s.corpse_grip_w[i] > 0.0f)) {
        const B::Vec3 grip =
            B::Compose(*root, s.locals[static_cast<size_t>(side == C::Right ? C::R_Weapon
                                                                            : C::L_Weapon)])
                .t;
        const auto finger_of = [&](int f) {
            FT::Finger out{};
            out.root = *root;
            for (size_t j = 0; j < 3; ++j) {
                out.offset[j] =
                    s.locals[static_cast<size_t>(fingers[static_cast<size_t>(f)][j])].t;
            }
            out.r = f == 0 ? FT::ThumbR : FT::FingerR;
            return out;
        };
        // The other hand's shape, where the fingers could reach it from the grip.
        constexpr float Reach = 0.16f;
        const size_t o = 1 - i;
        for (int k = 0; k < in.cap_count[o]; ++k) {
            const FT::Capsule& c = in.caps[o][static_cast<size_t>(k)];
            const B::Vec3 a = B::ToModel(s.frame, c.a), b = B::ToModel(s.frame, c.b);
            const float len2 = B::LengthSq(b - a);
            const float t =
                len2 > 1e-12f ? std::clamp(B::Dot(grip - a, b - a) / len2, 0.0f, 1.0f) : 0.0f;
            const float reach = Reach + c.r;
            if (B::LengthSq(grip - B::Lerp(a, b, t)) <= reach * reach) {
                near_by.Add(FT::Capsule{a, b, c.r});
            }
        }
        // The walls: ahead of the open fingers and under the palm, then the one the ball touches.
        std::array<FT::Chain, 5> chains;
        for (int f = 0; f < 5; ++f) {
            chains[static_cast<size_t>(f)] = FT::ChainOf(finger_of(f), f, *sk, side);
        }
        from = B::ToWorld(s.frame, grip);
        const auto probe = [&](B::Vec3 to_model) {
            constexpr float ProbeR = 0.012f;
            const B::Vec3 to = B::ToWorld(s.frame, to_model);
            const float a[3] = {from.x, from.y, from.z};
            const float b[3] = {to.x, to.y, to.z};
            float hit[3]{};
            float n[3]{};
            float f = 1.0f;
            if (CastMapSphere(a, b, ProbeR, hit, n, f)) {
                const B::Vec3 normal{n[0], n[1], n[2]};
                near_by.Add(FT::Wall{
                    B::ToModel(s.frame, B::Vec3{hit[0], hit[1], hit[2]} - normal * ProbeR),
                    B::RotateToModel(s.frame, normal)});
            }
        };
        if (!in.through[i] && VR::Tricks::GetTrickSettings().weapon_wall_map) {
            const FT::Points open = FT::PointsOf(chains[2], FT::JointsOf(2, 0.0f));
            const B::Vec3 along = B::Normalize(open[3] - open[0]);
            const auto bent = FT::PointsOf(chains[2], FT::JointsOf(2, 0.4f));
            const B::Vec3 palm_way = B::Normalize(B::Perp(bent[3] - open[3], along));
            if (B::LengthSq(along) > 0.5f && B::LengthSq(palm_way) > 0.5f) {
                probe(open[3] + along * 0.02f);
                probe(grip + palm_way * (FT::BareHandR * scale + 0.035f));
            }
        }
        if (in.walled[i]) {
            near_by.Add(FT::Wall{B::ToModel(s.frame, in.wall[i].point),
                                 B::RotateToModel(s.frame, in.wall[i].n)});
        }
        // Each finger on what it can reach (finger_touch.h HugStep: it hugs, gives the way a
        // finger does and never passes through; one that could reach nothing costs one distance
        // per thing near and no pose). Passing through the other weapon (held past CrossM), the
        // fingers as before the hug until the hand is out.
        FT::Hug& hug = s.finger_hug[i];
        hug.passing = hug.passing || in.passing;
        const FT::Hugged fitted = hug.passing ? FT::PassStep(hug, chains, want, near_by, dt)
                                               : FT::HugStep(hug, chains, want, near_by, dt);
        hug.passing = hug.passing && (in.passing || !fitted.clear);
        joints = fitted.joints;
        on = fitted.on;
        bool changed = false;
        for (size_t fi = 0; fi < 5; ++fi) {
            changed = changed || std::abs(joints[fi][0] - want[fi]) > 1e-3f ||
                      std::abs(joints[fi][2] - joints[fi][0]) > 1e-3f;
            if (in.fresh_motion && on[fi] && near_by.wall_count > 0) {
                const auto points = FT::PointsOf(chains[fi], joints[fi]);
                unsigned faces = 0;
                for (int j = 0; j < near_by.wall_count; ++j) {
                    if (FT::WallDepth(points, chains[fi].r, near_by.walls[j]) > -FT::TouchNear)
                        faces |= 1u << j;
                }
                touched_walls |= faces;
                on_wall += faces != 0;
            }
        }
        if (!s.finger_touch_logged[i] && changed) {
            s.finger_touch_logged[i] = true;
            LOG_INFO(Core,
                     "VR hand touch: the {} hand's fingers meet something for the first time "
                     "({} capsule(s) of the other hand, {} wall(s)): shares of the fist "
                     "{:.2f} {:.2f} {:.2f} {:.2f} {:.2f} (the rig's {:.2f} {:.2f} {:.2f} "
                     "{:.2f} {:.2f}), {} finger poses tried",
                     side == C::Right ? "right" : "left", near_by.cap_count, near_by.wall_count,
                     joints[0][0], joints[1][0], joints[2][0], joints[3][0], joints[4][0], want[0],
                     want[1], want[2], want[3], want[4], fitted.posed);
        }
        if (!s.finger_solid_logged[i] && hug.AnySolid() && near_by.cap_count > 0) {
            s.finger_solid_logged[i] = true;
            const auto as = [&hug](size_t f) {
                return !hug.solid[f] ? "-" : hug.side[f] > 0 ? "bent back" : "curled in";
            };
            LOG_INFO(Core,
                     "VR hand touch: the {} hand's fingers pressed on the other hand's thing have "
                     "run out of give: solid with the palm from here (thumb {}, index {}, middle "
                     "{}, ring {}, little {}){}",
                     side == C::Right ? "right" : "left", as(0), as(1), as(2), as(3), as(4),
                     hug.passing ? "; passing through it" : "");
        }
        have_grip = true;
    } else {
        s.finger_hug[i].Reset(); // no hand to fit, or it holds a corpse: the rig's own
    }
    // What the hand feels of it (the presenter's, with the next update's WeaponWall state).
    const int landed = s.finger_feel[i].Sample(
        in.fresh_motion, s.finger_touch_ns, on, have_grip ? &from : nullptr, s.frame, scale,
        near_by, touched_walls, VR::WeaponWall::GlitchSpeed);
    if (landed > 0 && !s.finger_feel_logged[i]) {
        s.finger_feel_logged[i] = true;
        LOG_INFO(Core,
                 "VR hand touch: the {} hand feels its fingers land for the first time ({} "
                 "at once, {} on a wall): a tick in that hand",
                 side == C::Right ? "right" : "left", landed, on_wall);
    }
    return FT::ShapeOf(joints);
}

// hand_touch off for hand `i` (armed, untracked, the setting): its fingers' easing and feel start
// over, and nothing of them is solid.
void ResetFingerTouch(PoseSide& s, size_t i) {
    s.finger_hug[i].Reset();
    s.finger_feel[i].Reset();
    s.finger_touch_drawn[i] = false;
}

void ApplyFingerRig(PoseSide& s, B::HkQsTransform* local, s64 now, bool left_gripping) {
    const auto& fingers_in = s.used.fingers;
    constexpr s64 stale_ns = 250'000'000;
    const bool inactive = (fingers_in[0].weight <= 0.0f && fingers_in[1].weight <= 0.0f) ||
                          now - s.used.steady_ns > stale_ns;
    // A solve may also have skipped the finger rig for the entire tracking gap.
    if (s.finger_touch_ns && (inactive || now - s.finger_touch_ns > stale_ns)) {
        ResetFingerTouch(s, 0);
        ResetFingerTouch(s, 1);
        s.finger_touch_ns = 0;
    }
    if (inactive) return;
    // hand_touch: only with what SolidWeapons found this update (weapon_wall on, the hand bare).
    const bool touch = VR::GetSettings().hand_touch && s.solid.fingers.ns == now;
    const float touch_dt =
        s.finger_touch_ns != 0
            ? std::clamp(static_cast<float>(now - s.finger_touch_ns) * 1e-9f, 0.0f, 0.1f)
            : 0.0f;
    // A pair's second eye (the same hand sample, a later clock): the first eye's fingers again,
    // not eased a step further, so both eyes draw one hand; and no casts or fits a second time.
    const bool second_eye = s.reused && s.finger_touch_ns != 0;
    if (!second_eye) {
        s.finger_touch_ns = now;
    }
    for (int h = 0; h < 2; ++h) {
        const auto i = static_cast<size_t>(h);
        const B::FingerCurl& c = fingers_in[i];
        const float w = std::clamp(c.weight, 0.0f, 1.0f) * std::clamp(s.arm_weight[i], 0.0f, 1.0f);
        // (A hand held in place through a short tracking gap, HandUse::Held, is still that hand.)
        if (!(w > 0.0f) || s.use[i] == B::HandUse::Lost) {
            ResetFingerTouch(s, i);
            continue;
        }
        const auto side = static_cast<C::Side>(h);
        const auto& fingers = side == C::Right ? G::RightFingers : G::LeftFingers;
        G::Shape shape = VR::Body::Rig::ShapeOf({c.thumb, c.index, c.grip});
        // A hand closed round something it holds (the left's vial or quick item, ApplyGrip; the
        // right's music box) draws that grip: nothing fitted, cast or felt for fingers not drawn.
        const bool holding = h == C::Left ? left_gripping || s.grip_weight > 0.0f
                                          : s.used.music_box_weight > 0.0f;
        if (touch && s.solid.fingers.bare[i] && !holding) {
            if (second_eye && s.finger_touch_drawn[i]) {
                shape = s.finger_touch_shape[i];
            } else {
                shape = FingerTouchShape(s, h, {c.thumb, c.index, c.grip}, touch_dt);
                s.finger_touch_shape[i] = shape;
                s.finger_touch_drawn[i] = true;
            }
        } else {
            ResetFingerTouch(s, i);
        }
        const float k = w * w * (3.0f - 2.0f * w);
        for (int f = 0; f < 5; ++f) {
            for (int j = 0; j < 3; ++j) {
                const int bone = fingers[static_cast<size_t>(f)][static_cast<size_t>(j)];
                if (!s.edited.test(static_cast<size_t>(bone))) {
                    s.animated[static_cast<size_t>(bone)] = local[bone];
                    s.edited.set(static_cast<size_t>(bone));
                }
                B::QsTransform x = B::FromHavok(local[bone]);
                x.q = B::Slerp(x.q, G::ShapeLocal(shape, f, j, 1.0f, 1.0f, C::Ref(), side), k);
                B::ToHavok(x, local[bone]);
                s.locals[static_cast<size_t>(bone)] = x;
            }
        }
    }
}

// ---- The two-handed grip (core/vr/two_hand_grip.h) ---------------------------------------------

// [[PlayerIns+0xF0]]: the right weapon's arm style (1 form A, 3 form B two-handed, 5 form B
// one-handed), or -1 (as bloodborne_gun.cpp reads it).
constexpr u32 OffsetTwoHandArmStyle = 0xF0;

s32 ReadArmStyle(const u8* chr) {
    u8* const style = Read<u8*>(chr + OffsetTwoHandArmStyle);
    return Plausible(style, 4) ? Read<s32>(style) : -1;
}

struct TwoHandSide {
    VR::TwoHand::GripCache grips{};
    s32 family{-1};
    s32 style{-1};
    bool logged{false};
};

// Capture native animation before VR edits; retain each weapon's own position AND rotation.
// Context-owned arms and transform blends must not contaminate a calibrated handle.
void ObserveTwoHand(PoseSide& s, float dt, s64 now) {
    namespace T = VR::TwoHand;
    static TwoHandSide th;
    const s32 style = s.arm_style;
    const s32 family = s.weapon_family;
    const bool two = T::TwoHandedForm(family, style);
    if (family != th.family || style != th.style) {
        th.family = family;
        th.style = style;
        th.logged = false;
        LOG_INFO(Core, "VR two-hand: right weapon {} style {}: {}", B::WeaponName(family), style,
                 two ? "a two-handed form" : "not a two-handed form");
    }
    const float scale = std::max(s.anchor.world_scale, 1e-3f);
    th.grips.Select(family, style, dt);
    const B::GateOut& g = s.gate_out;
    const bool eligible = two && g.ik[C::Right] && g.ik[C::Left] && !g.held &&
                          !g.kept && !g.switching && !s.levelup_pose;
    T::GameGrip reading{};
    if (eligible) {
        const auto r = B::ModelOf(s.locals.data(), C::Parents.data(), C::BoneCount, C::R_Weapon);
        const auto l = B::ModelOf(s.locals.data(), C::Parents.data(), C::BoneCount, C::L_Weapon);
        if (r && l) {
            const B::Quat inv = B::Conjugate(B::Normalize(r->q));
            reading = {true, B::Rotate(inv, l->t - r->t),
                       B::Normalize(inv * B::Normalize(l->q))};
        }
    }
    th.grips.Observe(reading, scale, dt, eligible);
    T::GameStatus st{};
    st.ns = now;
    st.family = family;
    st.style = style;
    st.two_handed = two;
    st.grip = th.grips.Get(scale, st.measured);
    // Logarius' Wheel's second handle is its model's (WheelOtherHandle), known before the game
    // ever shows its two-handed pose: its grab in form A transforms it (GrabFamily).
    if (family == 120) st.measured = true;
    // The greatsword hilts' too: whatever the game's animation does, the hand goes on the hilt.
    if (T::GreatswordHilt(family)) {
        st.measured = true;
        st.grip = T::DefaultGrip;
        st.grip.t = st.grip.t * scale;
    }
    if (st.measured)
        st.grip = T::OnHandle(family, st.grip, two ? &C::Ref().right_two_hand_big : nullptr);
    // Keep the learned transformed grip in form A too: it defines the cue/rail's axis and
    // estimated extent, not a forced hand position. Unknown grips only request a transform;
    // SupportGrip leaves the hand tracked until the native rail is available and reached.
    st.readings = th.grips.Readings();
    if (st.measured && !th.logged) {
        th.logged = true;
        const auto t = st.grip.t * (100.0f / scale);
        LOG_INFO(Core, "VR two-hand: the game's two-handed grip for {}: ({:.1f}, {:.1f}, {:.1f}) "
                       "cm, rotation {:.1f} deg ({})",
                 B::WeaponName(family), t.x, t.y, t.z, B::AngleOf(st.grip.q) / B::Deg,
                 T::GreatswordHilt(family) ? "its model's hilt" : "cached native pose");
    }
    const float pitch = VR::GetSettings().blade_pitch_deg;
    const B::GripTrim& tr = s.grip;
    st.right = {B::DefaultGrip(C::Right, pitch, tr.yaw_deg, tr.pitch_deg, tr.roll_deg),
                B::TrimOffset(tr)};
    const B::GripTrim tl = B::DefaultWeaponGrip();
    st.left = {B::DefaultGrip(C::Left, pitch, tl.yaw_deg, tl.pitch_deg, tl.roll_deg),
               B::TrimOffset(tl)};
    st.scale = scale;
    // A handle known from the model is round, all along its line (not the Wheel's second one).
    s.two_hand_handle = st.grip.fixed_support ? B::Vec3{} : st.grip.rail_axis;
    T::PublishGameStatus(st);
}

// ---- The body's edits ------------------------------------------------------------------------

// The body's edits of this fresh pose copy, written into the game's locals unless dry run. Runs on
// the loop thread right after the copy, before anything reads the pose (vt+0xE8/F0 sync the model
// pose from these locals; the weapon parts, dummy polys and skinning follow).
std::string PostureText(const B::Posture& p) {
    return fmt::format("eye {} lean {:+.1f}/{:+.1f} twist {:+.1f} trunk {:.1f} chest-pel {}",
                       Cm(p.eye), p.lean_fwd, p.lean_right, p.twist, p.trunk * 100.0f,
                       Cm(p.chest_from_pelvis));
}

// VR_BODY_POSTURE_LOG: the body shape before (the game's animation) and after the edits.
void LogPosture(PoseSide& s, const B::BodyInput& in, const B::Posture& out, s64 now) {
    // The character's speed in his own axes (forward = model -Z, right = model -X), m/s.
    B::Vec3 v{};
    if (s.frame.valid && s.posture_last_ns != 0 && now > s.posture_last_ns) {
        const float dt = static_cast<float>(now - s.posture_last_ns) * 1e-9f;
        const float scale = std::max(s.anchor.world_scale, 1e-3f);
        v = B::RotateToModel(s.frame, s.frame.t - s.posture_last_t) * (1.0f / (dt * scale));
    }
    if (s.frame.valid) {
        s.posture_last_t = s.frame.t;
        s.posture_last_ns = now;
    }
    const B::Posture& a = s.posture_anim;
    const B::Vec3 shear = out.chest_from_pelvis - a.chest_from_pelvis;
    LOG_INFO(Core,
             "VR posture: v fwd {:+.2f} right {:+.2f} m/s anim {} pitch {:.0f} w {:.2f} | anim {} "
             "| out {} | d shear {} cm trunk {:+.1f} cm lean {:+.1f}/{:+.1f} twist {:+.1f} | "
             "goal-anim eye {} shift {} torso {:+.1f} lean {:+.1f}/{:+.1f} res {:.1f} cm dip "
             "{:+.1f} cm",
             -v.z, -v.x, s.posture_anim_id, s.last_view_pitch / B::Deg, s.body_weight,
             PostureText(a), PostureText(out), Cm(shear), (out.trunk - a.trunk) * 100.0f,
             out.lean_fwd - a.lean_fwd, out.lean_right - a.lean_right, out.twist - a.twist,
             Cm(in.eye_m - a.eye), Cm(s.out.shift), s.out.torso_delta / B::Deg,
             s.out.lean_fwd / B::Deg, s.out.lean_right / B::Deg, s.out.eye_residual * 100.0f,
             s.anchor.camera_dip * 100.0f);
}

// ---- Solid weapons (vr.ini weapon_wall; core/vr/solid_weapon.h) -----------------------------

bool PairedPartLine(int hand, VR::Solid::Shape& sh) {
    B::Vec3 base{}, tip{};
    bool seen = false;
    if (MeleePartLine(hand, base, tip, seen) < 0) {
        return false;
    }
    const C::Skeleton* const sk = C::Active();
    if (seen && sk != nullptr) {
        const auto& dummy = hand == C::Left ? sk->left_weapon_base : sk->right_weapon_base;
        const B::Vec3 origin{dummy.position[0], dummy.position[1], dummy.position[2]};
        const B::Vec3 forward{dummy.forward[0], dummy.forward[1], dummy.forward[2]};
        const B::Vec3 up{dummy.up[0], dummy.up[1], dummy.up[2]};
        const B::Vec3 right = B::Cross(up, forward);
        const auto on_bone = [&](B::Vec3 p) {
            return origin + right * p.x + up * p.y + forward * p.z;
        };
        sh.line = true;
        sh.base = on_bone(base);
        sh.tip = on_bone(tip);
    }
    return true;
}

// weapon_wall_shape: capsules fitted in the held weapon's grip frame (dummy 300 or 340), then
// placed on its weapon bone (the skeleton's weapon base, as PairedPartLine), the first the line
// from the hand, the others its further capsules: what the other weapon meets (SolidWeapons' clash;
// most walls meet the line; Beast Claw uses its pair for both). False (the shape
// untouched) when none is fitted.
bool FittedShape(int hand, float scale, VR::Solid::Shape& sh) {
    VR::WeaponFit::Fit fit{};
    const C::Skeleton* const sk = C::Active();
    if (sk == nullptr || !MeleeFittedShape(fit, hand == C::Left)) {
        return false;
    }
    const auto& dummy = hand == C::Left ? sk->left_weapon_base : sk->right_weapon_base;
    const B::Vec3 origin{dummy.position[0], dummy.position[1], dummy.position[2]};
    const B::Vec3 forward{dummy.forward[0], dummy.forward[1], dummy.forward[2]};
    const B::Vec3 up{dummy.up[0], dummy.up[1], dummy.up[2]};
    const B::Vec3 right = B::Cross(up, forward);
    const auto on_bone = [&](B::Vec3 p) { return origin + right * p.x + up * p.y + forward * p.z; };
    sh.line = true;
    sh.base = on_bone(fit.caps[0].a);
    sh.tip = on_bone(fit.caps[0].b);
    sh.line_r = fit.caps[0].r * scale;
    sh.extra = std::min(fit.count - 1, VR::Solid::MaxMore);
    for (int k = 0; k < sh.extra; ++k) {
        const VR::WeaponFit::Capsule& c = fit.caps[static_cast<std::size_t>(k + 1)];
        sh.more[static_cast<std::size_t>(k)] = {on_bone(c.a), on_bone(c.b), c.r * scale, c.carried, c.detached};
    }
    return true;
}

// corpse_hands (bloodborne_corpse.cpp): each bare hand where its controller holds it (its weapon
// bone, the palm) with its squeeze, for the corpses near. Bare: that hand's weapon family 10, the
// bare fists (unarmed at its shoulder or on the game's own empty slot, as the finger rig's: the
// user, 2026-12-01, "I want the game's default unarmed mode to be same as when B is held"),
// tracked and yours (not a clip's), not on a lever.
void CorpseHandsUpdate(PoseSide& s, const u8* chr, const B::BodyInput& in, bool driven,
                       int lever_hand, s64 now) {
    VR::Bloodborne::CorpseHandsIn c{};
    c.now = now;
    c.scale = std::max(s.anchor.world_scale, 1e-3f);
    c.player = chr;
    c.feet = s.frame.t;
    const bool on = driven && s.frame.valid && s.have_used;
    for (int i = 0; i < 2; ++i) {
        const auto h = static_cast<size_t>(i);
        const int family =
            i == C::Right ? s.weapon_family : B::Weapons::FamilyOf(s.left_weapon_id);
        if (!on || family != 10 || i == lever_hand || !in.target[i].has_value() ||
            !(s.arm_weight[h] >= B::DetachWatch::OwnedWeight) || !B::IsTracked(s.used.hand[h])) {
            continue;
        }
        const B::ModelTarget& t = *in.target[i];
        c.bare[h] = true;
        c.palm[h] = B::ToWorld(s.frame, t.p);
        c.q[h] = B::Normalize(s.frame.q * t.q);
        c.squeeze[h] = s.used.hand[h].grip;
    }
    VR::Bloodborne::GehrmanChairHands(c);
    VR::Bloodborne::CorpseHands(c);
}

// corpse_hands: a hand holding a corpse is drawn where its palm holds it (bloodborne_corpse.h
// CorpseGrip), eased on in CorpseGripOnS and off in CorpseGripOffS; the controller goes on, its
// pull with it. After CorpseHandsUpdate (which hands over the controllers). A hand holding
// Gehrman's wheelchair likewise, on its grip (bloodborne_wheelchair.h LatestChairGrips).
constexpr float CorpseGripOnS = 0.08f;
constexpr float CorpseGripOffS = 0.15f;
constexpr s64 CorpseGripFreshNs = 250'000'000;
void SocialHands(PoseSide& s, B::BodyInput& in, bool active, s64 now);
void CorpseGripPresent(PoseSide& s, B::BodyInput& in, s64 now) {
    std::array<VR::Bloodborne::CorpseGrip, 2> grips{};
    bool have = VR::Bloodborne::LatestCorpseGrips(grips);
    std::array<VR::Bloodborne::CorpseGrip, 2> chair{};
    if (VR::Bloodborne::LatestChairGrips(chair)) {
        for (size_t h = 0; h < 2; ++h) {
            if (!(have && grips[h].on) && chair[h].on) {
                grips[h] = chair[h];
            }
        }
        have = true;
    }
    const float dt = s.corpse_grip_ns != 0
                         ? std::clamp(static_cast<float>(now - s.corpse_grip_ns) * 1e-9f, 0.0f, 0.1f)
                         : 0.0f;
    s.corpse_grip_ns = now;
    for (int i = 0; i < 2; ++i) {
        const auto h = static_cast<size_t>(i);
        const VR::Bloodborne::CorpseGrip& g = grips[h];
        const bool on = have && g.on && now - g.ns <= CorpseGripFreshNs && in.target[i].has_value();
        float& w = s.corpse_grip_w[h];
        w = on ? std::min(w + dt / CorpseGripOnS, 1.0f) : std::max(w - dt / CorpseGripOffS, 0.0f);
        if (!(w > 0.0f) || !in.target[i].has_value()) {
            continue;
        }
        if (on) {
            s.corpse_palm[h] = B::ToModel(s.frame, g.palm);
        }
        B::ModelTarget& t = *in.target[i];
        const float k = w * w * (3.0f - 2.0f * w);
        t.p = t.p + (s.corpse_palm[h] - t.p) * k;
    }
}

u8* LeftWeaponPart(const u8* chr) {
    const auto* parts = Read<const u8*>(chr + OffsetChrAsm);
    auto* part = Plausible(parts) ? Read<u8*>(parts + OffsetAsmParts + 8 * LeftPartSlot) : nullptr;
    if (!Plausible(part) || Read<const u8*>(part) != g_base + WeaponPartVtableRva ||
        Read<s32>(part + OffsetPartMode) != 2) return nullptr;
    return part;
}

bool LeftWeaponOut(s32 style) {
    return style >= 0 && style != 2 && style != 3;
}

bool LeftHandVisible(const u8* chr) {
    return LeftWeaponOut(ReadArmStyle(chr)) && !HeldLeftHidden();
}

// The Church Cannon's 350 rides the elbow. In the reference pose its barrel matches 348 on L_Weapon
// (Gun::AttachOf), so while the arm is ours the gun belongs there: a bent wrist turns it as you hold
// it, and the shot leaves along the barrel. The game attaches the part again every frame and its model
// follows the dummy named in that call; the id kept in the part (+0x13C) only says what it was last
// given, and another value there made the game rebuild the attachment every frame. So the call itself
// gets 348 (InstallChurchAttach), for this one part: never the rig or the weapon parameters. Without
// the part named, the game's next call puts its own 350 back.
constexpr u64 AttachToDmyRva = 0x1CA5760; // (part, body, &dummy), only ever called through the slot
constexpr u64 AttachToDmySlotRva = WeaponPartVtableRva + 0x38;
const s32 g_church_dummy = C::DmyIdLeftGun3;
std::atomic<u64> g_church_part{0}; // the part to hold on 348 (0: none)
std::atomic<bool> g_church_ready{false};

void UpdateChurchCannonMount(const u8* chr, const PoseSide& s, bool body) {
    if (!g_church_ready.load(std::memory_order_relaxed)) return;
    u64 held = 0;
    if (body && B::Weapons::FamilyOf(s.left_weapon_id) == 350) {
        const auto* sk = C::Active();
        const auto* parts = Read<const u8*>(chr + OffsetChrAsm);
        const auto* part = Plausible(parts) ? Read<const u8*>(parts + OffsetAsmParts + 8 * LeftPartSlot) : nullptr;
        // From the first bit of the arm's blend to the last: at full weight only, the gun would
        // jump by the wrist's bend as each dodge, heal or hit took the arm and gave it back.
        if (Plausible(part) && Read<const u8*>(part) == g_base + WeaponPartVtableRva && sk &&
            sk->left_gun4.id == C::DmyIdLeftGun4 && sk->left_gun4.bone == C::L_Forearm &&
            sk->left_gun3.id == C::DmyIdLeftGun3 && sk->left_gun3.bone == C::L_Weapon &&
            s.edits_in_pose && s.edits_chr == chr && s.solved && s.out.ok &&
            s.arm_weight[C::Left] > 0.0f && s.out.arm[C::Left].status == B::ArmStatus::Solved &&
            !DryRun() && !VR::FlatScreen() &&
            VR::CurrentPlayStyle() == VR::PlayStyle::Style::Motion && FirstPersonNow()) {
            held = reinterpret_cast<u64>(part);
        }
    }
    g_church_part.store(held, std::memory_order_relaxed);
}

void InstallChurchAttach(u8* module, u64 size) {
    if (size < AttachToDmySlotRva + sizeof(u64)) return;
    try {
        using namespace Xbyak::util;
        static Xbyak::CodeGenerator c(128); // never freed: the game runs it
        Xbyak::Label own;
        const u64 stub = reinterpret_cast<u64>(c.getCurr());
        const u64 original = reinterpret_cast<u64>(module + AttachToDmyRva);
        c.mov(r11, reinterpret_cast<u64>(&g_church_part));
        c.cmp(rdi, ptr[r11]);
        c.jne(own);
        c.cmp(dword[rdx], static_cast<u32>(C::DmyIdLeftGun4));
        c.jne(own);
        c.mov(rdx, reinterpret_cast<u64>(&g_church_dummy));
        c.L(own);
        c.mov(r11, original);
        c.jmp(r11);
        u64 found = 0;
        if (!Hook::SwapVtableSlot(module + AttachToDmySlotRva, original, stub, found)) {
            LOG_WARNING(Core, "VR body: the weapon attach slot holds {}; the Church Cannon stays on the forearm",
                        Rva(reinterpret_cast<const u8*>(found)));
            return;
        }
        g_church_ready.store(true, std::memory_order_release);
    } catch (const Xbyak::Error& e) {
        LOG_ERROR(Core, "VR body: failed to generate the Church Cannon's attach ({})", e.what());
    }
}

// A stowed, hidden or transforming off-hand part must not acquire a clash shape.
int VisibleLeftMount(const u8* chr, int expected) {
    if (!LeftHandVisible(chr)) return -1;
    const auto* part = LeftWeaponPart(chr);
    if (!part) return -1;
    const int id = Read<s32>(part + OffsetPartDummy);
    if (expected == C::DmyIdLeftGun4 && id == C::DmyIdLeftGun3 &&
        reinterpret_cast<u64>(part) == g_church_part.load(std::memory_order_relaxed)) return id;
    return id == expected ? id : -1;
}

bool LeftClashShape(const PoseSide& s, const C::Skeleton& sk, int attach,
                    std::span<const VR::Solid::Capsule> caps, float scale, VR::Solid::Shape& out) {
    const C::DummyPoly* mount = nullptr;
    for (const auto* d : {&sk.left_weapon_base, &sk.left_shield, &sk.left_gun, &sk.left_gun2,
                          &sk.left_gun3, &sk.left_gun4}) {
        if (d->id == attach) { mount = d; break; }
    }
    if (!mount || (mount->bone != C::L_Weapon && mount->bone != C::L_Forearm)) return false;
    B::Vec3 origin{mount->position[0], mount->position[1], mount->position[2]};
    B::Vec3 up{mount->up[0], mount->up[1], mount->up[2]};
    B::Vec3 forward{mount->forward[0], mount->forward[1], mount->forward[2]};
    if (mount->bone == C::L_Forearm) {
        // Church Cannon: its mount is on the forearm, but Separate consumes L_Weapon space.
        const auto weapon = B::Compose(s.locals[C::L_Hand], s.locals[C::L_Weapon]);
        const auto inv = B::Conjugate(weapon.q);
        origin = B::Rotate(inv, origin - weapon.t);
        up = B::Rotate(inv, up);
        forward = B::Rotate(inv, forward);
    }
    const auto right = B::Cross(up, forward);
    if (!B::IsFinite(origin) || !B::IsFinite(right) || B::LengthSq(right) < 0.5f) return false;
    const auto point = [&](B::Vec3 p) { return origin + right*p.x + up*p.y + forward*p.z; };
    out.line = true;
    out.base = point(caps[0].a);
    out.tip = point(caps[0].b);
    out.line_r = caps[0].r * scale;
    out.extra = static_cast<int>(caps.size()) - 1;
    for (int k = 0; k < out.extra; ++k) {
        const auto& c = caps[k + 1];
        out.more[k] = {point(c.a), point(c.b), c.r * scale};
    }
    return true;
}

// The weapon in hand `i` on its weapon bone (SolidWeapons, BladeSounds): the right one its blade
// along R_Weapon -Y (MeleeBladeReach: the default grip's blade axis, its dummies within 3 degrees of
// it) or its part in that hand, the left a gun along its barrel (GunBarrelReach) or the right
// weapon's part in it (PairedPartLine: the dual blades' second blade), a torch on dummy 340,
// else the bare hand.
// `fitted` (SolidWeapons against the other weapon): the held weapon's fitted capsules when there
// are (FittedShape), else the same; true when it is those.
// `wood`: set true when the hand's own item is wood (WeaponWall::WoodenFamily, a torch or the
// Wooden Shield: no steel where it meets the other weapon or a wall; it counts where the shape has
// a line, the item held up); else untouched.
bool HandShape(const PoseSide& s, const u8* chr, int i, float scale,
               VR::Solid::Shape& sh, bool fitted = false, bool* wood = nullptr) {
    namespace S = VR::Solid;
    sh.hand_r = 0.05f * scale;
    sh.line_r = 0.02f * scale;
    if (i == C::Left && VR::Held::SplitBlades(s.weapon_family, s.arm_style) &&
        HeldSplitBladeHidden()) {
        return false; // the vial has the palm, even if the blade fit is still cached
    }
    if (fitted && FittedShape(i, scale, sh)) {
        return true;
    }
    if (i == C::Right) {
        float base = 0.0f;
        float tip = 0.0f;
        S::Shape part{};
        PairedPartLine(C::Right, part);
        const bool have_reach = MeleeBladeReach(base, tip);
        S::BladeOrPartLine(have_reach, base, tip, 0.05f * scale, part, sh);
    } else if (!PairedPartLine(C::Left, sh)) {
        const int family = B::Weapons::FamilyOf(s.left_weapon_id);
        // (The left hand's own item here, never the right weapon's part in it.)
        if (wood != nullptr && VR::WeaponWall::WoodenFamily(family)) {
            *wood = true;
        }
        if (fitted && VR::Tricks::GetTrickSettings().weapon_wall_shape) {
            const auto caps = VR::LeftClash::Find(family);
            if (!caps.empty()) {
                const auto* info = B::Weapons::FindFamily(family);
                const int mount = info ? VisibleLeftMount(chr, info->dmy_left) : -1;
                if (mount < 0) return false;
                if (const auto* sk = C::Active(); sk && LeftClashShape(s, *sk, mount, caps, scale, sh))
                    return true;
            }
        }
        if (family == 200 || family == 201) {
            // Check the current part, not the flame effect (torch_lift can be off).
            // A stowed torch or a vial hiding it must never leave a solid shaft behind.
            if (const auto* sk = C::Active(); sk && VisibleLeftMount(chr, 340) == 340) {
                const auto& d = sk->left_weapon_base;
                VR::Torch::CollisionShape(family, true, scale,
                    {d.position[0], d.position[1], d.position[2]},
                    {d.forward[0], d.forward[1], d.forward[2]},
                    {d.up[0], d.up[1], d.up[2]}, sh);
            }
            return false; // simple line, not the right weapon's fitted multi-capsule shape
        }
        s32 attach = -1;
        float back = 0.0f;
        float front = 0.0f;
        const B::Vec3 dir =
            GunBarrelReach(attach, back, front) ? VR::Gun::BarrelInWeaponBone(attach) : B::Vec3{};
        if (B::LengthSq(dir) > 0.0f && front > back + 0.05f * scale) {
            sh.line = true;
            sh.base = dir * back;
            sh.tip = dir * front;
        }
    }
    return false;
}

// Before the arms are solved: each hand's weapon against the static map (the game's own sweep,
// CastMapSphere) and the two weapons against each other; the arms then hold the weapons where they
// are (their targets moved there) while the controllers go on. The right weapon is its blade along
// R_Weapon -Y (MeleeBladeReach: the default grip's blade axis, its dummies within 3 degrees of it),
// the left a gun along its barrel (GunBarrelReach) or the right weapon's part in it (PairedPartLine:
// the dual blades' second blade), else the bare hand; a left hand on the right weapon's handle
// (the two-handed grip) goes where that weapon goes. Against the other weapon the right one is its
// capsules fitted to its model when there are (weapon_wall_shape), each pair of capsules touching
// from the side it lay on where the two were last solved (SolidSide::solved; Solid::Separate); the
// walls meet the line, or Beast Claw's two authored prongs. Each contact and the
// controller's motion where it touches go through WeaponWall::Contact (a strike, a scrape) to the
// presenter (the feel, the sparks: tracking space). A snap turn places the weapons again from the
// chest (no sweep through the turn, never into a wall); it and a stereo pair's second eye (its
// hands reused) are no motion of the hands: felt over the next fresh update.
// `lever_hand`: the hand on a lever (its fist pinned to the handle, its weapon hidden): not solid,
// so neither it nor the hidden weapon pushes the fist off the handle; let go, it is placed again
// from the chest like any hand the game gave back (-1: none).
void SolidWeapons(PoseSide& s, const u8* chr, B::BodyInput& in, bool driven, int lever_hand, s64 now) {
    namespace S = VR::Solid;
    namespace WW = VR::WeaponWall;
    SolidSide& w = s.solid;
    auto& scrape = VR::Melee::ludwig_surface;
    if (!VR::Tricks::GetTrickSettings().weapon_wall) {
        // Off: nothing runs. Turned off, it lets go once: on again, the weapons start from the
        // hunter's chest and the hands' motion afresh (the strikes' count kept: no late thud).
        if (w.active) {
            w.active = false;
            scrape.Cancel();
            for (int i = 0; i < 2; ++i) {
                w.weapon[i].Reset();
                w.touch[i] = {};
                w.have_last[i] = false;
                w.have_solved[i] = false;
            }
            w.clash = {};
            w.clash_met = false;
            w.have_yaw = false;
            w.last_ns = 0;
            w.fingers = {};
        }
        return;
    }
    w.active = true;
    w.fingers.cap_count = {};
    w.fingers.bare = {};
    w.fingers.walled = {};
    w.fingers.through = {};
    w.fingers.passing = false;
    w.fingers.ns = now;
    // hand_touch: a bare hand is its palm against the other hand's weapon, a smaller ball at the
    // walls, and its fingers meet what it touches (ApplyFingerRig).
    const bool hand_touch = VR::GetSettings().hand_touch && VR::GetSettings().hand_rig;
    std::array<bool, 2> bare{};
    // A bare hand's own capsules in its clash shape (its palm's; its solid fingers follow them).
    std::array<int, 2> own_caps{};
    std::array<bool, 2> wood{}; // a torch or the Wooden Shield held up in that hand: no steel
    VR::FeatureCost::Scope cost{VR::FeatureCost::SolidWeapons};
    const float turn =
        w.have_yaw ? std::remainder(s.anchor.base_yaw - w.yaw, 2.0f * 3.14159265f) : 0.0f;
    const bool snap = std::abs(turn) > 8.0f * B::Deg;
    w.yaw = s.anchor.base_yaw;
    w.have_yaw = true;
    const bool feel = !s.reused && !snap;
    w.fingers.fresh_motion = feel;
    if (snap) {
        for (auto& hand : s.finger_feel) hand.Reset(true);
    }
    const float dt = feel && w.last_ns != 0
                         ? std::clamp(static_cast<float>(now - w.last_ns) * 1e-9f, 0.0f, 0.1f)
                         : 0.0f;
    if (feel) {
        w.last_ns = now;
    }
    const bool on = driven && s.frame.valid;
    const float scale = std::max(s.anchor.world_scale, 1e-3f);
    S::Config cfg{};
    cfg.skin *= scale;
    cfg.back_m *= scale;
    cfg.let_go_m *= scale;
    cfg.let_go_arc_m *= scale;
    cfg.step_m *= scale;
    const B::Vec3 eye = s.frame.t + s.anchor.eye_rel;
    // Where a weapon is reached from: the hunter's chest over his feet (W), inside his own capsule,
    // which the game keeps out of the walls (never the camera's: your head can lean into one).
    const B::Vec3 safe = B::ToWorld(s.frame, {0.0f, 1.2f * scale, 0.0f});
    // weapon_wall=2 (weapons only): the walls are never hit; the weapons still meet each other.
    const bool walls = VR::Tricks::GetTrickSettings().weapon_wall_map;
    const auto cast = [walls](B::Vec3 a, B::Vec3 b, float r) -> S::Hit {
        if (!walls) {
            return {};
        }
        const float from[3] = {a.x, a.y, a.z};
        const float to[3] = {b.x, b.y, b.z};
        float hit[3]{};
        float n[3]{};
        float f = 1.0f;
        if (!CastMapSphere(from, to, r, hit, n, f)) {
            return {};
        }
        return {true, f, {n[0], n[1], n[2]}};
    };
    // Tracking space for the presenter (the body's own mapping, as ModelToTracking).
    const auto track = [&](B::Vec3 world) {
        return s.anchor.head_k + B::WorldToTracking(world - eye, s.anchor.base_yaw, scale);
    };
    const auto put = [](float out[3], B::Vec3 v) {
        out[0] = v.x;
        out[1] = v.y;
        out[2] = v.z;
    };
    std::array<S::Shape, 2> shape{};       // against the walls: the lines (as in 0.7.0)
    std::array<S::Shape, 2> clash_shape{}; // against each other (Separate): weapon_wall_shape's
                                           // fitted capsules when there are, else the lines
    std::array<bool, 2> fitted{};          // ... it is those capsules
    std::array<S::Pose, 2> pose{};
    std::array<S::Pose, 2> target{};
    std::array<S::Pose, 2> prev{};
    std::array<bool, 2> had{};
    std::array<bool, 2> own{};
    std::array<bool, 2> mine{};
    std::array<bool, 2> solid{};
    const float two = s.have_used ? std::clamp(s.used.two_hand, 0.0f, 1.0f) : 0.0f;
    if (scrape.tracking && (snap || s.weapon_family != 81 || !walls)) scrape.Cancel();
    if (snap) {
        w.clash_met = false;
    }
    // The Church Pick carrying him (its drive or its vault: the user, 2026-12-03: "once we start
    // the slide, we should compute the collision but shouldn't make the weapon get stuck ... it
    // can get stuck in a wall in a weird position while I jump ... And it also might impact my
    // next slide"): the walls are met as ever (the pick's anchor, the sparks, the feel), but the
    // weapon is held where the controller has it, and met afresh from the chest each update, so
    // nothing it met is carried on. Only while it really moves him (PickCarrying: a drive's
    // stretch or the vault's, the last 100 ms), not the whole time it is anchored and still.
    const bool pick_carried = s.weapon_family == VR::PickHook::Family && PickCarrying(now);
    for (int i = 0; i < 2; ++i) {
        own[i] = on && in.target[i].has_value() && s.arm_weight[i] >= B::DetachWatch::OwnedWeight;
        mine[i] = own[i] && !(i == C::Left && two > 0.0f) && i != lever_hand;
        WW::Touching& out = w.state.hand[i];
        if (!mine[i]) {
            w.weapon[i].Reset();
            w.touch[i] = {};
            w.have_last[i] = false;
            w.have_solved[i] = false;
            out.scraping = false;
            out.touching = false;
            if (i == C::Right && scrape.tracking) scrape.Cancel();
            continue;
        }
        S::Shape& sh = shape[i];
        bool wooden = false;
        HandShape(s, chr, i, scale, sh, false, &wooden);
        if (i == C::Right && sh.line && walls) {
            sh.line_r =
                S::MapBladeRadius(s.weapon_family, VR::Transform::IsFormB(s.arm_style), sh.line_r);
        }
        fitted[i] = HandShape(s, chr, i, scale, clash_shape[i], true);
        // (The shield has no line against the walls, only its planks against the other weapon.)
        wood[i] = wooden && (sh.line || clash_shape[i].line);
        // The bare hand (as the finger rig's and corpse_hands': the bare fists, however the hand
        // came to them, tracked): its palm from its own bones, where the other hand's weapon stops
        // as at a weapon. (Held in place through a short tracking gap, HandUse::Held, it is still
        // bare: by the raw sample a one-frame dropout took the palm away, and the pressed hands
        // jumped.)
        if (hand_touch && !sh.line && !clash_shape[i].line && s.have_used &&
            s.use[static_cast<size_t>(i)] != B::HandUse::Lost &&
            (i == C::Right ? s.weapon_family : B::Weapons::FamilyOf(s.left_weapon_id)) == 10) {
            namespace FT = VR::Body::FingerTouch;
            bare[i] = true;
            sh.hand_r = clash_shape[i].hand_r = FT::BareHandR * scale;
            const auto& bones = i == C::Right ? G::RightFingers : G::LeftFingers;
            std::array<B::Vec3, 5> knuckle{};
            for (size_t f = 0; f < 5; ++f) {
                knuckle[f] = s.locals[static_cast<size_t>(bones[f][0])].t;
            }
            const B::QsTransform& weapon_bone =
                s.locals[static_cast<size_t>(i == C::Right ? C::R_Weapon : C::L_Weapon)];
            fitted[i] = FT::Palm(weapon_bone, knuckle, clash_shape[i]);
            own_caps[static_cast<size_t>(i)] = 1 + clash_shape[i].extra;
            // ... and with it the fingers that have run out of give (bent right back, a fist, or
            // wedged), where ApplyFingerRig left them last update (finger_touch.h SolidFingers).
            // A hand in the open, or one whose fingers are still giving, has none: nothing is
            // read or posed for it.
            const FT::Hug& hug = s.finger_hug[static_cast<size_t>(i)];
            const C::Skeleton* const sk = C::Active();
            if (fitted[i] && sk != nullptr && hug.AnySolid()) {
                std::array<FT::Chain, 5> chains;
                for (size_t f = 0; f < 5; ++f) {
                    if (!hug.solid[f]) {
                        continue;
                    }
                    FT::Finger finger{};
                    for (size_t j = 0; j < 3; ++j) {
                        finger.offset[j] = s.locals[static_cast<size_t>(bones[f][j])].t;
                    }
                    finger.r = f == 0 ? FT::ThumbR : FT::FingerR;
                    chains[f] = FT::ChainOf(finger, static_cast<int>(f), *sk,
                                            static_cast<C::Side>(i));
                }
                FT::SolidFingers(hug, chains, weapon_bone, clash_shape[i]);
            }
        }
        // The transformed left beast hand is articulated: read its current
        // fingers once, then share those capsules between walls and clashes.
        // No pose work for other weapons, unavailable hands or the setting off.
        if (i == C::Left && VR::BeastClaw::IsFamily(s.weapon_family) &&
            VR::Tricks::GetTrickSettings().weapon_wall_shape) {
            const auto* sk = C::Active();
            S::Shape fingers{};
            if (sk && MeleeLeftClawShape(const_cast<u8*>(chr), scale, fingers)) {
                const auto& d = sk->left_weapon_base;
                const B::Vec3 origin{d.position[0],d.position[1],d.position[2]};
                const B::Vec3 up{d.up[0],d.up[1],d.up[2]};
                const B::Vec3 forward{d.forward[0],d.forward[1],d.forward[2]};
                const B::Vec3 right = B::Cross(up,forward);
                const auto on_bone = [&](B::Vec3 p) {
                    return origin + right*p.x + up*p.y + forward*p.z;
                };
                fingers.base = on_bone(fingers.base);
                fingers.tip = on_bone(fingers.tip);
                for (int k = 0; k < fingers.extra; ++k) {
                    fingers.more[k].a = on_bone(fingers.more[k].a);
                    fingers.more[k].b = on_bone(fingers.more[k].b);
                }
                sh = clash_shape[i] = fingers;
                fitted[i] = true;
            }
        }
        // Beast Claw's two rigid prongs (both forms): use the same checked, cached
        // pair against walls as against the other weapon. Until ready, or with
        // weapon_wall_shape off, keep the old line.
        if (i == C::Right && VR::BeastClaw::IsFamily(s.weapon_family) && fitted[i] &&
            clash_shape[i].extra == 1) {
            sh = clash_shape[i];
            sh.more[0].sweep_tip = true;
        }
        static bool base_logged = std::getenv("VR_SOLID_SHAPE_LOG") == nullptr;
        if (const C::Skeleton* sk = C::Active(); !base_logged && sk != nullptr) {
            base_logged = true;
            const auto dummy = [](const C::DummyPoly& d) {
                return fmt::format("({:.4f},{:.4f},{:.4f}) forward ({:.3f},{:.3f},{:.3f}) up "
                                   "({:.3f},{:.3f},{:.3f})",
                                   d.position[0], d.position[1], d.position[2], d.forward[0],
                                   d.forward[1], d.forward[2], d.up[0], d.up[1], d.up[2]);
            };
            LOG_INFO(Core, "VR solid dump: weapon bases on their bones: right {} | left {}",
                     dummy(sk->right_weapon_base), dummy(sk->left_weapon_base));
        }
        const S::Shape& met = clash_shape[i];
        const int logged = !sh.line ? 0 : fitted[i] ? 2 + met.extra : 1;
        if (w.shape_logged[i] != logged) {
            w.shape_logged[i] = logged;
            LOG_INFO(Core, "VR solid: the {} hand: {}{}", i == C::Right ? "right" : "left",
                     sh.line ? fmt::format("its weapon from {:.0f} to {:.0f} cm out of the hand",
                                           B::Length(sh.base) * 100.0f / scale,
                                           B::Length(sh.tip) * 100.0f / scale)
                             : std::string{"the bare hand"},
                     fitted[i] ? fmt::format("; against the other weapon its {} capsule{} fitted "
                                             "to its model (reaching {:.0f} cm)",
                                             1 + met.extra, met.extra == 0 ? "" : "s",
                                             S::ReachOf(met) * 100.0f / scale)
                               : std::string{});
        }
        const B::ModelTarget& t = *in.target[i];
        target[i] = {B::ToWorld(s.frame, t.p), B::Normalize(s.frame.q * t.q)};
        if (snap) {
            w.weapon[i].Reset(); // placed again from the chest: a carried pose could be in a wall
            w.have_last[i] = false;
            w.have_solved[i] = false;
        }
        prev[i] = w.last[i];
        had[i] = w.have_last[i];
        const S::Result r = w.weapon[i].Step(target[i], safe, sh, cfg, cast);
        pose[i] = r.pose;
        if (pick_carried) {
            pose[i] = target[i];
            w.weapon[i].Reset();
        }
        solid[i] = !r.through;
        out.touching = r.contact.any && r.contact.line && !r.through && !bare[i];
        w.fingers.through[static_cast<size_t>(i)] = r.through;
        if (bare[i] && r.contact.any && !r.contact.line && !r.through) {
            w.fingers.walled[static_cast<size_t>(i)] = true;
            w.fingers.wall[static_cast<size_t>(i)] = {r.contact.point, r.contact.normal};
        }
        if (r.back) {
            LOG_INFO(Core, "VR solid: the {} hand's weapon was caught far from the controller: "
                           "back at it (clear from the chest)",
                     i == C::Right ? "right" : "left");
        }
        if (r.replaced) {
            LOG_INFO(Core, "VR solid: the {} hand's new shape met something where the weapon "
                           "rested: placed again from the chest{}",
                     i == C::Right ? "right" : "left", r.through ? " (not reached yet)" : "");
        }
        if (!feel) {
            continue;
        }
        // The contact as it feels: the controller's motion where the weapon touches.
        WW::Sample sample{};
        sample.dt = dt;
        if (r.contact.any && had[i] && dt > 0.0f) {
            if (i == C::Right && s.weapon_family == VR::BloodBlast::Family && r.contact.line &&
                !r.replaced && !r.through) {
                VR::BloodBlast::g_map_touch_ns.store(now, std::memory_order_relaxed);
            }
            const B::Vec3 local = B::Rotate(B::Conjugate(r.pose.q), r.contact.point - r.pose.p);
            const B::Vec3 v =
                (S::At(target[i], local) - S::At(prev[i], local)) * (1.0f / (dt * scale));
            sample.contact = true;
            sample.normal = r.contact.normal;
            sample.v = v;
            out.steel = r.contact.line && !wood[i]; // (wood throws no sparks)
            put(out.point, track(r.contact.point));
            put(out.normal, B::WorldToTracking(r.contact.normal, s.anchor.base_yaw, 1.0f));
            put(out.slide,
                B::WorldToTracking(B::Perp(v, r.contact.normal), s.anchor.base_yaw, 1.0f));
            if (!w.touch_logged[i]) {
                w.touch_logged[i] = true;
                LOG_INFO(Core, "VR solid: the {} hand's first contact: its {} at {:.2f} m/s, "
                               "the surface facing ({:.2f}, {:.2f}, {:.2f})",
                         i == C::Right ? "right" : "left", r.contact.line ? "weapon" : "hand",
                         B::Length(v), r.contact.normal.x, r.contact.normal.y,
                         r.contact.normal.z);
            }
        }
        const WW::Out o = w.touch[i].Step(sample);
        if (i == C::Right && s.weapon_family == 81 && (o.scraping || scrape.tracking)) {
            // Either form (the greatsword in two hands too), not the transform between them.
            const s32 style = s.arm_style;
            if (!walls || r.replaced || r.through ||
                (style != VR::Transform::StyleFormA && !VR::Transform::IsFormB(style))) {
                scrape.Cancel();
            } else {
                scrape.Measure(now, sample.contact && r.contact.line && !wood[i], o.scraping);
            }
        }
        // A bare hand's touch is skin: the presenter's softer feel, and a tick for a slow landing.
        out.skin = bare[i] ? 1 : 0;
        if (o.landed && bare[i]) {
            ++out.land_serial;
            out.land_speed = o.land_speed;
        }
        if (o.strike) {
            ++out.strike_serial;
            out.strike_speed = o.strike_speed;
            // A weapon (not a bare hand) driven into a Chalice lever's own body is a blow
            // (lever_smack.h Contact; only the Chalice Dungeons wake the lever side for it).
            if (sample.contact && r.contact.line)
                VR::Lever::Smack::Posted().PostContact({r.contact.point, o.strike_speed, now});
        }
        out.scraping = o.scraping;
        out.scrape_speed = o.scrape_speed;
        w.last[i] = target[i];
        w.have_last[i] = true;
    }
    // The two weapons against each other (the right blade's capsules or line, the left gun's line),
    // each kept to its side. With the fitted capsules, each pair of them touches from the side it
    // lay on where the two were last solved; the lines alone keep the contact's side as in 0.7.0.
    // What they meet as: steel on steel sparks and rings; a bare hand or wood in it does not.
    const WW::Meet meet = WW::MeetOf(bare[0], bare[1], wood[0], wood[1]);
    WW::Sample clash{};
    clash.dt = dt;
    float clash_press = 0.0f; // m the two are pushed into each other (the grind's force)
    float clash_apart = 0.0f; // world m Separate moved the two apart this update
    bool met = false;
    if (!(s.have_used && s.used.suppress_self_clash) &&
        mine[0] && mine[1] && solid[0] && solid[1] && clash_shape[0].line &&
        clash_shape[1].line) {
        const std::array<S::Pose, 2> was = pose;
        const bool sides = (fitted[0] || fitted[1]) && w.have_solved[0] && w.have_solved[1];
        // One bare hand against a weapon: the hand is solid and takes the whole push, the weapon
        // only its give (the user, 2026-12-01: "it should hug it and do the 2cm push"). Picked
        // afresh at each new contact from one update's wrist motion, the split jumped the weapon
        // or the hand by up to half the press whenever contact broke and caught again (2026-12-04).
        const bool one_bare = bare[C::Right] != bare[C::Left];
        const float share = one_bare ? (bare[C::Right] ? 1.0f : 0.0f)
                                     : (w.clash_met ? w.clash_share : 0.5f);
        const S::Touch k =
            S::Separate(pose[C::Right], clash_shape[C::Right], pose[C::Left], clash_shape[C::Left],
                        w.clash_met ? &w.clash_side : nullptr, S::CrossM * scale,
                        had[0] && had[1] ? &prev[C::Right] : nullptr,
                        had[0] && had[1] ? &prev[C::Left] : nullptr, share,
                        sides ? &w.solved[C::Right] : nullptr, sides ? &w.solved[C::Left] : nullptr,
                        one_bare);
        met = k.any;
        w.clash_side = k.normal;
        w.clash_share = k.a_share;
        w.fingers.passing = k.passing && (bare[0] || bare[1]);
        // (Logs: when the two are let through each other, pressed past CrossM, once a crossing.)
        if (k.passing != w.passing_logged) {
            w.passing_logged = k.passing;
            if (k.passing) {
                LOG_INFO(Core, "VR solid: the two hands' things pass through each other (pressed "
                               "past {:.1f} cm)", S::CrossM * 100.0f);
            }
        }
        if (k.any) {
            // Each pushed only where the map lets it (never into a wall); one that cannot move
            // leaves the whole push to the other, else they stay where they were.
            std::array<B::Vec3, 2> push{pose[0].p - was[0].p, pose[1].p - was[1].p};
            clash_apart = B::Length(push[C::Right] - push[C::Left]);
            // The weapon underneath, pressed far out along it, tips about its grip (below).
            S::GiveTurned tip{};
            int tipped = -1;
            // The one pressed on gives a little under the other, once they are pressed in a
            // little (weapon_wall_give_cm, weapon_wall_give_after_cm; the share kept for the
            // contact stays Separate's own).
            if (const float give = VR::Tricks::GetTrickSettings().weapon_wall_give_m; give > 0.0f) {
                S::Give g{};
                g.most = give * scale;
                g.after = VR::Tricks::GetTrickSettings().weapon_wall_give_after_m * scale;
                S::GivePushes(push[C::Right], push[C::Left], k.a_share, g);
                const int under = k.a_share >= 0.5f ? C::Left : C::Right;
                const auto u = static_cast<size_t>(under);
                // It knows where it is pressed (weapon_wall_give_turn_cm; the user, 2026-12-01:
                // "make the tip go down, or near the hilt ... the zone of pressure"): a weapon
                // (not a bare hand), by the lever arm of the touch about its grip.
                if (const float half = VR::Tricks::GetTrickSettings().weapon_wall_give_turn_m;
                    half > 0.0f && !bare[u]) {
                    tip = S::GiveTurn(push[u], was[u].p, k.point, half * scale);
                    tipped = tip.angle > 0.0f ? under : -1;
                }
                // (logs) the first few presses: how far the one underneath dips.
                const float dip = B::Length(push[u]) / scale;
                if (dip >= 0.005f && !w.give_latched && w.give_logs < 3) {
                    w.give_latched = true;
                    ++w.give_logs;
                    LOG_INFO(Core,
                             "VR solid: pressed {:.1f} cm into each other, the {} hand's {} dips "
                             "{:.1f} cm under the other (weapon_wall_give_cm {:.1f}, starting "
                             "{:.1f} cm in){}",
                             B::Length(push[0] - push[1]) * 100.0f / scale,
                             under == C::Right ? "right" : "left", bare[u] ? "palm" : "weapon",
                             dip * 100.0f, give * 100.0f, g.after * 100.0f / scale,
                             tipped < 0 ? std::string{}
                                        : fmt::format("; pressed {:.0f} cm from its grip, {:.1f} "
                                                      "deg of that is a tip about the grip",
                                                      B::Length(k.point - was[u].p) * 100.0f / scale,
                                                      tip.angle / B::Deg));
                }
            }
            std::array<bool, 2> moved{};
            for (int i = 0; i < 2; ++i) {
                pose[i] = was[i];
                if (i == tipped) {
                    const B::Quat turn = B::AxisAngle(tip.axis, tip.angle);
                    moved[i] = w.weapon[i].Push(tip.slide, shape[i], cfg, cast, pose[i], &turn);
                    if (moved[i]) {
                        continue;
                    }
                    // (Something in the way of the turn: it moves whole, as before.)
                }
                moved[i] = w.weapon[i].Push(push[i], shape[i], cfg, cast, pose[i]);
            }
            if (moved[0] != moved[1]) {
                const int i = moved[0] ? 0 : 1;
                w.weapon[i].Push(-push[1 - i], shape[i], cfg, cast, pose[i]);
            }
        }
        if (feel && k.any && had[0] && had[1] && dt > 0.0f) {
            const auto motion = [&](int i) {
                const B::Vec3 local = B::Rotate(B::Conjugate(pose[i].q), k.point - pose[i].p);
                return (S::At(target[i], local) - S::At(prev[i], local)) * (1.0f / (dt * scale));
            };
            const B::Vec3 v = motion(C::Right) - motion(C::Left);
            clash.contact = true;
            clash.normal = k.normal;
            clash.v = v;
            // The grind's press: how far the hands hold the two into each other, the whole of
            // what Separate moved them apart. (Not k.depth: with the fitted shapes that is the
            // last small step from where they were solved, 1-2 cm at most however hard the
            // press, a few mm in a rub: 2026-12-16 review.)
            clash_press = clash_apart / scale;
            s.blade.solid_point = k.point;
            w.state.clash.steel = WW::SteelOnSteel(meet); // a bare hand, wood: no sparks

            put(w.state.clash.point, track(k.point));
            put(w.state.clash.normal, B::WorldToTracking(k.normal, s.anchor.base_yaw, 1.0f));
            put(w.state.clash.slide,
                B::WorldToTracking(B::Perp(v, k.normal), s.anchor.base_yaw, 1.0f));
        }
    }
    if (met && w.meet_logged != static_cast<u8>(meet) + 1) {
        w.meet_logged = static_cast<u8>(static_cast<u8>(meet) + 1);
        LOG_INFO(Core, "VR solid: the two hands' things meet: {}", WW::MeetText(meet));
    }
    w.clash_met = met;
    w.give_latched = w.give_latched && met;
    for (int i = 0; i < 2; ++i) {
        if (mine[i]) {
            w.solved[i] = pose[i];
            w.have_solved[i] = true;
        }
    }
    // The glint follows the solved blade, including the slide along the map and any clash.
    if (feel && mine[C::Right] && s.weapon_family == 81 && solid[C::Right] &&
        shape[C::Right].line && scrape.show.load(std::memory_order_relaxed)) {
        const auto& sword = pose[C::Right];
        const auto& sh = shape[C::Right];
        scrape.blade.Store({now, track(S::At(sword, sh.base)), track(S::At(sword, sh.tip)),
                            VR::Transform::IsFormB(s.arm_style)});
    }
    s.blade.solid_fresh = feel;
    s.blade.solid = {clash.dt, clash.contact && meet != WW::Meet::Skin, clash.normal, clash.v};
    s.blade.solid.press = clash_press;
    if (meet == WW::Meet::Wood) {
        s.blade.solid.surface = VR::BladeSound::ImpactSurface(B::Weapons::FamilyOf(s.left_weapon_id));
    }
    if (feel) {
        const WW::Out oc = w.clash.Step(clash);
        w.state.clash.skin = static_cast<u8>((bare[0] ? 1 : 0) + (bare[1] ? 1 : 0));
        if (oc.landed && (bare[0] || bare[1])) {
            ++w.state.clash.land_serial;
            w.state.clash.land_speed = oc.land_speed;
        }
        if (oc.strike) {
            ++w.state.clash.strike_serial;
            w.state.clash.strike_speed = oc.strike_speed;
        }
        w.state.clash.scraping = oc.scraping;
        w.state.clash.scrape_speed = oc.scrape_speed;
    }
    // The left hand on the right weapon's handle (eased by the grip's weight) goes where it went.
    const bool ride = own[C::Left] && two > 0.0f && mine[C::Right];
    if (ride) {
        const B::ModelTarget& t = *in.target[C::Left];
        const B::Vec3 p = B::ToWorld(s.frame, t.p);
        const auto attached = VR::TwoHand::FollowWeaponCorrection(
            {target[C::Right].p, target[C::Right].q},
            {pose[C::Right].p, pose[C::Right].q}, {p, s.frame.q * t.q}, two);
        pose[C::Left] = {attached.p, attached.q};
    }
    // hand_touch: each hand's shape against the other where it is now, for the other hand's fingers.
    for (int i = 0; i < 2; ++i) {
        const auto h = static_cast<size_t>(i);
        w.fingers.bare[h] = bare[h];
        const S::Shape& sh = clash_shape[h];
        if (!hand_touch || !mine[h] || !sh.line) {
            continue;
        }
        int n = 0;
        w.fingers.caps[h][static_cast<size_t>(n++)] = {S::At(pose[h], sh.base),
                                                       S::At(pose[h], sh.tip), sh.line_r};
        // (A bare hand: its palm only, as before. Its solid fingers are only the ones out of
        // give, there one update and gone the next: not for the other hand's fingers to meet.)
        const int more = bare[h] ? std::min(sh.extra, own_caps[h] - 1) : sh.extra;
        for (int k = 0; k < std::min(more, S::MaxMore); ++k) {
            const S::Capsule& c = sh.more[static_cast<size_t>(k)];
            w.fingers.caps[h][static_cast<size_t>(n++)] = {S::At(pose[h], c.a),
                                                           S::At(pose[h], c.b), c.r};
        }
        w.fingers.cap_count[h] = n;
    }
    // melee_deflect: the right weapon's capsules where it is now (the clash shape: fitted to its
    // model when ready; not the hand's sphere), for the enemies' bullets (bloodborne_deflect.h).
    // A bare hand's palm deflects nothing.
    if (mine[C::Right] && clash_shape[C::Right].line && !bare[C::Right]) {
        const S::Shape& sh = clash_shape[C::Right];
        const S::Pose& at = pose[C::Right];
        VR::Deflect::Blade blade{};
        const auto add = [&blade](B::Vec3 a, B::Vec3 b, float r) {
            if (blade.n < VR::Deflect::MaxCapsules) {
                blade.caps[static_cast<std::size_t>(blade.n++)] = {a, b, r};
            }
        };
        add(S::At(at, sh.base), S::At(at, sh.tip), sh.line_r);
        for (int k = 0; k < sh.extra; ++k) {
            const S::Capsule& c = sh.more[static_cast<std::size_t>(k)];
            add(S::At(at, c.a), S::At(at, c.b), c.r);
        }
        VR::Bloodborne::DeflectBlade(blade, scale, !s.reused, snap, now);
    } else {
        VR::Bloodborne::DeflectNoBlade();
    }
    // VR_SOLID_SHAPES (tests): each hand's shapes where its weapon is. The weapon-clash shape
    // (authored/fitted capsules when ready) is `now` (green, =new); the wall shape is
    // `old` (red, =old), normally a line, the same pair for Beast Claw.
    static const bool debug_shapes = std::getenv("VR_SOLID_SHAPES") != nullptr;
    if (debug_shapes) {
        WW::DebugShapes d{};
        d.ns = now;
        for (int i = 0; i < 2; ++i) {
            if (!mine[i]) {
                continue;
            }
            const auto fill = [&](const S::Shape& sh, std::array<WW::ShapeCapsule, 8>& out,
                                  u8& n) {
                const auto add = [&](B::Vec3 a, B::Vec3 b, float r) {
                    if (n < out.size()) {
                        put(out[n].a, a);
                        put(out[n].b, b);
                        out[n].r = r;
                        ++n;
                    }
                };
                add(pose[i].p, pose[i].p, sh.hand_r);
                if (sh.line) {
                    add(S::At(pose[i], sh.base), S::At(pose[i], sh.tip), sh.line_r);
                }
                for (int k = 0; k < sh.extra; ++k) {
                    const S::Capsule& c = sh.more[static_cast<std::size_t>(k)];
                    add(S::At(pose[i], c.a), S::At(pose[i], c.b), c.r);
                }
            };
            WW::DebugShapes::Hand& h = d.hand[static_cast<std::size_t>(i)];
            fill(clash_shape[i], h.now, h.now_count);
            fill(shape[i], h.old, h.old_count);
        }
        WW::DebugChannel().Store(d);
    }
    // The arms hold the weapons where they are.
    for (int i = 0; i < 2; ++i) {
        if (!mine[i] && !(i == C::Left && ride)) {
            continue;
        }
        in.target[i]->p = B::ToModel(s.frame, pose[i].p);
        in.target[i]->q = B::Normalize(B::Conjugate(s.frame.q) * pose[i].q);
        s.target[i] = *in.target[i];
    }
    // A bullet deflected since the last update (bloodborne_deflect.cpp): the right weapon's strike
    // (the sparks, the thud).
    if (VR::Bloodborne::DeflectStrike k{}; VR::Bloodborne::TakeDeflectStrike(k) && mine[C::Right]) {
        WW::Touching& out = w.state.hand[C::Right];
        ++out.strike_serial;
        out.strike_speed = k.speed;
        out.steel = true;
        put(out.point, track(k.point));
        put(out.normal, B::WorldToTracking(k.normal, s.anchor.base_yaw, 1.0f));
        put(out.slide, B::Vec3{});
    }
    // hand_touch: what the fingers felt on the last update (ApplyFingerRig runs after this).
    for (size_t h = 0; h < 2; ++h) {
        const auto& hand = s.finger_feel[h];
        w.state.finger_serial[h] = hand.serial;
        w.state.finger_count[h] = bare[h] && now - hand.tap_ns < 100'000'000
                                      ? static_cast<u8>(hand.count) : 0;
        w.state.finger_drag[h] =
            bare[h] && now - hand.sample_ns < 100'000'000 ? hand.drag : 0.0f;
    }
    w.state.ns = now;
    put(w.state.anchor_head, s.anchor.head_k);
    put(w.state.anchor_eye, eye);
    w.state.anchor_yaw = s.anchor.base_yaw;
    w.state.anchor_scale = scale;
    WW::Channel().Store(w.state);
}

// blade_sounds (core/vr/blade_sounds.h), after SolidWeapons: the two weapons' lines (HandShape)
// meeting, heard through BladeSound::Director and played with the game's PlaySound where they
// meet. Torches tap, the Wooden Shield plays its recorded strikes, and only steel grinds.
// With weapon_wall on, its solid clash is what is heard; off, the weapons pass through each
// other and their lines meet here: closer than their thicknesses, or crossed over since the last
// update (a quick hit goes through in one), with the motion of the controllers where they meet.
// A left hand on the right weapon's handle (the two-handed grip) is one weapon. A snap turn and a
// stereo pair's second eye are no motion (as SolidWeapons). The hand on a lever (`lever_hand`, its
// weapon hidden) is not the hunter's to ring, as when the game has the arm (-1: none).
// Game:Main (the body's pose copy).
void BladeSounds(PoseSide& s, const u8* chr, B::BodyInput& in, bool driven, int lever_hand, s64 now) {
    namespace S = VR::Solid;
    namespace BS = VR::BladeSound;
    BladeSide& b = s.blade;
    const BS::Settings& set = BS::GetSettings();
    // The grind (blade_grind): the director's level, published on every way out (an update that
    // hears nothing new holds it; the mixer silences a level not renewed for 150 ms).
    const bool grinding = set.on && set.grind != 0 && VR::Grind::GrindReady();
    struct Publish {
        const BS::Settings& set;
        const BladeSide& b;
        bool grinding;
        s64 now;
        ~Publish() {
            // (The loop's rate follows the grind's force: BladeSound::GrindRate.)
            VR::Grind::PublishGrind({now, grinding ? b.director.Grind() : 0.0f, b.grind_pan,
                                     (set.grind == 2 ? VR::Grind::LowPitch : 1.0f) *
                                         b.director.GrindRate(),
                                     set.grind_volume});
        }
    } publish{set, b, grinding, now};
    const bool solid = VR::Tricks::GetTrickSettings().weapon_wall && s.solid.active;
    const float two = s.have_used ? std::clamp(s.used.two_hand, 0.0f, 1.0f) : 0.0f;
    std::array<bool, 2> own{};
    for (int i = 0; i < 2; ++i) {
        own[i] = driven && s.frame.valid && in.target[i].has_value() &&
                 s.arm_weight[i] >= B::DetachWatch::OwnedWeight && i != lever_hand;
    }
    if (!set.on || g_play_sound == nullptr || !own[0] || !own[1] || two > 0.0f ||
        (s.have_used && s.used.suppress_self_clash)) {
        b.have_last = false;
        b.have_side = false;
        b.solid_fresh = false;
        b.last_ns = 0;
        b.director.Step({0.2f, false, {}, {}}, set, grinding); // apart (its contact over)
        return;
    }
    const float turn =
        b.have_yaw ? std::remainder(s.anchor.base_yaw - b.yaw, 2.0f * 3.14159265f) : 0.0f;
    const bool snap = std::abs(turn) > 8.0f * B::Deg;
    b.yaw = s.anchor.base_yaw;
    b.have_yaw = true;
    if (s.reused || snap) {
        b.have_last = b.have_last && !snap;
        b.have_side = b.have_side && !snap;
        return;
    }
    const float dt = b.last_ns != 0
                         ? std::clamp(static_cast<float>(now - b.last_ns) * 1e-9f, 0.0f, 0.1f)
                         : 0.0f;
    b.last_ns = now;
    const float scale = std::max(s.anchor.world_scale, 1e-3f);
    BS::Sample sample{};
    sample.dt = dt;
    B::Vec3 point{};
    if (solid) {
        // (The lines' own motion starts afresh if weapon_wall goes off: no stale pose.)
        b.have_last = false;
        b.have_side = false;
        if (!b.solid_fresh) {
            return;
        }
        b.solid_fresh = false;
        sample = b.solid;
        point = b.solid_point;
    } else {
        std::array<S::Shape, 2> shape{};
        std::array<S::Pose, 2> pose{};
        bool wood = false;
        for (int i = 0; i < 2; ++i) {
            HandShape(s, chr, i, scale, shape[i], false, &wood);
            const B::ModelTarget& t = *in.target[i];
            pose[i] = {B::ToWorld(s.frame, t.p), B::Normalize(s.frame.q * t.q)};
        }
        const S::Shape& sr = shape[C::Right];
        const S::Shape& sl = shape[C::Left];
        if (wood) {
            sample.surface = BS::ImpactSurface(B::Weapons::FamilyOf(s.left_weapon_id));
            // Shields have a fitted clash shape but no barrel or wall-contact line.
            if (sample.surface == BS::Surface::WoodenShield && !sl.line) {
                HandShape(s, chr, C::Left, scale, shape[C::Left], true);
            }
        }
        if (!sr.line || !sl.line) {
            b.have_last = false;
            b.have_side = false;
            b.director.Step({dt, false, {}, {}}, set, grinding);
            return;
        }
        const B::Vec3 a0 = S::At(pose[C::Right], sr.base);
        const B::Vec3 a1 = S::At(pose[C::Right], sr.tip);
        const B::Vec3 b0 = S::At(pose[C::Left], sl.base);
        const B::Vec3 b1 = S::At(pose[C::Left], sl.tip);
        float ta = 0.0f;
        float tb = 0.0f;
        S::Closest(a0, a1, b0, b1, ta, tb);
        const B::Vec3 pa = B::Lerp(a0, a1, ta);
        const B::Vec3 pb = B::Lerp(b0, b1, tb);
        const B::Vec3 d = pa - pb;
        const float dist = B::Length(d);
        const float reach = sr.line_r + sl.line_r;
        // Crossed over since the last update: the side flipped where both lines go on past the
        // point (not off an end), and they are still near.
        const bool inside = ta > 0.02f && ta < 0.98f && tb > 0.02f && tb < 0.98f;
        const bool crossed = b.have_side && inside && B::Dot(d, b.side) < 0.0f &&
                             dist < 0.12f * scale;
        const bool met = dist < reach || crossed;
        const B::Vec3 across = B::Normalize(B::Cross(a1 - a0, b1 - b0),
                                            B::AnyPerpendicular(a1 - a0));
        const B::Vec3 normal = crossed ? b.side : B::Normalize(d, b.have_side ? b.side : across);
        if (dist > 1e-4f * scale) {
            b.side = d * (1.0f / dist);
            b.have_side = true;
        }
        point = B::Lerp(pa, pb, 0.5f);
        if (met && b.have_last && dt > 0.0f) {
            const auto motion = [&](int i) {
                const B::Vec3 local = B::Rotate(B::Conjugate(pose[i].q), point - pose[i].p);
                return (S::At(pose[i], local) - S::At(b.last[i], local)) * (1.0f / (dt * scale));
            };
            sample.contact = true;
            sample.normal = normal;
            sample.v = motion(C::Right) - motion(C::Left);
            sample.press = std::max(0.0f, reach - dist) / scale; // (the grind's press)
        }
        b.last = pose;
        b.have_last = true;
    }
    if (dt <= 0.0f) {
        return;
    }
    const BS::Out o = b.director.Step(sample, set, grinding);
    if (o.kind == BS::Kind::Scrape) {
        VR::DualBlades::NoteStroke(); // a rub (the split blades hone: core/vr/dual_blades.h)
    }
    if (o.grind > 0.0f && s.have_used && s.used.head_valid) {
        // Left or right of the head, as the whip's drag (the mix turns with it).
        const B::Vec3 eye = s.anchor.eye_world +
                            B::TrackingToWorld(s.used.head_p - s.anchor.head_k,
                                               s.anchor.base_yaw, s.anchor.world_scale);
        const B::Vec3 right = B::TrackingToWorld(
            B::Rotate(B::Normalize(s.used.head_q), {1.0f, 0.0f, 0.0f}), s.anchor.base_yaw, 1.0f);
        b.grind_pan = std::clamp(B::Dot(B::Normalize(point - eye), right), -0.85f, 0.85f);
    }
    if (o.kind == BS::Kind::ShieldSplit || o.kind == BS::Kind::ShieldCrush) {
        VR::ItemAudio::Play(o.kind == BS::Kind::ShieldCrush ? VR::ItemAudio::ShieldCrush
                                                           : VR::ItemAudio::ShieldSplit, now);
        return;
    }
    if (o.id < 0) {
        return;
    }
    alignas(16) std::array<float, 4> pos{point.x, point.y, point.z, 1.0f};
    u64 handle = 0;
    // BladeSound pools contain verified c-prefixed (SoundType 1) events. The native
    // animation sound-type flag must not reinterpret these IDs in the g namespace.
    constexpr s32 type = 1;
    g_play_sound(&handle, pos.data(), type, o.id);
    if (b.played < 20 || BladeSoundLog()) {
        ++b.played;
        LOG_INFO(Core, "VR blade: {} c{} (type {}) at {:.2f} m/s, {}, h={:#x}",
                 BS::KindName(o.kind), o.id, type, o.speed,
                 solid ? "the solid clash" : "the lines met", handle);
    }
}

// The bow's grip on the fist, learned at full draw (VR::Bow::HeldBow): the hold stays the player's
// own between shots. Game:Main (the body's pose copy) only.
VR::Bow::BowHold g_bow_hold{};

// Two hands on the weapon, the right one slid along it (the presenter's SupportGrip): the weapon
// moves in the hunter's right fist, the fist stays on its controller. Only R_Weapon moves, after
// the arms are solved, so his hand keeps its place and the weapon's hit dummies follow it.
void ApplyTwoHandShift(PoseSide& s) {
    if (!s.have_used || s.arm_weight[C::Right] <= 0.0f) {
        return;
    }
    const B::Vec3 shift = s.used.two_hand_weapon_shift;
    if (!B::IsFinite(shift) || B::LengthSq(shift) < 1e-10f) {
        return;
    }
    auto& weapon = s.locals[C::R_Weapon];
    weapon.t = weapon.t + B::Rotate(weapon.q, shift);
    s.out.written.set(C::R_Weapon);
}

// Keep the bow in its VR grip even with an empty string hand after firing.
// Place the game's arrow after IK when present, moving only the weapon bones. Both endpoints
// come from this stereo-paired pose, so the shaft cannot drift off the bow due to
// a newer controller sample or a freely rotating string-hand wrist.
void ApplyNativeBow(PoseSide& s, const u8* chr) {
    MeleeBowString({}, 0);
    const auto* sk = C::Active();
    const int bi = s.used.bow_hand;
    if (!sk || !VR::Bow::GetBowSettings().enabled || bi < 0 || bi > 1 ||
        s.weapon_family != 320 || !s.solved || !s.out.ok || s.arm_weight[bi] <= 0.0f) {
        return;
    }
    const bool arrow_present = s.used.bow_arrow && s.arm_weight[1 - bi] > 0.0f;
    VR::Bow::NativeGeometry geometry{};
    if (!MeleeBowGeometry(chr, geometry, arrow_present)) return;
    const bool nocked = arrow_present && s.used.bow_nocked;
    s.out.written |= VR::Bow::PoseNativeArrow(
        s.locals.data(), *sk, bi, nocked, geometry,
        VR::Bow::GetBowSettings().arrow_pitch_deg * B::Deg, g_bow_hold, arrow_present);
    if (nocked) {
        const auto& bd = bi == C::Left ? sk->left_weapon_base : sk->right_weapon_base;
        const auto& ad = bi == C::Left ? sk->right_weapon_base : sk->left_weapon_base;
        const auto bb = B::ModelOf(s.locals.data(), C::Parents.data(), C::BoneCount, bd.bone);
        const auto ab = B::ModelOf(s.locals.data(), C::Parents.data(), C::BoneCount, ad.bone);
        if (bb && ab) {
            const auto bow = B::Compose(*bb, VR::Bow::Attachment(bd));
            const auto arrow = B::Compose(B::Compose(*ab, VR::Bow::Attachment(ad)), geometry.arrow_root);
            const auto nock = arrow.t + B::Rotate(arrow.q, {0, VR::Bow::NativeNockM * arrow.s.y, 0});
            MeleeBowString(B::Rotate(B::Conjugate(bow.q), nock - bow.t), s.used.steady_ns);
        }
    }
}

// The Chikage's scabbard (vr.ini chikage_scabbard, core/vr/chikage.h). The game hangs it on dummy
// 412 (on B_Weapon_Case_spine) in every form, and its model shares the sword's frame, so both are
// judged here, on the pose about to be drawn: the sword's frame (its attach dummy on R_Weapon)
// against the scabbard's (412) in the hunter's model space. While the blade is in, the scabbard
// eases onto its curve at entry and back to its anchor on exit; only B_Weapon_Case_spine moves.
// What happened goes to the presenter (BodyEvent, BodyStatus), which
// owns the haptics, the form and the quick draw. Game:Main (the body's pose copy) only.
bool DummyAt(u8* chr, s32 id, B::Vec3& out);

struct ScabbardState {
    s32 weapon_id{-1};
    u32 space{};
    s64 burst_ns{}, clip_release_ns{};
    bool form_b{};
    VR::Chikage::Sheath sheath;
    VR::Chikage::Out out{};
    s64 last_ns{0};
    float follow{0.0f};     // 0 on the hip .. 1 along the blade
    B::QsTransform along{}; // where it last lay along the blade (model space)
    // The scabbard's fixed grip in the left weapon bone's frame, and its carry blend.
    VR::Chikage::Grab grab;
    s64 taken_ns{}; // when the left hand took it (a landed draw after this puts it away)
    VR::Chikage::HeldSwordGuide blade_guide;
    // The two hands held together while seated (Ck::TandemPose): the case's move last applied,
    // and its release back to the controller.
    B::QsTransform tandem_move{};
    B::QsTransform tandem_rel{}; // the shown sword in the live sword's frame, last seated
    float tandem_w{0.0f};        // the tandem's weight now (eased)
    B::QsTransform in_hand{};
    float carry{0.0f};
    bool at_hand{false};
    bool logged{false};
};
ScabbardState g_scabbard{};
s32 g_scabbard_request_weapon{-1};

void ApplyScabbard(PoseSide& s, const u8* chr, s64 now, bool left_available) {
    namespace Ck = VR::Chikage;
    constexpr float FollowOutS = 0.16f;
    auto& g = g_scabbard;
    // Nothing to judge it by (another weapon, no solved pose or no write in this copy, no dummy
    // 412, none of the bones): a blade that was in it has slipped out (ScabbardSlip, once: the
    // state is cleared with it, so the next frame has nothing left to send) and nothing of the
    // last sheathing is kept. (Only when there is something to clear: not every frame of every
    // other weapon.)
    const auto drop = [&g] {
        if (g.sheath.In()) {
            B::PushBodyEvent({B::BodyEventKind::ScabbardSlip});
        }
        if (g.last_ns != 0 || g.sheath.In() || g.grab.held) {
            g = {};
        }
    };
    if (!VR::Tricks::Scabbard(s.weapon_family) || !s.solved || !s.out.ok) {
        drop();
        return;
    }
    const auto* sk = C::Active();
    if (!sk || sk->katana_case.id != C::DmyIdKatanaCase) {
        drop();
        return;
    }
    const auto model = [&](int bone) {
        return B::ModelOf(s.locals.data(), C::Parents.data(), C::BoneCount, bone);
    };
    // Our own model of it only draws it (bloodborne_quickitems.cpp AddScabbard): its mouth, line
    // and length are the dummy's and Ck::SeatY / Ck::BladeM, never the model's. Without it (the
    // weapon's file could not be read or held no scabbard: logged where it is built) sheathing,
    // the coat of blood and the quick draw still work, and the game's own part is left to draw.
    const bool drawn_by_us = WeaponShape::ScabbardModel() != 0;
    if (!drawn_by_us && g_scabbard_request_weapon != s.weapon_id) {
        WeaponShape::AskScabbard();
        g_scabbard_request_weapon = s.weapon_id;
    }
    if (g.last_ns && (now < g.last_ns || now - g.last_ns >= Ck::DrawFreshNs ||
                      g.weapon_id != s.weapon_id || g.space != s.used.space_serial)) {
        g = {};
    }
    const float dt = g.last_ns && now > g.last_ns
                         ? std::min(static_cast<float>(now - g.last_ns) * 1e-9f, 0.1f) : 0.0f;
    g.weapon_id = s.weapon_id;
    g.space = s.used.space_serial;
    g.last_ns = now;
    const auto weapon = model(C::R_Weapon);
    const auto hang = model(C::B_Weapon_Case_spine);
    const auto parent = model(C::Parents[C::B_Weapon_Case_spine]);
    if (!weapon || !hang || !parent) {
        drop();
        return;
    }
    // The scabbard is ours to draw (bloodborne_quickitems.cpp AddScabbard: the game's own does
    // not show where the bone puts it): the game's part 1 never beside it. (Without our model the
    // game's part stays: a scabbard where the bone puts it rather than none.)
    if (drawn_by_us) {
        HideRightWeaponPart(const_cast<u8*>(chr), 1);
    }
    const s32 style = ReadArmStyle(chr);
    const bool form_b = style >= 3 && style <= 5;
    g.form_b = form_b;
    const auto sword_attach = VR::Bow::Attachment(form_b ? sk->right_two_hand : sk->right_weapon_base);
    const B::QsTransform sword = B::Compose(*weapon, sword_attach);
    B::QsTransform hip = B::Compose(*hang, VR::Bow::Attachment(sk->katana_case));
    // The weapon's own metres (a scaled hunter's sword and scabbard are scaled alike).
    const float k = std::max(std::abs(sword.s.y), 1e-3f);
    const B::Vec3 blade{0.0f, -1.0f, 0.0f}; // both frames: the blade runs down -Y
    // It stays where the game hangs it (beside the left hip, running back and down): the coat
    // hides every place on that side from the hunter's eyes, so it is shown through the coat
    // instead (bloodborne_quickitems.cpp AddScabbard), and from there a blade put to its mouth
    // from the stretched sword arm comes in 62 degrees off its line (within the entry angle), where a
    // mouth at the belt's front would need the hand a metre ahead of it. VR_CHIKAGE_WORN=1
    // (tests): at the belt's front instead (Ck::WornMouth), from the pelvis, in the hunter's own
    // frame, turned by the shortest way (its curve keeps its side).
    static const bool worn = [] {
        const char* const env = std::getenv("VR_CHIKAGE_WORN");
        return env != nullptr && env[0] == '1';
    }();
    if (const auto pelvis = worn ? model(C::Pelvis) : std::nullopt) {
        const B::Vec3 hung = B::Normalize(B::Rotate(hip.q, blade));
        hip.q = B::Normalize(B::FromTo(hung, Ck::WornInto) * hip.q);
        // (The frame's origin is SeatY up the line from the mouth.)
        hip.t = pelvis->t + (Ck::WornMouth - Ck::WornInto * Ck::SeatY) * k;
    }
    // The left hand (its weapon bone: the fist's middle) takes the scabbard by its upper part
    // and settles into a repeatable grip regardless of how the wrist approached the belt.
    const auto fist = model(C::L_Weapon);
    s32 goods = -1, ffx = -1;
    VR::Quick::LatestHeldItem(goods, ffx);
    // (May hold it at all, and follows its controller now: a hit or a dodge loses the second a
    // moment, which keeps a hold already made: Ck::Grab, HoldThroughS.)
    const bool left_may = goods < 0 && !form_b && fist.has_value();
    const bool left_tracked = left_available && s.arm_weight[C::Left] >= 0.999f &&
                              B::IsTracked(s.used.hand[C::Left]) &&
                              s.out.arm[C::Left].status == B::ArmStatus::Solved;
    const bool left_ok = left_may && left_tracked;
    {
        const B::Vec3 into = B::Normalize(B::Rotate(hip.q, blade));
        Ck::Reach reach = left_ok ? Ck::ReachOf(fist->t * (1.0f / k),
                                                hip.t * (1.0f / k) + into * Ck::SeatY, into)
                                  : Ck::Reach{};
        // A pocket the fist is right on (Ck::PocketFirstM, holding an item, much nearer than the
        // scabbard): that squeeze is the pocket's. Only while the scabbard is not already held.
        if (reach.close && !g.grab.held) {
            VR::Holsters::Targets pockets{};
            if (VR::Quick::LatestHolsterTargets(pockets) &&
                VR::Holsters::Fresh(pockets, now, s.used.space_serial)) {
                const B::Vec3 fist_t = B::ModelToTracking(s.anchor, s.frame, fist->t);
                const B::Vec3 mouth_m = hip.t + into * (Ck::SeatY * k);
                const B::Vec3 to_fist = fist->t - mouth_m;
                const float along = std::clamp(B::Dot(to_fist, into), 0.0f, Ck::GrabAlongM * k);
                const float to_case = B::Length(to_fist - into * along);
                for (int slot = 0; slot < VR::Holsters::ShoulderSlot; ++slot) {
                    if (pockets.layout.assignment[slot] <= 0) {
                        continue;
                    }
                    const auto& c = pockets.layout.centre[slot];
                    const float to_pocket = B::Length(B::Vec3{c.x, c.y, c.z} - fist_t);
                    if (to_pocket <= Ck::PocketFirstM && to_pocket <= Ck::PocketFirstShare * to_case) {
                        reach.close = false;
                        break;
                    }
                }
            }
        }
        g.at_hand = reach.close && !g.grab.held;
        if (g.grab.Step(reach.close, s.used.hand[C::Left].grip, left_may, left_tracked, dt)) {
            g.in_hand = Ck::HeldGrip(VR::Bow::Attachment(sk->left_weapon_base).q, k);
            LOG_INFO(Core, "VR chikage: the left hand took the scabbard");
            g.taken_ns = now;
            B::PushBodyEvent({B::BodyEventKind::ScabbardTaken, C::Left, 0, 0, now, s.weapon_id});
        }
    }
    // A landed quick draw: the scabbard back to the hip (the squeeze must open and close again
    // to take it once more).
    if (g.grab.held && g.taken_ns > 0 &&
        Ck::g_draw_hit_ns.load(std::memory_order_acquire) > g.taken_ns && !g.sheath.In()) {
        g.grab.held = false;
        LOG_INFO(Core, "VR chikage: the draw landed: the scabbard goes back to the hip");
    }
    constexpr float CarryInS = 0.06f, CarryOutS = 0.16f;
    g.carry = g.grab.held ? std::min(1.0f, g.carry + dt / CarryInS)
                          : std::max(0.0f, g.carry - dt / CarryOutS);
    B::QsTransform rest = hip;
    if (g.carry > 0.0f && fist) {
        const B::QsTransform held = B::Compose(*fist, g.in_hand);
        const float w = g.carry * g.carry * (3.0f - 2.0f * g.carry);
        rest.t = B::Lerp(hip.t, held.t, w);
        rest.q = B::Slerp(hip.q, held.q, w);
    }
    Ck::Frame f{};
    f.dt = dt;
    // A lost or rejected controller sample can still pose the model at its last location.
    // It must not arm a draw against the other hand's live movement.
    f.blade = s.arm_weight[C::Right] >= 0.999f && s.use[C::Right] == B::HandUse::Tracked &&
              s.out.arm[C::Right].status == B::ArmStatus::Solved &&
              (!g.grab.held || (g.carry >= 1.0f && s.use[C::Left] == B::HandUse::Tracked));
    f.scabbard = true;
    f.axis = B::Normalize(B::Rotate(sword.q, blade));
    f.side = B::Rotate(sword.q, {1, 0, 0});
    f.rest_axis = B::Normalize(B::Rotate(rest.q, blade));
    f.grip = sword.t * (1.0f / k);
    f.held = g.grab.held && fist;
    // The held case is fixed to the fist. Follow the visible rim through the pickup blend.
    f.anchor = rest.t * (1.0f / k) + f.rest_axis * (Ck::SeatY + (f.held ? f.hold : 0.0f));
    // (A copy in the same instant as the last steps nothing and keeps what that one found.)
    Ck::Out o = g.out;
    o.event = Ck::Event::None;
    if (dt > 0.0f) {
        o = g.sheath.Step(f, VR::Tricks::GetTrickSettings().chikage_draw_speed);
    }
    if (f.held) {
        // Keep the case on the fist. Fit the sword hand to it only in the capture region,
        // during the slide, and briefly on release. The detector above saw the tracked pose.
        g.follow = 0.0f;
        B::QsTransform fitted{};
        const bool guide_fit = g.blade_guide.Pose(f, o, g.sheath.AimWeight(), rest, sword, k, fitted);
        // Seated: the two hands in tandem (Ck::TandemPose), the left arm re-aimed to carry the case
        // by the shared move. Eased both ways, in TandemInS and out TandemReleaseS (a fast draw
        // leaves the depth's ramp within a frame: the tester, 2026-11-20, "when I pull the blade out
        // sometimes it jumps positions"); on the way out the sword keeps its last offset from the
        // live hand, fading, so it follows the swing at once.
        const float depth_in = guide_fit && o.in && g.carry >= 1.0f && g.blade_guide.capture >= 1.0f
                                   ? std::clamp((o.depth - Ck::TandemDepthM) / Ck::TandemRampM, 0.0f, 1.0f)
                                   : 0.0f;
        Ck::Tandem tandem{};
        if (depth_in > 0.0f) {
            tandem = Ck::TandemPose(sword, Ck::SwordInHeldCase(rest, o.depth, k), k);
        }
        const float want = tandem.active ? depth_in * depth_in * (3.0f - 2.0f * depth_in) : 0.0f;
        g.tandem_w = want > g.tandem_w ? std::min(want, g.tandem_w + dt / Ck::TandemInS)
                                       : std::max(want, g.tandem_w - dt / Ck::TandemReleaseS);
        if (tandem.active) {
            g.tandem_move = tandem.move;
            g.tandem_rel = B::LocalFromModel(sword, tandem.sword);
        }
        const bool moved = g.tandem_w > 0.0f && fist.has_value();
        if (!guide_fit) {
            fitted = sword; // (only the fading tandem moves it)
        }
        const B::QsTransform guided = fitted;
        if (moved) {
            B::ArmParams lp{};
            lp.pole = s.out.arm[C::Left].bendDir;
            lp.rollToPole = lp.swingToPole = lp.clavicleReach = 0.0f;
            lp.limits.maxStretch = 0.0f;
            // (A target the arm cannot reach writes nothing, and the arm would snap back to its
            // controller for that frame: the tester, 2026-11-20, "it still jumps a tiny bit". Half
            // and a quarter of the move are tried before giving up; the case and the sword follow
            // wherever the fist ends.)
            B::ArmResult larm{};
            for (const float part : {1.0f, 0.5f, 0.25f}) {
                const B::QsTransform move = B::Blend({}, g.tandem_move, g.tandem_w * part);
                const B::QsTransform left_target = B::Compose(move, *fist);
                B::ArmState ls{};
                larm = B::SolveArm(s.locals.data(), C::Parents.data(), C::BoneCount,
                                   B::HunterLeftArm(*sk), {left_target.t, left_target.q, 1.0f},
                                   lp, ls, 0.0f, 0.05f * k);
                if (larm.status == B::ArmStatus::Solved || larm.status != B::ArmStatus::TooFar) break;
            }
            for (int i = 0; i < larm.writtenCount; ++i) {
                s.out.written.set(larm.written[i]);
            }
            if (larm.status == B::ArmStatus::Solved) {
                // The case goes with the fist where the arm put it.
                if (const auto moved_fist = model(C::L_Weapon)) {
                    const B::QsTransform shift = B::Compose(*moved_fist, B::LocalFromModel(*fist, rest));
                    rest.t = shift.t;
                    rest.q = shift.q;
                }
                // Seated: the sword in the case where it now is; on the way out its last offset
                // from the live hand, fading.
                fitted = B::Blend(guided,
                                  tandem.active ? Ck::SwordInHeldCase(rest, o.depth, k)
                                                : B::Compose(sword, g.tandem_rel),
                                  g.tandem_w);
                // The seated target is already exact at full weight. While easing
                // either way the case can move independently of the sword grip.
                if (o.in && g.blade_guide.capture >= 1.0f &&
                    (!tandem.active || g.tandem_w < 1.0f)) {
                    Ck::PinToMouth(fitted, rest, o.depth, k);
                }
                fitted.s = sword.s;
            } // (else the left arm could not follow: the sword hand alone, as the guide put it)
        }
        if (guide_fit || moved) {
            // Re-aim the already solved arm, keeping its elbow plane and current bone lengths.
            // The ordinary IK has already applied the player's arm scale and shoulder reach.
            B::ArmParams params{};
            params.pole = s.out.arm[C::Right].bendDir;
            params.rollToPole = params.swingToPole = params.clavicleReach = 0.0f;
            params.limits.maxStretch = 0.0f;
            // In the case, and while its fit is still easing off (the guide's release, the
            // tandem's), the wider tolerance; a fit out of reach is tried again at half and a
            // quarter of its correction rather than dropped (a dropped fit snaps the arm back to
            // its controller for that frame).
            const bool easing = o.in || g.tandem_w > 0.0f || g.blade_guide.release > 0.0f;
            B::ArmResult arm{};
            B::QsTransform target{};
            bool reduced = false;
            for (const float part : {1.0f, 0.5f, 0.25f}) {
                reduced = part < 1.0f;
                target = B::ParentFromChild(part >= 1.0f ? fitted : B::Blend(sword, fitted, part),
                                            sword_attach);
                B::ArmState state{};
                arm = B::SolveArm(s.locals.data(), C::Parents.data(), C::BoneCount,
                                  B::HunterRightArm(*sk), {target.t, target.q, 1.0f},
                                  params, state, 0.0f, (easing ? 0.035f : 0.012f) * k);
                if (arm.status != B::ArmStatus::TooFar) break;
            }
            for (int i = 0; i < arm.writtenCount; ++i) {
                s.out.written.set(arm.written[i]);
            }
            // A missed cosmetic fit writes no arm bones. With live hands the latch
            // still follows their physical separation; the next pose can fit again.
            // An invalid rig/pose must still invalidate the interaction.
            if (arm.status != B::ArmStatus::Solved) {
                g.blade_guide.release = 0.0f;
                if (o.in && arm.status != B::ArmStatus::TooFar) {
                    g.sheath.CancelHeld();
                    g.blade_guide = {};
                    o = {};
                    o.event = Ck::Event::Slipped;
                }
            } else if (easing && arm.error > 1e-5f * k) {
                // Near the reach limit keep the best arm pose. The final wrist correction
                // remains capped even when the latched guide accepts a slightly shorter reach.
                if (const auto forearm = model(C::Parents[C::R_Hand])) {
                    const auto offset = (target.t - arm.effector) * std::min(1.0f, 0.012f * k / arm.error);
                    s.locals[C::R_Hand].t += B::Rotate(B::Conjugate(forearm->q), offset);
                }
            }
            if (o.in && g.blade_guide.capture >= 1.0f && (reduced || arm.error > 0.012f * k)) {
                if (const auto hand = model(C::R_Hand)) {
                    const auto blade_in_hand = B::Compose(s.locals[C::R_Weapon], sword_attach);
                    const auto mouth = rest.t + B::Rotate(rest.q, {0, -Ck::SeatY * k, 0});
                    const auto to_mouth = B::Rotate(B::Conjugate(hand->q), mouth - hand->t);
                    auto& wrist = s.locals[C::R_Hand].q;
                    wrist = B::Normalize(wrist * Ck::RimTurn(blade_in_hand, to_mouth, o.depth, k));
                    s.out.written.set(C::R_Hand);
                }
            }
        }
    }
    if (dt > 0.0f && o.burst) g.burst_ns = now;
    if (dt > 0.0f && o.lunge) {
        const bool close = EnemyCloseAhead(chr, Ck::LungeClearM);
        if (!close) {
            RequestChikageDash(now); // (bloodborne_melee.cpp ChikageDashTick)
        }
        B::PushBodyEvent({B::BodyEventKind::ScabbardLunge, close ? 1 : 0, o.depth, 0, now, s.weapon_id});
        LOG_INFO(Core, "VR chikage: the pull's lunge at {:.0f} cm in: {}", o.depth * 100.0f,
                 close ? "an enemy right ahead, no step" : "the step forward");
    }
    if (o.in) g.clip_release_ns = 0;
    else if (o.event == Ck::Event::Left || o.event == Ck::Event::Slipped) g.clip_release_ns = now;
    g.out = o;
    if (!g.logged) {
        g.logged = true;
        const B::Vec3 mouth = f.anchor * k;
        LOG_INFO(Core,
                 "VR chikage: the scabbard hangs with its mouth at model ({:.3f} {:.3f} {:.3f}), "
                 "pointing ({:.2f} {:.2f} {:.2f}); the sword's grip at ({:.3f} {:.3f} {:.3f}), "
                 "scale {:.3f}",
                 mouth.x, mouth.y, mouth.z, f.rest_axis.x, f.rest_axis.y, f.rest_axis.z, sword.t.x,
                 sword.t.y, sword.t.z, k);
    }
    // VR_CHIKAGE_LOG=1 (tests): twice a second, both in tracking space (where a scripted hand is
    // put) with the sword hand's controller.
    static const bool watch = std::getenv("VR_CHIKAGE_LOG") != nullptr;
    static s64 watched_ns = 0;
    if (watch && now - watched_ns >= 500'000'000) {
        watched_ns = now;
        const auto local = [&](B::Vec3 m) { return B::ModelToTracking(s.anchor, s.frame, m); };
        const B::Vec3 mouth_m = Ck::RestMouth(f) * k;
        const B::Vec3 tip_m = sword.t + (f.axis * (Ck::SeatY + Ck::BladeM) + f.side * Ck::Bend(Ck::BladeM)) * k;
        const B::Vec3 mouth = local(mouth_m), grip = local(sword.t), tip = local(tip_m);
        const B::Vec3 into = B::Normalize(local(mouth_m + f.rest_axis) - mouth);
        const B::Vec3 axis = B::Normalize(tip - grip);
        const auto& hand = s.used.hand[C::Right];
        // The left hip's pocket (the quick items' mount, tracking space) against the part of the
        // scabbard the left hand takes: both want the left grip there.
        float pocket_cm = -1.0f;
        if (VR::Holsters::Targets pockets{};
            VR::Quick::LatestHolsterTargets(pockets) && pockets.layout.valid) {
            // (The nearest of the mounted pockets: the left hand picks from each of them.)
            for (int slot = 0; slot < VR::Holsters::ShoulderSlot; ++slot) {
                if (pockets.layout.assignment[slot] <= 0) {
                    continue;
                }
                const auto& c = pockets.layout.centre[slot];
                const B::Vec3 to = B::Vec3{c.x, c.y, c.z} - mouth;
                const float along = std::clamp(B::Dot(to, into), 0.0f, Ck::GrabAlongM);
                const float cm = B::Length(to - into * along) * 100.0f;
                pocket_cm = pocket_cm < 0.0f ? cm : std::min(pocket_cm, cm);
            }
        }
        // Where the game has the scabbard's dummy now (the pose before this one).
        B::Vec3 drawn_world{};
        const B::Vec3 drawn = DummyAt(const_cast<u8*>(chr), C::DmyIdKatanaCase, drawn_world)
                                  ? local(B::ToModel(s.frame, drawn_world))
                                  : B::Vec3{};
        LOG_INFO(Core,
                 "VR chikage: WATCH mouth {:.3f} {:.3f} {:.3f} into {:.3f} {:.3f} {:.3f} | grip "
                 "{:.3f} {:.3f} {:.3f} axis {:.3f} {:.3f} {:.3f} tip {:.3f} {:.3f} {:.3f} | "
                 "controller p {:.3f} {:.3f} {:.3f} q {:.4f} {:.4f} {:.4f} {:.4f} | tip to mouth "
                 "{:.1f} cm, blade vs scabbard {:.0f} deg | {} depth {:.0f} cm follow {:.2f} form "
                 "{} | left fist {:.3f} {:.3f} {:.3f} {}{} | the game's 412 at {:.3f} {:.3f} {:.3f} | "
                 "the nearest pocket {:.0f} cm from its upper part | part bytes {:#010x}",
                 mouth.x, mouth.y, mouth.z, into.x, into.y, into.z, grip.x, grip.y, grip.z, axis.x,
                 axis.y, axis.z, tip.x, tip.y, tip.z, hand.p.x, hand.p.y, hand.p.z, hand.q.x,
                 hand.q.y, hand.q.z, hand.q.w, B::Length(tip_m - mouth_m) / k * 100.0f,
                 B::Angle(f.axis, f.rest_axis) / B::Deg, o.in ? "IN" : "out", o.depth * 100.0f,
                 g.follow, form_b ? "B" : "A", fist ? local(fist->t).x : 0.0f,
                 fist ? local(fist->t).y : 0.0f, fist ? local(fist->t).z : 0.0f,
                 g.grab.held ? "HOLDS it" : g.at_hand ? "at it" : "away",
                 left_ok ? "" : " (not yours)", drawn.x, drawn.y, drawn.z, pocket_cm,
                 RightWeaponPartBytes(chr));
    }
    using K = B::BodyEventKind;
    switch (o.event) {
    case Ck::Event::Entered:
        B::PushBodyEvent({K::ScabbardIn, -1, 0, 0, now, s.weapon_id});
        break;
    case Ck::Event::Seated:
        B::PushBodyEvent({K::ScabbardSeated, form_b ? 0 : 1, 0, 0, now, s.weapon_id});
        PlayWeaponSound(const_cast<u8*>(chr), Ck::SheatheSound);
        break;
    case Ck::Event::Bottomed:
        B::PushBodyEvent({K::ScabbardHome, -1, 0, 0, now, s.weapon_id});
        break;
    case Ck::Event::Left:
        B::PushBodyEvent({o.draw ? K::ScabbardDraw : K::ScabbardOut, o.loaded ? 1 : 0, o.speed,
                          o.power, now, s.weapon_id});
        if (o.loaded) {
            PlayWeaponSound(const_cast<u8*>(chr), Ck::DrawSound);
        }
        break;
    case Ck::Event::Slipped:
        B::PushBodyEvent({K::ScabbardSlip});
        break;
    case Ck::Event::None:
        break;
    }
    if (o.event != Ck::Event::None) {
        LOG_INFO(Core, "VR chikage: {} (depth {:.0f} cm{}; form {}; out at {:.2f} m/s, power {:.2f})",
                 o.event == Ck::Event::Entered    ? "the blade went into the scabbard"
                 : o.event == Ck::Event::Seated   ? "seated"
                 : o.event == Ck::Event::Bottomed ? "pushed home"
                 : o.event == Ck::Event::Left     ? (o.draw ? "the QUICK DRAW" : "drawn")
                                                  : "slipped off the blade's line",
                 o.depth * 100.0f, o.loaded ? ", seated" : "", form_b ? "B" : "A", o.speed,
                 o.power);
    }
    if (!f.held) {
        g.blade_guide = {};
        g.tandem_w = 0.0f; // (the case on the hip: nothing held together)
        if (o.in) {
            g.along = Ck::SlidingPose(sword, o.depth, k);
            g.follow = Ck::CaptureFollow(g.follow, dt, o.depth);
        } else {
            g.follow = std::max(0.0f, g.follow - dt / FollowOutS);
        }
    }
    // VR_CHIKAGE_SHOW=1 (tests): the scabbard always on the blade, as sheathed, wherever the sword
    // is: a picture of the sword hand then shows whether the game draws it where the bone puts it.
    static const bool show = std::getenv("VR_CHIKAGE_SHOW") != nullptr;
    if (show) {
        g.along = sword;
        g.follow = 1.0f;
    }
    // (Always posed: at rest it is worn where the eyes find it, not where the game hangs it.)
    // (Never a blend with a blade's line that was not set: carried before the first sheathing.)
    const float w = g.follow * g.follow * (3.0f - 2.0f * g.follow);
    const B::Vec3 at = w > 0.0f ? B::Lerp(rest.t, g.along.t, w) : rest.t;
    const B::Quat turn = w == 1.0f ? g.along.q : w > 0.0f ? B::Slerp(rest.q, g.along.q, w) : rest.q;
    // The bone that puts dummy 412 there: bone * attachment = the scabbard's frame.
    const B::QsTransform attach = VR::Bow::Attachment(sk->katana_case);
    B::QsTransform bone = *hang;
    bone.q = B::Normalize(turn * B::Conjugate(attach.q));
    bone.t = at - B::Rotate(bone.q, attach.t);
    const B::QsTransform local = B::LocalFromModel(*parent, bone);
    if (!B::IsFinite(local)) {
        return;
    }
    auto& out = s.locals[C::B_Weapon_Case_spine];
    out.t = local.t;
    out.q = local.q;
    s.out.written.set(C::B_Weapon_Case_spine);
}

bool FreePalm(const PoseSide& s, size_t side, s64 now);
bool Punching(size_t side, s64 now);

// Sample the finger actually drawn, including curl and wall contact. No extra
// controller locates and no changes to the hand, weapon or combat state.
bool SampleWatchTip(PoseSide& s, s64 now) {
    if (!s.frame.valid || s.weapon_id < 0 || s.weapon_family != VR::Tricks::FistFamily ||
        s.use[C::Left] != B::HandUse::Tracked || s.arm_weight[C::Left] < 0.9f ||
        s.detach[C::Right].detached || s.detach[C::Left].detached || s.used.suppress_self_clash ||
        B::LengthSq(s.used.hand[C::Right].p - s.used.hand[C::Left].p) > 0.4f * 0.4f ||
        !VR::Vitals::WatchTipRequested(now) || s.used.steady_ns <= 0 ||
        now - s.used.steady_ns >= VR::Vitals::WatchTipMaxAgeNs ||
        !B::IsTracked(s.used.hand[C::Left]) || !FreePalm(s, C::Right, now) ||
        Punching(C::Right, now)) {
        return false;
    }
    const auto tip = B::ModelOf(s.locals.data(), C::Parents.data(), C::BoneCount, C::R_Finger12);
    if (!tip) return false;
    const auto pad = tip->t + B::Rotate(tip->q, s.locals[C::R_Finger12].t * B::FingerTouch::TipShare);
    const auto world = B::ToWorld(s.frame, pad);
    if (!B::IsFinite(world)) return false;
    if (!s.watch_tip_since) s.watch_tip_since = s.used.steady_ns;
    VR::Vitals::PublishWatchTip(
        {s.used.steady_ns, s.watch_tip_since, s.used.space_serial, world.x, world.y, world.z});
    return true;
}

void ClearWatchTip(PoseSide& s) {
    s.watch_tip_since = 0;
    VR::Vitals::PublishWatchTip({});
}

void SolveBody(PoseSide& s, const u8* chr, const u8* pose, B::HkQsTransform* local, s64 now) {
    const auto& settings = B::GetBodySettings();
    s.solved = false;
    // A fresh copy holds the game's whole pose again: nothing of ours is left in it.
    s.edits_in_pose = false;
    const bool driven = s.inactive == nullptr;
    // Not driven without a change of the view (a long hitch, W not a rotation for a frame): the
    // last targets and inputs stay and the weights ease out (arm_blend_out_ms) instead of
    // snapping the arms, torso and upper body back to the animation.
    const bool easing =
        !driven && !s.view_off && s.have_inputs &&
        (s.arm_w[0].Value() > 0.0f || s.arm_w[1].Value() > 0.0f || s.body_w.Value() > 0.0f);
    if (!driven && !easing) {
        // Not driven: no write, and everything eases in again when it is.
        s.solver.Reset();
        for (size_t i = 0; i < 2; ++i) {
            s.arm_w[i].Set(false);
            s.arm_weight[i] = 0.0f;
            s.hold[i].Reset();
            s.use[i] = B::HandUse::Lost;
            s.have_target[i] = false;
            s.detach[i].Reset();
        }
        s.body_w.Set(false);
        s.body_weight = 0.0f;
        s.last_solve_ns = 0;
        s.gun_angle = {};
        s.have_inputs = false;
        return;
    }
    s.easing += easing ? 1 : 0;
    float dt = s.last_solve_ns != 0
                   ? std::clamp(static_cast<float>(now - s.last_solve_ns) * 1e-9f, 0.0f, 0.1f)
                   : 0.0f;
    if (easing) {
        // At most one game frame: the first easing frame after a long stall would otherwise take
        // the stall's 0.1 s and drop the weights at once (arm_blend_out_ms is 80 ms).
        dt = std::min(dt, std::clamp(VR::GameFrameSeconds(), 1.0f / 120.0f, 1.0f / 15.0f));
    }
    s.last_solve_ns = now;
    const float blend_in = settings.arm_blend_in_ms * 0.001f;
    const float blend_out = settings.arm_blend_out_ms * 0.001f;
    const float blade_pitch = VR::GetSettings().blade_pitch_deg;
    const B::GateOut& g = s.gate_out;
    const bool dead = g.reason == B::GateReason::Dead;
    const bool hands_fresh = s.have_used && s.hands_age_ns <= HandsMaxAgeNs;

    B::BodyInput in{};
    in.dt = dt;
    // The sample's own time and head for the hold's glitch check (a jump no hand can make, unless
    // the head jumped with it: a runtime recentre).
    const s64 sample_ns = s.used.xr_time > 0 ? s.used.xr_time : s.used.steady_ns;
    const B::HeadPose head =
        hands_fresh ? B::HeadPose{s.used.head_valid, s.used.head_p, s.used.head_q} : B::HeadPose{};
    if (s.have_used && s.used.space_serial != s.hold_space) {
        // A recenter: the held hands (and a regain's ease) move into the new tracking space.
        VR::Space::Shift shift{};
        VR::SpaceShiftBetween(s.hold_space, s.used.space_serial, shift);
        for (auto& hold : s.hold) {
            hold.MoveSpace(shift);
        }
        s.hold_space = s.used.space_serial;
    }
    // Recoil, grip alignment and the two-hand observer must see the same stance on a swap.
    s.arm_style = ReadArmStyle(chr);
    VR::Lever::HandPresentation lever_hand{};
    const bool lever_present = VR::Lever::Channel().PresentedHand(lever_hand) &&
        VR::Lever::Fresh(lever_hand.ns, now) && lever_hand.space == s.used.space_serial &&
        lever_hand.hand >= 0 && lever_hand.hand <= 1;
    for (int side = 0; side < 2; ++side) {
        const auto i = static_cast<size_t>(side);
        if (driven) {
            // A sample the XR thread stopped refreshing counts as lost (held 0.3 s first).
            B::TrackedHand hand{};
            const bool optic = side == 0 && VR::MonocularEye(s.used.space_serial, now) >= 0;
            s.use[i] = s.hold[i].Update(hands_fresh ? s.used.hand[i] : B::TrackedHand{}, now,
                                        optic ? MonocularHoldNs : HoldNs, hand, sample_ns, head);
            s.glitches += s.hold[i].rejected ? 1 : 0;
            if (s.use[i] != B::HandUse::Lost) {
                // The right hand's weapon has its own grip (weapon_grip_<weapon>, the live
                // adjust); the left hand keeps the global trims.
                if (lever_present && lever_hand.hand == side) {
                    if (side == C::Left) {
                        s.gun_angle = {};
                    }
                    // Cache the closed-fist contact points once the runtime skeleton exists.
                    static const std::array<B::Vec3, 2> centres{
                        VR::Lever::GripCentre(C::Ref(), C::Left),
                        VR::Lever::GripCentre(C::Ref(), C::Right)};
                    const int effector = side == C::Right ? C::R_Weapon : C::L_Weapon;
                    const auto handle = B::HandToModel(s.anchor, s.frame, hand,
                                                       B::DefaultGrip(side, 0.0f));
                    const auto attachment = s.levelup_pose ? s.standing_pose[effector]
                                                          : B::FromHavok(local[effector]);
                    s.target[i] = VR::Lever::ContactTarget(handle, attachment, centres[i]);
                } else {
                    B::GripTrim trim = s.grip;
                    if (side == C::Left) {
                        // Only advance the angle when actually updating this hand's target.
                        // A stowed gun, a held item or a different weapon gets the plain grip.
                        if (s.gun_mount > 0 && VR::HasHeadset()) {
                            s.gun_alignment = s.gun_calibration.Resolve(s.gun_mount, s.used.gun_aim);
                            auto target = s.gun_alignment;
                            target.pitch += VR::Gun::GetGunSettings().angle_deg.Load();
                            if (target != VR::Gun::GunAngles{} || s.gun_angle.Active()) {
                                s.gun_angle.Update(LeftWeaponOut(s.arm_style) && !HeldLeftHidden(),
                                                   target, dt);
                            }
                        }
                        trim = B::GunWeaponGrip(s.gun_angle.Degrees());
                    }
                    const B::Quat grip = side == C::Left
                        ? s.left_grip.Resolve(blade_pitch, trim.yaw_deg, trim.pitch_deg, trim.roll_deg)
                        : B::DefaultGrip(side, blade_pitch, trim.yaw_deg, trim.pitch_deg, trim.roll_deg);
                    s.target[i] = B::HandToModel(s.anchor, s.frame,
                                                 B::OffsetGrip(hand, B::TrimOffset(trim)), grip);
                    if (side == C::Left) {
                        GunKick(s.target[i], now, LeftWeaponOut(s.arm_style) ? s.left_weapon_id : -1);
                    } else {
                        MeleeBite(s.target[i], now);
                        const B::ModelTarget unkicked = s.target[i];
                        BladeKick(s.target[i], now); // a blade's shot (core/vr/bloodborne_gun.h)
                        // Both hands on it: the hand on the shaft rides the kick (the left one is
                        // placed first: side 0).
                        const float two = s.have_used ? s.used.two_hand : 0.0f;
                        if (two > 0.0f && s.have_target[C::Left] &&
                            !(lever_present && lever_hand.hand == C::Left)) {
                            s.target[C::Left] = VR::Gun::CarryKick(unkicked, s.target[i],
                                                                   s.target[C::Left], two);
                            in.target[C::Left] = s.target[C::Left];
                        }

                    }
                }
                if (side == C::Right && hands_fresh && s.used.music_box_weight > 0.0f &&
                    !(lever_present && lever_hand.hand == side)) {
                    static const auto pinch = VR::MusicBox::CrankContact(C::Ref());
                    auto contact_hand = hand;
                    contact_hand.p = s.used.music_box_contact;
                    contact_hand.q = s.used.music_box_frame;
                    const auto contact = B::HandToModel(s.anchor, s.frame, contact_hand, B::Quat{});
                    const auto attachment = s.levelup_pose ? s.standing_pose[C::R_Weapon]
                                                          : B::FromHavok(local[C::R_Weapon]);
                    const auto target = VR::MusicBox::CrankHandTarget(contact, attachment, pinch);
                    const float w = std::clamp(s.used.music_box_weight, 0.0f, 1.0f);
                    s.target[i].p = s.target[i].p + (target.p - s.target[i].p)*w;
                    s.target[i].q = B::Slerp(s.target[i].q, target.q, w);
                }
                s.have_target[i] = true;
            }
        }
        // Lost: the last target, in model space, while the arm eases back to the animation.
        const bool wanted = driven && settings.arm_ik && g.ik[i] && s.use[i] != B::HandUse::Lost;
        const bool slow = s.use[i] == B::HandUse::Lost || dead;
        s.arm_weight[i] = s.arm_w[i].Update(wanted && s.have_target[i], dt, blend_in,
                                            slow ? SlowBlendOutS : blend_out);
        if (!s.have_target[i]) {
            s.arm_w[i].Set(false);
            s.arm_weight[i] = 0.0f;
        }
        in.target[i] = s.have_target[i] ? std::optional<B::ModelTarget>{s.target[i]} : std::nullopt;
        in.arm_weight[i] = s.arm_weight[i];
        ArmWindow& window = s.arm[i];
        window.lost += s.use[i] == B::HandUse::Lost ? 1 : 0;
        window.held += s.use[i] == B::HandUse::Held ? 1 : 0;
    }
    s.body_weight =
        s.body_w.Update(driven && g.torso && (settings.torso_follow || settings.body_align), dt,
                        blend_in, dead ? SlowBlendOutS : blend_out);
    in.body_weight = s.body_weight;
    if (driven) {
        // body_height_from_head: the comfort camera's vertical smoothing (stairs, slopes) and a
        // terrain offset between its physics position and the hunter's model (camera_dip) are
        // left out of the body's height goal: only your real head's height moves him (the hands
        // stay relative to the camera you see).
        B::Vec3 eye_rel = s.anchor.eye_rel;
        s.stair_dy = 0.0f;
        if (VR::Tune::Get("body.height_from_head", settings.body_height_from_head ? 1.0f : 0.0f) !=
                0.0f &&
            std::isfinite(s.anchor.camera_dip)) {
            eye_rel.y -= s.anchor.camera_dip;
            // ... which his upper body then rides (BodyInput::stair_dy; VR_TUNE_FILE
            // body.stair_ride=0: off, the shoulders on the root as before).
            // A throw's or a visceral's rig places all of him itself (its own dip): none.
            if (VR::Tune::Get("body.stair_ride", 1.0f) >= 0.5f && !s.anchor.rig_held &&
                B::LengthSq(s.anchor.rig_offset) == 0.0f) {
                s.stair_dy =
                    B::StairRide(s.anchor.camera_dip, std::max(s.anchor.world_scale, 1e-3f));
            }
        }
        s.last_eye_m = B::RotateToModel(s.frame, eye_rel);
        // fp_ahead_m / fp_ahead_down_m: the camera leads the hunter's eyes by this much along the
        // view's heading (bloodborne_camera.cpp); his eyes stay behind it, so the whole body
        // (legs included) is that much behind the camera and nothing between them bends.
        const float ahead =
            VR::FirstPersonAheadM(s.anchor.view_pitch) * std::max(s.anchor.world_scale, 1e-3f);
        s.last_ahead_m = B::RotateToModel(
            s.frame, B::Vec3{std::sin(s.anchor.view_yaw) * ahead, 0.0f,
                             std::cos(s.anchor.view_yaw) * ahead});
        s.last_head_yaw = s.anchor.view_yaw;
        s.last_view_pitch = s.anchor.view_pitch;
        s.have_inputs = true;
    }
    if (s.frame.valid) {
        s.last_chr_yaw = B::ChrYaw(s.frame);
    }
    in.chr_yaw = s.last_chr_yaw;
    in.head_yaw = s.last_head_yaw;
    in.eye_m = s.last_eye_m - s.last_ahead_m;
    in.stair_dy = s.stair_dy;
    // All descendants of Master (legs, torso, arms and attached weapons) move
    // with the same anchor as the eye and controller targets, before the solve.
    in.rig_offset = s.frame.valid ? B::RotateToModel(s.frame, s.anchor.rig_offset) : B::Vec3{};
    in.hide = B::EffectiveBodyMode() != B::BodyMode::Full;
    B::BodyParams params = Params(settings);
    // The bent knees only while physical evasion cancels them on the hurtboxes (installed and
    // hooked to the hunter's ragdoll: the game hangs the hurtboxes on the drawn bones). Otherwise
    // the duck is the trunk's alone, as before.
    if (!VR::Bloodborne::EvasionCancelsKnees()) {
        params.knee_share = 0.0f;
    }
    // A duck: his upper body follows the camera as deep as the camera goes (head_room.h: the
    // camera's deepest drop, positional_limit_down_m, 0.80 m by default), never less than the
    // solver's own 0.60 m. With 0.60 a straight duck past it left his eyes (and shoulders) above
    // yours. VR_TUNE_FILE body.align_down_m: a fixed depth (A/B tests).
    {
        const auto& vs = VR::GetSettings();
        // The floor guard from the camera's standing eye (his own + your height's offset).
        const float down = VR::HeadRoom::DownLimit(
            vs.positional_limit_m, vs.positional_limit_down_m,
            VR::PlayerBody::StandingEyeM(VR::HeightEyeOffsetM(), vs.fp_eye_height_m));
        const float deepest =
            vs.positional ? VR::HeadRoom::MaxDrop(vs.positional_limit_m, down) : 0.0f;
        params.align_down = VR::Tune::Get(
            "body.align_down_m",
            std::max(params.align_down, deepest * std::max(s.anchor.world_scale, 1e-3f)));
    }
    // Your height (player_body.h; the page's Height and Adjust height): the camera's standing eye
    // against the hunter's (model units; exactly 0 As the hunter + 0 cm): lower, his upper body
    // comes down to your eye; higher, his arms stretch further toward hands his shoulders are
    // below; his arms k as long (k = 1 + the offset over a 167 cm person's eye height). The body's
    // offset (HeightBodyOffsetM): the camera's, except As the player your head above the origin
    // adds to it (standing up after a recenter taken bent).
    {
        const auto& vs = VR::GetSettings();
        const float eye_offset = VR::HeightBodyOffsetM();
        params.arm_scale = VR::PlayerBody::BodyScaleFor(eye_offset);
        const float world = std::max(s.anchor.world_scale, 1e-3f);
        const float game_eye = eye_offset * world;
        const float camera_eye = VR::HeightEyeOffsetM() * world;
        params.stand_drop = VR::PlayerBody::StandDrop(game_eye);
        // Taller: toward hands his shoulders are below; shorter arms (k < 1): back out to his own
        // full reach toward a hand out of theirs.
        params.rise_stretch = VR::PlayerBody::RiseStretch(game_eye, params.arm_scale) +
                              VR::PlayerBody::ShortStretch(params.arm_scale);
        // Logged on a change of the camera's by 5 mm (As the player's floor moves a little with the
        // runtime), or of the body's by 3 cm at most every 2 s (your head above the origin).
        const s64 log_now = B::SteadyNowNs();
        if (std::isnan(s.logged_game_eye) || std::abs(camera_eye - s.logged_game_eye) >= 0.005f ||
            (camera_eye == 0.0f) != (s.logged_game_eye == 0.0f) ||
            (std::abs(game_eye - s.logged_body_eye) >= 0.03f &&
             log_now - s.logged_body_ns >= 2'000'000'000)) {
            s.logged_game_eye = camera_eye;
            s.logged_body_eye = game_eye;
            s.logged_body_ns = log_now;
            LOG_INFO(Core,
                     "VR body: arms x{:.3f} (a {:.0f} cm person's{}); {} {}: the eye {:+.3f} from "
                     "the hunter's{}: {}",
                     params.arm_scale, VR::PlayerBody::StatureCm(eye_offset, vs.fp_eye_height_m),
                     params.arm_scale == 1.0f ? ", the hunter's own" : "",
                     vs.height_player ? "As the player" : "As the hunter",
                     VR::PlayerBody::AdjustText(vs.height_adjust_cm), game_eye,
                     game_eye != camera_eye
                         ? fmt::format(" (the camera's standing eye {:+.3f}, your head above "
                                       "the origin)",
                                       camera_eye)
                         : std::string{},
                     params.stand_drop > 0.0f
                         ? fmt::format("his stance {:.3f} lower", params.stand_drop)
                     : params.rise_stretch > 0.0f
                         ? fmt::format("his arms stretch up to {:.0f}% more toward hands out of "
                                       "reach",
                                       params.rise_stretch * 100.0f)
                         : std::string{"his own stance"});
        }
    }
    // Looking down: the upper body further back (body_back_down_m), so the coat and collar right
    // under the eye leave the view; level and upward views keep body_back_m.
    {
        const float t = std::clamp(
            (s.last_view_pitch - BackDownStart) / (BackDownFull - BackDownStart), 0.0f, 1.0f);
        const float down = VR::Tune::Get("body.back_down_m", settings.body_back_down_m);
        params.back += down * t * t * (3.0f - 2.0f * t);
    }
    for (int i = 0; i < C::BoneCount; ++i) {
        if (s.levelup_pose) {
            s.locals[static_cast<size_t>(i)] = s.standing_pose[static_cast<size_t>(i)];
        } else {
            s.locals[static_cast<size_t>(i)] = B::FromHavok(local[i]);
            s.standing_pose[static_cast<size_t>(i)] = s.locals[static_cast<size_t>(i)];
        }
    }
    {
        VR::FeatureCost::Scope cost{VR::FeatureCost::TwoHandObserve};
        ObserveTwoHand(s, dt, now); // the game's two-handed grip, before our edits
    }
    const bool posture_log =
        PostureLogEvery() > 0 && (s.posture_frames++ % static_cast<u64>(PostureLogEvery())) == 0;
    if (posture_log) {
        B::LocalToModel(s.locals.data(), C::Parents.data(), C::BoneCount, s.posture_model.data());
        s.posture_anim = B::MeasurePosture(s.posture_model.data());
    }
    if (!s.levelup_pose) s.standing_player = chr;
    // The hand on a lever (its fist on the handle, its weapon hidden): neither solid nor ringing.
    const int lever_held = lever_present ? lever_hand.hand : -1;
    s.lever_held = lever_held;
    // VR_UNARMED_TEST (tests: the mock cannot hold a button at a shoulder): bit 0 the left hand,
    // bit 1 the right go unarmed through the shoulder's own request, as soon as the game takes it.
    // Bits 2 and 3 (4: the left hand, 8: the right): the same, and then the shoulder forgets the
    // weapon it put away, which leaves that hand on the game's own empty slot (bare fists with
    // nothing remembered, what a tap to a slot with nothing in it gives): the bare hand there
    // must be the same bare hand (the user, 2026-12-01).
    static const int unarmed_test = [] {
        const char* v = std::getenv("VR_UNARMED_TEST");
        return v != nullptr ? std::atoi(v) & 15 : 0;
    }();
    static std::array<bool, 2> unarmed_forgot{};
    for (unsigned side = 0; unarmed_test != 0 && driven && !dead && side < 2; ++side) {
        const bool forget = (unarmed_test >> (side + 2) & 1) != 0;
        if (unarmed_forgot[side] || !((unarmed_test >> side & 1) != 0 || forget)) {
            continue;
        }
        if (!VR::Bloodborne::ShoulderUnarmed(side)) {
            VR::Bloodborne::RequestShoulderEquipment(side, true);
        } else if (forget && VR::Bloodborne::ForgetShoulderEquipment(side)) {
            unarmed_forgot[side] = true;
            LOG_INFO(Core,
                     "VR test: the {} hand's shoulder forgets the weapon it put away: that hand "
                     "is on the game's own empty slot now (bare fists, nothing remembered)",
                     side == 0 ? "left" : "right");
        }
    }
    SolidWeapons(s, chr, in, driven && !dead, lever_held, now); // weapon_wall: the weapons against the
                                                           // walls (off: returns at once)
    BladeSounds(s, chr, in, driven && !dead, lever_held, now); // blade_sounds: the two weapons ring
    CorpseHandsUpdate(s, chr, in, driven && !dead, lever_held, now); // corpse_hands: bare hands
    CorpseGripPresent(s, in, now); // ... and a holding one drawn on its corpse
    in.two_hand = s.have_used ? s.used.two_hand : 0.0f;
    if (in.two_hand > 0.0f && B::LengthSq(s.two_hand_handle) > 0.5f) {
        in.handle = s.two_hand_handle;
    }
    if (s.weapon_family == 50 && ReadArmStyle(chr) == 3 && !s.levelup_pose) {
        in.right_weapon_local = VR::TwoHand::RightHandWeaponLocal(
            s.weapon_family, 3, s.locals[C::R_Weapon], in.arm_weight[C::Right]);
    }
    if (CoopInSession())
        SocialHands(s, in, driven && !dead && !s.levelup_pose, now);
    s.out = s.solver.Solve(s.locals.data(), in, params);
    if (s.levelup_pose && s.out.ok) s.out.written.set();
    s.solved = true;
    if (posture_log && s.out.ok) {
        B::LocalToModel(s.locals.data(), C::Parents.data(), C::BoneCount, s.posture_model.data());
        LogPosture(s, in, B::MeasurePosture(s.posture_model.data()), now);
    }
    if (!s.out.ok) {
        // Nothing is written: this frame shows the game's own pose.
        ++s.failures;
        s.fail_why = s.out.fail;
        if (now - s.last_fail_log_ns >= FailLogNs) {
            s.last_fail_log_ns = now;
            LOG_WARNING(Core, "VR body: solve failed ({}); this frame keeps the game's pose",
                        s.out.fail != nullptr ? s.out.fail : "?");
        }
        return;
    }
    s.torso_max = std::max(s.torso_max, std::abs(s.out.torso_delta));
    s.shift_max = std::max(s.shift_max, B::Length(s.out.shift));
    s.residual_max = std::max(s.residual_max, s.out.eye_residual);
    for (size_t i = 0; i < 2; ++i) {
        const B::ArmResult& r = s.out.arm[i];
        ArmWindow& window = s.arm[i];
        if (r.status == B::ArmStatus::Skipped) {
            continue;
        }
        if (r.status != B::ArmStatus::Solved) {
            ++window.failed;
            continue;
        }
        ++window.solved;
        window.reached += r.reached ? 1 : 0;
        window.detached += B::Detached(r) ? 1 : 0;
        window.max_error = std::max(window.max_error, r.error);
    }
    // A tracked hand the hunter's arm cannot reach (its weapon bone more than 3 cm off the
    // controller): a tick on that hand, at most once per 0.5 s (body_haptics; not in the dry run,
    // where the game's arms are shown).
    for (int side = 0; side < 2; ++side) {
        const auto i = static_cast<size_t>(side);
        const B::ArmResult& r = s.out.arm[i];
        const u32 before = s.detach[i].count;
        const bool tick = s.detach[i].Update(s.arm_weight[i],
                                             driven && r.status == B::ArmStatus::Solved &&
                                                 s.use[i] == B::HandUse::Tracked,
                                             r.reached, r.error, now);
        if (s.detach[i].count == before) {
            continue;
        }
        ++s.arm[i].detaches;
        ++s.perf_detaches;
        // (Not while a kept hit or dodge moves his shoulders: the game did it, not your hand.)
        const bool kept = s.gate_out.kept;
        if (tick && settings.body_haptics && !DryRun() && !kept) {
            B::PushBodyEvent({B::BodyEventKind::Detached, side});
        }
        if (LogLevel() > 0) {
            LOG_INFO(Core,
                     "VR arm: {} hand detached: {:.1f} cm off the controller, stretch {:.3f}{}",
                     side == C::Right ? "R" : "L", r.error * 100.0f, r.stretch,
                     kept   ? " (kept clip: no tick)"
                     : tick ? ""
                            : " (no tick: one played less than 0.5 s ago)");
        }
    }
    // VR_TUNE_FILE body.write=0 (tests): like the dry run, the game's own pose is shown (the
    // posture log's "anim" side) while everything else runs.
    if (DryRun() || (VR::Tune::Active() && VR::Tune::Get("body.write", 1.0f) == 0.0f)) {
        return;
    }
    ApplyNativeBow(s, chr);
    ApplyTwoHandShift(s);
    ApplyScabbard(s, chr, now, hands_fresh && g.items_ok && !(lever_present && lever_hand.hand == C::Left));
    // t.xyz, q and s.xyz of the written bones; the w lanes keep what the game left there. The
    // game's own locals of those bones are kept for RestoreGame.
    for (int i = 0; i < C::BoneCount; ++i) {
        if (s.out.written.test(static_cast<size_t>(i))) {
            s.animated[static_cast<size_t>(i)] = local[i];
            B::ToHavok(s.locals[static_cast<size_t>(i)], local[i]);
        }
    }
    s.edited = s.out.written;
    LogFingers(s, local, now);
    const auto held_grip = g_scabbard.grab.held && g_scabbard.last_ns == now
                               ? HeldGripState{static_cast<u8>(G::Kind::Flask), -1} : HeldGrip();
    const bool left_gripping = held_grip.kind && held_grip.kind < static_cast<u8>(G::Kind::Count) &&
                               VR::Quick::GetQuickSettings().held_grip;
    ApplyFingerRig(s, local, now, left_gripping);
    ApplyGrip(s, local, dt, chr, held_grip, left_gripping);
    ApplyLeverGrip(s, local, now);
    ApplyMusicBoxGrip(s, local, now);
    if (!s.reused && (s.weapon_family == VR::Tricks::FistFamily || s.watch_tip_since)) {
        const bool live = driven && !dead && hands_fresh && g.items_ok && !left_gripping &&
                          lever_held < 0 && SampleWatchTip(s, now);
        if (!live && s.watch_tip_since) ClearWatchTip(s);
    }
    std::memcpy(s.written_locals.data(), local, sizeof(s.written_locals));
    s.edits_in_pose = s.edited.any();
    s.edits_chr = chr;
    s.edits_pose = pose;
    s.edits_local = local;
    ++s.writes;
    ++s.window_writes;
    if (!s.first_write_logged) {
        s.first_write_logged = true;
        LOG_INFO(Core,
                 "VR body: first write: {} bones (arm weights R {:.2f} L {:.2f}, body {:.2f}, "
                 "torso {:.1f} deg, shift {} cm, {} hidden) eye_m {} eye {} arms R {} L {}",
                 s.out.written.count(), s.arm_weight[C::Right], s.arm_weight[C::Left],
                 s.body_weight, s.out.torso_delta / B::Deg, Cm(s.out.shift), s.out.hidden,
                 Pos(in.eye_m), Pos(s.out.eye), B::ArmStatusName(s.out.arm[C::Right].status),
                 B::ArmStatusName(s.out.arm[C::Left].status));
    }
}

// A stale copy (the original skipped it) leaves our last write in the locals. When the
// first-person view is off (cinematic flat, the virtual screen, another camera), every bone we
// wrote gets the game's own local back once (the head and torso shown, the arms and torso in the
// animation's pose), so the flat screen shows the hunter whole from its first frame. The last
// sync already rebuilt the model pose (model in sync, bone flags cleared), and syncModelSpace
// (0x6C4F20) skips a pose in that state: the pose is left the way setPoseLocalSpace (0x6C49B0)
// leaves it (every bone flag 2, u16 0x0100 at +0x38: model out of sync, local in sync), so the
// next vt+0xF0 sync rebuilds the model pose from these locals.
void RestoreGame(PoseSide& s, const u8* chr) {
    if (!s.edits_in_pose || FirstPersonNow()) {
        return;
    }
    s.edits_in_pose = false;
    // Only into the pose we wrote: the same character, pose node, local array and skeleton (a load
    // that replaced the player's pose never gets another pose's locals).
    const char* why = "";
    u8* const pose = PoseNode(chr, why);
    if (pose == nullptr || chr != s.edits_chr || pose != s.edits_pose ||
        Read<const u8*>(pose + OffsetPoseSkeleton) != s.checked_skeleton) {
        return;
    }
    u8* const flags = Read<u8*>(pose + OffsetPoseFlags);
    if (Read<s32>(pose + OffsetPoseFlagsSize) != C::BoneCount || !Plausible(flags, 4)) {
        return;
    }
    auto* const local = Read<B::HkQsTransform*>(pose + OffsetPoseLocal);
    if (local != s.edits_local) {
        return;
    }
    for (int i = 0; i < C::BoneCount; ++i) {
        if (s.edited.test(static_cast<size_t>(i))) {
            local[i] = s.animated[static_cast<size_t>(i)];
        }
    }
    for (int i = 0; i < C::BoneCount; ++i) {
        std::memcpy(flags + 4 * i, &BoneFlagCopied, sizeof(BoneFlagCopied));
    }
    std::memcpy(pose + OffsetPoseSync, &SyncLocalOnly, sizeof(SyncLocalOnly));
    if (LogLevel() > 0) {
        LOG_INFO(Core,
                 "VR body: {} bones back to the game's pose (stale copy, first-person view off)",
                 s.edited.count());
    }
}

// Animation throttling can leave a fully synchronized pose from the preceding
// frame. Keep VR IK live even then, at this existing pose hook before model sync.
u8* RefreshHeldPose(PoseSide& s, const u8* chr, s64 now) {
    if (!s.edits_in_pose || !DrivenNow(now) || chr != s.edits_chr)
        return nullptr;
    const char* why = "";
    auto* pose = PoseNode(chr, why);
    if (!pose || pose != s.edits_pose ||
        Read<const u8*>(pose + OffsetPoseSkeleton) != s.checked_skeleton ||
        Read<u16>(pose + OffsetPoseSync) != 0x0101)
        return nullptr;
    auto* local = Read<B::HkQsTransform*>(pose + OffsetPoseLocal);
    auto* flags = Read<u8*>(pose + OffsetPoseFlags);
    if (local != s.edits_local || Read<s32>(pose + OffsetPoseFlagsSize) != C::BoneCount ||
        !Plausible(flags, 4))
        return nullptr;
    if (!B::RestoreHeldLocals(local, s.animated, s.written_locals, s.edited))
        return nullptr;
    for (int i = 0; i < C::BoneCount; ++i)
        std::memcpy(flags + 4 * i, &BoneFlagCopied, sizeof(BoneFlagCopied));
    std::memcpy(pose + OffsetPoseSync, &SyncLocalOnly, sizeof(SyncLocalOnly));
    s.edits_in_pose = false;
    ++s.held_refreshes;
    return pose;
}

// The frame's input (the game's animated locals), before the body edits them.
void RecordInput(PoseSide& s, const B::HkQsTransform* local) {
    if (!s.record_failed) {
        std::memcpy(s.record_frame.locals.data(), local, sizeof(s.record_frame.locals));
    }
}

// The rest of the frame, after the solve.
void Record(PoseSide& s, const std::array<float, 12>& rows, s64 now) {
    if (s.record_failed) {
        return;
    }
    if (s.record == nullptr) {
        s.record = std::fopen(RecordPath().c_str(), "wb");
        if (s.record == nullptr) {
            s.record_failed = true;
            LOG_WARNING(Core, "VR body: VR_BODY_RECORD: could not create {}", RecordPath());
            return;
        }
        std::setvbuf(s.record, nullptr, _IOFBF, 4 << 20);
        const B::RecordHeader header{};
        std::fwrite(&header, sizeof(header), 1, s.record);
        LOG_INFO(Core, "VR body: recording every fresh pose copy to {} ({} bytes a frame)",
                 RecordPath(), sizeof(B::RecordFrame));
    }
    B::RecordFrame& f = s.record_frame;
    f.steady_ns = now;
    f.w_rows = rows;
    f.anchor = s.anchor;
    f.hands = s.have_used ? s.used : B::HandsSample{};
    f.arm_weight = s.arm_weight;
    f.body_weight = s.body_weight;
    f.flags = (s.inactive == nullptr ? B::RecordAnchorActive : 0u) |
              (s.reused ? B::RecordHandsReused : 0u) | (DryRun() ? B::RecordDryRun : 0u);
    std::fwrite(&f, sizeof(f), 1, s.record);
    s.record_bytes += sizeof(f);
    if (++s.record_unflushed >= 60) {
        s.record_unflushed = 0;
        std::fflush(s.record); // a killed emulator loses at most about a second
    }
    if (s.record_bytes >= RecordMaxBytes) {
        std::fclose(s.record);
        s.record = nullptr;
        s.record_failed = true;
        LOG_INFO(Core, "VR body: recording stopped at {} MB", s.record_bytes >> 20);
    }
}

std::string ArmText(const PoseSide& s, int side) {
    const auto i = static_cast<size_t>(side);
    const char* name = side == C::Right ? "R" : "L";
    const ArmWindow& w = s.arm[i];
    const B::ArmResult& r = s.out.arm[i];
    if (!s.solved || r.status == B::ArmStatus::Skipped) {
        return fmt::format("{} w {:.2f} {} (held {} lost {})", name, s.arm_weight[i],
                           B::HandUseName(s.use[i]), w.held, w.lost);
    }
    return fmt::format("{} w {:.2f} {} {} err {:.1f}/{:.1f} mm reached {}/{} det {} (new {}) fail "
                       "{} st {:.3f} flex {:.0f} roll {:.0f} pole {:.0f} held {} lost {} p_m {} "
                       "trk {}",
                       name, s.arm_weight[i], B::HandUseName(s.use[i]), B::ArmStatusName(r.status),
                       r.error * 1000.0f, w.max_error * 1000.0f, w.reached, w.solved, w.detached,
                       w.detaches, w.failed, r.stretch, r.flex / B::Deg, r.wristRoll / B::Deg,
                       r.poleTurn / B::Deg, w.held, w.lost, Pos(s.target[i].p),
                       Pos(B::ModelToTracking(s.anchor, s.frame, s.target[i].p)));
}

std::string BodyText(const PoseSide& s) {
    if (!s.solved) {
        return "not solved";
    }
    if (!s.out.ok) {
        return fmt::format("FAILED ({})", s.out.fail != nullptr ? s.out.fail : "?");
    }
    return fmt::format("body w {:.2f} torso {:.1f} deg (max {:.1f}) shift {} cm (max {:.1f}) eye "
                       "res {:.1f} cm (max {:.1f}) hidden {} lean {:+.1f} deg (limit {:.1f})",
                       s.body_weight, s.out.torso_delta / B::Deg, s.torso_max / B::Deg,
                       Cm(s.out.shift), s.shift_max * 100.0f, s.out.eye_residual * 100.0f,
                       s.residual_max * 100.0f, s.out.hidden, s.out.lean_fwd / B::Deg,
                       s.out.lean_fwd_limit / B::Deg);
}

void LogWindow(PoseSide& s, s64 now) {
    const u64 others = g_other_calls.exchange(0, std::memory_order_relaxed);
    const u64 busy = g_busy_calls.exchange(0, std::memory_order_relaxed);
    const u32 calls = std::max(s.calls, 1u);
    std::string anchor;
    if (s.inactive != nullptr) {
        anchor = fmt::format("inactive: {}{}", s.inactive, s.solved ? " (easing out)" : "");
    } else {
        anchor = fmt::format("anchor age {} ms eye_m {} eye {} drift {} cm", s.anchor_age_ns / Ms,
                             Pos(B::RotateToModel(s.frame, s.anchor.eye_rel)),
                             B::EyeSourceName(s.eye_source), Cm(s.drift));
    }
    if (s.eye_locked != 0 || s.eye_pair != 0 || s.easing != 0 || s.glitches != 0) {
        anchor += fmt::format(" | eyes locked {} pair-first {} easing {} glitches {}", s.eye_locked,
                              s.eye_pair, s.easing, s.glitches);
    }
    std::string body;
    if (s.solved) {
        const B::GateOut& g = s.gate_out;
        body = fmt::format(" | {} | gate {}{} | {} | {} | {} {} fail {}{}", BodyText(s),
                           B::GateReasonName(g.reason),
                           g.held ? fmt::format(" {} {} {} ms", B::AnimClassName(g.owner),
                                                g.owner_id, g.owner_age_ns / Ms)
                                  : std::string{},
                           ArmText(s, C::Right), ArmText(s, C::Left),
                           DryRun() ? "dry run, solves" : "writes", s.window_writes, s.failures,
                           s.failures != 0 ? fmt::format(" ({})", s.fail_why) : std::string{});
    }
    LOG_INFO(Core,
             "VR body: pose fresh {}/{} ({:.0f}%){}{} other chrs {} busy {} | {} | hands age {} "
             "seq {}{} reuse {}{} | held animation refreshed {} pose gap max {:.1f} ms | "
             "{:.1f}/{:.1f} us",
             s.fresh, s.calls, 100.0f * static_cast<float>(s.fresh) / static_cast<float>(calls),
             s.stale != 0 ? fmt::format(" stale {} ({})", s.stale, s.stale_why) : std::string{},
             s.active != s.fresh ? fmt::format(" active {}", s.active) : std::string{}, others,
             busy, anchor,
             s.hands_age_ns >= 0 ? fmt::format("{} ms", s.hands_age_ns / Ms) : std::string{"-"},
             s.used.seq, s.used.simulated ? " (sim)" : "", s.reuses, body, s.held_refreshes,
             static_cast<double>(s.max_pose_gap_ns) * 1e-6,
             static_cast<double>(s.time_sum_ns) * 1e-3 / static_cast<double>(calls),
             static_cast<double>(s.time_max_ns) * 1e-3);
    s.window_start = now;
    s.calls = s.fresh = s.stale = s.active = s.reuses = s.window_writes = s.failures = 0;
    s.easing = s.eye_locked = s.eye_pair = s.glitches = s.held_refreshes = 0;
    s.torso_max = s.shift_max = s.residual_max = 0.0f;
    s.time_sum_ns = s.time_max_ns = s.max_pose_gap_ns = 0;
    s.arm = {};
}

void FinishCall(PoseSide& s, s64 start) {
    const s64 end = B::SteadyNowNs();
    s.time_sum_ns += end - start;
    s.time_max_ns = std::max(s.time_max_ns, end - start);
    if (LogLevel() == 0) {
        return;
    }
    if (s.window_start == 0) {
        s.window_start = end;
    } else if (end - s.window_start >= WindowNs) {
        LogWindow(s, end);
    }
}

// What the presenter needs (haptics, ghost hands, the grip adjust). `driven`: our edits are in
// the hunter's pose this frame (never in the dry run).
// Trial-only numerical diagnostics: final weapon-bone orientation against its IK target.
// File I/O and FK only run with an explicit path, for at most 180 seconds.
void TraceHandBones(const PoseSide& s, s64 now, bool driven) {
    static const char* path = std::getenv("VR_HAND_BONE_TRACE");
    if (!path || !driven || !s.frame.valid || !s.have_used) return;
    static bool done = false;
    static std::FILE* file = nullptr;
    static s64 start = 0;
    static unsigned frames = 0;
    if (done) return;
    if (!file) {
        file = std::fopen(path,"w");
        if (!file) { done = true; return; }
        start = now;
        std::fprintf(file,"steady_ns,xr_time,seq,hand,weight,detached,have_target,target_qx,target_qy,target_qz,target_qw,bone_qx,bone_qy,bone_qz,bone_qw,solve_status,weapon_written,ik_requested,solver_ok,target_px,target_py,target_pz,bone_px,bone_py,bone_pz,two_hand\n");
    }
    if (now-start > 180'000'000'000LL) { std::fclose(file); file=nullptr; done=true; return; }
    for (int side=0; side<2; ++side) {
        const auto bone=B::ModelOf(s.locals.data(),C::Parents.data(),C::BoneCount,
                                   side==C::Right ? C::R_Weapon : C::L_Weapon);
        if (!bone) continue;
        const auto a=B::Normalize(s.target[side].q), b=B::Normalize(bone->q);
        std::fprintf(file,"%lld,%lld,%llu,%d,%.6f,%d,%d,%.8f,%.8f,%.8f,%.8f,%.8f,%.8f,%.8f,%.8f,%d,%d,%d,%d,%.7f,%.7f,%.7f,%.7f,%.7f,%.7f,%.6f\n",
            static_cast<long long>(now),static_cast<long long>(s.used.xr_time),
            static_cast<unsigned long long>(s.used.seq),side,s.arm_weight[side],
            s.detach[side].detached,s.have_target[side],a.x,a.y,a.z,a.w,b.x,b.y,b.z,b.w,
            static_cast<int>(s.out.arm[side].status),
            s.out.written.test(side==C::Right ? C::R_Weapon : C::L_Weapon),
            s.gate_out.ik[side],s.out.ok,s.target[side].p.x,s.target[side].p.y,s.target[side].p.z,
            bone->t.x,bone->t.y,bone->t.z,s.used.two_hand);
    }
    if (++frames%60==0) std::fflush(file);
}

void PublishStatus(PoseSide& s, s64 now, bool driven) {
    TraceHandBones(s,now,driven);
    B::BodyStatus status{};
    status.grab_eye = s.grab_eye;
    if (driven && !DryRun()) status.throw_placement = s.throw_placement;
    status.seq = ++s.status_seq;
    status.steady_ns = now;
    status.gun_mount = s.gun_mount;
    status.gun_angles = s.gun_angle.Degrees();
    status.driven = driven && !DryRun();
    status.kos_ritual_start_ns = s.kos_ritual_start_ns;
    status.kos_ritual_sample_ns = s.kos_ritual_sample_ns;
    for (size_t i = 0; i < 2; ++i) {
        // A kept hit or dodge: the arm is drawn yours, but nothing uses it before the game's
        // cancel window (items, the crank: as when the game had it).
        const bool waits = s.gate_out.kept && !s.gate_out.attack_ok[i];
        status.drawn_weight[i] = status.driven ? s.arm_weight[i] : 0.0f;
        status.arm_weight[i] = waits ? 0.0f : status.drawn_weight[i];
        status.detached[i] = status.driven && s.detach[i].detached;
        status.tracked[i] = s.use[i] != B::HandUse::Lost;
    }
    status.items_ok = s.gate_out.items_ok;
    status.transform_interrupted = B::PhysicalTransformInterrupted(s.gate_out);
    status.weapon_id = s.weapon_id >= 0 ? s.weapon_id : -1;
    status.weapon_slot = s.weapon_slot;
    status.left_weapon_slot = s.left_weapon_slot;
    status.weapon_family = s.weapon_id >= 0 ? s.weapon_family : -1;
    const bool scabbard_enabled = VR::Tricks::Scabbard(status.weapon_family);
    if (!scabbard_enabled) g_scabbard_request_weapon = -1;
    if (g_scabbard.last_ns && (!scabbard_enabled || !status.driven || status.weapon_id != g_scabbard.weapon_id ||
                               now - g_scabbard.last_ns >= VR::Chikage::DrawFreshNs)) {
        g_scabbard = {};
    }
    status.scabbard_form_b = g_scabbard.form_b;
    status.scabbard_clip_release_ns = g_scabbard.clip_release_ns;
    status.scabbard_pose_ns = g_scabbard.last_ns;
    status.scabbard_in = g_scabbard.out.in;
    status.scabbard_loaded = g_scabbard.out.loaded;
    status.scabbard_build = g_scabbard.out.build;
    status.scabbard_depth = g_scabbard.out.depth;
    status.scabbard_near = g_scabbard.at_hand;
    status.scabbard_held = g_scabbard.grab.held;
    SetScabbardHand(status.scabbard_held ? status.scabbard_pose_ns : 0);
    status.left_weapon_family = s.left_weapon_id >= 0 ? B::Weapons::FamilyOf(s.left_weapon_id) : -1;
    // A right-hand weapon's voice line the first time it comes to hand (core/vr/weapon_voice.h):
    // one compare while that weapon is unchanged.
    VR::WeaponVoice::Tick(status.weapon_family, now);
    status.guard_serial = s.guard_serial;
    status.guard_clip = s.guard_clip;
    // Physical evasion: leaning counts in idle, locomotion, your attacks, guard and items; never
    // while the game moves the body on its own.
    const B::GateOut& g = s.gate_out;
    const char* block = nullptr;
    switch (g.reason) {
    case B::GateReason::Dead:
        block = "dead";
        break;
    case B::GateReason::Throw:
        block = "throw";
        break;
    case B::GateReason::Ladder:
        block = "ladder";
        break;
    case B::GateReason::Event:
        block = "event";
        break;
    default:
        break;
    }
    // The VR heading (core/vr/bloodborne_facing.cpp) leaves him to the animations that place him
    // themselves; a dodge, a hit or an item keeps it (the game's lock-on keeps its target there
    // too).
    status.facing_block = block;
    if (block == nullptr && g.held) {
        switch (g.owner) {
        case B::AnimClass::Dodge:
            block = "dodge";
            break;
        case B::AnimClass::Grabbed:
            block = "grabbed";
            status.facing_block = block;
            break;
        case B::AnimClass::Damage:
            block = "damage";
            break;
        case B::AnimClass::Death:
            block = "death";
            status.facing_block = block;
            break;
        case B::AnimClass::Event:
            block = "event anim";
            status.facing_block = block;
            break;
        default:
            break;
        }
    }
    // Easing out (not driven, our edits still in the pose): the hurtboxes keep the game's.
    status.roomscale_yaw = s.frame.valid ? B::ChrYaw(s.frame) : 0.0f;
    status.roomscale_ok = status.driven && s.inactive == nullptr && block == nullptr &&
                          !g.held && !g.switching && s.roomscale_idle;
    status.roomscale_why = status.roomscale_ok     ? ""
                           : !status.driven        ? "the body is not driven"
                           : s.inactive != nullptr ? "the body is inactive"
                           : block != nullptr      ? block
                           : g.held                ? "an animation holds the arms"
                           : g.switching           ? "a weapon switch"
                                                   : s.roomscale_idle_why;
    status.evade_ok = status.driven && s.inactive == nullptr && block == nullptr;
    status.evade_block = block != nullptr ? block : (status.evade_ok ? "" : "body not driven");
    if (status.driven && s.frame.valid) {
        // (The slide without the bent knees: they took `knee` of it back into the hips, published
        // as knee_lift, so the hurtboxes cancel the knees in full and the slide as the duck did.)
        const B::Vec3 shift =
            B::RotateToWorld(s.frame, s.out.shift - B::Vec3{0.0f, s.out.knee, 0.0f});
        status.upper_shift = {shift.x, shift.y, shift.z};
        const B::Vec3 lift = B::RotateToWorld(s.frame, B::Vec3{0.0f, s.out.knee, 0.0f});
        status.knee_lift = {lift.x, lift.y, lift.z};
        const B::Vec3 lean = B::RotateToWorld(s.frame, s.out.lean_eye);
        status.upper_lean = {lean.x, lean.y, lean.z};
        const B::Vec3 hips = B::RotateToWorld(s.frame, s.out.hips);
        status.hips_move = {hips.x, hips.y, hips.z};
        for (std::size_t k = 0; k < 2; ++k) {
            const B::Vec3 knee = B::RotateToWorld(s.frame, s.out.knee_move[k]);
            status.knee_move[k] = {knee.x, knee.y, knee.z};
        }
        if (s.out.knee > 0.0f) {
            // The legs' turns in world axes: R q R^-1 (R the frame's rotation, its columns the
            // model axes in world; scale divided out).
            const auto& R = s.frame.R;
            const B::Quat frame_q = B::FromBasis(B::Normalize(B::Vec3{R[0], R[3], R[6]}),
                                                 B::Normalize(B::Vec3{R[1], R[4], R[7]}),
                                                 B::Normalize(B::Vec3{R[2], R[5], R[8]}));
            for (std::size_t k = 0; k < 4; ++k) {
                const B::Quat w = B::Normalize(frame_q * s.out.knee_turn[k] * B::Conjugate(frame_q));
                status.knee_turn[k] = {w.x, w.y, w.z, w.w};
            }
        }
        for (std::size_t k = 0; k < 9; ++k) {
            status.chr_frame[k] = s.frame.R[k];
        }
        status.chr_frame[9] = s.frame.t.x;
        status.chr_frame[10] = s.frame.t.y;
        status.chr_frame[11] = s.frame.t.z;
        // Tests (VR_EVADE_LOG=4): the drawn pose's joints for the hurtbox pictures.
        static const bool test_joints = [] {
            const char* level = std::getenv("VR_EVADE_LOG");
            return level != nullptr && std::atoi(level) >= 4;
        }();
        if (test_joints) {
            static constexpr std::array<int, 24> TestJoints = {
                C::Pelvis,     C::L_Thigh,    C::L_Calf,    C::L_Foot,    C::L_Toe0,    C::R_Thigh,
                C::R_Calf,     C::R_Foot,     C::R_Toe0,    C::Spine,     C::Spine1,    C::Spine2,
                C::Neck,       C::Head,       C::L_Clavicle, C::L_UpperArm, C::L_Forearm, C::L_Hand,
                C::R_Clavicle, C::R_UpperArm, C::R_Forearm, C::R_Hand,    C::UpperPos,  C::Root};
            static thread_local std::array<B::QsTransform, C::BoneCount> model{};
            if (B::LocalToModel(s.locals.data(), C::Parents.data(), C::BoneCount, model.data())) {
                for (std::size_t k = 0; k < TestJoints.size(); ++k) {
                    const B::Vec3 t = model[static_cast<std::size_t>(TestJoints[k])].t;
                    status.test_joints[3 * k] = t.x;
                    status.test_joints[3 * k + 1] = t.y;
                    status.test_joints[3 * k + 2] = t.z;
                }
            }
        }
        // A kept hit or dodge: that shift and lean only bring the shoulders under your head for
        // the arms; the hurtboxes keep the game's animation (VR_TUNE_FILE body.hurt_anim=0: they
        // follow the drawn trunk, as before).
        status.look_only = g.kept && VR::Tune::Get("body.hurt_anim", 1.0f) != 0.0f;
        status.cam_ahead_m = s.out.cam_ahead;
        status.cam_above_m = s.out.cam_above;
        status.cam_side_m = s.out.cam_side;
    }
    if (status.driven && s.frame.valid && VR::Quick::GetQuickSettings().holster_mode != 0) {
        if (const auto* sk = C::Active()) {
            // Only the two short ancestor chains, not a second full-skeleton FK pass.
            const auto pelvis =
                B::ModelOf(s.locals.data(), C::Parents.data(), C::BoneCount, C::Pelvis);
            const auto chest =
                B::ModelOf(s.locals.data(), C::Parents.data(), C::BoneCount, C::Spine2);
            if (pelvis && chest) {
                const auto bind = [&](int bone) {
                    const auto& q = sk->model[bone].q;
                    return B::Quat{q[0], q[1], q[2], q[3]};
                };
                status.mounts.frame = {VR::BodyMounts::OfBone(*pelvis, bind(C::Pelvis)),
                                       VR::BodyMounts::OfBone(*chest, bind(C::Spine2))};
                // Skinning/dummies retain the character transform from this pose update.
                // Publish it with the bones; a newer ChrCtrl transform can lead the body.
                status.mounts.character = s.frame;
                status.mounts.space = s.used.space_serial;
                status.mounts.valid = true;
            }
        }
    }
    u64 contact_drain_word = 0;
    // The left arm's anatomy for a stab: the left hand's Blood Vial ours, or the right hand's
    // empty syringe out (its stab gate needs the same zones and the right grip; without it the
    // syringe never injected, the user's headset run, 2026-11-04).
    VR::BloodDraw::Scene syringe{};
    const bool syringe_out = VR::BloodDraw::LatestActive(now, syringe);
    if (status.driven && s.frame.valid && s.out.ok &&
        (HeldVialOurs(now, contact_drain_word) || syringe_out)) {
        auto locals = s.locals;
        // Visibility shrink must not shrink the anatomical head target.
        for (auto& local : locals)
            if (local.s.x == B::HiddenScale && local.s.y == B::HiddenScale &&
                local.s.z == B::HiddenScale) local.s = {1,1,1};
        std::array<B::QsTransform, C::BoneCount> posed{};
        B::LocalToModel(locals.data(), C::Parents.data(), C::BoneCount, posed.data());
        auto& anatomy = status.injection_body;
        anatomy.valid = true;
        anatomy.ns = now;
        anatomy.space = s.used.space_serial;
        anatomy.scale = 1.f / std::max(s.anchor.world_scale, .01f);
        anatomy.grip_valid = B::IsTracked(s.used.hand[C::Left]);
        anatomy.grip_p = s.used.hand[C::Left].p;
        anatomy.grip_q = s.used.hand[C::Left].q;
        anatomy.right_grip_valid = B::IsTracked(s.used.hand[C::Right]);
        anatomy.right_grip_p = s.used.hand[C::Right].p;
        anatomy.right_grip_q = s.used.hand[C::Right].q;
        for (size_t i = 0; i < VR::VialContact::Bones.size(); ++i)
            anatomy.p[i] = B::ModelToTracking(s.anchor, s.frame,
                                             posed[VR::VialContact::Bones[i]].t);
        // Centre of the thumb pad, just beyond its last joint, for the syringe cap.
        const auto& thumb = posed[C::L_Finger02];
        anatomy.p[26] = B::ModelToTracking(s.anchor, s.frame,
            thumb.t + B::Rotate(B::Normalize(thumb.q), B::Vec3{.012f,0,0}));
        if (s.used.head_valid) {
            // Headset exterior: 12 cm radius, centred 2 cm behind the eyes.
            anatomy.p[5] = s.used.head_p+B::Rotate(B::Normalize(s.used.head_q),
                                                  B::Vec3{0,0,.02f});
        }
    }
    status.daze = static_cast<u8>(VR::Daze::LevelOf(g));
    status.stun_clip = VR::HitStun::StunClip(g);
    B::PublishBodyStatus(status);
}

// The time budget (body_budget_us): every call's work (not the logs or the recording) into 5 s
// windows; two windows over it in a row turn the body off. A summary line every 60 s, always.
void CheckBudget(PoseSide& s, s64 work_ns, s64 now) {
    const float budget = B::GetBodySettings().body_budget_us;
    ++s.perf_calls;
    s.perf_sum_ns += work_ns;
    s.perf_max_ns = std::max(s.perf_max_ns, work_ns);
    if (budget > 0.0f && static_cast<float>(work_ns) > budget * 1000.0f) {
        ++s.perf_over;
    }
    const B::BudgetWindow w = s.budget.Add(work_ns, now, budget);
    if (w.closed && w.over) {
        LOG_WARNING(Core,
                    "VR body: over the time budget: {:.0f} us a pose copy on average (max {:.0f} "
                    "us, {} of {} calls over) in the last 5 s, budget body_budget_us={:.0f} ({} "
                    "of {} windows in a row)",
                    w.avg_us, w.max_us, w.over_calls, w.calls, budget, w.over_windows,
                    B::BudgetGuard::WindowsToDisable);
        if (w.exceeded) {
            Disable(fmt::format("over the time budget: {:.0f} us a pose copy on average for {} "
                                "windows of 5 s, body_budget_us={:.0f}",
                                w.avg_us, w.over_windows, budget));
        }
    }
    if (s.perf_start == 0) {
        s.perf_start = now;
    } else if (now - s.perf_start >= PerfLogNs) {
        const u64 calls = std::max<u64>(s.perf_calls, 1);
        LOG_INFO(Core,
                 "VR body: perf {:.0f} s: {} pose copies, body work avg {:.1f} us max {:.1f} us "
                 "(budget {:.0f} us, {} calls over), {} writes, {} detaches",
                 static_cast<double>(now - s.perf_start) * 1e-9, s.perf_calls,
                 static_cast<double>(s.perf_sum_ns) * 1e-3 / static_cast<double>(calls),
                 static_cast<double>(s.perf_max_ns) * 1e-3, budget, s.perf_over,
                 s.writes - s.perf_writes, s.perf_detaches);
        s.perf_start = now;
        s.perf_calls = s.perf_over = s.perf_detaches = 0;
        s.perf_sum_ns = s.perf_max_ns = 0;
        s.perf_writes = s.writes;
    }
}

void MainPoseWritten(u8* chr) {
    auto& s = Pose();
    const s64 now = B::SteadyNowNs();
    if (s.last_pose_call_ns != 0) {
        s.max_pose_gap_ns = std::max(s.max_pose_gap_ns, now - s.last_pose_call_ns);
    }
    s.last_pose_call_ns = now;
    ++s.calls;
    if (!s.first_logged) {
        s.first_logged = true;
        LOG_INFO(Core, "VR body: first main-player pose copy, player={} vtable={} thread '{}'",
                 fmt::ptr(chr), Rva(Read<u8*>(chr)), Common::GetCurrentThreadName());
    }
    const char* why = "";
    u8* pose = FreshPose(chr, why);
    const bool fresh_animation = pose != nullptr;
    if (!pose && std::strcmp(why, "sync state") == 0)
        pose = RefreshHeldPose(s, chr, now);
    if (pose == nullptr) {
        if (!s.grab_eye.own_throw) {
            s.grab_eye = {}; // (a throw's last sample stays: GrabCamera::Fresh ages it out)
        }
        // The original skipped the copy: the locals are last frame's (ours where we wrote).
        ++s.stale;
        s.stale_why = why;
        std::array<float, 12> rows{};
        B::ChrFrame frame{};
        if (ReadWorld(chr, rows)) {
            B::ChrFrameFromRows(rows, frame);
        }
        s.eyes.NoteCopy(frame, now);
        RestoreGame(s, chr);
        PublishStatus(s, now, s.solved && s.out.ok && DrivenNow(now));
        CheckBudget(s, B::SteadyNowNs() - now, now);
        FinishCall(s, now);
        return;
    }
    s.grab_eye = {};
    if (!ValidateSkeleton(s, pose)) {
        return;
    }
    s.fresh += fresh_animation ? 1 : 0;
    if (LogLevel() > 0 && !s.map_checked) {
        s.map_checked = true;
        CheckBoneMap(chr);
    }
    std::array<float, 12> rows{};
    s.frame = {};
    if (ReadWorld(chr, rows)) {
        B::ChrFrameFromRows(rows, s.frame);
        // The game owns the pose in third person. Reuse its validated frame for the fog wake.
        if (s.frame.valid && VR::FlatFirstPerson() && VR::GetDisplayMode() == VR::DisplayMode::Screen) {
            FlatPoseTick(chr, s.frame);
        }
        // W as it is drawn: the game applies the heading in his physics module (the facing's turn,
        // the game's own) to W after this copy, so the arms are placed in that frame (MockXR
        // 2026-10-18: that heading is W's at render to 0.000 deg over every turning frame; W read
        // here was up to 5 deg behind: the hands carried into each turn, then settling).
        float phys = 0.0f;
        if (s.frame.valid && PhysicsYawNow(phys)) {
            const float world = B::ChrYaw(s.frame);
            const float d = std::remainder(phys - world, 2.0f * 3.14159265f);
            if (std::abs(d) > 1e-5f &&
                (std::abs(d) < 0.6f || (VR::FlatFirstPerson() &&
                                        MatchesFlatIdleTurn(chr, now, world, phys)))) {
                const float c = std::cos(d), sn = std::sin(d);
                std::array<float, 12> turned = rows;
                for (int k = 0; k < 3; ++k) {
                    turned[k] = c * rows[k] + sn * rows[8 + k];
                    turned[8 + k] = -sn * rows[k] + c * rows[8 + k];
                }
                B::ChrFrame drawn{};
                if (B::ChrFrameFromRows(turned, drawn) &&
                    std::abs(std::remainder(B::ChrYaw(drawn) - phys, 2.0f * 3.14159265f)) < 1e-3f) {
                    s.frame = drawn;
                    ++s.drawn_heading;
                }
            }
        }
    }
    UpdateWeapon(s, chr);
    // Read native throw entry before predicting the eye/root for this pose.
    const B::GateSignals signals = ReadGate(s, chr);
    Gather(s, now, signals.visceral_freehand && signals.throw_valid &&
                   (signals.throw_state & 1) != 0 && signals.hp_valid && signals.hp > 0);
    // Who owns the arms: stepped on every fresh copy (driven or not), so the ring's ids and the
    // holds stay current.
    if (s.new_count > 0) {
        s.posture_anim_id = s.new_anims[s.new_count - 1].id;
    }
    const auto walk_class = B::ClassifyAnim(s.posture_anim_id);
    // (Not the move-cancel bit: the game raises it only in a clip's cancelable tail, never while
    // standing idle, so it kept the walk from ever starting from a stand; the classes are the
    // check: an idle or walking clip, no event, throw or ladder.)
    s.roomscale_idle = signals.ring_valid && signals.cancel_valid &&
                      signals.hp_valid && signals.hp > 0 && signals.event_valid &&
                      !signals.event && signals.throw_valid && signals.throw_state == 0 &&
                      signals.ladder_valid && signals.ladder == -1 &&
                      (walk_class == B::AnimClass::Idle || walk_class == B::AnimClass::Locomotion);
    s.roomscale_idle_why =
        s.roomscale_idle                                  ? ""
        : !signals.ring_valid                             ? "the animation ring is not read"
        : !signals.cancel_valid                           ? "the cancel windows are not read"
        : !signals.hp_valid || signals.hp <= 0            ? "dead or HP unread"
        : !signals.event_valid || signals.event           ? "an event animation"
        : !signals.throw_valid || signals.throw_state != 0 ? "a throw"
        : !signals.ladder_valid || signals.ladder != -1   ? "a ladder"
                                                          : "the animation is not idle or walking";
    s.gate_out = s.gate.Step(signals, now);
    // Read only on a fresh pose: republishing a stale pose must not extend the effect.
    // Milkweed can swap the equipped Parasite for hidden families 400/410.
    const bool kos = s.weapon_family == 380 || s.weapon_family == 400 || s.weapon_family == 410;
    const bool ritual = kos && signals.ring_valid &&
        signals.hp_valid && signals.hp > 0 && s.gate_out.held &&
        s.gate_out.owner_id == 156046000 &&
        (s.gate_out.reason == B::GateReason::None || s.gate_out.reason == B::GateReason::Anim);
    s.kos_ritual_start_ns = ritual ? now - s.gate_out.owner_age_ns : 0;
    s.kos_ritual_sample_ns = now;
    // Keep the player's last standing pose during the Doll's known kneel sequence.
    // The guest animation/event still runs to completion; only this main-player
    // render pose changes. NPCs, root motion, and the level-up script stay untouched.
    const bool was_levelup_pose = s.levelup_pose;
    s.levelup_pose = signals.event_valid && signals.event &&
        s.gate_out.reason == B::GateReason::Event &&
        (VR::Cinematic::IsLevelUpKneel(s.gate_out.owner_id) ||
         VR::Cinematic::IsLevelUpKneel(s.posture_anim_id)) && s.standing_player == chr;
    if (s.levelup_pose != was_levelup_pose) {
        LOG_INFO(Core, "VR body: Doll level-up standing pose {} (clip {})",
                 s.levelup_pose ? "on" : "off", s.posture_anim_id);
    }
    if (s.levelup_pose) {
        s.gate_out.ik = {true, true};
        s.gate_out.torso = true;
        s.gate_out.attack_ok = {false, false};
        s.gate_out.kept = true;
    }
    if (s.gate_out.throw_released) {
        LOG_INFO(Core,
                 "VR arm: the grab's / visceral's cancel window: your arms back (swings, shots, "
                 "items) while its throw state plays on (cinematic_release)");
    }
    LogNewAnims(s, s.gate_out);
    if (AnimLog() && signals.cancel_valid &&
        (signals.allow != s.last_allow || signals.move_ok != s.last_move)) {
        s.last_allow = signals.allow;
        s.last_move = signals.move_ok;
        const B::GateOut& g = s.gate_out;
        LOG_INFO(Core,
                 "VR anim: cancel allow {:#x} (R1/R2 {} L2 {}) move {} | held {} {} {} ms | arms "
                 "R {} L {}{}{}{}",
                 signals.allow, (signals.allow & B::AllowRightAttack) != 0 ? 1 : 0,
                 (signals.allow & B::AllowLeftAttack) != 0 ? 1 : 0, signals.move_ok ? 1 : 0,
                 g.held ? B::AnimClassName(g.owner) : "-", g.owner_id, g.owner_age_ns / Ms,
                 Owner(g.ik[C::Right]), Owner(g.ik[C::Left]),
                 g.switching ? " | weapon switch: swings and shots wait" : "",
                 g.kept ? fmt::format(" | kept: attack R {} L {}",
                                      g.attack_ok[C::Right] ? "ok" : "waits",
                                      g.attack_ok[C::Left] ? "ok" : "waits")
                        : std::string{},
                 g.released != nullptr ? fmt::format(" (released: {})", g.released)
                                       : std::string{});
    }
    if (LogLevel() > 0 && s.gate_out.changed) {
        LogGateEdge(s.gate_out);
    }
    auto* const local = Read<B::HkQsTransform*>(pose + OffsetPoseLocal);
    // RefreshHeldPose also restores verified, untouched animation locals. Sampling those
    // keeps a throttled animation attached to its current character transform.
    const bool victim =
        VR::GetSettings().vr_grab_attacks &&
        VR::GrabCamera::Victim(signals.throw_valid, signals.throw_state) &&
        (s.gate_out.reason == B::GateReason::Throw || s.gate_out.reason == B::GateReason::Dead);
    // A freehand throw the hunter performs (a visceral, riposte, backstab): the camera holds
    // your place (GrabCamera::ThrowCamera) until the throw state clears (past the cancel window
    // too), or another clip takes over (a dodge or an attack out of the cancel window).
    const bool throwing = signals.visceral_freehand && signals.throw_valid &&
                          (signals.throw_state & 1) != 0 &&
                          s.gate_out.reason != B::GateReason::Dead;
    if (!throwing) {
        s.throw_seen = false;
        s.throw_over = false;
    } else if (s.gate_out.reason == B::GateReason::Throw) {
        s.throw_clip = s.gate_out.owner_id; // the throw's clip, while the throw holds the arms
    } else if (s.throw_seen && s.gate_out.owner_id != s.throw_clip) {
        s.throw_seen = false;
        s.throw_over = true; // (not again until this throw is over)
    }
    if (s.frame.valid && throwing && !s.throw_over) {
        // The model faces -Z. The victim's root: read as the hunter's own (its ChrCtrl must
        // point back to it; the rows must be a rotation).
        s.grab_eye = {{}, now, true, true};
        s.grab_eye.facing = B::RotateToWorld(s.frame, B::Vec3{0.0f, 0.0f, -1.0f});
        std::array<float, 12> rows{};
        B::ChrFrame victim_frame{};
        if (const u8* const target = VisceralPullVictim(chr);
            target != nullptr && ReadWorld(target, rows) &&
            B::ChrFrameFromRows(rows, victim_frame)) {
            s.grab_eye.victim = victim_frame.t;
            s.grab_eye.victim_valid = true;
        }
        s.throw_seen = true;
    } else if (s.frame.valid && victim) {
        if (const auto* skeleton = C::Active()) {
            std::array<B::QsTransform, C::BoneCount> untouched{};
            for (size_t i = 0; i < untouched.size(); ++i) {
                untouched[i] = B::FromHavok(local[i]);
            }
            if (const auto head = B::ModelOf(untouched.data(), C::Parents.data(),
                                            C::BoneCount, C::Head)) {
                const auto& e = skeleton->eye_center_on_head;
                const auto eye = VR::GrabCamera::Eye(s.frame, *head, {e[0], e[1], e[2]});
                s.grab_eye = {eye, now, B::IsFinite(eye)};
            }
        }
    }
    // Decide the artificial camera and whole-body placement before IK. The
    // renderer consumes this exact decision; there is no second clearance cast.
    s.throw_placement = {};
    if (s.throw_player != chr) {
        s.throw_controller.Reset();
        s.throw_player = chr;
    }
    if (VisceralStageEnabled()) {
        s.throw_controller.Reset();
        s.anchor.rig_offset = {};
        s.anchor.rig_held = false;
        if (s.inactive == nullptr &&
            VisceralStagePlacement(now, s.anchor.world_scale, s.throw_placement)) {
            s.anchor.eye_world = s.throw_placement.base + s.anchor.head_offset;
            s.anchor.eye_rel = s.anchor.eye_world - (s.frame.t + s.drift);
            s.anchor.rig_offset = s.throw_placement.root - (s.frame.t + s.drift);
            s.anchor.rig_held = true;
            s.anchor.camera_dip = s.throw_placement.base.y - s.throw_placement.root.y -
                VR::GetSettings().fp_eye_height_m * s.anchor.world_scale;
        }
    } else if (s.inactive != nullptr || !VR::GetSettings().dodge_camera) {
        s.throw_controller.Reset();
        s.anchor.rig_offset = {};
        s.anchor.rig_held = false;
    } else {
        VR::Combat::VisceralHold receipt{};
        (void)VR::Combat::VisceralHoldChannel().Load(receipt);
        auto policy = VR::GrabCamera::SelectSample(s.grab_eye, receipt,
                                                  signals.visceral_freehand, now);
        // Native ThrowState may clear before the finishing animation. The camera
        // receipt still owns that tail, and its retained victim still needs clearance.
        if (policy.valid && policy.own_throw && !policy.victim_valid) {
            policy.facing = B::RotateToWorld(s.frame, B::Vec3{0, 0, -1});
            std::array<float, 12> victim_rows{};
            B::ChrFrame victim_frame{};
            if (const u8* target = VisceralPullVictim(chr);
                target && ReadWorld(target, victim_rows) && B::ChrFrameFromRows(victim_rows, victim_frame)) {
                policy.victim = victim_frame.t;
                policy.victim_valid = true;
            }
        }
        if (policy.valid && !policy.own_throw) {
            s.throw_controller.Reset(); // incoming grabs use their animated eye
            s.anchor.rig_offset = {};
            s.anchor.rig_held = false;
        } else {
            const auto scale = s.anchor.world_scale;
            const bool advance = !B::ReuseHands(s.anchor) || s.anchor_age_ns > 250'000'000;
            s.throw_placement = s.throw_controller.Step(
                s.frame.t + s.drift, s.anchor.chr_t, s.anchor.unheld_base,
                s.anchor.head_offset, policy, scale, advance, now,
                [&](B::Vec3 eye) {
                    return CastVisceralSurface(VisceralPullVictim(chr), eye,
                                               policy.victim, policy.facing, scale);
                });
            if (s.throw_placement.valid) {
                s.anchor.eye_world = s.throw_placement.base + s.anchor.head_offset;
                s.anchor.eye_rel = s.anchor.eye_world - (s.frame.t + s.drift);
                s.anchor.rig_offset = s.throw_placement.root - (s.frame.t + s.drift);
                s.anchor.rig_held = s.throw_placement.holding;
                s.anchor.camera_dip = s.throw_placement.base.y - s.throw_placement.root.y -
                    VR::GetSettings().fp_eye_height_m * scale;
            }
        }
    }
    if (const auto* skeleton=C::Active()) {
        // Before IK overrides: the physics capsule stays flat, but Master hops.
        PublishJumpLift(B::FromHavok(local[C::Master]).t.y-
                        skeleton->local[C::Master].t[1],now);
    }
    if (!RecordPath().empty()) {
        RecordInput(s, local);
    }
    SolveBody(s, chr, pose, local, now);
    if (s.watch_tip_since && !s.edits_in_pose) ClearWatchTip(s);
    PublishStatus(s, now, s.solved && s.out.ok);
    CheckBudget(s, B::SteadyNowNs() - now, now);
    if (!RecordPath().empty()) {
        Record(s, rows, now);
    }
    if (LogLevel() > 0) {
        std::scoped_lock lock{g_snapshot_mutex};
        g_snapshot.ns = now;
        g_snapshot.chr = chr;
        g_snapshot.w = rows;
        std::memcpy(g_snapshot.locals.data(), local, sizeof(g_snapshot.locals));
        g_snapshot.wrote = s.solved && s.out.ok && !DryRun();
        for (size_t i = 0; i < 2; ++i) {
            g_snapshot.arm_weight[i] = s.solved ? s.arm_weight[i] : 0.0f;
            g_snapshot.arm_solved[i] =
                s.solved && s.out.ok && s.out.arm[i].status == B::ArmStatus::Solved;
            g_snapshot.target[i] = s.target[i];
        }
        g_snapshot.right_family = B::Weapons::FamilyOf(s.weapon_id);
        g_snapshot.left_family = B::Weapons::FamilyOf(s.left_weapon_id);
    }
    if (LogLevel() >= 2) {
        if (const u32 marks = B::MarkCount(); marks != s.marks_seen) {
            s.marks_seen = marks;
            s.detail_until_ns = now + DetailNs;
            LOG_INFO(Core, "VR body: MARK {}: one line per frame for 2 s", marks);
        }
        if (now < s.detail_until_ns) {
            std::string state = "active";
            if (s.inactive != nullptr) {
                state = s.inactive;
            } else {
                state = BodyText(s) + " | " + ArmText(s, C::Right) + " | " + ArmText(s, C::Left);
            }
            LOG_INFO(Core, "VR body: frame {} | hands age {} ms{} | gate {} | {}", s.anchor.record,
                     s.hands_age_ns / Ms, s.reused ? " reused" : "",
                     B::GateReasonName(s.gate_out.reason), state);
        }
    }
    FinishCall(s, now);
}

// Slot path: the wrapper's post call for every PlayerIns pose copy (rdi = the character). The
// held vial (core/vr/bloodborne_held.h) ticks here for the main player too, also while the body
// is disabled (with no arm gate then).
// BodyLateRootFix's shift of the whole hunter (Master's local) for one frame's render, and where
// it went (the render-camera hook and the pose copy run on the same loop thread).
struct LateFix {
    bool on{false};
    const u8* chr{nullptr};
    const u8* pose{nullptr};
    B::HkQsTransform* local{nullptr};
    float before[3]{};
    float after[3]{};
    u32 checks{0}; // log mode: GetDmyPolyMtx seen following the shift (the first few)
};
LateFix g_late_fix;

// Takes the shift back out before anything reads the pose again: unless a fresh copy has replaced
// Master since (it holds just what the shift left), it gets its value from before the shift. Only
// on `main`, the main player now (a load that replaced him leaves the old one's memory alone).
void UndoLateFix(const u8* main) {
    auto& f = g_late_fix;
    if (!f.on) {
        return;
    }
    f.on = false;
    const char* why = "";
    u8* const pose = f.chr != nullptr && f.chr == main ? PoseNode(f.chr, why) : nullptr;
    if (pose == nullptr || pose != f.pose || Read<B::HkQsTransform*>(pose + OffsetPoseLocal) != f.local) {
        return;
    }
    auto& m = f.local[C::Master];
    if (m.t[0] != f.after[0] || m.t[1] != f.after[1] || m.t[2] != f.after[2]) {
        return; // a fresh copy since
    }
    std::memcpy(m.t, f.before, sizeof(f.before));
    u8* const flags = Read<u8*>(pose + OffsetPoseFlags);
    if (Read<s32>(pose + OffsetPoseFlagsSize) == C::BoneCount && Plausible(flags, 4)) {
        for (int i = 0; i < C::BoneCount; ++i) {
            std::memcpy(flags + 4 * i, &BoneFlagCopied, sizeof(BoneFlagCopied));
        }
        std::memcpy(pose + OffsetPoseSync, &SyncLocalOnly, sizeof(SyncLocalOnly));
    }
}

// ---- Co-op: the VR player's arms on the other players' screens (TRIAL) ---------------------------
// The game's netcode sends where a hunter stands and which animation plays; his arms as his hands
// drive them go beside it (core/vr/coop_pose.h, the P2P side channel). Sender: our own arm targets
// after the solve, in his model space. Receiver: the newest frame on the other PlayerIns whose
// place matches it, through an arm solver of its own (the same IK, no torso, nothing hidden).
// coop_arms=0 / VR_COOP_ARMS=0: neither sends nor shows.
// One slot per other player (the address his frames come from): up to four.
struct CoopSession {
    s64 since{};
    u64 revision{};
};
struct CoopPeer {
    u32 addr{0};
    u16 port{0};
    VR::Coop::Frame frame{};
    VR::Coop::HandTrack track{}; // his hands frame by frame, drawn between buffered samples
    VR::Coop::SessionHello hello{};
    s64 hello_ns{}, peer_since{};
    CoopSession session{};
    VR::Coop::StaggerHello stagger{};
    s64 stagger_ns{};
    VR::Coop::DifficultyHello difficulty{};
    s64 difficulty_ns{};
    VR::Coop::ModeHello mode{}; // his Arcade mode, if he hosts (coop_pose.h ModeHello)
    s64 mode_ns{};
    u32 hunter_handle{};
    bool confirmed_hunter{};
    CoopVial::Pulse vial_glow{};
    s64 at_ns{0};
    bool have{false};
    const u8* chr{nullptr}; // the one hunter these frames are drawn on (game thread, under the mutex)
    s64 chr_seen_ns{0};     // his last pose copy here (he is alive in this game: the held item's draw)
    // The Chikage's scabbard bone (B_Weapon_Case_spine's local) as his build carries it.
    B::QsTransform scabbard{};
    u8 scabbard_seq{0};
    s64 scabbard_ns{0};
    B::QsTransform scabbard_shown{};
    bool scabbard_have_shown{false};
    s64 scabbard_shown_ns{0};
};
struct CoopRemote {
    std::mutex mutex;
    std::array<CoopPeer, 4> peer{};
    u64 received{0};
    int active_peers{};
    VR::Coop::HunterObservations observations;
};
CoopRemote g_coop_remote;
std::atomic<bool> g_coop_plain{false};
std::atomic<bool> g_coop_all_ours{false}; // a partner is here and every one of them sends frames
std::atomic<bool> g_coop_in_session{false}; // the game is sending to another player now
std::atomic<s64> g_coop_newest_ns{0}; // last frame from anyone
std::atomic<s64> g_vial_glow_until{0}; // a flat partner sends poses only twice a second

// The raw targets stay untouched for melee, item use and the outgoing pose. Only
// the two IK solves see the separation, so a peer can never push our controller.
namespace Touch = VR::Coop::Touch;
struct SocialSlot {
    SeqLock<Touch::SocialPose> pose;
    SeqLock<Touch::SocialPush> push;
    bool pushed{}; // main player's pose hook only
};
std::array<SocialSlot,4> social;

bool FreePalm(const PoseSide& s, size_t side, s64 now) {
    if (!s.have_used || static_cast<int>(side) == s.lever_held || s.gate_out.switching ||
        !s.gate_out.ik[side] || s.use[side] != B::HandUse::Tracked ||
        !B::IsTracked(s.used.hand[side]) || s.corpse_grip_w[side] > 0.f ||
        s.used.two_hand > 0.f || s.used.music_box_weight > 0.f ||
        s.arm_weight[side] < B::DetachWatch::OwnedWeight)
        return false;
    if (side == C::Right) {
        VR::BloodDraw::Scene syringe{};
        return s.weapon_family == VR::Tricks::FistFamily && !VR::BloodDraw::LatestActive(now, syringe);
    }
    if (B::Weapons::FamilyOf(s.left_weapon_id) != VR::Tricks::FistFamily)
        return false;
    if (s.weapon_family == VR::Tricks::FistFamily)
        return true;
    if (s.arm_style < 0 || s.arm_style == 2 || s.arm_style == 3)
        return false;
    if (s.arm_style == 4 || s.arm_style == 5) {
        const auto* weapon = B::Weapons::FindFamily(s.weapon_family);
        return weapon && !VR::Tricks::LeftPartWeapon(weapon->variation);
    }
    return true;
}

// A punch uses the actual fist bone for its hitbox. Keep its native position
// during an attack, even when the hand would otherwise meet a partner's.
bool Punching(size_t side, s64 now) {
    VR::Combat::MeleeWindow window{};
    const bool have = side == C::Left ? VR::Combat::LatestMeleeWindowLeft(window)
                                      : VR::Combat::LatestMeleeWindow(window);
    return have && window.open && now - window.ns <= 250 * Touch::Ms;
}

Touch::Hand WorldPalm(const B::ChrFrame& frame, const B::ModelTarget& target,
                      const std::array<B::QsTransform, C::BoneCount>& locals, size_t side, u8 bits) {
    const auto& bones = side == C::Right ? G::RightFingers : G::LeftFingers;
    const auto& weapon = locals[side == C::Right ? C::R_Weapon : C::L_Weapon];
    const auto q = B::Normalize(frame.q * target.q * B::Conjugate(weapon.q));
    const auto wrist = B::ToWorld(frame, target.p) - B::Rotate(q, weapon.t);
    const auto base = [&](size_t f) {
        return wrist + B::Rotate(q, locals[static_cast<size_t>(bones[f][0])].t);
    };
    // The centre of the curled fingers is on the palm side of the knuckle plane.
    const auto* sk = C::Active();
    if (!sk) return {};
    static const auto centres = std::array{VR::Lever::GripCentre(*sk, C::Left),
                                          VR::Lever::GripCentre(*sk, C::Right)};
    return Touch::Palm(wrist, base(1), base(2), base(4),
                       wrist + B::Rotate(q, centres[side]), bits);
}

void RemoteHands(size_t slot, s64 since, u32 actor, s64 stamp, s64 now,
                 const B::ChrFrame& frame, const Coop::Frame& f,
                 const std::array<B::QsTransform, C::BoneCount>& locals, B::BodyInput& in) {
    auto& peer = social[slot];
    Touch::SocialPose pose{since, stamp, actor};
    Touch::SocialPush push{};
    const bool have = peer.push.Load(push, 2) && push.since == since && push.actor == actor &&
                      now >= push.stamp && now - push.stamp < 80 * Touch::Ms;
    for (size_t i = 0; i < 2; ++i) {
        if (!in.target[i] || !(f.fingers[i] & Coop::FingersValid) ||
            (i == C::Left && (f.held || (f.flags & Coop::VialInHand)))) continue;
        pose.hand[i] = WorldPalm(frame, *in.target[i], locals, i, f.fingers[i]);
        if (have) in.target[i]->p += B::RotateToModel(frame, push.offset[i]);
    }
    peer.pose.Store(pose);
}

void SocialHands(PoseSide& s, B::BodyInput& in, bool active, s64 now) {
    static Touch::Group group;
    static std::array<B::Vec3, 2> correction{};
    static s64 sample{};
    static bool tracking{};
    std::array<Touch::Hand, 2> mine{};
    if (active && s.frame.valid && s.have_used && now >= s.used.steady_ns &&
        now - s.used.steady_ns < 120 * Touch::Ms) {
        for (size_t i = 0; i < 2; ++i) {
            const auto& c = s.used.fingers[i];
            if (!in.target[i] || c.weight < .5f || !FreePalm(s, i, now))
                continue;
            if (i == C::Left) {
                s32 goods = -1, ffx = -1;
                VR::Quick::LatestHeldItem(goods, ffx);
                if (goods > 0 || HeldVialInHand(now)) continue;
            }
            mine[i] = WorldPalm(s.frame, *in.target[i], s.locals, i,
                                Coop::PackFingers(c.thumb, c.index, c.grip));
        }
    }
    const bool have = mine[0].Valid() || mine[1].Valid();
    if (!tracking && !have) return;
    if (!have || !s.reused || sample != s.used.steady_ns) {
        tracking = have;
        sample = s.used.steady_ns;
        std::array<Touch::SocialPose,4> poses{};
        for (size_t p = 0; p < social.size(); ++p)
            social[p].pose.Load(poses[p], 2);
        const auto result = group.Step(mine, poses, now, [now](size_t side) {
            return Punching(side, now);
        });
        correction = result.shift;
        for (unsigned i = 0; i < 2; ++i) Touch::Signal(i, result.cue[i], now);
        Touch::left_offer.store(result.offer ? now : 0, std::memory_order_relaxed);
        for (size_t p = 0; p < social.size(); ++p) {
            auto& peer = social[p];
            const auto& push = result.push[p];
            const bool moved = B::LengthSq(push.offset[0]) + B::LengthSq(push.offset[1]) > 0;
            if (peer.pushed || moved) peer.push.Store(push);
            peer.pushed = moved;
        }
    }
    for (size_t i = 0; i < 2; ++i)
        if (mine[i].Valid()) in.target[i]->p += B::RotateToModel(s.frame, correction[i]);
}

// Every build that can draw a VR player's arms says so with its frames (a flat one sends empty
// ones): more players the game is sending to than frames coming back for 4 s = one who cannot.
bool CoopNotePeers(s64 now, const u8* chr) {
    // A peer of the game for PlainAfterNs with no frame of his in the last 3 s cannot draw our
    // arms (a build without the feature). The wait covers his join and loading, when his build
    // sends nothing yet.
    constexpr s64 PlainAfterNs = 15'000'000'000;
    std::array<Libraries::Net::P2PSidePeerInfo, 8> peers{};
    const int n = Libraries::Net::P2PSidePeerList(peers.data(), static_cast<int>(peers.size()));
    static s64 hp_next_ns = 0;
    static VR::Coop::HpReconnectGrace hp_grace;
    const bool hp_due = now >= hp_next_ns;
    using namespace Libraries::Np::NpMatching2;
    static constexpr RoomRoster empty_room{};
    // Keep the membership through a load even when no packets are flowing.
    const auto snapshot = hp_due ? std::optional{CurrentRoomAuthority()} : std::nullopt;
    const RoomRoster& room = snapshot ? *snapshot : empty_room;
    using Classic = VR::Coop::ClassicParty;
    auto classic_owner = room.local_owner ? Classic::Owner::Local : Classic::Owner::Silent;
    int capable = 0, classic_able = 0, classic_agreeing = 0;
    VR::Coop::SessionHello host{};
    VR::Coop::DifficultyVotes votes;
    const auto classic_members = Classic::Members(room.partner_count);
    s64 roster_since = room.local_since, last_join = room.local_since;
    for (size_t i = 0; i < std::min(room.partner_count, room.partners.size()); ++i) {
        roster_since = std::max(roster_since, room.partners[i].since_ns);
        last_join = std::max(last_join, room.partners[i].joined_ns);
    }
    bool plain = false;
    int with = 0;
    if (n > 0) {
        std::lock_guard lock(g_coop_remote.mutex);
        g_coop_remote.active_peers = n;
        for (int i = 0; i < n; ++i) {
            bool has = false;
            for (const auto& p : g_coop_remote.peer) {
                const auto& peer = peers[static_cast<size_t>(i)];
                if (p.have && p.addr == peer.addr_nbo && p.port == peer.port_nbo &&
                    p.at_ns >= peer.first_ns) {
                    has = true;
                    if (hp_due && room.room && p.hello.room == room.room &&
                        p.hello_ns >= peer.first_ns && now - p.hello_ns < 3'000'000'000 &&
                        room.AcceptsHello(p.addr, p.port, p.hello_ns)) {
                        ++capable;
                        const bool owner = !room.local_owner && p.addr == room.addr && p.port == room.port;
                        if (p.stagger.owner == owner &&
                            p.stagger.Matches(room.room, classic_members, p.stagger_ns,
                                              std::max<s64>(last_join, peer.first_ns), now) &&
                            room.AcceptsHello(p.addr, p.port, p.stagger_ns)) {
                            ++classic_able;
                            classic_agreeing += p.stagger.all;
                            if (owner)
                                classic_owner = p.stagger.all ? Classic::Owner::Confirmed
                                                              : Classic::Owner::Pending;
                        }
                        if (p.difficulty.Matches(room.room, room.partner_count, p.difficulty_ns,
                                                 std::max<s64>(roster_since, peer.first_ns), now) &&
                            room.AcceptsHello(p.addr, p.port, p.difficulty_ns))
                            votes.Note(p.difficulty, owner);
                        if (owner) {
                            host = p.hello;
                        }
                    }
                    break;
                }
            }
            with += has;
            plain |= !has && now - peers[static_cast<size_t>(i)].first_ns > PlainAfterNs;
        }
    }
    g_coop_all_ours.store(n > 0 && with == n, std::memory_order_relaxed);
    SeamlessNotePeers(now, peers.data(), n); // (a boss kill keeps the session: bloodborne_seamless.cpp)
    // (Held 5 s past the last sight of a peer: the list drops a player this game has not sent to for
    // 3 s, a load, and a visceral's slowed world must not come on in that gap.)
    static s64 peers_seen_ns = 0;
    if (n > 0) {
        peers_seen_ns = now;
    }
    const bool in_session = n > 0 || (peers_seen_ns != 0 && now - peers_seen_ns < 5'000'000'000) ||
                            SeamlessKept(); // (a kept session through his load)
    if (g_coop_in_session.exchange(in_session, std::memory_order_relaxed) != in_session) {
        LOG_INFO(Core, "VR coop: {}", in_session ? "another player is in this game: a visceral no longer slows the rest of the world"
                                            : "alone again: a visceral slows the world as before");
    }
    // The enemies' health with a partner (core/vr/bloodborne_tuning.h), twice a second.
    if (hp_due) {
        constexpr s64 interval = 500'000'000;
        const s64 previous_tick = hp_next_ns - interval;
        hp_next_ns = now + interval;
        // Arcade mode (core/vr/assist_settings.h): the room's host decides for everyone in it,
        // by the mode he started with.
        const RoomRoster& mode_room = room;
        if (mode_room.room && n && mode_room.local_owner) {
            const auto wire =
                VR::Coop::ModeHello{mode_room.room, VR::Assists::live.SessionArcade()}.Encode();
            Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
        }
        static VR::Coop::GuestMode mode;
        if (mode.heard.room || (mode_room.room && !mode_room.local_owner)) {
            if (mode.Begin(mode_room, ReadModeVisit(now), now)) {
                std::lock_guard lock(g_coop_remote.mutex);
                for (const auto& p : g_coop_remote.peer) {
                    if (p.have)
                        mode.Observe(mode_room, p.addr, p.port, p.mode, p.mode_ns);
                }
            }
        }
        const int host_mode = mode.Effective(mode_room, now);
        if (const int was = VR::Assists::live.HostArcade(); was != host_mode) {
            VR::Assists::live.SetHostArcade(host_mode);
            const char* const now_playing =
                VR::Assists::live.Arcade() ? "Arcade" : "Soulslike Experience";
            LOG_INFO(Core, "VR coop: {}",
                     host_mode < 0
                         ? fmt::format("our own mode again: {}", now_playing)
                         : fmt::format("the host plays {}: we play {}{}",
                                       host_mode ? "Arcade" : "Soulslike Experience", now_playing,
                                       host_mode && !VR::Assists::live.Eligible()
                                           ? " (Arcade is first person with motion controls only)"
                                           : ""));
        }
        const bool supported = CanApplyCoopHp();
        // The summon handshake opens a transport link before room admission.
        // Count the same roster for votes, readiness and reconnect grace.
        std::array<u64, 8> endpoints;
        int admitted = 0;
        for (int i = 0; i < n; ++i) {
            const auto& peer = peers[i];
            if (room.AcceptsHello(peer.addr_nbo, peer.port_nbo, now))
                endpoints[admitted++] = (static_cast<u64>(peer.addr_nbo) << 16) | peer.port_nbo;
        }
        static Classic classic_party;
        const unsigned classic_guests = classic_party.Select(
            now, supported && room.owner_member ? room.room : 0, classic_members, admitted,
            capable, classic_able, classic_agreeing, last_join, classic_owner, room.owner_member);
        const bool ready = supported && room.owner_member &&
                           VR::Coop::AllHpPeersReady(room.partner_count, admitted, capable);
        const auto local = LocalCoopHpPolicy(room.local_owner && ready ? room.partner_count : 0);
        const auto requested = room.room && supported
            ? VR::Coop::ParseDifficulty(VR::GetSettings().coop_difficulty)
            : VR::Coop::Difficulty::Custom;
        VR::Coop::DifficultyPolicy difficulty{};
        if (room.room && n && supported) {
            static u8 seq = 0;
            const VR::Coop::SessionHello hello{room.room, local, ++seq, Read<s32>(chr + 0x78) == 0,
                                               room.local_owner && ready};
            const auto wire = VR::Coop::EncodeHello(hello);
            Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
            const auto reply = votes.Reply(room.room, room.partner_count, room.local_owner,
                ready && (room.local_owner || host.enabled),
                requested, IsOffhandDamageInstalled(), seq);
            if (reply.room) {
                const auto offer = reply.Encode();
                Libraries::Net::P2PSideSend(offer.data(), static_cast<u32>(offer.size()));
                difficulty = votes.Agreed(reply);
            }
            // Once per second, with a seat empty too (ClassicParty). No change to pose or HP traffic.
            if (classic_members >= 1 && classic_members <= VR::Coop::MaxGuests && (seq & 1)) {
                const auto cap = VR::Coop::StaggerHello{
                    room.room, static_cast<u8>(classic_members),
                    room.local_owner ? classic_guests != 0
                                     : Classic::Hears(classic_members, admitted, classic_able),
                    room.local_owner}.Encode();
                Libraries::Net::P2PSideSend(cap.data(), static_cast<u32>(cap.size()));
            }
        }
        const auto preset_hp = VR::Coop::PresetHp(difficulty);
        const auto* policy = difficulty.guests ? &preset_hp :
            VR::Coop::SessionHp(room.room, room.local_owner, ready, local, host);
        const auto classic_hp = VR::Coop::PresetHp(
            VR::Coop::PolicyFor(VR::Coop::Difficulty::Custom, classic_guests));
        const VR::Coop::HpPolicy* applied = classic_guests ? &classic_hp : nullptr;
        if (!supported || !room.owner_member || room.partner_count == 0 ||
            (room.local_owner && !local.boss && !local.enemy &&
             requested == VR::Coop::Difficulty::Custom)) {
            hp_grace = {};
            difficulty = {};
            CoopEnemyHpTick(applied);
        } else {
            const auto* agreed = hp_grace.Select(
                now, room.room, room.revision, room.partner_count, policy,
                std::span(endpoints).first(static_cast<size_t>(admitted)), previous_tick, difficulty.preset);
            if (agreed && (agreed->boss || agreed->enemy))
                applied = agreed;
            CoopEnemyHpTick(applied);
            // Keep the entire agreed preset for exactly as long as its HP policy.
            difficulty = hp_grace.Effective();
        }
        VR::Coop::PublishDifficulty(difficulty);
        CoopStaggerTick(applied == &classic_hp ? classic_guests : 0);
    }
    if (g_coop_plain.exchange(plain) != plain) {
        LOG_INFO(Core, "VR coop: {} ({} player(s), {} with arm frames)",
                 plain ? "a player here cannot see our arms: swings press R1 / R2 for him"
                       : "every player here sees our arms",
                 n, with);
    }
    return n > 0;
}

std::atomic<u64> g_coop_sent{0}, g_coop_shown{0};

bool CoopArmsOn() {
    static const bool on = [] {
        const char* v = std::getenv("VR_COOP_ARMS");
        return v == nullptr || std::strcmp(v, "0") != 0;
    }();
    return on;
}

// The transport retains an endpoint for three seconds. A new room member can
// already be using it. Refresh the snapshot on the receiver, outside all pose
// and sword locks, and only when membership or endpoints may have changed.
CoopSession SessionForPeer(u32 addr, u16 port, s64 peer_since) {
    using namespace Libraries::Np::NpMatching2;
    static thread_local RoomRoster room{};
    static thread_local u64 seen{};
    const u64 revision = RoomMembershipRevision();
    if (revision != seen) {
        room = CurrentRoomAuthority();
        seen = revision;
    }
    return {room.SessionSince(addr, port, peer_since), revision};
}

bool CoopEnemyPacket(u32 addr, u16 port, s64 peer_since, const u8* data, size_t size);
void CoopSideHandler(u32 addr, u16 port, s64 peer_since, const u8* data, size_t size) {
    if (size >= 2 && data[0] == 'B' && data[1] == 'H') {
        VR::Coop::SessionHello h{};
        const auto cap = VR::Coop::StaggerHello::Decode(data, size);
        const auto difficulty = VR::Coop::DifficultyHello::Decode(data, size);
        if (cap.room || difficulty.room || VR::Coop::DecodeHello(data, size, h)) {
            const auto now = B::SteadyNowNs();
            std::lock_guard lock(g_coop_remote.mutex);
            for (auto& p : g_coop_remote.peer) {
                if (!p.have || p.at_ns < peer_since || p.addr != addr || p.port != port)
                    continue;
                if (difficulty.room) {
                    if (p.difficulty.room != difficulty.room || p.difficulty_ns < peer_since ||
                        now - p.difficulty_ns >= 3'000'000'000 ||
                        VR::Coop::Newer(difficulty.seq, p.difficulty.seq)) {
                        p.difficulty = difficulty;
                        p.difficulty_ns = now;
                    }
                } else if (cap.room) {
                    p.stagger = cap;
                    p.stagger_ns = now;
                } else if (p.hello.room != h.room || now - p.hello_ns >= 3'000'000'000 ||
                           VR::Coop::Newer(h.seq, p.hello.seq)) {
                    p.hello = h;
                    p.hello_ns = now;
                }
                break;
            }
        }
        return;
    }
    // The host's Arcade mode (coop_pose.h ModeHello). Only a packet that decodes: another
    // packet may begin with these two bytes (the boss AI ticket starts with its room id).
    if (const auto mode = VR::Coop::ModeHello::Decode(data, size); mode.room) {
        {
            const auto now = B::SteadyNowNs();
            std::lock_guard lock(g_coop_remote.mutex);
            for (auto& p : g_coop_remote.peer) {
                if (p.have && p.at_ns >= peer_since && p.addr == addr && p.port == port) {
                    p.mode = mode;
                    p.mode_ns = now;
                    break;
                }
            }
        }
        return;
    }
    if (SeamlessPacket(addr, port, data, size)) {
        return; // "I keep the session through a boss kill" (bloodborne_seamless.cpp)
    }
    if (CoopLaunchPacket(addr, port, peer_since, data, size)) {
        return; // a throw (bloodborne_quickitems.cpp)
    }
    if (CoopBurstPacket(addr, port, peer_since, data, size)) {
        return; // a player's bottle shot out of the air (bloodborne_quickitems.cpp)
    }
    if (size >= 7 && data[0] == 'B' && data[1] == 'P' && (data[6] & 0x40) != 0) {
        // A bone of his own skeleton: the Chikage's scabbard as he carries it.
        VR::Coop::Bones bones{};
        if (VR::Coop::DecodeBones(data, size, bones) && bones.n == 1 && bones.first == C::B_Weapon_Case_spine) {
            const s64 at = B::SteadyNowNs();
            std::lock_guard lock(g_coop_remote.mutex);
            for (CoopPeer& p : g_coop_remote.peer) {
                if (p.have && p.addr == addr && p.port == port &&
                    (p.scabbard_ns == 0 || VR::Coop::Newer(bones.seq, p.scabbard_seq) || at - p.scabbard_ns > 1'000'000'000)) {
                    const auto& b = bones.b[0];
                    if (p.scabbard_ns == 0) {
                        LOG_INFO(Core, "VR coop: the first scabbard bone from another player");
                    }
                    p.scabbard = {{b.t.x, b.t.y, b.t.z}, {b.q.x, b.q.y, b.q.z, b.q.w}, {1.0f, 1.0f, 1.0f}};
                    p.scabbard_seq = bones.seq;
                    p.scabbard_ns = at;
                }
            }
        }
        return;
    }
    if (WhipCoopPacket(addr, port, data, size)) {
        return; // a whip's chain (bloodborne_whip.cpp)
    }
    if (CoopEnemyPacket(addr, port, peer_since, data, size)) {
        return; // an enemy's health one of his features wrote
    }
    if (TransformCoopPacket(addr, port, data, size)) {
        return; // the weapon parts' clip (bloodborne_transform.cpp)
    }
    if (size >= 2 && data[0] == 'B' && data[1] == 'M') {
        MoonCoopPacket(addr, port, SessionForPeer(addr, port, peer_since).since, data, size);
        return; // his lit Moonlight Sword (bloodborne_transform.cpp)
    }
    VR::Coop::Frame f{};
    if (!VR::Coop::Decode(data, size, f)) {
        return;
    }
    const auto session = SessionForPeer(addr, port, peer_since);
    const s64 now = B::SteadyNowNs();
    std::lock_guard lock(g_coop_remote.mutex);
    // His own slot, else a free or the stalest one.
    CoopPeer* slot = nullptr;
    for (auto& p : g_coop_remote.peer) {
        if (p.have && p.addr == addr && p.port == port) {
            slot = &p;
            break;
        }
    }
    if (slot == nullptr) {
        slot = &g_coop_remote.peer[0];
        for (auto& p : g_coop_remote.peer) {
            if (!p.have || p.at_ns < slot->at_ns) {
                slot = &p;
            }
        }
        *slot = {};
        slot->addr = addr;
        slot->port = port;
    } else if (slot->at_ns < session.since) {
        *slot = {};
        slot->addr = addr;
        slot->port = port;
    } else if (!VR::Coop::Newer(f.seq, slot->frame.seq) && now - slot->at_ns < 1'000'000'000) {
        return;
    }
    {
        // TEST (VR_COOP_NET_LOG=1): how his arm frames arrive, every 5 s: frames a second, the
        // longest gap, how many gaps were over 100 ms (a visible hitch of his arms) and over 500 ms
        // (his arms fall back to the game's animation).
        static const bool net_log = std::getenv("VR_COOP_NET_LOG") != nullptr;
        static s64 since_ns = 0, max_gap_ns = 0;
        static int frames = 0, over100 = 0, over500 = 0;
        if (net_log && slot->have && slot->at_ns != 0 && (f.flags & VR::Coop::Driving) != 0) {
            const s64 gap = now - slot->at_ns;
            ++frames;
            max_gap_ns = std::max(max_gap_ns, gap);
            over100 += gap > 100'000'000;
            over500 += gap > 500'000'000;
            if (since_ns == 0) {
                since_ns = now;
            }
            if (now - since_ns >= 5'000'000'000) {
                LOG_INFO(Core, "VR coop NET: his arm frames: {:.1f} a second, longest gap {} ms, {} gaps over 100 ms, {} over 500 ms",
                         static_cast<double>(frames) / (static_cast<double>(now - since_ns) * 1e-9), max_gap_ns / 1'000'000,
                         over100, over500);
                since_ns = now;
                max_gap_ns = 0;
                frames = over100 = over500 = 0;
            }
        }
    }
    slot->peer_since = peer_since;
    slot->session = session;
    slot->frame = f;
    slot->track.Push(f.clock, now, f.left, (f.flags & VR::Coop::LeftValid) != 0, f.right,
                     (f.flags & VR::Coop::RightValid) != 0);
    slot->at_ns = now;
    slot->have = true;
    g_coop_newest_ns.store(now, std::memory_order_relaxed);
    if (g_coop_remote.received++ == 0) {
        LOG_INFO(Core, "VR coop: the first arm frame from another player (flags {:#x})", f.flags);
    }
}

// TEST (VR_COOP_HP_LOG=1): every living character's health every 5 s, to read the game's own
// co-op scaling off a log (a character's handle, health / most health (its base)).
void CoopHpProbe(s64 now) {
    static const bool on = std::getenv("VR_COOP_HP_LOG") != nullptr;
    static s64 next_ns = 0;
    if (!on || now < next_ns) {
        return;
    }
    next_ns = now + 5'000'000'000;
    u8* const mgr = Read<u8*>(g_base + WorldChrManRva);
    u8* const blocks = Plausible(mgr) ? Read<u8*>(mgr + 0x08) : nullptr;
    if (!Plausible(blocks)) {
        return;
    }
    const s32 block_count = std::clamp(Read<s32>(blocks + 0x18), 0, 62);
    std::string text;
    int listed = 0;
    for (s32 block = 0; block < block_count + 2 && listed < 60; ++block) {
        u8* const set = Read<u8*>(mgr + 0x850 + 8 * block);
        if (!Plausible(set)) {
            continue;
        }
        const s32 count = Read<s32>(set);
        u8* const entries = Read<u8*>(set + 0x08);
        if (count <= 0 || count > 0x4000 || !Plausible(entries)) {
            continue;
        }
        for (s32 slot = 0; slot < count && listed < 60; ++slot) {
            u8* const chr = Read<u8*>(entries + 0x38 * slot);
            if (!Plausible(chr)) {
                continue;
            }
            u8* const mods = Read<u8*>(chr + OffsetChrModules);
            u8* const data = Plausible(mods) ? Read<u8*>(mods + 0x20) : nullptr;
            if (!Plausible(data) || Read<s32>(data + 0xF8) <= 0) {
                continue;
            }
            text += fmt::format(" {:x}:{}/{}({})", Read<u32>(chr + 0x08), Read<s32>(data + 0xF8),
                                Read<s32>(data + 0xFC), Read<s32>(data + 0x100));
            ++listed;
        }
    }
    LOG_INFO(Core, "VR coop HP: {} alive:{}", listed, text);
}

// ---- Co-op: an enemy's health written by one of our features, on every game --------------------
std::mutex g_coop_enemy_mutex;
VR::Coop::EnemyInbox g_coop_enemy_queue;
std::atomic<bool> g_coop_enemy_pending{false};

void CoopEnemyHealthDownSend(u32 handle, s32 amount) {
    if (handle == 0 || amount <= 0) {
        return;
    }
    static u8 seq = 0;
    VR::Coop::EnemyEvent e{};
    e.seq = ++seq;
    e.kind = VR::Coop::EnemyHealthDown;
    e.handle = handle;
    e.amount = static_cast<u16>(std::min(amount, 65535));
    std::array<u8, VR::Coop::EnemyEventWire> wire{};
    // (The size the encoder gives, 11: the whole buffer, 15, is a throw's and was refused as a
    // health change; a review, 2026-12-09.)
    const size_t size = VR::Coop::EncodeEnemyEvent(e, wire.data(), wire.size());
    if (size == 0) {
        return;
    }
    const int reached = Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size));
    Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size)); // (again: a lost one)
    if (reached > 0) {
        LOG_INFO(Core, "VR coop: an enemy's health ({:x}, down {}) sent to the other player(s)", handle, amount);
    }
}

void CoopEnemyThrownSend(u32 handle, B::Vec3 offset, B::Vec3 velocity) {
    if (handle == 0) {
        return;
    }
    static u8 seq = 100;
    VR::Coop::EnemyEvent e{};
    e.seq = ++seq;
    e.kind = VR::Coop::EnemyThrown;
    e.handle = handle;
    e.offset = {offset.x, offset.y, offset.z};
    e.velocity = {velocity.x, velocity.y, velocity.z};
    std::array<u8, VR::Coop::EnemyEventWire> wire{};
    const size_t size = VR::Coop::EncodeEnemyEvent(e, wire.data(), wire.size());
    if (size == 0) {
        return;
    }
    const int reached = Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size));
    Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size)); // (again: a lost one)
    if (reached > 0) {
        LOG_INFO(Core, "VR coop: an enemy's throw into its ragdoll ({:x}, {:.1f} m/s) sent to the other player(s)", handle,
                 B::Length(velocity));
    }
}

// ---- Co-op: an enemy one of our features holds still or slows, on every game -------------------
// The detour that scales a character's frame time (bloodborne_stagger.cpp) notes the rate each
// update it is not 1. It goes out when it starts, when it changes and every 150 ms while it lasts,
// each good for half a second; when the notes stop, its own time goes out at once (twice).
// VR_COOP_RATE_SEND=0 (tests): nothing is sent, as before this.
struct CoopRateOut {
    std::mutex mutex;
    struct Slot {
        u32 handle{0};
        float rate{1.0f};
        s64 noted_ns{0};
        s64 sent_ns{0};
    };
    std::array<Slot, 4> slots{};
};
CoopRateOut g_coop_rate_out;
std::atomic<int> g_coop_rate_active{0};

void CoopEnemyRateSend(u32 handle, float rate, float hold_s, bool twice) {
    static std::atomic<u8> seq{0};
    VR::Coop::EnemyEvent e{};
    e.seq = ++seq;
    e.kind = VR::Coop::EnemyRate;
    e.handle = handle;
    e.rate = rate;
    e.hold_s = hold_s;
    std::array<u8, VR::Coop::EnemyEventWire> wire{};
    const size_t size = VR::Coop::EncodeEnemyEvent(e, wire.data(), wire.size());
    if (size == 0) {
        return;
    }
    Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size));
    if (twice) {
        Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size)); // (again: a lost one)
    }
}

void CoopEnemyRateNoteImpl(u8* chr, float rate) {
    static const bool send_on = [] {
        const char* v = std::getenv("VR_COOP_RATE_SEND");
        return v == nullptr || std::strcmp(v, "0") != 0;
    }();
    if (!send_on || !g_coop_in_session.load(std::memory_order_relaxed) || g_base == nullptr ||
        !Plausible(chr) || Read<u8*>(chr) != g_base + 0x538EBC0 || !std::isfinite(rate)) {
        return; // (alone, or no enemy: a hunter's time is never asked of another game)
    }
    const u32 handle = Read<u32>(chr + 0x08);
    const s64 now = B::SteadyNowNs();
    bool send = false, first = false;
    {
        std::lock_guard lock(g_coop_rate_out.mutex);
        CoopRateOut::Slot* slot = nullptr;
        for (auto& s : g_coop_rate_out.slots) {
            if (s.handle == handle) {
                slot = &s;
                break;
            }
            if (slot == nullptr && s.handle == 0) {
                slot = &s;
            }
        }
        if (slot == nullptr || handle == 0) {
            return; // four at once already
        }
        first = slot->handle == 0;
        send = first || std::fabs(rate - slot->rate) > 0.02f || now - slot->sent_ns >= 150'000'000;
        slot->handle = handle;
        slot->noted_ns = now;
        if (send) {
            slot->rate = rate;
            slot->sent_ns = now;
        }
        if (first) {
            g_coop_rate_active.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (send) {
        CoopEnemyRateSend(handle, rate, 0.5f, first);
        if (first) {
            LOG_INFO(Core, "VR coop: an enemy's time ({:x}, x{:.2f}) goes to the other player(s) while it lasts", handle,
                     rate);
        }
    }
}

// The game thread, 30 times a second: one whose notes stopped has its own time again everywhere.
void CoopEnemyRateTick(s64 now) {
    if (g_coop_rate_active.load(std::memory_order_relaxed) == 0) {
        return;
    }
    std::array<u32, 4> ended{};
    int n = 0;
    {
        std::lock_guard lock(g_coop_rate_out.mutex);
        for (auto& s : g_coop_rate_out.slots) {
            if (s.handle != 0 && now - s.noted_ns > 100'000'000) {
                ended[static_cast<size_t>(n++)] = s.handle;
                s = {};
                g_coop_rate_active.fetch_sub(1, std::memory_order_relaxed);
            }
        }
    }
    for (int i = 0; i < n; ++i) {
        CoopEnemyRateSend(ended[static_cast<size_t>(i)], 1.0f, 0.0f, true);
        LOG_INFO(Core, "VR coop: an enemy's time ({:x}) is its own again, said to the other player(s)",
                 ended[static_cast<size_t>(i)]);
    }
}

void CoopEnemyTetherSend(u32 handle, const CoopTether& t) {
    if (handle == 0 || !g_coop_in_session.load(std::memory_order_relaxed)) {
        return;
    }
    static std::atomic<u8> seq{0};
    static std::atomic<u32> logged{0};
    VR::Coop::EnemyEvent e{};
    e.seq = ++seq;
    e.kind = VR::Coop::EnemyTether;
    e.handle = handle;
    e.begin = t.begin;
    e.held = t.held;
    e.clear = t.clear;
    e.grip = {t.grip[0], t.grip[1], t.grip[2]};
    e.velocity = {t.velocity[0], t.velocity[1], t.velocity[2]};
    e.lever = {t.lever[0], t.lever[1], t.lever[2]};
    e.offset = {t.contact[0], t.contact[1], t.contact[2]};
    e.launch = {t.launch[0], t.launch[1], t.launch[2]};
    e.pelvis = {t.pelvis[0], t.pelvis[1], t.pelvis[2]};
    e.scale = t.scale;
    e.rope = t.rope;
    e.power = t.power;
    e.strength = static_cast<u8>(std::clamp(t.strength, 0, 99));
    std::array<u8, VR::Coop::EnemyEventWire> wire{};
    const size_t size = VR::Coop::EncodeEnemyEvent(e, wire.data(), wire.size());
    if (size == 0) {
        return;
    }
    Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size));
    if (!t.held || t.begin) {
        Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size)); // (again: a lost one)
    }
    if (!t.held) {
        if (logged.exchange(0, std::memory_order_relaxed) != 0) {
            LOG_INFO(Core, "VR coop: the tether on {:x} let go, said to the other player(s)", handle);
        }
    } else if (logged.exchange(handle, std::memory_order_relaxed) != handle) {
        LOG_INFO(Core, "VR coop: {:x} limp on our tether: the hand goes to the other player(s) while it holds", handle);
    }
}

bool CoopEnemyPacket(u32 addr, u16 port, s64 peer_since, const u8* data, size_t size) {
    if (size < 2 || data[0] != 'B' || data[1] != 'E') {
        return false;
    }
    VR::Coop::EnemyEvent e{};
    if (!VR::Coop::DecodeEnemyEvent(data, size, e)) {
        return true;
    }
    const u64 who = (static_cast<u64>(addr) << 16) | port;
    std::lock_guard lock(g_coop_enemy_mutex);
    if (g_coop_enemy_queue.Push(who, peer_since, e)) {
        g_coop_enemy_pending.store(true, std::memory_order_release);
    }
    return true;
}

u8* CoopChrByHandle(u32 handle);

// The game thread: what the others' games asked for, written here.
void CoopEnemyEventsApply() {
    if (!g_coop_enemy_pending.load(std::memory_order_acquire)) {
        return;
    }
    VR::Coop::EnemyInbox::Batch items;
    size_t n;
    {
        std::lock_guard lock(g_coop_enemy_mutex);
        n = g_coop_enemy_queue.Drain(items);
        g_coop_enemy_pending.store(false, std::memory_order_release);
    }
    for (size_t i = 0; i < n; ++i) {
        const auto& e = items[i];
        u8* const chr = CoopChrByHandle(e.handle);
        // An enemy only (never a hunter), alive; never a kill from a packet: 1 at the least.
        if (chr == nullptr || Read<u8*>(chr) != g_base + 0x538EBC0) {
            continue;
        }
        if (e.kind == VR::Coop::EnemyPlace) {
            CoopRemotePlace(chr, {e.place.x, e.place.y, e.place.z});
            continue;
        }
        if (e.kind == VR::Coop::EnemyKilled) {
            CoopKill k{};
            k.blade = (e.kill_flags & VR::Coop::KillBlade) != 0;
            k.stake_blast = (e.kill_flags & VR::Coop::KillStake) != 0;
            k.spear_shot = (e.kill_flags & VR::Coop::KillSpear) != 0;
            k.charged = (e.kill_flags & VR::Coop::KillCharged) != 0;
            k.swing = (e.kill_flags & VR::Coop::KillSwing) != 0;
            k.extra_impact = (e.kill_flags & VR::Coop::KillExtraImpact) != 0;
            k.push = e.push;
            const VR::Coop::Vec3 from[3] = {e.offset, e.killer, e.velocity};
            float* const to[3] = {k.hit, k.killer, k.blade_vel};
            for (int j = 0; j < 3; ++j) {
                to[j][0] = from[j].x, to[j][1] = from[j].y, to[j][2] = from[j].z;
            }
            k.hit_speed = e.hit_speed;
            k.tip_speed = e.tip_speed;
            const bool ok = CoopRemoteKill(chr, k);
            LOG_INFO(Core, "VR coop: {:x} killed and thrown limp on another player's game: {}", e.handle,
                     ok ? "armed here too (limp once it has died here)" : "not armed here (no ragdoll of its own, or four pending)");
            continue;
        }
        if (e.kind == VR::Coop::EnemyBurst) {
            // (Never a boss, whatever the packet says; never further than our own burst throws.)
            const bool ok = MoonBurstTarget(chr);
            const bool thrown = ok && PushChr(chr, std::sin(e.yaw), std::cos(e.yaw), std::min(e.metres, 1.5f), .28f);
            const bool staggered = ok && BlastStagger(chr);
            LOG_INFO(Core, "VR coop: {:x} in another player's burst: {}, {:.2f} m{}", e.handle,
                     !ok ? "a boss, left alone" : thrown ? "thrown back here too" : "not thrown", e.metres,
                     staggered ? ", staggered" : "");
            continue;
        }
        if (e.kind == VR::Coop::EnemyTether) {
            CoopTether t{};
            t.begin = e.begin, t.held = e.held, t.clear = e.clear;
            const VR::Coop::Vec3 from[6] = {e.grip, e.velocity, e.lever, e.offset, e.launch, e.pelvis};
            float* const to[6] = {t.grip, t.velocity, t.lever, t.contact, t.launch, t.pelvis};
            for (int k = 0; k < 6; ++k) {
                to[k][0] = from[k].x, to[k][1] = from[k].y, to[k][2] = from[k].z;
            }
            t.scale = e.scale, t.rope = e.rope, t.power = e.power, t.strength = e.strength;
            CoopRemoteTether(chr, t);
            continue;
        }
        if (e.kind == VR::Coop::EnemyRate) {
            // (Bounded by its bytes: x0 to x2.5, 1.5 s at most; it runs out when they stop.)
            const bool ok = StaggerRemoteRate(chr, e.rate, e.hold_s);
            static u32 logged_handle = 0;
            static float logged_rate = 1.0f;
            if (logged_handle != e.handle || logged_rate != e.rate) {
                logged_handle = e.handle;
                logged_rate = e.rate;
                LOG_INFO(Core, "VR coop: an enemy's time as another player's game runs it ({:x}, x{:.2f}): {}", e.handle,
                         e.rate, ok ? (e.rate == 1.0f ? "its own again here" : "run so here too") : "not run here (four held, or no detour)");
            }
            continue;
        }
        if (e.kind == VR::Coop::EnemyThrown) {
            // (A throw from a packet: bounded, 12 m/s at most by its bytes.)
            const bool ok = CoopRemoteThrow(chr, {e.offset.x, e.offset.y, e.offset.z},
                                            {e.velocity.x, e.velocity.y, e.velocity.z});
            LOG_INFO(Core, "VR coop: an enemy thrown into its ragdoll as another player's game asked ({:x}): {}", e.handle,
                     ok ? "thrown here too" : "not played here (no ragdoll on this copy, or it is busy)");
            continue;
        }
        u8* const mods = Read<u8*>(chr + OffsetChrModules);
        u8* const data = Plausible(mods) ? Read<u8*>(mods + 0x20) : nullptr;
        if (!Plausible(data)) {
            continue;
        }
        const s32 before = Read<s32>(data + 0xF8);
        if (before <= 1) {
            continue;
        }
        const s32 after = std::max(1, before - static_cast<s32>(e.amount));
        std::memcpy(data + 0xF8, &after, sizeof(after));
        LOG_INFO(Core, "VR coop: an enemy's health written as another player's game asked ({:x}: {} -> {})", e.handle,
                 before, after);
    }
}

// TEST (co-op experiments on what the game itself carries of an enemy):
// VR_COOP_WATCH=<handle hex>: that character's place, health and animation here, 4 times a second.
// VR_COOP_TEST_PUSH=<handle hex>:<seconds>: that long after every player here first runs this
// build, a 2 m push on that enemy from this copy (the push module's own, as a weapon's would).
u8* CoopChrByHandle(u32 handle) {
    u8* const mgr = Read<u8*>(g_base + WorldChrManRva);
    if (!Plausible(mgr)) {
        return nullptr;
    }
    const u32 block = (handle >> 14) & 0x3f, slot = handle & 0x3fff;
    // (A handle off the wire: its block within the blocks there are, as the other walks check.)
    u8* const blocks = Read<u8*>(mgr + 0x08);
    if (!Plausible(blocks) || block >= static_cast<u32>(std::clamp(Read<s32>(blocks + 0x18), 0, 62)) + 2) {
        return nullptr;
    }
    u8* const set = Read<u8*>(mgr + 0x850 + 8 * block);
    if (!Plausible(set)) {
        return nullptr;
    }
    const s32 count = Read<s32>(set);
    u8* const entries = Read<u8*>(set + 0x08);
    if (count <= 0 || count > 0x4000 || slot >= static_cast<u32>(count) || !Plausible(entries)) {
        return nullptr;
    }
    u8* const chr = Read<u8*>(entries + 0x38 * slot);
    return Plausible(chr) && Read<u32>(chr + 0x08) == handle ? chr : nullptr;
}

void CoopExperimentTick(s64 now) {
    // ("near" for either: the living enemy nearest our own hunter 5 s after t = 0.)
    static u32 watch = [] {
        const char* v = std::getenv("VR_COOP_WATCH");
        return v == nullptr ? 0u : std::strcmp(v, "near") == 0 ? 0xFFFFFFFFu : static_cast<u32>(std::strtoul(v, nullptr, 16));
    }();
    static u32 push_handle = 0;
    static double push_after_s = -1.0;
    static bool parsed = false;
    if (!parsed) {
        parsed = true;
        if (const char* v = std::getenv("VR_COOP_TEST_PUSH"); v != nullptr) {
            char* end = nullptr;
            if (std::strncmp(v, "near", 4) == 0) {
                push_handle = 0xFFFFFFFFu;
                end = const_cast<char*>(v) + 4;
            } else {
                push_handle = static_cast<u32>(std::strtoul(v, &end, 16));
            }
            push_after_s = end != nullptr && *end == ':' ? std::atof(end + 1) : 20.0;
        }
    }
    if (watch == 0 && push_handle == 0) {
        return;
    }
    static s64 next_ns = 0, ours_since_ns = 0;
    static bool pushed = false;
    if (g_coop_all_ours.load(std::memory_order_relaxed)) {
        if (ours_since_ns == 0) {
            ours_since_ns = now;
            LOG_INFO(Core, "VR coop TEST: every player here runs this build (t = 0)");
        }
    }
    if ((watch == 0xFFFFFFFFu || push_handle == 0xFFFFFFFFu) && ours_since_ns != 0 &&
        now - ours_since_ns >= 5'000'000'000) {
        u32 best = 0;
        float best_d2 = 1e30f;
        u8* const mgr = Read<u8*>(g_base + WorldChrManRva);
        u8* const me = Plausible(mgr) ? Read<u8*>(mgr + OffsetMainPlayer) : nullptr;
        std::array<float, 12> mine{}, his{};
        u8* const blocks = Plausible(mgr) ? Read<u8*>(mgr + 0x08) : nullptr;
        if (Plausible(me) && ReadWorld(me, mine) && Plausible(blocks)) {
            const s32 block_count = std::clamp(Read<s32>(blocks + 0x18), 0, 62);
            for (s32 block = 0; block < block_count + 2; ++block) {
                u8* const set = Read<u8*>(mgr + 0x850 + 8 * block);
                const s32 count = Plausible(set) ? Read<s32>(set) : 0;
                u8* const entries = Plausible(set) ? Read<u8*>(set + 0x08) : nullptr;
                for (s32 slot = 0; Plausible(entries) && slot < count && count <= 0x4000; ++slot) {
                    u8* const chr = Read<u8*>(entries + 0x38 * slot);
                    if (!Plausible(chr) || Read<u8*>(chr) != g_base + 0x538EBC0 || !ReadWorld(chr, his)) {
                        continue; // (EnemyIns only)
                    }
                    u8* const mods = Read<u8*>(chr + OffsetChrModules);
                    u8* const data = Plausible(mods) ? Read<u8*>(mods + 0x20) : nullptr;
                    if (!Plausible(data) || Read<s32>(data + 0xF8) <= 0) {
                        continue;
                    }
                    if (std::getenv("VR_COOP_TEST_RAGDOLL") != nullptr &&
                        !VR::Ragdoll::ChrCanRagdoll(Read<s32>(chr + 0x74))) {
                        continue; // (a ragdoll test: one that has a ragdoll)
                    }
                    const float dx = his[3] - mine[3], dy = his[7] - mine[7], dz = his[11] - mine[11];
                    if (const float d2 = dx * dx + dy * dy + dz * dz; d2 < best_d2) {
                        best_d2 = d2;
                        best = Read<u32>(chr + 0x08);
                    }
                }
            }
        }
        LOG_INFO(Core, "VR coop TEST: the nearest living enemy is {:x}, {:.1f} m from our hunter at ({:.1f}, {:.1f}, {:.1f})",
                 best, std::sqrt(best_d2), mine[3], mine[7], mine[11]);
        if (watch == 0xFFFFFFFFu) watch = best;
        if (push_handle == 0xFFFFFFFFu) push_handle = best;
    }
    if (push_handle != 0 && push_handle != 0xFFFFFFFFu && !pushed && ours_since_ns != 0 &&
        static_cast<double>(now - ours_since_ns) * 1e-9 >= push_after_s) {
        pushed = true;
        u8* const chr = CoopChrByHandle(push_handle);
        const bool ok = chr != nullptr && PushInstalled() && PushChr(chr, 1.0f, 0.0f, 2.0f, 0.4f);
        LOG_INFO(Core, "VR coop TEST: push on {:x} from this copy: {}", push_handle,
                 ok ? "asked" : chr == nullptr ? "not found here" : "refused (no push module?)");
    }
    // VR_COOP_TEST_RAGDOLL=<seconds>: the watched enemy thrown into its living ragdoll from this copy
    // (the Arm's recovery test; needs VR_AMYGDALA_HOOK_TEST=1). VR_COOP_TEST_SLOW=<seconds>:<for>:
    // its time at 5% on this copy for that long (a hold, an open visceral).
    static bool ragdoll_done = false, slow_on = false, slow_done = false;
    if (const char* v = std::getenv("VR_COOP_TEST_RAGDOLL");
        v != nullptr && !ragdoll_done && watch != 0 && watch != 0xFFFFFFFFu && ours_since_ns != 0 &&
        static_cast<double>(now - ours_since_ns) * 1e-9 >= std::atof(v)) {
        ragdoll_done = true;
        u8* const chr = CoopChrByHandle(watch);
        // (As a hammer's knockdown: a throw from chest height; through the same start, which sends it.)
        const bool own = std::strcmp(v, "") != 0 && std::getenv("VR_COOP_TEST_RAGDOLL_HERE") != nullptr;
        bool ok = false;
        if (chr != nullptr && own) {
            ok = CoopRemoteThrow(chr, {0.0f, 1.0f, 0.0f}, {2.0f, 1.2f, 0.5f});
            if (ok) {
                CoopEnemyThrownSend(watch, {0.0f, 1.0f, 0.0f}, {2.0f, 1.2f, 0.5f});
            }
        }
        LOG_INFO(Core, "VR coop TEST: living ragdoll on {:x} (c{}) from this copy: {}", watch,
                 chr != nullptr ? Read<s32>(chr + 0x74) : -1,
                 !own ? "not this copy's to start" : ok ? "started" : "refused");
    }
    if (const char* v = std::getenv("VR_COOP_TEST_SLOW");
        v != nullptr && !slow_done && watch != 0 && watch != 0xFFFFFFFFu && ours_since_ns != 0) {
        char* end = nullptr;
        const double at_s = std::strtod(v, &end);
        const double for_s = end != nullptr && *end == ':' ? std::atof(end + 1) : 6.0;
        const double t = static_cast<double>(now - ours_since_ns) * 1e-9;
        if (!slow_on && t >= at_s) {
            slow_on = true;
            StaggerTestSlow(CoopChrByHandle(watch), 0.05f);
            LOG_INFO(Core, "VR coop TEST: time of {:x} at 5% on this copy for {:.0f} s", watch, for_s);
        } else if (slow_on && t >= at_s + for_s) {
            slow_done = true;
            StaggerTestSlow(nullptr, 1.0f);
            LOG_INFO(Core, "VR coop TEST: time of {:x} back to normal", watch);
        }
    }
    // VR_COOP_TEST_HP=<seconds>:<amount>: that long after t = 0, the watched enemy's health down
    // by that much from this copy, written straight into it (as the Amygdalan Arm's latch does).
    static const char* const hp_env = std::getenv("VR_COOP_TEST_HP");
    static bool hp_done = false;
    if (hp_env != nullptr && !hp_done && watch != 0 && watch != 0xFFFFFFFFu && ours_since_ns != 0) {
        char* end = nullptr;
        const double at_s = std::strtod(hp_env, &end);
        const s32 amount = end != nullptr && *end == ':' ? std::atoi(end + 1) : 50;
        if (static_cast<double>(now - ours_since_ns) * 1e-9 >= at_s) {
            hp_done = true;
            u8* const chr = CoopChrByHandle(watch);
            u8* const mods = chr != nullptr ? Read<u8*>(chr + OffsetChrModules) : nullptr;
            u8* const data = Plausible(mods) ? Read<u8*>(mods + 0x20) : nullptr;
            if (Plausible(data)) {
                const s32 before = Read<s32>(data + 0xF8);
                const s32 after = std::max(1, before - amount);
                std::memcpy(data + 0xF8, &after, sizeof(after));
                LOG_INFO(Core, "VR coop TEST: health of {:x} written {} -> {} from this copy", watch, before, after);
                if (std::getenv("VR_COOP_TEST_HP_SHARE") != nullptr) {
                    CoopEnemyHealthDownSend(watch, before - after); // (as the Arm's latch does now)
                }
            }
        }
    }
    if (watch != 0 && watch != 0xFFFFFFFFu && now >= next_ns) {
        next_ns = now + 250'000'000;
        u8* const chr = CoopChrByHandle(watch);
        std::array<float, 12> rows{};
        u8* const mods = chr != nullptr ? Read<u8*>(chr + OffsetChrModules) : nullptr;
        u8* const data = Plausible(mods) ? Read<u8*>(mods + 0x20) : nullptr;
        if (chr != nullptr && ReadWorld(chr, rows) && Plausible(data)) {
            s32 anim = -1;
            if (u8* const timeact = Read<u8*>(mods + 0x18); Plausible(timeact)) {
                const s32 write = Read<s32>(timeact + 0xC0);
                anim = Read<s32>(timeact + 0x20 + 16 * static_cast<u32>(((write % 10) + 9) % 10));
            }
            // (dt: the frame time its last update ran with, chr+0xE0; a hold shows as 0.)
            LOG_INFO(Core, "VR coop TEST: watch {:x} t {:.2f} pos ({:.3f}, {:.3f}, {:.3f}) hp {}/{} anim {} dt {:.4f}", watch,
                     ours_since_ns != 0 ? static_cast<double>(now - ours_since_ns) * 1e-9 : -1.0, rows[3], rows[7],
                     rows[11], Read<s32>(data + 0xF8), Read<s32>(data + 0xFC), anim, Read<float>(chr + 0xE0));
        }
    }
}

// Our own hunter's arm targets to the other players, at most 30 times a second.
void CoopSendPose(const u8* chr, const PoseSide& s, bool driven, s64 now) {
    static s64 next_ns = 0;
    static u16 seq = 0;
    static bool installed = false;
    if (!CoopArmsOn() || now < next_ns) {
        return;
    }
    next_ns = now + 33'000'000;
    if (!installed) {
        installed = true;
        Libraries::Net::P2PSetSideHandler(&CoopSideHandler);
    }
    const bool has_peer = CoopNotePeers(now, chr);
    CoopHpProbe(now);
    CoopExperimentTick(now);
    CoopEnemyEventsApply();
    CoopEnemyRateTick(now);
    CoopRemoteTetherTick();
    if (!has_peer || !s.frame.valid) {
        return;
    }
    VR::Coop::Frame f{};
    f.seq = ++seq;
    f.clock = VR::Coop::ClockOf(B::SteadyNowNs()); // (when on our clock: his game plays it in time)
    f.feet = {s.frame.t.x, s.frame.t.y, s.frame.t.z};
    f.yaw = B::ChrYaw(s.frame);
    for (int side = 0; side < 2; ++side) {
        if (!driven || s.arm_weight[static_cast<size_t>(side)] < 0.5f) {
            continue;
        }
        const B::ModelTarget& t = s.target[static_cast<size_t>(side)];
        VR::Coop::Pose& pose = side == C::Left ? f.left : f.right;
        pose.pos = {t.p.x, t.p.y, t.p.z};
        pose.rot = {t.q.x, t.q.y, t.q.z, t.q.w};
        f.flags |= side == C::Left ? VR::Coop::LeftValid : VR::Coop::RightValid;
        const B::FingerCurl& c = s.used.fingers[static_cast<size_t>(side)];
        if (c.weight > 0.0f && now - s.used.steady_ns < 250'000'000 &&
            FreePalm(s, static_cast<size_t>(side), now)) {
            const auto hand = static_cast<size_t>(side);
            f.fingers[hand] = Punching(hand, now) ? VR::Coop::PunchFingers
                                                 : VR::Coop::PackFingers(c.thumb, c.index, c.grip);
        }
    }
    if ((f.flags & (VR::Coop::LeftValid | VR::Coop::RightValid)) != 0) {
        f.flags |= VR::Coop::Driving;
    }
    if (HeldVialInHand(now)) {
        f.flags |= VR::Coop::VialInHand;
    }
    {
        // Our weapon parts hidden this update (the form override bytes our own features write: a
        // held item puts the gun away, the music box the right weapon): the others hide theirs of
        // us. (The game takes and clears the bytes each update: a sight of them holds 150 ms.)
        static std::array<u8, 2> code{};
        static std::array<s64, 2> seen_ns{};
        u8* const world = Read<u8*>(g_base + WorldChrManRva);
        u8* const me = Plausible(world) ? Read<u8*>(world + OffsetMainPlayer) : nullptr;
        u8* const chr_asm = Plausible(me) ? Read<u8*>(me + 0x4D0) : nullptr;
        if (Plausible(chr_asm)) {
            for (size_t side = 0; side < 2; ++side) {
                const u8* const b = chr_asm + 0x268 + 4 * side;
                const bool h0 = b[0] == 0xFF, h1 = b[1] == 0xFF, h2 = b[2] == 0xFF, h3 = b[3] == 0xFF;
                const u8 c = h0 && h1 && h2 && h3 ? 1 : h1 && !h0 && !h2 && !h3 ? 2 : h0 && !h1 && !h2 && !h3 ? 3 : 0;
                if (c != 0) {
                    code[side] = c;
                    seen_ns[side] = now;
                } else if (now - seen_ns[side] > 150'000'000) {
                    code[side] = 0;
                }
                f.hide[side] = code[side];
            }
            static std::array<u8, 2> told{};
            if (f.hide != told) {
                told = f.hide;
                LOG_INFO(Core, "VR coop: our hidden weapon parts as sent: left {}, right {} (0 none, 1 all, 2 part 1, 3 part 0)",
                         f.hide[0], f.hide[1]);
            }
        }
    }
    if (driven && s.have_inputs) {
        // Where the headset is over his feet (what our own body solve leans and ducks to).
        const B::Vec3 eye = s.last_eye_m - s.last_ahead_m;
        if (B::IsFinite(eye) && eye.y > 0.2f) {
            f.eye_valid = true;
            f.eye = {eye.x, eye.y, eye.z};
        }
    }
    {
        // The quick item in the left hand (a Molotov, a bell...): the others draw it in his fist.
        std::int32_t goods = -1, ffx = -1;
        VR::Quick::LatestHeldItem(goods, ffx);
        if (driven && goods > 0 && goods < 65536 && (f.flags & VR::Coop::LeftValid) != 0) {
            f.held = static_cast<u16>(goods);
        }
    }
    // Where the headset looks, from his body's forward (model space: +z forward, +y up, +x his
    // left: the first test read forward as 180 degrees with -z).
    if (driven && s.have_used && s.used.head_valid && now - s.used.steady_ns < 250'000'000) {
        const B::Vec3 world = B::Rotate(B::TrackingToWorldRotation(s.used.head_q, s.anchor.base_yaw), {0.0f, 0.0f, -1.0f});
        const B::Vec3 m = B::RotateToModel(s.frame, world);
        if (std::isfinite(m.x) && std::isfinite(m.y) && std::isfinite(m.z)) {
            f.head_valid = true;
            f.head_yaw = std::atan2(m.x, m.z);
            f.head_pitch = std::asin(std::clamp(m.y, -1.0f, 1.0f));
            static s64 told_ns = 0;
            static const bool coop_log = std::getenv("VR_COOP_LOG") != nullptr;
            if (coop_log && now - told_ns > 3'000'000'000) {
                told_ns = now;
                LOG_INFO(Core, "VR coop: our head, from the body's forward: {:.0f} degrees to the left, {:.0f} up",
                         f.head_yaw * 57.2958f, f.head_pitch * 57.2958f);
            }
        }
    }
    // Still (nothing moved since the frame last sent): one every 100 ms (150 until 2026-12-09: with a
    // quarter of the packets lost, four in a row went missing often enough for the receiver's
    // 0.5 s to run out and his arms to fall back to the animation; at 100 ms it takes five).
    static VR::Coop::Frame sent{};
    static s64 sent_ns = 0;
    WhipCoopSend(now); // the whip's chain beside it, while it is driven
    TransformCoopSend(now); // ... and the weapon parts' clip while a transform or a spin plays
    MoonCoopSend(now); // ... and the Moonlight Sword's light while it is lit
    if (driven && s.out.written.test(C::B_Weapon_Case_spine)) {
        // The Chikage's scabbard as our pose carries it (in the hand, along the blade): its bone's
        // local, 20 bytes, when it moved or every 150 ms.
        static B::QsTransform last{};
        static s64 last_ns = 0;
        static u8 scab_seq = 0;
        const B::QsTransform& x = s.locals[C::B_Weapon_Case_spine];
        const float dq = std::fabs(B::Dot(B::Normalize(x.q), B::Normalize(last.q)));
        if (B::IsFinite(x) && (now - last_ns > 150'000'000 || B::Length(x.t - last.t) > 0.002f || dq < 0.9999f)) {
            last = x;
            last_ns = now;
            VR::Coop::Bones bones{};
            bones.seq = ++scab_seq;
            bones.first = C::B_Weapon_Case_spine;
            bones.n = 1;
            bones.body = true;
            bones.b[0] = {{x.t.x, x.t.y, x.t.z}, {x.q.x, x.q.y, x.q.z, x.q.w}, {1.0f, 1.0f, 1.0f}};
            std::array<u8, VR::Coop::BonesMaxWire> wire{};
            if (const size_t size = VR::Coop::EncodeBones(bones, wire.data(), wire.size()); size != 0) {
                const int reached = Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size));
                static bool told = false;
                if (reached > 0 && !told) {
                    told = true;
                    LOG_INFO(Core, "VR coop: sending our scabbard's bone to the other player(s) ({} bytes)", size);
                }
            }
        }
    }
    if (sent_ns != 0 && now - sent_ns < 100'000'000 && !VR::Coop::Moved(f, sent)) {
        --seq;
        return;
    }
    sent = f;
    sent_ns = now;
    const auto wire = VR::Coop::Encode(f);
    const int reached = Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
    if (reached > 0 &&
        g_coop_sent.fetch_add(1, std::memory_order_relaxed) == 0) {
        LOG_INFO(Core, "VR coop: sending our arm frames to the other player(s)");
    }
}

// Another PlayerIns right after its pose copy: his arms from his own hands, when a fresh frame of
// his is here. Anything missing: the game's animation stays as it is.
void CoopRemotePoseWritten(u8* chr) {
    if (!CoopArmsOn()) {
        return;
    }
    // VR_COOP_ARMS_SHOW=0 (tests): what a build without this feature shows of a VR player.
    static const bool show = [] {
        const char* v = std::getenv("VR_COOP_ARMS_SHOW");
        return v == nullptr || std::strcmp(v, "0") != 0;
    }();

    // A pulse may bridge a gap in flat poses. Never extend the age limit for hands.
    const s64 check_ns = B::SteadyNowNs();
    if (check_ns - g_coop_newest_ns.load(std::memory_order_relaxed) >
            static_cast<s64>(VR::Coop::StaleS * 1e9) &&
        check_ns >= g_vial_glow_until.load(std::memory_order_relaxed)) {
        return;
    }
    std::array<float, 12> rows{};
    B::ChrFrame frame{};
    if (!ReadWorld(chr, rows) || !B::ChrFrameFromRows(rows, frame)) {
        return;
    }
    // Whose frame is this hunter's: the fresh one that says he stands nearest to where the game
    // has this hunter, within 4 m (the netcode lags and smooths).
    VR::Coop::Frame f{};
    int who = -1;
    s64 pose_ns{}, peer_since{};
    CoopSession session{};
    int vial_layers = 0;
    u32 whip_addr = 0;
    B::QsTransform scabbard{};
    bool scabbard_on = false;
    u16 whip_port = 0;
    {
        const s64 now = B::SteadyNowNs();
        const s64 fresh = now - static_cast<s64>(VR::Coop::StaleS * 1e9);
        std::lock_guard lock(g_coop_remote.mutex);
        const auto dist2 = [&frame](const CoopPeer& p) {
            const float dx = frame.t.x - p.frame.feet.x, dy = frame.t.y - p.frame.feet.y,
                        dz = frame.t.z - p.frame.feet.z;
            return dx * dx + dy * dy + dz * dz;
        };
        const u32 handle = Read<u32>(chr + 0x08);
        const bool world_host = Read<s32>(chr + 0x78) == 0;
        const VR::Coop::HunterObservations::Sample observed{handle, world_host,
                                                           {frame.t.x, frame.t.y, frame.t.z}, now};
        g_coop_remote.observations.Observe(observed);
        const bool complete = g_coop_all_ours.load(std::memory_order_relaxed);
        float best = 16.0f, second = 1e9f;
        int candidate = -1;
        for (size_t i = 0; i < g_coop_remote.peer.size(); ++i) {
            auto& p = g_coop_remote.peer[i];
            const bool same_actor = p.chr == chr;
            // Distance to this actor says nothing about a different actor's binding.
            if (!p.have || p.at_ns < fresh - 1'000'000'000 || now - p.chr_seen_ns > 1'500'000'000 ||
                (p.chr && !p.confirmed_hunter && complete) ||
                (same_actor && (dist2(p) > 64.0f || p.hunter_handle != handle ||
                                (p.hello_ns && p.hello.world_host != world_host)))) {
                p.chr = nullptr;
                p.hunter_handle = 0;
                p.confirmed_hunter = false;
                p.vial_glow = {};
            }
            if (same_actor && p.confirmed_hunter)
                vial_layers = p.vial_glow.Layers(now);
            if (!p.have || p.at_ns < fresh || (p.hello_ns && p.hello.world_host != world_host)) {
                continue;
            }
            if (p.chr == chr) {
                who = static_cast<int>(i);
                break;
            }
            if (!p.chr) {
                const float d = dist2(p);
                if (d < best) {
                    second = candidate >= 0 ? best : second;
                    best = d;
                    candidate = static_cast<int>(i);
                } else {
                    second = std::min(second, d);
                }
            }
        }
        // Wait for separation when two unbound hunters stand together. Once identified,
        // the binding follows the native actor and survives crossings.
        if (who < 0 && candidate >= 0 && second > best + 1.0f) {
            auto& p = g_coop_remote.peer[static_cast<size_t>(candidate)];
            const bool exclusive = complete && g_coop_remote.observations.Exclusive(
                observed, p.frame.feet, best, p.hello_ns != 0, g_coop_remote.active_peers);
            if (exclusive || !complete) {
                who = candidate;
                p.chr = chr;
                p.hunter_handle = handle;
                p.confirmed_hunter = exclusive;
            }
        }
        if (who >= 0) {
            g_coop_remote.peer[static_cast<size_t>(who)].chr_seen_ns = now;
            f = g_coop_remote.peer[static_cast<size_t>(who)].frame;
            // His hands between the two frames around the adaptive playback time (HandTrack): they
            // move evenly however the network spaces his frames.
            std::array<VR::Coop::Pose, 2> hands{};
            std::array<bool, 2> hands_valid{};
            if (g_coop_remote.peer[static_cast<size_t>(who)].track.Hands(now, hands, hands_valid)) {
                // TEST (VR_COOP_NET_LOG=1): how his drawn left hand moves from one drawn frame to
                // the next, every 5 s: the largest step and the mean (an even sweep: the two close).
                static const bool hand_log = std::getenv("VR_COOP_NET_LOG") != nullptr;
                if (hand_log && hands_valid[0]) {
                    static VR::Coop::Vec3 was{};
                    static s64 since = 0, was_ns = 0;
                    static float most = 0.0f, sum = 0.0f, fastest = 0.0f;
                    static int draws = 0;
                    const float dx = hands[0].pos.x - was.x, dy = hands[0].pos.y - was.y,
                                dz = hands[0].pos.z - was.z;
                    const float step = std::sqrt(dx * dx + dy * dy + dz * dz);
                    const float dt = was_ns != 0 ? static_cast<float>(now - was_ns) * 1e-9f : 0.0f;
                    was = hands[0].pos;
                    was_ns = now;
                    if (since != 0 && step < 0.5f) {
                        most = std::max(most, step);
                        sum += step;
                        ++draws;
                        if (dt > 0.002f) {
                            fastest = std::max(fastest, step / dt);
                        }
                    }
                    if (since == 0) {
                        since = now;
                    } else if (now - since > 5'000'000'000 && draws > 0) {
                        auto& tr = g_coop_remote.peer[static_cast<size_t>(who)].track;
                        LOG_INFO(Core, "VR coop TEST: his drawn hand: {} draws, step largest {:.1f} mm, mean {:.1f} mm; "
                                       "fastest drawn {:.2f} m/s, fastest sent {:.2f} m/s; past his newest frame {} "
                                       "draws; the mapping's largest drop {:.1f} ms; delay {:.0f} ms",
                                 draws, most * 1000.0f, sum / static_cast<float>(draws) * 1000.0f, fastest,
                                 tr.sent_fastest, tr.carried, static_cast<double>(tr.drop_most) * 1e-6,
                                 static_cast<double>(tr.delay) * 1e-6);
                        tr.carried = 0;
                        tr.drop_most = 0;
                        tr.sent_fastest = 0.0f;
                        fastest = 0.0f;
                        since = now;
                        most = sum = 0.0f;
                        draws = 0;
                    }
                }
                f.left = hands[0];
                f.right = hands[1];
                f.flags = static_cast<u8>((f.flags & ~(VR::Coop::LeftValid | VR::Coop::RightValid)) |
                                          (hands_valid[0] ? VR::Coop::LeftValid : 0) |
                                          (hands_valid[1] ? VR::Coop::RightValid : 0));
            }
            whip_addr = g_coop_remote.peer[static_cast<size_t>(who)].addr;
            whip_port = g_coop_remote.peer[static_cast<size_t>(who)].port;
            CoopPeer& sp = g_coop_remote.peer[static_cast<size_t>(who)];
            pose_ns = sp.at_ns;
            peer_since = sp.peer_since;
            session = sp.session;
            if (sp.scabbard_ns != 0 && B::SteadyNowNs() - sp.scabbard_ns < 500'000'000) {
                // Eased toward the newest (his packets come 30 a second at most).
                if (!sp.scabbard_have_shown) {
                    sp.scabbard_shown = sp.scabbard;
                    sp.scabbard_have_shown = true;
                } else {
                    // (By the time passed, 45 ms: the same at any frame rate.)
                    const float dt = std::clamp(static_cast<float>(B::SteadyNowNs() - sp.scabbard_shown_ns) * 1e-9f, 0.0f, 0.2f);
                    const float k = 1.0f - std::exp(-dt / 0.045f);
                    sp.scabbard_shown.t = sp.scabbard_shown.t + (sp.scabbard.t - sp.scabbard_shown.t) * k;
                    sp.scabbard_shown.q = B::Slerp(sp.scabbard_shown.q, sp.scabbard.q, k);
                }
                sp.scabbard_shown_ns = B::SteadyNowNs();
                scabbard = sp.scabbard_shown;
                scabbard_on = true;
            } else {
                sp.scabbard_have_shown = false;
            }
        }
    }
    // A downed or flat hunter need not be driving their hands. Never call the
    // game's effect controller while holding the pose lock.
    if (vial_layers)
        HeldVialGlow(chr, vial_layers);
    if (!show || !C::Active()) {
        return;
    }
    if (who >= 0) {
        WhipCoopRemoteTick(chr, whip_addr, whip_port); // his whip's chain, when he sends one
        TransformCoopRemoteTick(chr, whip_addr, whip_port); // his weapon parts' clip
    }
    // His lit Moonlight Sword, whichever way this ends: once his arms (and so his blade) are where
    // they are drawn.
    struct MoonLast {
        u8* chr;
        int who;
        u32 addr;
        u16 port;
        CoopSession session;
        ~MoonLast() {
            // A departed hunter's last pose can still be drawable. Wait for a
            // current pose before consuming effects, without resetting teammates.
            if (who >= 0 && session.revision == Libraries::Np::NpMatching2::RoomMembershipRevision()) {
                MoonCoopRemoteTick(chr, static_cast<size_t>(who), addr, port, session.since);
            }
        }
    } const moon_last{chr, who, whip_addr, whip_port, session};
    static std::array<std::array<u8, 2>, 4> hide_was{}; // (the game thread only)
    if (who >= 0 && ((f.hide[0] | f.hide[1]) != 0 || hide_was[static_cast<size_t>(who)] != f.hide)) {
        // His weapon parts as his own game hides them: the same form override bytes, asked every
        // update (the game takes and clears them, as on his side).
        if (u8* const chr_asm = Read<u8*>(chr + 0x4D0); Plausible(chr_asm)) {
            for (size_t side = 0; side < 2; ++side) {
                u8* const b = chr_asm + 0x268 + 4 * side;
                // A hide that just ended: the bytes back to the game's own "no change" once, in
                // case its reset does not run for another player's hunter (a review's point).
                if (const u8 was = hide_was[static_cast<size_t>(who)][side]; was != 0 && f.hide[side] != was) {
                    for (int k = 0; k < 4; ++k) {
                        if (b[k] == 0xFF) {
                            b[k] = 0xFE;
                        }
                    }
                }
                switch (f.hide[side]) {
                case 1:
                    std::memset(b, 0xFF, 4);
                    break;
                case 2:
                    // Part 1 alone: on his side the Chikage's scabbard, which his own build draws
                    // itself where his hand carries it. Not drawn for him here yet: the game's
                    // scabbard stays on his hip rather than none at all.
                    break;
                case 3:
                    b[0] = 0xFF;
                    break;
                default:
                    break;
                }
            }
            hide_was[static_cast<size_t>(who)] = f.hide;
            static std::array<u8, 2> told{};
            if (f.hide != told) {
                told = f.hide;
                LOG_INFO(Core, "VR coop: the other player's weapon parts are hidden as on his side: left {}, right {}",
                         f.hide[0], f.hide[1]);
            }
        }
    }
    // A flat copy: his quick item with the game's own held effect (a VR copy draws our model of it).
    // VR_COOP_TEST_HELD=<goods> (tests: the rig's guest can only hold its bell): shown as if he held that.
    static const s32 test_held = [] {
        const char* v = std::getenv("VR_COOP_TEST_HELD");
        return v != nullptr ? std::atoi(v) : 0;
    }();
    if (test_held > 0 && who >= 0) {
        f.held = static_cast<u16>(test_held);
        f.flags |= VR::Coop::Driving;
    }
    // (The headset draws our model of it in the frame; the flat screen, first person too, shows
    // the game's.)
    if (who >= 0 && !VR::HasHeadset() && f.held != 0 && (f.flags & VR::Coop::Driving) != 0 &&
        (f.flags & VR::Coop::VialInHand) == 0) {
        const s32 ffx = CoopHeldFfx(static_cast<s32>(f.held));
        HeldRemoteEffect(chr, who, ffx);
        static s32 told = -1;
        if (told != static_cast<s32>(f.held)) {
            told = static_cast<s32>(f.held);
            LOG_INFO(Core, "VR coop: the other player's quick item {} is shown in his hand: {}", f.held,
                     ffx >= 0 ? fmt::format("the game's effect {}", ffx) : std::string{"no effect of the game's for it"});
        }
    }
    if (who >= 0 && (f.flags & VR::Coop::VialInHand) != 0) {
        HeldRemoteVial(chr, who); // asked every update while he holds it
        static bool logged = false;
        if (!logged) {
            logged = true;
            LOG_INFO(Core, "VR coop: the other player's Blood Vial is shown in his hand");
        }
    }
    if (who < 0 || (f.flags & VR::Coop::Driving) == 0) {
        return;
    }
    const char* why = nullptr;
    u8* const pose = FreshPose(chr, why);
    if (pose == nullptr || Read<s32>(pose + 0x10) != C::BoneCount) {
        return;
    }
    B::HkQsTransform* const local = Read<B::HkQsTransform*>(pose + 0x08);
    if (!Plausible(reinterpret_cast<const u8*>(local))) {
        return;
    }
    static std::array<B::QsTransform, C::BoneCount> locals;
    static std::array<B::BodySolver, 4> solvers;
    static std::array<s64, 4> last{};
    B::BodySolver& solver = solvers[static_cast<size_t>(who)];
    s64& last_ns = last[static_cast<size_t>(who)];
    const s64 now = B::SteadyNowNs();
    for (int i = 0; i < C::BoneCount; ++i) {
        locals[static_cast<size_t>(i)] = B::FromHavok(local[i]);
    }
    B::BodyInput in{};
    in.dt = last_ns != 0 && now - last_ns < 200'000'000 ? static_cast<float>(now - last_ns) * 1e-9f : 0.0f;
    last_ns = now;
    in.chr_yaw = B::ChrYaw(frame);
    in.head_yaw = in.chr_yaw;
    in.eye_m = {0.0f, 1.6f, 0.0f};
    in.body_weight = 0.0f;
    in.hide = false;
    // His posture: his eye over his feet as his headset has it (eased, 80 ms): the same solve that
    // leans and ducks our own hunter under our camera leans and ducks him, and turns his trunk
    // toward where he looks. No eye in his frame (a flat build's hello): the game's own posture.
    static std::array<B::Vec3, 4> eye_now{};
    static std::array<bool, 4> eye_have{};
    bool posture = false;
    if (f.eye_valid) {
        B::Vec3& e = eye_now[static_cast<size_t>(who)];
        const B::Vec3 want{f.eye.x, f.eye.y, f.eye.z};
        const float k = eye_have[static_cast<size_t>(who)] && in.dt > 0.0f ? 1.0f - std::exp(-in.dt / 0.08f) : 1.0f;
        e = e + (want - e) * k;
        eye_have[static_cast<size_t>(who)] = true;
        in.eye_m = e;
        in.body_weight = 1.0f;
        in.head_yaw = in.chr_yaw + (f.head_valid ? std::clamp(f.head_yaw, -1.31f, 1.31f) : 0.0f);
        posture = true;
    } else {
        eye_have[static_cast<size_t>(who)] = false;
    }
    // (His hands come smoothed already: HandTrack interpolates between two buffered frames, so the
    // arm moves every drawn frame and his cloth is not jerked in steps; the user, 2026-12-08:
    // "computed locally based on the values we receive + smoothing", and 2026-12-12.)
    if ((f.flags & VR::Coop::LeftValid) != 0) {
        in.target[C::Left] = B::ModelTarget{{f.left.pos.x, f.left.pos.y, f.left.pos.z},
                                            {f.left.rot.x, f.left.rot.y, f.left.rot.z, f.left.rot.w}};
        in.arm_weight[C::Left] = 1.0f;
    }
    if ((f.flags & VR::Coop::RightValid) != 0) {
        in.target[C::Right] = B::ModelTarget{{f.right.pos.x, f.right.pos.y, f.right.pos.z},
                                             {f.right.rot.x, f.right.rot.y, f.right.rot.z, f.right.rot.w}};
        in.arm_weight[C::Right] = 1.0f;
    }
    if (VR::IsEnabled()) {
        RemoteHands(static_cast<size_t>(who), peer_since, Read<u32>(chr + 0x08), pose_ns,
                    now, frame, f, locals, in);
    }
    B::BodyParams params{};
    params.torso_follow = posture;
    params.align = posture;
    const B::BodyOutput out = solver.Solve(locals.data(), in, params);
    if (posture) {
        static bool told = false;
        if (!told && out.ok && (std::fabs(out.lean_fwd) > 0.15f || out.duck > 0.3f || std::fabs(out.shift.y) > 0.1f)) {
            told = true;
            LOG_INFO(Core, "VR coop: the other player's body follows his headset (lean {:.0f} deg, duck {:.2f}, shift {:.2f} m down)",
                     out.lean_fwd * 57.2958f, out.duck, -out.shift.y);
        }
    }
    if (!out.ok) {
        static int logged = 0;
        if (logged++ < 4) {
            LOG_INFO(Core, "VR coop: the other player's arms not solved ({})", out.fail ? out.fail : "?");
        }
        return;
    }
    for (int i = 0; i < C::BoneCount; ++i) {
        if (out.written.test(static_cast<size_t>(i))) {
            B::ToHavok(locals[static_cast<size_t>(i)], local[i]);
        }
    }
    // His head: turned from where the animation has it by where his headset looks (eased, at most
    // 75 degrees to a side and 45 up or down: a neck's reach), about the model's up and his right.
    static std::array<std::array<float, 2>, 4> look{};
    {
        auto& l = look[static_cast<size_t>(who)];
        const float want_yaw = f.head_valid ? std::clamp(f.head_yaw, -1.31f, 1.31f) : 0.0f;
        const float want_pitch = f.head_valid ? std::clamp(f.head_pitch, -0.79f, 0.79f) : 0.0f;
        const float k = in.dt > 0.0f ? 1.0f - std::exp(-in.dt / 0.08f) : 1.0f;
        l[0] += (want_yaw - out.torso_delta - l[0]) * k; // (his trunk already turned that much)
        l[1] += (want_pitch - l[1]) * k;
        if (std::fabs(l[0]) > 0.01f || std::fabs(l[1]) > 0.01f) {
            static std::array<B::QsTransform, C::BoneCount> model;
            for (int i = 0; i < C::BoneCount; ++i) {
                locals[static_cast<size_t>(i)] = B::FromHavok(local[i]);
            }
            if (B::LocalToModel(locals.data(), C::Parents.data(), C::BoneCount, model.data())) {
                const B::Quat turn = B::Normalize(B::AxisAngle({0.0f, 1.0f, 0.0f}, l[0]) * B::AxisAngle({1.0f, 0.0f, 0.0f}, -l[1]));
                const B::Quat parent = model[static_cast<size_t>(C::Parents[C::Head])].q;
                B::QsTransform x = locals[C::Head];
                x.q = B::Normalize(B::Conjugate(parent) * turn * model[C::Head].q);
                B::ToHavok(x, local[C::Head]);
                static std::array<bool, 2> told{};
                const size_t side = l[0] > 0.0f ? 0 : 1;
                if (std::fabs(l[0]) > 0.5f && !told[side]) {
                    told[side] = true;
                    LOG_INFO(Core, "VR coop: the other player's head is turned {:.0f} degrees to his left, {:.0f} up",
                             l[0] * 57.2958f, l[1] * 57.2958f);
                }
            }
        }
    }
    // His fingers: each bit a curled finger, eased so a bit's flip is a quick close, not a snap.
    static std::array<std::array<std::array<float, 3>, 2>, 4> curl{};
    for (int h = 0; h < 2; ++h) {
        const u8 bits = f.fingers[static_cast<size_t>(h)];
        const bool arm = (f.flags & (h == C::Left ? VR::Coop::LeftValid : VR::Coop::RightValid)) != 0;
        if (!arm || !VR::Coop::DrawCurls(bits)) {
            continue;
        }
        auto& c = curl[static_cast<size_t>(who)][static_cast<size_t>(h)];
        const std::array<float, 3> want = {(bits & VR::Coop::Thumb) ? 1.0f : 0.0f, (bits & VR::Coop::Index) ? 1.0f : 0.0f,
                                           (((bits & VR::Coop::Middle) ? 1.0f : 0.0f) + ((bits & VR::Coop::RingPinky) ? 1.0f : 0.0f)) * 0.5f};
        const float step = in.dt > 0.0f ? std::min(in.dt * 14.0f, 1.0f) : 1.0f;
        for (size_t k = 0; k < 3; ++k) {
            c[k] += (want[k] - c[k]) * step;
        }
        const auto side = static_cast<C::Side>(h);
        const auto& bones = side == C::Right ? G::RightFingers : G::LeftFingers;
        const G::Shape shape = VR::Body::Rig::ShapeOf({c[0], c[1], c[2]});
        for (int fi = 0; fi < 5; ++fi) {
            for (int j = 0; j < 3; ++j) {
                const int bone = bones[static_cast<size_t>(fi)][static_cast<size_t>(j)];
                B::QsTransform x = B::FromHavok(local[bone]);
                x.q = G::ShapeLocal(shape, fi, j, 1.0f, 1.0f, C::Ref(), side);
                B::ToHavok(x, local[bone]);
            }
        }
    }
    if (scabbard_on && B::IsFinite(scabbard) && B::Length(scabbard.t) < 3.0f) {
        // His scabbard where his own build carries it: the game hangs its scabbard on this bone.
        B::QsTransform x = B::FromHavok(local[C::B_Weapon_Case_spine]);
        x.t = scabbard.t;
        x.q = B::Normalize(scabbard.q);
        B::ToHavok(x, local[C::B_Weapon_Case_spine]);
        static bool told = false;
        if (!told) {
            told = true;
            LOG_INFO(Core, "VR coop: the other player's scabbard is carried as on his side");
        }
    }
    if (g_coop_shown.fetch_add(1, std::memory_order_relaxed) == 0) {
        LOG_INFO(Core, "VR coop: the other player's arms are drawn from his own hands ({} bones)",
                 out.written.count());
    }
}

void PS4_SYSV_ABI OnPoseWritten(u8* chr) {
    if (chr == nullptr) {
        return;
    }
    u8* const world = Read<u8*>(g_base + WorldChrManRva);
    if (!Plausible(world) || Read<u8*>(world + OffsetMainPlayer) != chr) {
        g_other_calls.fetch_add(1, std::memory_order_relaxed);
        CoopRemotePoseWritten(chr);
        VR::Bloodborne::SeamlessKeepDownedBody(chr); // (a downed partner stays in sight)
        return;
    }
    UndoLateFix(chr); // a throttled frame (no copy) keeps no render shift into its refresh and solve
    if (g_busy.test_and_set(std::memory_order_acquire)) {
        g_busy_calls.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const bool body = !g_disabled.load(std::memory_order_relaxed);
    if (body) {
        MainPoseWritten(chr);
    }
    const PoseSide& s = Pose();
    const B::GateOut& g = s.gate_out;
    UpdateChurchCannonMount(chr, s, body);
    const bool tonitrus = body && s.weapon_family == 130 && s.weapon_id >= 0;
    // Only a hit or its get-up can refund a lift that already sent L1.
    const bool hit = tonitrus && g.reason == B::GateReason::Anim &&
                     (g.owner == B::AnimClass::Damage || g.owner == B::AnimClass::Dodge) &&
                     B::PhysicalTransformInterrupted(g);
    HeldPoseTick(chr, {body, g.reason, g.owner, g.held, B::BloodBulletVialWindow(g), tonitrus,
                       hit});
    // The gun after the held item (a vial stepping aside for a pull is seen this update): its
    // shot, flash and status (core/vr/bloodborne_gun.h).
    // A weapon switch keeps both arms yours, but the game takes no shot or swing until it takes
    // R1 again (AnimGate's swing lock): the gun and the melee see the arm as the game's.
    // A kept dodge with dodge_attack takes the swing and the shot at once (GateOut::dodge_attack);
    // a kept hit reaction with hit_shoot takes the shot (GateOut::hit_shoot; the swing waits).
    GunPoseTick(chr, {body, body && s.inactive == nullptr && !DryRun(),
                      g.ik[C::Left] && (g.attack_ok[C::Left] || g.dodge_attack || g.hit_shoot),
                      body ? s.arm_weight[C::Left] : 0.0f, g.reason,
                      body && g.dodge_attack && g.ik[C::Left],
                      body && g.hit_shoot && !g.attack_ok[C::Left],
                      body ? s.gun_angle.Degrees() : VR::Gun::GunAngles{}, s.gun_alignment,
                      s.gun_mount});
    // Physical melee: the swing's attack on the IK blade (core/vr/bloodborne_melee.h).
    const bool chair_grip = GehrmanChairGrabAvailable(0, s.last_pose_call_ns) || GehrmanChairGrabAvailable(1, s.last_pose_call_ns);
    MeleePoseTick(chr, {body, body && s.inactive == nullptr && !DryRun() && !chair_grip,
                        g.ik[C::Right] && g.attack_ok[C::Right],
                        body ? s.arm_weight[C::Right] : 0.0f, g.reason, g.held, g.owner_id,
                        g.kept && g.ik[C::Right] && !g.attack_ok[C::Right],
                        body && g.dodge_attack && g.ik[C::Right],
                        g.ik[C::Left] && g.attack_ok[C::Left],
                        body ? s.arm_weight[C::Left] : 0.0f, s.reused, s.anchor.base_yaw,
                        s.edits_in_pose ? s.locals.data() : nullptr,
                        s.edits_in_pose && s.frame.valid ? &s.frame : nullptr, s.last_solve_ns,
                        g_scabbard.weapon_id == s.weapon_id ? g_scabbard.burst_ns : 0});
    // The right hand's shots, after the melee update named the weapon and its form.
    BladeShotTick(chr, {body && s.inactive == nullptr && !DryRun(),
                        body && g.ik[C::Right] && g.attack_ok[C::Right] &&
                            s.arm_weight[C::Right] >= 0.5f,
                        g.reason});
    CoopTick(chr);
    CoopLaunchTick();
    CoopSendPose(chr, s, body && s.inactive == nullptr && !DryRun(), B::SteadyNowNs());
    g_busy.clear(std::memory_order_release);
}

// Tail-patch path: after the copy of every character (rdi = the character, rsi = its pose).
void PS4_SYSV_ABI OnPoseWrittenTail(u8* chr, u8* /*pose*/) {
    GehrmanChairPose(chr);
    SeverPose(chr);
    OnPoseWritten(chr);
}

// ---- Render-camera hook (loop thread) -----------------------------------------------------------

struct RenderSide {
    bool first_logged{false};
    bool anchor_logged{false};
    s64 window_start{0};
    u32 ticks{0};
    u32 anchors{0};
    B::Vec3 eye_m{};
    // W drift between the pose copy and this hook.
    u32 drift_frames{0};
    float drift_yaw_max{0.0f};
    double drift_yaw_sum{0.0};
    float drift_angle_max{0.0f};
    float drift_distance_max{0.0f};
    // FK check against GetDmyPolyMtx (the game's dummies from the locals we left), and the
    // rendered weapon dummy against the arm's target.
    s64 last_proof_ns{0};
    std::array<float, 2> proof_error{-1.0f, -1.0f};    // with W read here
    std::array<float, 2> proof_error_e0{-1.0f, -1.0f}; // with W at the pose copy
    std::array<float, 2> target_error{-1.0f, -1.0f};   // dummy vs target, m
    std::array<float, 2> target_angle{-1.0f, -1.0f};   // dummy vs target, radians
    std::array<bool, 2> axes_rows{};                   // the game's dummy axes are its rows
    std::array<s32, 2> proof_found{};
    std::array<bool, 2> proof_logged{};
    // The weapon follows the hand (body plan S11): the in-hand blade line (dummies x100 -> x110
    // of a right-weapon part, dummy groups 10-13) against R_Weapon -Y (the default grip's blade
    // axis) and against the arm's target, its length (constant across poses), and the left gun's
    // attach dummy against the left target.
    s32 blade_group{-1};
    float blade_length{-1.0f};
    s32 blade_family{-1};          // the weapon the length range and the first line are for
    float blade_length_min{-1.0f}; // since that weapon was drawn
    float blade_length_max{-1.0f};
    float blade_vs_bone{-1.0f};   // radians
    float blade_vs_target{-1.0f}; // radians
    bool blade_logged{false};
    s32 gun_dummy{-1};
    float gun_error{-1.0f}; // m
    // Kept here, off the guest thread's stack.
    Snapshot snapshot{};
    std::array<B::QsTransform, C::BoneCount> proof_locals{};
};

RenderSide& Render() {
    static RenderSide side;
    return side;
}

// A dummy poly's world position (GetDmyPolyMtx), or false when the game has none with that id.
bool DummyAt(u8* chr, s32 id, B::Vec3& out) {
    alignas(16) std::array<float, 8 * 12> m{};
    if (g_dmy_poly(chr, m.data(), &id, 1) < 1) {
        return false;
    }
    out = {m[3], m[7], m[11]};
    return true;
}

// S11: the blade line of the part in the right hand. A part's dummies 100 and 110 (bone "edge":
// the Saw Cleaver's blade segment, 100 by the handle) exist for every right-weapon part that is
// loaded, sheathed or not; the one in hand has one of them within 0.25 m of R_Weapon.
void BladeCheck(RenderSide& r, u8* chr, const B::ChrFrame& render) {
    r.blade_group = -1;
    r.blade_length = r.blade_vs_bone = r.blade_vs_target = -1.0f;
    const auto weapon =
        B::ModelOf(r.proof_locals.data(), C::Parents.data(), C::BoneCount, C::R_Weapon);
    if (!weapon) {
        return;
    }
    const B::Vec3 grip = B::ToWorld(render, weapon->t);
    if (r.snapshot.right_family != r.blade_family) {
        r.blade_family = r.snapshot.right_family;
        r.blade_length_min = r.blade_length_max = -1.0f;
        r.blade_logged = false;
    }
    for (const s32 group : {10, 12, 11, 13}) {
        B::Vec3 root{}, tip{};
        if (!DummyAt(chr, group * 1000 + 100, root) || !DummyAt(chr, group * 1000 + 110, tip) ||
            std::min(B::Length(root - grip), B::Length(tip - grip)) > 0.25f) {
            continue;
        }
        const B::Vec3 line = tip - root;
        if (B::Length(line) < 0.01f) {
            continue;
        }
        const B::Vec3 down{0.0f, -1.0f, 0.0f}; // the default grip's blade axis on R_Weapon
        r.blade_group = group;
        r.blade_length = B::Length(line);
        r.blade_length_min = r.blade_length_min < 0.0f
                                 ? r.blade_length
                                 : std::min(r.blade_length_min, r.blade_length);
        r.blade_length_max = std::max(r.blade_length_max, r.blade_length);
        r.blade_vs_bone = B::Angle(line, B::RotateToWorld(render, B::Rotate(weapon->q, down)));
        const auto& snap = r.snapshot;
        if (snap.wrote && snap.arm_solved[C::Right] && snap.arm_weight[C::Right] >= 0.999f) {
            const B::Vec3 target =
                B::RotateToWorld(render, B::Rotate(snap.target[C::Right].q, down));
            r.blade_vs_target = B::Angle(line, target);
        }
        if (!r.blade_logged) {
            r.blade_logged = true;
            LOG_INFO(Core,
                     "VR body: blade check ({}) dmy {}100 -> {}110: {} -> {} ({:.1f} mm, {:.1f} cm "
                     "from R_Weapon), {:.1f} deg from R_Weapon -Y (the default grip's blade axis; "
                     "about 180 = the dummies run the other way)",
                     B::WeaponName(r.blade_family), group, group, Pos(root), Pos(tip),
                     r.blade_length * 1000.0f, B::Length(root - grip) * 100.0f,
                     r.blade_vs_bone / B::Deg);
        }
        return;
    }
}

// S11: the left gun's attach dummy (its weapon family's left form-A dummy on L_Weapon: 345, 347 or
// 348; 345 when unknown) against where the left target puts it, with the left arm fully on IK.
void GunCheck(RenderSide& r, u8* chr, const B::ChrFrame& render) {
    r.gun_dummy = -1;
    r.gun_error = -1.0f;
    const auto& snap = r.snapshot;
    if (!snap.wrote || !snap.arm_solved[C::Left] || snap.arm_weight[C::Left] < 0.999f ||
        HeldLeftHidden()) { // the held vial hid the gun
        return;
    }
    const C::Skeleton* const sk = C::Active();
    if (sk == nullptr) {
        return;
    }
    const C::DummyPoly* dummy = &sk->left_gun;
    if (const auto* f = B::Weapons::FindFamily(snap.left_family); f != nullptr) {
        for (const C::DummyPoly* d : {&sk->left_gun, &sk->left_gun2, &sk->left_gun3}) {
            if (d->id == f->dmy_left) {
                dummy = d;
            }
        }
    }
    B::Vec3 game{};
    if (!DummyAt(chr, dummy->id, game)) {
        return;
    }
    const B::ModelTarget& t = snap.target[C::Left];
    const B::Vec3 offset{dummy->position[0], dummy->position[1], dummy->position[2]};
    r.gun_dummy = dummy->id;
    r.gun_error = B::Length(B::ToWorld(render, t.p + B::Rotate(t.q, offset)) - game);
}

// The game's dummy 300 (R_Weapon) / 340 (L_Weapon) against host FK of the locals the pose copy
// left (the animation, or the body's write) composed with W: proves the FK, W and the space
// conventions, and with the write that nothing later overwrote the arms (expected under 1 mm).
// With an arm fully on IK, also the dummy against the arm's target: where the weapon is rendered
// against where your controller says it should be.
void ProveFk(RenderSide& r, u8* chr, const B::ChrFrame& e0, const B::ChrFrame& render) {
    const C::Skeleton* const sk = C::Active();
    if (sk == nullptr) {
        return;
    }
    auto& locals = r.proof_locals;
    for (size_t i = 0; i < locals.size(); ++i) {
        locals[i] = B::FromHavok(r.snapshot.locals[i]);
    }
    for (int side = 0; side < 2; ++side) {
        const auto i = static_cast<size_t>(side);
        const C::DummyPoly& dummy =
            side == C::Right ? sk->right_weapon_base : sk->left_weapon_base;
        const auto model = B::ModelOf(locals.data(), C::Parents.data(), C::BoneCount, dummy.bone);
        r.proof_error[i] = r.proof_error_e0[i] = r.target_error[i] = r.target_angle[i] = -1.0f;
        if (!model) {
            continue;
        }
        const B::Vec3 offset{dummy.position[0], dummy.position[1], dummy.position[2]};
        const B::Vec3 forward{dummy.forward[0], dummy.forward[1], dummy.forward[2]};
        const B::Vec3 up{dummy.up[0], dummy.up[1], dummy.up[2]};
        const B::Vec3 m = model->t + B::Rotate(model->q, B::Mul(model->s, offset));
        alignas(16) std::array<float, 8 * 12> out{};
        const s32 id = dummy.id;
        r.proof_found[i] = g_dmy_poly(chr, out.data(), &id, 1);
        if (r.proof_found[i] < 1) {
            if (!r.proof_logged[i]) {
                r.proof_logged[i] = true;
                LOG_INFO(Core, "VR body: FK check dmy {}: GetDmyPolyMtx found {}", dummy.id,
                         r.proof_found[i]);
            }
            continue;
        }
        const B::Vec3 game{out[3], out[7], out[11]};
        r.proof_error[i] = B::Length(B::ToWorld(render, m) - game);
        r.proof_error_e0[i] = e0.valid ? B::Length(B::ToWorld(e0, m) - game) : -1.0f;
        // The dummy's forward and up from the game's 3x4: its columns 2 and 1, or its rows
        // (whichever matches host FK; the first line logs both).
        const B::Vec3 fk_forward = B::RotateToWorld(render, B::Rotate(model->q, forward));
        const B::Vec3 fk_up = B::RotateToWorld(render, B::Rotate(model->q, up));
        const B::Vec3 col_forward{out[2], out[6], out[10]}, col_up{out[1], out[5], out[9]};
        const B::Vec3 row_forward{out[8], out[9], out[10]}, row_up{out[4], out[5], out[6]};
        const float col_err = std::max(B::Angle(fk_forward, col_forward), B::Angle(fk_up, col_up));
        const float row_err = std::max(B::Angle(fk_forward, row_forward), B::Angle(fk_up, row_up));
        r.axes_rows[i] = row_err < col_err;
        const B::Vec3 game_forward = r.axes_rows[i] ? row_forward : col_forward;
        const B::Vec3 game_up = r.axes_rows[i] ? row_up : col_up;
        if (r.snapshot.wrote && r.snapshot.arm_solved[i] && r.snapshot.arm_weight[i] >= 0.999f) {
            const B::ModelTarget& t = r.snapshot.target[i];
            const B::Vec3 target = t.p + B::Rotate(t.q, offset);
            r.target_error[i] = B::Length(B::ToWorld(render, target) - game);
            r.target_angle[i] =
                std::max(B::Angle(B::RotateToWorld(render, B::Rotate(t.q, forward)), game_forward),
                         B::Angle(B::RotateToWorld(render, B::Rotate(t.q, up)), game_up));
        }
        if (!r.proof_logged[i]) {
            r.proof_logged[i] = true;
            LOG_INFO(Core,
                     "VR body: FK check dmy {} on bone {}: found {}, game rows ({:.4f} {:.4f} "
                     "{:.4f} {:.4f}) ({:.4f} {:.4f} {:.4f} {:.4f}) ({:.4f} {:.4f} {:.4f} {:.4f}) "
                     "next ({:.4f} {:.4f} {:.4f} {:.4f}) | FK pos {} fwd {} up {} | error {:.2f} "
                     "mm (W at the copy {:.2f} mm), axes {:.2f} deg as columns, {:.2f} as rows",
                     dummy.id, static_cast<int>(dummy.bone), r.proof_found[i], out[0], out[1],
                     out[2], out[3], out[4], out[5], out[6], out[7], out[8], out[9], out[10],
                     out[11], out[12], out[13], out[14], out[15], Pos(B::ToWorld(render, m)),
                     Pos(fk_forward), Pos(fk_up), r.proof_error[i] * 1000.0f,
                     r.proof_error_e0[i] * 1000.0f, col_err / B::Deg, row_err / B::Deg);
        }
    }
    BladeCheck(r, chr, render);
    GunCheck(r, chr, render);
}

// Log mode: W drift between the pose copy and now, and (every 0.5 s) the FK and target checks.
void Measure(RenderSide& r, u8* chr, const B::ChrFrame& now_frame, s64 now) {
    std::array<float, 12> snapshot_w{};
    const bool proof_due = g_dmy_poly != nullptr && now - r.last_proof_ns >= WindowNs;
    {
        std::scoped_lock lock{g_snapshot_mutex};
        if (g_snapshot.chr != chr || now - g_snapshot.ns > SnapshotMaxAgeNs) {
            return; // no pose copy of this character in this frame
        }
        snapshot_w = g_snapshot.w;
        if (proof_due) {
            r.snapshot = g_snapshot;
        }
    }
    B::ChrFrame e0{};
    if (B::ChrFrameFromRows(snapshot_w, e0)) {
        const B::FrameDrift drift = B::Drift(e0, now_frame);
        ++r.drift_frames;
        r.drift_yaw_max = std::max(r.drift_yaw_max, std::abs(drift.yaw));
        r.drift_yaw_sum += std::abs(drift.yaw);
        r.drift_angle_max = std::max(r.drift_angle_max, drift.angle);
        r.drift_distance_max = std::max(r.drift_distance_max, drift.distance);
    }
    if (proof_due) {
        r.last_proof_ns = now;
        ProveFk(r, chr, e0, now_frame);
    }
}

void LogRender(RenderSide& r, s64 now) {
    const auto error = [](float metres) {
        return metres < 0.0f ? std::string{"-"} : fmt::format("{:.2f}", metres * 1000.0f);
    };
    const auto target = [&r](int side) {
        const auto i = static_cast<size_t>(side);
        if (r.target_error[i] < 0.0f) {
            return std::string{"-"};
        }
        return fmt::format("{:.1f} mm {:.1f} deg", r.target_error[i] * 1000.0f,
                           r.target_angle[i] / B::Deg);
    };
    const auto angle = [](float radians) {
        return radians < 0.0f ? std::string{"-"} : fmt::format("{:.1f}", radians / B::Deg);
    };
    std::string blade = "blade -";
    if (r.blade_group >= 0) {
        blade = fmt::format("blade grp {} {:.1f} mm ({:.1f}..{:.1f}) vs R_Weapon -Y {} deg vs "
                            "target {} deg",
                            r.blade_group, r.blade_length * 1000.0f, r.blade_length_min * 1000.0f,
                            r.blade_length_max * 1000.0f, angle(r.blade_vs_bone),
                            angle(r.blade_vs_target));
    }
    LOG_INFO(Core,
             "VR body: view anchors {}/{} eye_m {} | W drift (copy->render) yaw max {:.2f} avg "
             "{:.3f} deg rot max {:.2f} deg pos max {:.1f} cm ({} frames) | FK vs GetDmyPolyMtx "
             "dmy300 {} mm (W at copy {}) dmy340 {} mm (W at copy {}) | dummy vs target R {} L "
             "{} | {} | gun dmy {} {} mm",
             r.anchors, r.ticks, Pos(r.eye_m), r.drift_yaw_max / B::Deg,
             r.drift_frames != 0 ? r.drift_yaw_sum / static_cast<double>(r.drift_frames) / B::Deg
                                 : 0.0,
             r.drift_angle_max / B::Deg, r.drift_distance_max * 100.0f, r.drift_frames,
             error(r.proof_error[C::Right]), error(r.proof_error_e0[C::Right]),
             error(r.proof_error[C::Left]), error(r.proof_error_e0[C::Left]), target(C::Right),
             target(C::Left), blade, r.gun_dummy, error(r.gun_error));
    r.window_start = now;
    r.ticks = r.anchors = r.drift_frames = 0;
    r.drift_yaw_max = r.drift_angle_max = r.drift_distance_max = 0.0f;
    r.drift_yaw_sum = 0.0;
}

// ---- Install ------------------------------------------------------------------------------------

// The hunter's skeleton for everything that needs it, the body on or off (the gun's barrel, the
// vial's arm zone, the wrist gauge): from the main player's live pose (his behaviour graph
// running), as soon as he exists (core/vr/bloodborne_skeleton.cpp; once).
void ReadSkeleton() {
    if (*SkeletonFailure() != '\0') {
        return;
    }
    u8* const chr = MainPlayer();
    if (chr == nullptr) {
        return;
    }
    u8* const mods = Read<u8*>(chr + OffsetChrModules);
    u8* const mod = Plausible(mods) ? Read<u8*>(mods + OffsetBehaviorModule) : nullptr;
    u8* const wrapper = Plausible(mod) ? Read<u8*>(mod + OffsetModWrapper) : nullptr;
    if (!Plausible(wrapper) || Read<u8>(mod + OffsetModActive) == 0 ||
        Read<u64>(wrapper + OffsetWrapperGraph) == 0) {
        return;
    }
    const char* why = "";
    u8* const pose = PoseNode(chr, why);
    if (pose != nullptr) {
        EnsureSkeleton(Read<u8*>(pose + OffsetPoseSkeleton));
    }
}

// The settings allow a body (logged when they do not).
bool BodyWanted() {
    if (!B::GetBodySettings().body) {
        LOG_INFO(Core, "VR body: off (vr.ini body=0)");
        return false;
    }
    if (!VR::IsFirstPerson()) {
        LOG_INFO(Core, "VR body: off (third person: vr.ini first_person=0)");
        return false;
    }
    return true;
}

void CheckDmyPoly(u8* module) {
    if (std::memcmp(module + DmyPolyRva, DmyPolySig.data(), DmyPolySig.size()) == 0) {
        g_dmy_poly = reinterpret_cast<DmyPolyFn>(module + DmyPolyRva);
    } else if (LogLevel() > 0) {
        LOG_WARNING(Core, "VR body: GetDmyPolyMtx signature MISMATCH (no FK check); live bytes {}",
                    Hook::HexBytes(module + DmyPolyRva, DmyPolySig.size()));
    }
}

// The engine code behind the animation gate's signals (the same checks as the cinematic
// detection's). A mismatch turns that signal off for the session; without the ring the arms stay
// yours except for the signals left.
void CheckGateCode(u8* module) {
    const auto matches = [module](u64 rva, const auto& signature) {
        return std::memcmp(module + rva, signature.data(), signature.size()) == 0;
    };
    g_gate_ring = matches(L::TimeActPushRva, L::TimeActPushSig);
    g_gate_event = matches(L::Act8Rva, L::Act8Sig);
    g_gate_throw = matches(L::IsInThrowRva, L::IsInThrowSig);
    g_gate_ladder = matches(L::Act26Rva, L::Act26Sig);
    g_gate_cancel = matches(L::JumpTableRva, L::JumpTableSig) &&
                    matches(L::JumpTable4Rva, L::JumpTable4Sig) &&
                    matches(L::JumpTable11Rva, L::JumpTable11Sig) &&
                    matches(L::JumpTable16Rva, L::JumpTable16Sig);
    const auto verdict = [](bool ok) { return ok ? "ok" : "MISMATCH"; };
    LOG_INFO(Core,
             "VR body: animation gate taPush@1A28173={} act8@1A11557={} isInThrow@1A61550={} "
             "act26@1A11A67={} cancel windows@1A2173A={} (arm_anim_gate={} arm_keep_on_hit={} "
             "arm_keep_on_dodge={})",
             verdict(g_gate_ring), verdict(g_gate_event), verdict(g_gate_throw),
             verdict(g_gate_ladder), verdict(g_gate_cancel),
             B::GetBodySettings().arm_anim_gate ? 1 : 0,
             B::GetBodySettings().arm_keep_on_hit ? 1 : 0,
             B::GetBodySettings().arm_keep_on_dodge ? 1 : 0);
    const auto dump = [module](const char* name, u64 rva, size_t length) {
        LOG_WARNING(Core, "VR body: {} live bytes at {:#x}: {}", name, rva,
                    Hook::HexBytes(module + rva, length));
    };
    if (!g_gate_ring) {
        dump("TimeActPush", L::TimeActPushRva, L::TimeActPushSig.size());
    }
    if (!g_gate_event) {
        dump("act8", L::Act8Rva, L::Act8Sig.size());
    }
    if (!g_gate_throw) {
        dump("IsInThrow", L::IsInThrowRva, L::IsInThrowSig.size());
    }
    if (!g_gate_ladder) {
        dump("act26", L::Act26Rva, L::Act26Sig.size());
    }
    if (!g_gate_cancel) {
        dump("JumpTable", L::JumpTableRva, L::JumpTableSig.size());
        dump("JumpTable 4", L::JumpTable4Rva, L::JumpTable4Sig.size());
        dump("JumpTable 11", L::JumpTable11Rva, L::JumpTable11Sig.size());
        dump("JumpTable 16", L::JumpTable16Rva, L::JumpTable16Sig.size());
    }
}

// blade_sounds: the game's PlaySound and its sound type table (both compared, never patched).
// PlaySound's first 16 bytes may already be a jump: the bow's release-sound listener and
// VR_SOUND_TRACE detour them before the body installs (the 2026-10-13 run: no blade sounds), and
// a call through the detour still plays the sound; so only the bytes after them are compared.
constexpr size_t PlaySoundDetoured = 16;
void CheckSoundCode(u8* module) {
    // The game's recordings the VR mixers play (the grind, the Beast Cutter's close): decoded from
    // the player's files now, whatever the sound code below (they need no hook).
    VR::GameSounds::LoadAsync();
    const bool ok =
        std::memcmp(module + PlaySoundRva + PlaySoundDetoured,
                    PlaySoundSig.data() + PlaySoundDetoured,
                    PlaySoundSig.size() - PlaySoundDetoured) == 0 &&
        std::memcmp(module + SoundTypeRva, SoundTypeSig.data(), SoundTypeSig.size()) == 0;
    if (!ok) {
        LOG_WARNING(Core, "VR body: PlaySound / sound type signature MISMATCH: no blade sounds");
        return;
    }
    g_play_sound = reinterpret_cast<PlaySoundFn>(module + PlaySoundRva);
    s32 disp{};
    std::memcpy(&disp, module + SoundTypeRva + 3, sizeof(disp));
    g_sound_table = module + SoundTypeRva + 7 + disp;
    const auto& set = VR::BladeSound::GetSettings();
    LOG_INFO(Core, "VR body: PlaySound ok (blade_sounds={}, blade_grind={})", set.on ? 1 : 0,
             set.grind);
}

// PlayerIns vt+0x388 holds the equip data layout the weapon id is read with; without it every
// weapon uses the global grip and the grip adjust is refused.
void CheckWeaponCode(u8* module) {
    g_weapon_ok = std::memcmp(module + WeaponIdRva, WeaponIdSig.data(), WeaponIdSig.size()) == 0;
    if (g_weapon_ok) {
        LOG_INFO(Core, "VR body: weapon id code@18FB090=ok (per-weapon grips, grip adjust={})",
                 B::GetBodySettings().grip_adjust ? 1 : 0);
    } else {
        LOG_WARNING(Core,
                    "VR body: weapon id code@18FB090 MISMATCH (live bytes {}); every weapon uses "
                    "the weapon_grip_pitch_deg/_yaw_deg/_roll_deg grip, no grip adjust",
                    Hook::HexBytes(module + WeaponIdRva, WeaponIdSig.size()));
    }
}

void LogInstalled(const char* how) {
    const auto& b = B::GetBodySettings();
    LOG_INFO(
        Core,
        "VR body: pose hook installed ({}, {}); mode={} arm_ik={} pair_sync={} torso_follow={} "
        "({}/{} deg, {} ms) body_align={} ({}, vertical deadband {} m, duck lean {} deg, shoulder "
        "reach {} deg, {} m, back {} m, down {} m, {} ms) natural_arms={} (forearm {}/{} deg, "
        "twist {} deg) blend in/out "
        "{}/{} ms "
        "anim_gate={} grip trim pitch/yaw/roll={}/{}/{} blade_pitch={} grip_adjust={} "
        "body_haptics={} budget={} us | {}{}{}",
        MethodName(Method()), how, B::BodyModeName(b.mode), b.arm_ik ? 1 : 0,
        b.arm_pair_sync ? 1 : 0, b.torso_follow ? 1 : 0, b.torso_deadzone_deg, b.torso_max_deg,
        b.torso_follow_ms, b.body_align ? 1 : 0, b.body_posture_lean ? "lean" : "shift",
        b.body_vertical_deadband_m, b.body_duck_lean_deg, b.body_shoulder_reach_deg,
        b.body_align_max_m, b.body_back_m, b.body_back_down_m,
        b.body_align_ms, b.body_natural_arms ? 1 : 0, b.body_forearm_pronation_deg,
        b.body_forearm_supination_deg, b.body_wrist_twist_max_deg, b.arm_blend_in_ms,
        b.arm_blend_out_ms, b.arm_anim_gate ? 1 : 0,
        b.weapon_grip_pitch_deg, b.weapon_grip_yaw_deg, b.weapon_grip_roll_deg,
        VR::GetSettings().blade_pitch_deg, b.grip_adjust ? 1 : 0, b.body_haptics ? 1 : 0,
        b.body_budget_us,
        DryRun() ? "DRY RUN: the body is solved every frame, nothing written"
                 : "the body is written into the hunter's pose",
        LogLevel() > 0 ? fmt::format(" log={}", LogLevel()) : std::string{},
        RecordPath().empty() ? std::string{} : " record=" + RecordPath());
}

// The Gehrman wheelchair (bloodborne_wheelchair.cpp) needs the seated Gehrman's own pose
// copy. The slot hook wraps only the player classes' tables (PoseCopySlotRvas), so the chair
// never saw him (the user's headset run, 2026-11-04: "I still can't push gehrman around"): the
// same slot (+0xE0) of the ChrIns and EnemyIns tables it accepts, each checked to hold the same
// pose copy first, wrapped only while the chair is on.
constexpr std::array<u64, 2> NpcPoseCopySlotRvas = {0x538E2D0 + 0xE0, 0x538EBC0 + 0xE0};
// (Never freed: a game thread may still call through the tables at exit.)
Xbyak::CodeGenerator* g_npc_code = nullptr;

// The same two tables' update (vt+0xF8, 0x18BF460, every character every frame on its own thread:
// its ChrCtrl's ragdoll update writes a dead enemy's model-space pose from the ragdoll, after the
// pose copy). Its wrapper (the Beast Claw's dismemberment: a cut corpse's piece is shrunk in that
// pose too, bloodborne_sever.cpp SeverAfterUpdate) is built at start but in the game's tables only
// while a cut corpse is hidden (SeverNpcUpdateHook): otherwise the game calls its own update
// straight, nothing added.
constexpr std::array<u64, 2> NpcUpdateSlotRvas = {0x538E2D0 + 0xF8, 0x538EBC0 + 0xF8};
constexpr u64 NpcUpdateRva = 0x18BF460;
std::array<Xbyak::CodeGenerator*, 2> g_npc_update_code{}; // never freed (as g_npc_code)
std::mutex g_npc_update_mutex;
u8* g_npc_update_module = nullptr;            // under g_npc_update_mutex
std::array<u64, 2> g_npc_update_stub{};      // ... 0: that slot not wrapped
bool g_npc_update_in = false;                // ... swapped in
std::atomic<bool> g_npc_pose_wrapped{false}; // InstallNpcSlots swapped both pose slots

void PS4_SYSV_ABI OnNpcUpdated(u8* chr) {
    VR::Bloodborne::SeverAfterUpdate(chr);
}

void InstallNpcUpdateSlots(u8* module, u64 size) {
    if (!VR::Bloodborne::SeverEnabled()) {
        return;
    }
    const u64 original = reinterpret_cast<u64>(module + NpcUpdateRva);
    int wrapped = 0;
    for (size_t i = 0; i < NpcUpdateSlotRvas.size(); ++i) {
        const u64 rva = NpcUpdateSlotRvas[i];
        if (size < rva + sizeof(u64) || Read<u64>(module + rva) != original) {
            LOG_WARNING(Core, "VR sever: NPC update slot {:#x} is not the update ({}); a ragdolled "
                              "cut corpse keeps its part there",
                        rva, size < rva + sizeof(u64)
                                 ? std::string{"past the eboot"}
                                 : Rva(reinterpret_cast<const u8*>(Read<u64>(module + rva))));
            continue;
        }
        void* stub = nullptr;
        try {
            g_npc_update_code[i] = new Xbyak::CodeGenerator(256);
            stub = Hook::EmitPostCallWrapper(*g_npc_update_code[i], original,
                                             reinterpret_cast<void*>(&OnNpcUpdated));
        } catch (const Xbyak::Error& e) {
            LOG_ERROR(Core, "VR sever: no NPC update wrapper ({})", e.what());
            continue;
        }
        std::scoped_lock lock{g_npc_update_mutex};
        g_npc_update_module = module;
        g_npc_update_stub[i] = reinterpret_cast<u64>(stub);
        ++wrapped;
    }
    LOG_INFO(Core, "VR sever: {} of 2 NPC update wrappers ready (in the game's tables only while a "
                   "cut corpse is hidden, its part hidden in its drawn pose)",
             wrapped);
}

void PS4_SYSV_ABI OnNpcPoseWritten(u8* chr) {
    VR::Bloodborne::GehrmanChairPose(chr);
    VR::Bloodborne::SeverPose(chr); // a Beast Claw cut corpse's piece hidden
}

void InstallNpcSlots(u8* module, u64 size, u64 original) {
    if (!VR::Bloodborne::GehrmanChairEnabled() && !VR::Bloodborne::SeverEnabled()) {
        return;
    }
    for (const u64 rva : NpcPoseCopySlotRvas) {
        if (size < rva + sizeof(u64) || Read<u64>(module + rva) != original) {
            LOG_WARNING(Core, "VR wheelchair: NPC pose slot {:#x} is not the pose copy ({}); the "
                              "chair stays still",
                        rva, size < rva + sizeof(u64)
                                 ? std::string{"past the eboot"}
                                 : Rva(reinterpret_cast<const u8*>(Read<u64>(module + rva))));
            return;
        }
    }
    void* stub = nullptr;
    try {
        g_npc_code = new Xbyak::CodeGenerator(256);
        stub = Hook::EmitPostCallWrapper(*g_npc_code, original,
                                         reinterpret_cast<void*>(&OnNpcPoseWritten));
    } catch (const Xbyak::Error& e) {
        LOG_ERROR(Core, "VR wheelchair: no NPC pose wrapper ({}); the chair stays still", e.what());
        return;
    }
    const u64 replacement = reinterpret_cast<u64>(stub);
    for (size_t i = 0; i < NpcPoseCopySlotRvas.size(); ++i) {
        u64 found = 0;
        if (!Hook::SwapVtableSlot(module + NpcPoseCopySlotRvas[i], original, replacement, found)) {
            for (size_t k = 0; k < i; ++k) {
                u64 ignored = 0;
                Hook::SwapVtableSlot(module + NpcPoseCopySlotRvas[k], replacement, original,
                                     ignored);
            }
            LOG_WARNING(Core, "VR wheelchair: could not swap NPC pose slot {:#x}; the chair stays "
                              "still",
                        NpcPoseCopySlotRvas[i]);
            return;
        }
    }
    g_npc_pose_wrapped.store(true, std::memory_order_release);
    LOG_INFO(Core, "VR wheelchair: NPC pose slots {:#x} and {:#x} wrapped (Gehrman's pose, cut "
                   "corpses)",
             NpcPoseCopySlotRvas[0], NpcPoseCopySlotRvas[1]);
}

void InstallSlots(u8* module, u64 size, const char* how) {
    if (g_tried) {
        return;
    }
    g_tried = true;
    if (Method() == HookMethod::Off) {
        LOG_INFO(Core, "VR body: VR_BODY_HOOK=off, no body hook");
        return;
    }
    if (Method() != HookMethod::Slot || !BodyWanted()) {
        return;
    }
    if (size < PoseCopySlotRvas[1] + sizeof(u64) || size < WorldChrManRva + sizeof(u64)) {
        LOG_INFO(Core, "VR body: eboot too small ({:#x}) for Bloodborne 1.09; no body", size);
        return;
    }
    if (std::memcmp(module + PoseCopyRva, PoseCopySig.data(), PoseCopySig.size()) != 0) {
        LOG_WARNING(Core, "VR body: pose copy signature MISMATCH at {:#x} ({}); no body",
                    PoseCopyRva, Hook::HexBytes(module + PoseCopyRva, PoseCopySig.size()));
        return;
    }
    const u64 original = reinterpret_cast<u64>(module + PoseCopyRva);
    for (const u64 rva : PoseCopySlotRvas) {
        const u64 found = Read<u64>(module + rva);
        if (found != original) {
            LOG_WARNING(Core,
                        "VR body: vtable slot {:#x} holds {} (expected +{:#x}, i.e. not relocated "
                        "yet or another build); no body",
                        rva, Rva(reinterpret_cast<const u8*>(found)), PoseCopyRva);
            return;
        }
    }
    CheckDmyPoly(module);
    CheckGateCode(module);
    CheckWeaponCode(module);
    CheckSoundCode(module);
    void* stub = nullptr;
    try {
        g_code = std::make_unique<Xbyak::CodeGenerator>(256);
        stub =
            Hook::EmitPostCallWrapper(*g_code, original, reinterpret_cast<void*>(&OnPoseWritten));
    } catch (const Xbyak::Error& e) {
        LOG_ERROR(Core, "VR body: failed to generate the pose-copy wrapper ({}); no body",
                  e.what());
        return;
    }
    const u64 replacement = reinterpret_cast<u64>(stub);
    for (size_t i = 0; i < PoseCopySlotRvas.size(); ++i) {
        u64 found = 0;
        if (!Hook::SwapVtableSlot(module + PoseCopySlotRvas[i], original, replacement, found)) {
            for (size_t k = 0; k < i; ++k) {
                u64 ignored = 0;
                Hook::SwapVtableSlot(module + PoseCopySlotRvas[k], replacement, original, ignored);
            }
            LOG_WARNING(Core, "VR body: could not swap vtable slot {:#x} (holds {}); no body",
                        PoseCopySlotRvas[i], Rva(reinterpret_cast<const u8*>(found)));
            return;
        }
        LOG_INFO(Core, "VR body: vtable slot {:#x} +{:#x} -> wrapper {}", PoseCopySlotRvas[i],
                 PoseCopyRva, fmt::ptr(stub));
    }
    g_installed.store(true);
    InstallNpcSlots(module, size, original);
    InstallNpcUpdateSlots(module, size);
    InstallChurchAttach(module, size);
    LogInstalled(how);
}

void InstallTailPatch(u8* module, u64 size) {
    g_tried = true;
    if (!BodyWanted()) {
        return;
    }
    if (size < WorldChrManRva + sizeof(u64)) {
        LOG_INFO(Core, "VR body: eboot too small ({:#x}) for Bloodborne 1.09; no body", size);
        return;
    }
    u8* const site = module + PoseTailRva;
    // Live bytes: the static red-zone patcher ran before this.
    if (std::memcmp(module + PoseCopyRva, PoseCopySig.data(), PoseCopySig.size()) != 0 ||
        std::memcmp(site, PoseTailSig.data(), PoseTailSig.size()) != 0) {
        LOG_WARNING(Core, "VR body: pose copy tail signature MISMATCH ({} | {}); no body",
                    Hook::HexBytes(module + PoseCopyRva, PoseCopySig.size()),
                    Hook::HexBytes(site, PoseTailSig.size()));
        return;
    }
    if (!Hook::MakeWritable(site, PoseTailSig.size())) {
        LOG_ERROR(Core, "VR body: could not make the pose copy writable; no body");
        return;
    }
    CheckDmyPoly(module);
    CheckGateCode(module);
    CheckWeaponCode(module);
    CheckSoundCode(module);
    try {
        using namespace Xbyak::util;
        g_code = std::make_unique<Xbyak::CodeGenerator>(256);
        auto& c = *g_code;
        c.align(16);
        void* const stub = const_cast<u8*>(c.getCurr());
        // The replaced instructions, the copy as a call instead of a tail jump (rsp is 16-byte
        // aligned here), then the host function, then the original epilogue.
        c.add(r14, 0x38);
        c.mov(rdi, ptr[rbx + 0x10]);
        c.mov(rsi, r14);
        c.mov(rax, reinterpret_cast<u64>(module + SetPoseRva));
        c.call(rax);
        c.mov(rdi, ptr[rbx + 0x08]);
        c.mov(rsi, r14);
        c.mov(rax, reinterpret_cast<u64>(&OnPoseWrittenTail));
        c.call(rax);
        c.pop(rbx);
        c.pop(r14);
        c.pop(rbp);
        c.ret();
        Hook::WriteJump(site, PoseTailSig.size(), stub);
    } catch (const Xbyak::Error& e) {
        LOG_ERROR(Core, "VR body: failed to generate the tail patch ({}); no body", e.what());
        return;
    }
    g_installed.store(true);
    InstallChurchAttach(module, size);
    LogInstalled("from OnEbootLoaded");
}

} // Anonymous namespace

bool SeverHookedCharacter(const u8* chr) {
    if (!Plausible(chr) || !g_npc_pose_wrapped.load(std::memory_order_acquire)) {
        return false;
    }
    const u64 table = Read<u64>(chr);
    std::scoped_lock lock{g_npc_update_mutex};
    if (g_npc_update_module == nullptr) {
        return false;
    }
    for (size_t i = 0; i < NpcUpdateSlotRvas.size(); ++i) {
        const u64 base = reinterpret_cast<u64>(g_npc_update_module) + NpcUpdateSlotRvas[i] - 0xF8;
        if (table == base) {
            return g_npc_update_stub[i] != 0;
        }
    }
    return false;
}

void SeverNpcUpdateHook(bool on) {
    std::scoped_lock lock{g_npc_update_mutex};
    if (g_npc_update_module == nullptr || on == g_npc_update_in) {
        return;
    }
    const u64 original = reinterpret_cast<u64>(g_npc_update_module + NpcUpdateRva);
    int swapped = 0;
    for (size_t i = 0; i < NpcUpdateSlotRvas.size(); ++i) {
        const u64 stub = g_npc_update_stub[i];
        if (stub == 0) {
            continue;
        }
        u64 found = 0;
        // (An aligned word swapped atomically: a character mid-update finishes either way; the
        // wrapper's code stays for good.)
        if (Hook::SwapVtableSlot(g_npc_update_module + NpcUpdateSlotRvas[i], on ? original : stub,
                                 on ? stub : original, found)) {
            ++swapped;
        } else {
            LOG_WARNING(Core, "VR sever: NPC update slot {:#x} holds {:#x}, not the expected: left "
                              "as it is",
                        NpcUpdateSlotRvas[i], found);
        }
    }
    g_npc_update_in = on;
    LOG_INFO(Core, "VR sever: NPC update wrapper {} ({} slots)",
             on ? "in (a cut corpse is hidden)" : "out (no cut corpse left: the game's own update)",
             swapped);
}

void BodyEbootLoaded(VAddr base, u64 size) {
    if (!VR::IsEnabled() || g_base != nullptr || base == 0) {
        return;
    }
    g_base = reinterpret_cast<u8*>(base);
    g_size = size;
    InstallGehrmanChair(base, size);
    if (Method() == HookMethod::Code) {
        InstallTailPatch(g_base, size);
    }
}

// The flat screen with our graphics: his place, and his two weapon bones from the game's own pose
// (read only) as offsets from it (as the camera records' bones are): the fog's wake and swing stir.
void FlatPoseTick(const u8* chr, const B::ChrFrame& at) {
    VR::SetSwingSize(VR::FogImpulse::SwingSizeOf(HunterRightWeapon(chr))); // (the fog's swing split)
    const VR::Vec3 hunter{at.t.x, at.t.y, at.t.z};
    const auto place_only = [&] { VR::SetFlatPose(hunter, nullptr, nullptr); };
    const char* why = "";
    const u8* const pose = PoseNode(chr, why);
    if (pose == nullptr || Read<s32>(pose + 0x20) != C::BoneCount) {
        return place_only();
    }
    const auto* const local = Read<const B::HkQsTransform*>(pose + OffsetPoseLocal);
    if (!Plausible(reinterpret_cast<const u8*>(local), 16)) {
        return place_only();
    }
    // Only the two weapon bones' parent chains (some 20 of the 108 bones; ModelOf reads no other).
    std::array<B::QsTransform, C::BoneCount> locals;
    std::array<bool, C::BoneCount> converted{};
    for (const int bone : {static_cast<int>(C::R_Weapon), static_cast<int>(C::L_Weapon)}) {
        for (int b = bone; b >= 0 && !converted[static_cast<size_t>(b)];) {
            locals[static_cast<size_t>(b)] = B::FromHavok(local[b]);
            converted[static_cast<size_t>(b)] = true;
            const int parent = static_cast<int>(C::Parents[static_cast<size_t>(b)]);
            if (parent >= b) {
                break; // (ModelOf refuses such a chain)
            }
            b = parent;
        }
    }
    const auto r = B::ModelOf(locals.data(), C::Parents.data(), C::BoneCount, C::R_Weapon);
    const auto l = B::ModelOf(locals.data(), C::Parents.data(), C::BoneCount, C::L_Weapon);
    if (!r || !l) {
        return place_only();
    }
    const B::Vec3 rw = B::RotateToWorld(at, r->t);
    const B::Vec3 lw = B::RotateToWorld(at, l->t);
    for (const float f : {rw.x, rw.y, rw.z, lw.x, lw.y, lw.z}) {
        if (!std::isfinite(f) || std::abs(f) > 5.0f) {
            return place_only(); // (a bone over 5 m from his place: not a pose we can read)
        }
    }
    const VR::Vec3 right{rw.x, rw.y, rw.z}, left{lw.x, lw.y, lw.z};
    const VR::Vec3 right_model{r->t.x, r->t.y, r->t.z}, left_model{l->t.x, l->t.y, l->t.z};
    VR::SetFlatPose(hunter, &right, &left, &right_model, &left_model);
    static bool logged = false;
    if (!logged) {
        logged = true;
        LOG_INFO(Core, "VR fog (flat): his weapon bones for the swing stir: right ({:.2f},{:.2f},{:.2f}) left ({:.2f},{:.2f},{:.2f})",
                 rw.x, rw.y, rw.z, lw.x, lw.y, lw.z);
    }
}

// Co-op with VR off (a flat player): only the other players' arms. The same two PlayerIns slots,
// a wrapper that reads the reference skeleton from our own hunter once and draws the others'
// arms from their frames; nothing of our own hunter is touched and nothing is sent.
void PS4_SYSV_ABI OnPoseWrittenFlat(u8* chr) {
    if (chr == nullptr) {
        return;
    }
    u8* const world = Read<u8*>(g_base + WorldChrManRva);
    if (!Plausible(world)) {
        return;
    }
    if (Read<u8*>(world + OffsetMainPlayer) != chr) {
        CoopRemotePoseWritten(chr);
        VR::Bloodborne::SeamlessKeepDownedBody(chr); // (a downed partner stays in sight)
        return;
    }
    // The lamp page on the flat screen (vk_flat_lamp.cpp): the lamp code's site, as the headset's
    // player update hook runs it (the game thread, our own hunter).
    LampsSiteA(chr);
    if (!C::Active()) {
        const char* why = "";
        if (u8* const pose = PoseNode(chr, why); pose != nullptr) {
            EnsureSkeleton(Read<u8*>(pose + OffsetPoseSkeleton));
        }
    }
    if (VR::GraphicsOn()) {
        // The flat screen with our graphics: the area he is in, the moon's state and the fog's
        // (the headset's camera hook does this; there is none here).
        VR::GameArea::Publish(Read<u32>(chr + VR::GameArea::PlayerMapOffset));
        StrangeMoonTick();
        // (The frame's camera record: bloodborne_camera.cpp FlatRenderCameraHook.)
        std::array<float, 12> rows{};
        B::ChrFrame at{};
        if (ReadWorld(chr, rows) && B::ChrFrameFromRows(rows, at)) {
            VR::GameArea::PublishHunter(at.t.x, at.t.y, at.t.z);
            FogLampReachTick(at.t.x, at.t.y, at.t.z);
            FlatPoseTick(chr, at); // the fog's wake and swing stir (vk_rasterizer_fog_grid.cpp)
        }
        FlameLightsWithoutPose(chr);
        FogStateFrame();
    }
    CoopExperimentTick(B::SteadyNowNs()); // (tests: VR_COOP_WATCH)
    CoopEnemyEventsApply();
    CoopRemoteTetherTick();
    CoopSetOurHandle(Read<u32>(chr + 0x08)); // (the launch hook tells our projectiles from the others')
    CoopLaunchTick();
    // "I draw your arms": an empty frame twice a second (VR_COOP_ARMS_HELLO=0, tests: silent, as
    // a build without the feature is).
    static const bool hello = [] {
        const char* v = std::getenv("VR_COOP_ARMS_HELLO");
        return v == nullptr || std::strcmp(v, "0") != 0;
    }();
    static s64 next_ns = 0;
    static u16 seq = 0;
    const s64 now = B::SteadyNowNs();
    SeamlessFlatAssistTick(now); // local only: pad holds need fresher contacts than the 2 Hz hello
    if (now >= next_ns) {
        next_ns = now + 500'000'000;
        const bool has_peer = CoopNotePeers(now, chr);
        CoopHpProbe(now);
        if (!hello || !has_peer) {
            return;
        }
        VR::Coop::Frame f{};
        f.seq = ++seq;
        f.clock = VR::Coop::ClockOf(B::SteadyNowNs());
        std::array<float, 12> rows{};
        B::ChrFrame frame{};
        if (ReadWorld(chr, rows) && B::ChrFrameFromRows(rows, frame)) {
            f.feet = {frame.t.x, frame.t.y, frame.t.z}; // so his slot binds to him, not to a neighbour
        }
        const auto wire = VR::Coop::Encode(f);
        Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
    }
}

Coop::HunterRoutes CoopHunterRoutes(s64 now) {
    Coop::HunterRoutes routes{};
    size_t n = 0;
    std::lock_guard lock(g_coop_remote.mutex);
    for (const auto& p : g_coop_remote.peer) {
        if (p.confirmed_hunter && p.chr && now - p.chr_seen_ns < 1'500'000'000 &&
            now - p.at_ns < 1'500'000'000) {
            routes.entries[n++] = {p.hunter_handle, {(static_cast<u64>(p.addr) << 16) | p.port, p.peer_since}};
        }
    }
    return routes;
}

void CoopVialGlow(const CoopVial::Sent& sent, s64 now, bool delayed_cut) {
    std::lock_guard lock(g_coop_remote.mutex);
    for (auto& p : g_coop_remote.peer) {
        if (p.have && p.confirmed_hunter && p.chr && p.hunter_handle == sent.hunter &&
            p.peer_since == sent.route_since &&
            ((static_cast<u64>(p.addr) << 16) | p.port) == sent.peer.endpoint &&
            now - p.chr_seen_ns < 1'500'000'000 && now - p.at_ns < 1'500'000'000) {
            p.vial_glow.Start(now, sent.down);
            if (delayed_cut)
                Touch::Signal(0, Touch::Cue::Revive, now);
            g_vial_glow_until.store(p.vial_glow.until, std::memory_order_relaxed);
            return;
        }
    }
}

int CoopRemoteHeld(CoopHeldItem* out, int max) {
    // (Nobody's frames lately: one load and a compare.)
    const s64 now = B::SteadyNowNs();
    if (now - g_coop_newest_ns.load(std::memory_order_relaxed) > static_cast<s64>(VR::Coop::StaleS * 1e9)) {
        return 0;
    }
    int n = 0;
    std::lock_guard lock(g_coop_remote.mutex);
    for (const CoopPeer& p : g_coop_remote.peer) {
        // His frame fresh, his hunter posed here within the last 0.2 s (still in this world).
        if (n < max && p.have && p.chr != nullptr && p.frame.held != 0 &&
            (p.frame.flags & VR::Coop::Driving) != 0 &&
            now - p.at_ns < static_cast<s64>(VR::Coop::StaleS * 1e9) && now - p.chr_seen_ns < 200'000'000) {
            out[n++] = {const_cast<u8*>(p.chr), static_cast<s32>(p.frame.held),
                        static_cast<u8>(&p - g_coop_remote.peer.data())};
        }
    }
    return n;
}

void CoopEnemyHealthDown(u32 handle, s32 amount) {
    CoopEnemyHealthDownSend(handle, amount);
}

void CoopEnemyThrown(u32 handle, float ox, float oy, float oz, float vx, float vy, float vz) {
    CoopEnemyThrownSend(handle, {ox, oy, oz}, {vx, vy, vz});
}

void CoopEnemyRateNote(u8* chr, float rate) {
    CoopEnemyRateNoteImpl(chr, rate);
}

void CoopEnemyTether(u32 handle, const CoopTether& tether) {
    CoopEnemyTetherSend(handle, tether);
}

void CoopEnemyKilled(u32 handle, const CoopKill& k) {
    if (handle == 0 || !g_coop_in_session.load(std::memory_order_relaxed)) {
        return;
    }
    static std::atomic<u8> seq{0};
    VR::Coop::EnemyEvent e{};
    e.seq = ++seq;
    e.kind = VR::Coop::EnemyKilled;
    e.handle = handle;
    e.kill_flags = static_cast<u8>((k.blade ? VR::Coop::KillBlade : 0) | (k.stake_blast ? VR::Coop::KillStake : 0) |
                                   (k.spear_shot ? VR::Coop::KillSpear : 0) | (k.charged ? VR::Coop::KillCharged : 0) |
                                   (k.swing ? VR::Coop::KillSwing : 0) |
                                   (k.extra_impact ? VR::Coop::KillExtraImpact : 0));
    e.push = static_cast<u8>(std::clamp(k.push, 0, 4));
    e.offset = {k.hit[0], k.hit[1], k.hit[2]};
    e.killer = {k.killer[0], k.killer[1], k.killer[2]};
    e.velocity = {k.blade_vel[0], k.blade_vel[1], k.blade_vel[2]};
    e.hit_speed = k.hit_speed;
    e.tip_speed = k.tip_speed;
    std::array<u8, VR::Coop::EnemyEventWire> wire{};
    if (const size_t size = VR::Coop::EncodeEnemyEvent(e, wire.data(), wire.size()); size != 0) {
        const int reached = Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size));
        Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size)); // (again: a lost one)
        if (reached > 0) {
            LOG_INFO(Core, "VR coop: {:x} killed and thrown limp here: sent to the other player(s)", handle);
        }
    }
}

void CoopEnemyBurst(u32 handle, float dx, float dz, float metres) {
    if (handle == 0 || !g_coop_in_session.load(std::memory_order_relaxed)) {
        return;
    }
    static u8 seq = 0; // (Game:Main)
    VR::Coop::EnemyEvent e{};
    e.seq = ++seq;
    e.kind = VR::Coop::EnemyBurst;
    e.handle = handle;
    e.yaw = std::atan2(dx, dz);
    e.metres = metres;
    std::array<u8, VR::Coop::EnemyEventWire> wire{};
    if (const size_t size = VR::Coop::EncodeEnemyEvent(e, wire.data(), wire.size()); size != 0) {
        Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size));
        Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size)); // (again: a lost one)
    }
}

void CoopEnemyPlace(u32 handle, float x, float y, float z) {
    if (handle == 0 || !g_coop_in_session.load(std::memory_order_relaxed)) {
        return;
    }
    static std::atomic<u8> seq{0};
    VR::Coop::EnemyEvent e{};
    e.seq = ++seq;
    e.kind = VR::Coop::EnemyPlace;
    e.handle = handle;
    e.place = {x, y, z};
    std::array<u8, VR::Coop::EnemyEventWire> wire{};
    if (const size_t size = VR::Coop::EncodeEnemyEvent(e, wire.data(), wire.size()); size != 0) {
        Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(size));
    }
}

bool CoopInSession() {
    return g_coop_in_session.load(std::memory_order_relaxed);
}

bool CoopPlainPeer() {
    return g_coop_plain.load(std::memory_order_relaxed);
}

void StartPadFile();
void InstallFlatCoop(u8* module, u64 size) {
    static bool tried = false;
    // (Also for the flat screen's new graphics: its pose hook publishes the hunter and his area;
    // and for the flat screen's lamp page: its site runs there.)
    if (tried || !(CoopArmsOn() || VR::GraphicsOn() || VR::Lamps::Enabled())) {
        return;
    }
    tried = true;
    if (size < PoseCopySlotRvas[1] + sizeof(u64) || size < WorldChrManRva + sizeof(u64) ||
        std::memcmp(module + PoseCopyRva, PoseCopySig.data(), PoseCopySig.size()) != 0) {
        return; // another game or version
    }
    const u64 original = reinterpret_cast<u64>(module + PoseCopyRva);
    for (const u64 rva : PoseCopySlotRvas) {
        if (Read<u64>(module + rva) != original) {
            return;
        }
    }
    g_base = module;
    g_size = size;
    try {
        g_code = std::make_unique<Xbyak::CodeGenerator>(256);
        const u64 replacement = reinterpret_cast<u64>(Hook::EmitPostCallWrapper(
            *g_code, original, reinterpret_cast<void*>(&OnPoseWrittenFlat)));
        u64 found = 0;
        if (!Hook::SwapVtableSlot(module + PoseCopySlotRvas[0], original, replacement, found)) {
            return;
        }
        if (!Hook::SwapVtableSlot(module + PoseCopySlotRvas[1], original, replacement, found)) {
            Hook::SwapVtableSlot(module + PoseCopySlotRvas[0], replacement, original, found);
            return;
        }
    } catch (const Xbyak::Error& e) {
        LOG_ERROR(Core, "VR coop: flat arm hook not installed ({})", e.what());
        return;
    }
    Libraries::Net::P2PSetSideHandler(&CoopSideHandler);
    InstallFlatCoopLaunch(reinterpret_cast<u64>(module), size);
    InstallWhipForFlatCoop(reinterpret_cast<VAddr>(module), size);
    InstallTransformForFlatCoop(reinterpret_cast<VAddr>(module), size);
    InstallCoopEnemyHp(reinterpret_cast<VAddr>(module), size);
    // (Full parity with a VR partner: his living ragdolls play here, his enemy's place lands.)
    InstallRagdollForFlatCoop(reinterpret_cast<VAddr>(module), size);
    InstallHeldForFlatCoop(reinterpret_cast<VAddr>(module), size);
    InstallPush(reinterpret_cast<VAddr>(module), size);
    InstallStaggerForFlatCoop(reinterpret_cast<VAddr>(module), size);
    InstallSeamless(reinterpret_cast<u64>(module), size);
    LOG_INFO(Core, "VR coop: VR is off: the other players' arms are still drawn from their frames");
    StartPadFile();
}

void StartPadFile() {
    // VR_COOP_PAD_FILE=<file> (tests of a flat copy, which has no mock headset to press buttons):
    // lines "wait <s>", "<button> <s>" (cross circle square triangle up down left right options
    // l1 r1) or a stick's word (below), pressed on the game's pad; the file is deleted once read.
    if (const char* file = std::getenv("VR_COOP_PAD_FILE"); file != nullptr && *file != 0) {
        std::thread([path = std::string(file)] {
            using Pad = Libraries::Pad::OrbisPadButtonDataOffset;
            const std::pair<const char*, Pad> names[] = {
                {"cross", Pad::Cross},   {"circle", Pad::Circle}, {"square", Pad::Square},
                {"triangle", Pad::Triangle}, {"up", Pad::Up},     {"down", Pad::Down},
                {"left", Pad::Left},     {"right", Pad::Right},   {"options", Pad::Options},
                {"l1", Pad::L1},         {"r1", Pad::R1},         {"l2", Pad::L2},
                {"r2", Pad::R2}};
            for (;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                std::ifstream in(path);
                if (!in) {
                    continue;
                }
                std::vector<std::pair<std::string, double>> steps;
                std::string word;
                double seconds = 0.0;
                while (in >> word >> seconds) {
                    steps.emplace_back(word, seconds);
                }
                in.close();
                std::remove(path.c_str());
                auto* controller = (*Common::Singleton<Input::GameControllers>::Instance())[0];
                for (const auto& [name, s] : steps) {
                    const auto wait = std::chrono::milliseconds(static_cast<int>(s * 1000.0));
                    bool pressed = false;
                    for (const auto& [n, button] : names) {
                        if (name == n && controller != nullptr) {
                            controller->InjectButton(button, true);
                            std::this_thread::sleep_for(wait);
                            controller->InjectButton(button, false);
                            std::this_thread::sleep_for(std::chrono::milliseconds(250));
                            pressed = true;
                        }
                    }
                    // ("walk" / "walkslow" / "back": the left stick held forward or back.)
                    if (!pressed && controller != nullptr &&
                        (name == "walk" || name == "walkslow" || name == "back")) {
                        const int y = name == "walk" ? 0 : name == "walkslow" ? 70 : 255;
                        controller->InjectAxis(Input::Axis::LeftY, y);
                        std::this_thread::sleep_for(wait);
                        controller->InjectAxis(Input::Axis::LeftY, 128);
                        pressed = true;
                    }
                    // ("look" / "lookback": the right stick held right or left; "wild": running with the
                    // camera thrown from side to side.)
                    if (!pressed && controller != nullptr &&
                        (name == "look" || name == "lookback" || name == "wild")) {
                        const auto end = std::chrono::steady_clock::now() + wait;
                        if (name == "wild") {
                            controller->InjectAxis(Input::Axis::LeftY, 0);
                        }
                        int side = name == "lookback" ? 0 : 255;
                        while (std::chrono::steady_clock::now() < end) {
                            controller->InjectAxis(Input::Axis::RightX, side);
                            std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(
                                end - std::chrono::steady_clock::now(), std::chrono::milliseconds(900)));
                            if (name == "wild") {
                                side = 255 - side;
                            }
                        }
                        controller->InjectAxis(Input::Axis::RightX, 128);
                        controller->InjectAxis(Input::Axis::LeftY, 128);
                        pressed = true;
                    }
                    if (!pressed) {
                        std::this_thread::sleep_for(wait);
                    }
                    LOG_INFO(Core, "VR coop: TEST pad '{}' {:.2f} s", name, s);
                }
            }
        }).detach();
    }
}

void OnEbootRelocated(VAddr base, u64 size) {
    g_relocated = true;
    if (!VR::IsEnabled() && base != 0) {
        InstallFlatCoop(reinterpret_cast<u8*>(base), size);
    }
    if (VR::FlatFirstPerson()) {
        StartPadFile();
    }
    if (!VR::IsEnabled() || base == 0) {
        return;
    }
    if (g_base == nullptr) {
        g_base = reinterpret_cast<u8*>(base);
        g_size = size;
    }
    InstallSlots(reinterpret_cast<u8*>(base), size, "after relocation");
}

bool PoseHookInstalled() {
    return g_installed.load(std::memory_order_relaxed);
}

bool BodyGrabEye(s64 now, VR::GrabCamera::Sample& sample) {
    B::BodyStatus status{};
    (void)B::LatestBodyStatus(status);
    VR::Combat::VisceralHold hold{};
    const bool freehand = VisceralPullFreehand();
    if (freehand)
        (void)VR::Combat::VisceralHoldChannel().Load(hold);
    sample = VR::GrabCamera::SelectSample(status.grab_eye, hold, freehand, now);
    if (!sample.valid || (!sample.own_throw && !VR::GetSettings().vr_grab_attacks))
        return false;
    if (sample.own_throw) {
        // These are character transforms, not animated bones. Refresh them even when the
        // held stab has no new pose; its old eye sample must not end the camera hold.
        sample.victim_valid = false;
        sample.victim_character = nullptr;
        const u8* player = MainPlayer();
        std::array<float, 12> rows{};
        B::ChrFrame frame{};
        if (player != nullptr && ReadWorld(player, rows) && B::ChrFrameFromRows(rows, frame))
            sample.facing = B::RotateToWorld(frame, B::Vec3{0.0f, 0.0f, -1.0f});
        if (const u8* target = player != nullptr ? VisceralPullVictim(player) : nullptr;
            target != nullptr && ReadWorld(target, rows) && B::ChrFrameFromRows(rows, frame)) {
            sample.victim = frame.t;
            sample.victim_valid = true;
            sample.victim_character = target;
        }
    }
    return true;
}

bool BodyThrowPlacement(s64 now, float scale, VR::GrabCamera::ThrowPlacement& out) {
    B::BodyStatus status{};
    if (!B::LatestBodyStatus(status) || !status.driven) return false;
    out = status.throw_placement;
    return out.valid && out.scale == scale && now >= out.ns && now - out.ns <= 250'000'000;
}

bool BodyRootHeight(float& height, float* yaw) {
    if (g_base == nullptr || !PoseHookInstalled() || g_disabled.load(std::memory_order_relaxed)) {
        return false;
    }
    const u8* chr = MainPlayer();
    std::array<float, 12> rows{};
    B::ChrFrame frame{};
    if (chr == nullptr || !ReadWorld(chr, rows) || !B::ChrFrameFromRows(rows, frame)) {
        return false;
    }
    height = frame.t.y;
    if (yaw != nullptr) {
        *yaw = B::ChrYaw(frame);
    }
    return true;
}

// The root's late move (the tester's 2026-11-04 "my weapons jitter up and down a bit as the hunter
// goes up and down the stairs"). His arms are solved against W at the pose copy, assuming the eye
// this frame sits eye_rel from W plus its predicted move (EyeTracker::PredictDrift, the comfort
// camera's next height: ComfortNextDeltaY). The game then moves W again (its ground fit, every
// step on stairs: the prediction, the last frame's move, alternates there) and the comfort camera
// lands where it lands: the weapons missed the view by up to 6 cm on the mock's stairs. Here, at
// the render-camera hook with this frame's camera placed and before anything reads his hands
// (HeldRenderTick, VitalsRenderTick, QuickItemsRenderTick: GetDmyPolyMtx and the render rebuild
// the model pose from the locals, the mock's probe), both are known: the whole hunter (Master)
// moves by how far the eye really sits from W against what the solve assumed, for this frame's
// render only (UndoLateFix before the next copy reads the pose), so his hands and weapons are
// where you hold them against the view. First person with our arms in the pose (not a held
// visceral rig: it places its own), translation only, at most 10 cm (more is a warp, not a step).
// VR_TUNE body.late_fix=0: off. VR_SYNC_LOG: each frame's shift and his hands against the eye.
void BodyLateRootFix(const VR::CameraOverride& result, const float* position) {
    if (g_base == nullptr || !g_installed.load(std::memory_order_relaxed) ||
        g_disabled.load(std::memory_order_relaxed)) {
        return;
    }
    u8* const chr = MainPlayer();
    UndoLateFix(chr); // the last frame's, when no pose copy came since
    if (!FirstPersonNow() || position == nullptr || !result.active) {
        return;
    }
    PoseSide& s = Pose();
    const s64 now = B::SteadyNowNs();
    if (chr == nullptr || !s.edits_in_pose || s.edits_chr != chr || !s.frame.valid ||
        s.inactive != nullptr || s.anchor.rig_held || now - s.last_solve_ns > 100'000'000) {
        return;
    }
    std::array<float, 12> rows{};
    B::ChrFrame w{};
    if (!ReadWorld(chr, rows) || !B::ChrFrameFromRows(rows, w)) {
        return;
    }
    const B::Vec3 eye{position[0] - result.eye_offset.x, position[1] - result.eye_offset.y,
                      position[2] - result.eye_offset.z};
    const float scale = s.anchor.world_scale > 0.0f ? s.anchor.world_scale : 1.0f;
    const char* why = "";
    u8* const pose = PoseNode(chr, why);
    auto* const local = pose != nullptr ? Read<B::HkQsTransform*>(pose + OffsetPoseLocal) : nullptr;
    u8* const flags = pose != nullptr ? Read<u8*>(pose + OffsetPoseFlags) : nullptr;
    B::Vec3 shift{};
    bool on = false;
    if (pose != nullptr && pose == s.edits_pose && local == s.edits_local &&
        Read<s32>(pose + OffsetPoseFlagsSize) == C::BoneCount && Plausible(flags, 4)) {
        // Rebuilt from the locals against the character as it is now, shift or not: the model
        // pose the game synced before its late move gave his dummies (GetDmyPolyMtx: our vial,
        // the gauge, the quick items) his hands from before it.
        const auto resync = [&] {
            for (int i = 0; i < C::BoneCount; ++i) {
                std::memcpy(flags + 4 * i, &BoneFlagCopied, sizeof(BoneFlagCopied));
            }
            std::memcpy(pose + OffsetPoseSync, &SyncLocalOnly, sizeof(SyncLocalOnly));
        };
        resync();
        // As far as his arms are ours (the arm weights, blending): the game's own hands (a ladder's
        // rungs, an event) stay where the game put them against the world.
        const float own = std::clamp(std::max(s.arm_weight[0], s.arm_weight[1]), 0.0f, 1.0f);
        shift = ((eye - w.t) - s.anchor.eye_rel) * own;
        on = VR::Tune::Get("body.late_fix", 1.0f) >= 0.5f && B::IsFinite(shift) &&
             B::Length(shift) >= 1e-4f && B::Length(shift) <= 0.10f * scale;
        if (on) {
            const B::Vec3 m = B::RotateToModel(w, shift);
            auto& f = g_late_fix;
            f.on = true;
            f.chr = chr;
            f.pose = pose;
            f.local = local;
            std::memcpy(f.before, local[C::Master].t, sizeof(f.before));
            local[C::Master].t[0] += m.x;
            local[C::Master].t[1] += m.y;
            local[C::Master].t[2] += m.z;
            std::memcpy(f.after, local[C::Master].t, sizeof(f.after));
            resync();
        }
    }
    // (The left palm, dummy 3 on L_Hand itself: the weapon's dummy 300 also carries its weighted
    // sway. Both as the game's dummies place them: they trail his drawn hands by one update of your
    // play space's move, which inframe_hand_sync carries what is placed from them across, so this
    // is not what the screen shows; that is measured by tracking the hand in the mirror's
    // recording.)
    if (B::Vec3 palm{}, blade{}; Common::SyncLog::On() && g_dmy_poly != nullptr &&
                                 DummyAt(chr, 3, palm) && DummyAt(chr, 300, blade)) {
        const B::Vec3 late = w.t - (s.frame.t + s.drift);
        Common::SyncLog::Line("latefix applied=%d shift=(%.4f %.4f %.4f) late=(%.4f %.4f %.4f) "
                              "hand_eye=(%.4f %.4f %.4f) weapon_eye=(%.4f %.4f %.4f)",
                              g_late_fix.on ? 1 : 0, shift.x, shift.y, shift.z, late.x, late.y,
                              late.z, palm.x - eye.x, palm.y - eye.y, palm.z - eye.z,
                              blade.x - eye.x, blade.y - eye.y, blade.z - eye.z);
    }
}

bool DrawnLeftForearm(const u8* chr, B::Vec3 near_elbow, B::Vec3 side, B::Forearm& out) {
    const char* why = "";
    const u8* const pose = PoseNode(chr, why);
    const auto* const sk = C::Active();
    std::array<float, 12> rows{};
    B::ChrFrame w{};
    if (pose == nullptr || sk == nullptr || !ReadWorld(chr, rows) ||
        !B::ChrFrameFromRows(rows, w)) {
        return false;
    }
    const auto* const local = Read<const B::HkQsTransform*>(pose + OffsetPoseLocal);
    const B::Forearm arm = B::LeftForearmOf(
        [&](int bone) { return B::FromHavok(local[bone]); }, *sk, near_elbow, side);
    out = {B::ToWorld(w, arm.wrist), B::ToWorld(w, arm.elbow), B::RotateToWorld(w, arm.side)};
    return true;
}

void BodyRenderTick(const VR::CameraOverride* result, const float* position, bool fp_follow) {
    static VR::GrabCamera::ThrowBodyRig throw_rig;
    if (g_base == nullptr) {
        return;
    }
    if (C::Active() == nullptr) {
        ReadSkeleton();
    }
    if (!g_relocated && !g_tried) {
        // No post-relocation call came (Linker::Execute without the VR call): install here, on
        // the loop thread that dispatches the pose copy, so it cannot race with that dispatch.
        InstallSlots(g_base, g_size, "lazily from the render-camera hook");
    }
    if (!g_installed.load(std::memory_order_relaxed) ||
        g_disabled.load(std::memory_order_relaxed)) {
        // (No body: third person, or the body off. The map he stands in all the same
        // (game_area.h: the fog's banks and every look of one area go by it; without it the
        // taken-over fog was nowhere in third person, the tester, 2026-11-17) and the walls round
        // the lamps that light the fog near him (map_lights.h Reach).)
        if (!g_installed.load(std::memory_order_relaxed)) {
            // No pose hook runs this in third person: on the virtual screen, where the quick items'
            // tick rests too, the Flamesprayer's flames left from nowhere else.
            CoopLaunchTick();
        }
        if (u8* const hunter = MainPlayer(); hunter != nullptr) {
            VR::GameArea::Publish(Read<u32>(hunter + VR::GameArea::PlayerMapOffset));
            StrangeMoonTick(); // (... and whether the blood moon is up: bloodborne_frame_rate.h)
            std::array<float, 12> rows{};
            B::ChrFrame frame{};
            if (ReadWorld(hunter, rows) && B::ChrFrameFromRows(rows, frame)) {
                VR::GameArea::PublishHunter(frame.t.x, frame.t.y, frame.t.z);
                FogLampReachTick(frame.t.x, frame.t.y, frame.t.z);
            }
        }
        return;
    }
    auto& r = Render();
    const s64 now = B::SteadyNowNs();
    if (!r.first_logged) {
        r.first_logged = true;
        LOG_INFO(Core,
                 "VR body: render-camera hook on thread '{}' (the pose copy must run on the same "
                 "one); character update jobs byte +{:#x} = {} (1: site A runs on job workers)",
                 Common::GetCurrentThreadName(), ChrUpdateJobsRva,
                 Read<u8>(g_base + ChrUpdateJobsRva));
    }
    u8* const chr = MainPlayer();
    std::array<float, 12> rows{};
    B::ChrFrame frame{};
    const bool w_ok = chr != nullptr && ReadWorld(chr, rows) && B::ChrFrameFromRows(rows, frame);
    B::Anchor anchor{};
    anchor.steady_ns = now;
    if (result != nullptr && position != nullptr && fp_follow && result->active && w_ok) {
        const B::Vec3 camera{position[0], position[1], position[2]};
        const B::Vec3 eye_offset{result->eye_offset.x, result->eye_offset.y, result->eye_offset.z};
        anchor.valid = true;
        anchor.record = result->record_id;
        anchor.eye = result->eye;
        anchor.aer = result->aer;
        // Stereo pairs (this tick used the live mode: it only switches between pairs). The second
        // eye's camera keeps this tick's position: the comfort camera when the next pose copy
        // comes within 1.5 game frames (pair_lock_position; the copy decides it and the camera
        // follows that decision), the old camera always (bloodborne_camera.cpp). DIBR and mono
        // start a pair every tick.
        const VR::StereoConfig stereo = VR::GetStereo();
        const auto& vs = VR::GetSettings();
        anchor.pair_first = result->pair_first;
        anchor.paired = stereo.stereo && (stereo.mode == 0 || stereo.mode == 1);
        anchor.lock_ns =
            !anchor.paired     ? 0
            : !vs.dodge_camera ? std::numeric_limits<s64>::max()
            : vs.pair_lock_position
                ? static_cast<s64>(1.5 * static_cast<double>(VR::GameFrameSeconds()) * 1e9)
                : 0;
        anchor.eye_world = camera - eye_offset;
        anchor.chr_t = frame.t;
        anchor.eye_rel = anchor.eye_world - frame.t;
        Common::SyncLog::Line("camw rec=%llu t=(%.4f %.4f %.4f) yaw=%.5f eye=(%.4f %.4f %.4f) "
                              "base_yaw=%.5f",
                              static_cast<unsigned long long>(result->record_id), frame.t.x,
                              frame.t.y, frame.t.z, B::ChrYaw(frame), anchor.eye_world.x,
                              anchor.eye_world.y, anchor.eye_world.z, result->base_yaw);
        const float forward = (vs.fp_forward_m + VR::FirstPersonAheadM(result->view_pitch)) *
                              result->world_scale;
        const B::Vec3 camera_offset{result->throw_offset.x, result->throw_offset.y,
                                    result->throw_offset.z};
        const B::Vec3 unheld_base{
            position[0] - result->render_offset.x - std::sin(result->view_yaw) * forward - camera_offset.x,
            position[1] - result->render_offset.y - camera_offset.y,
            position[2] - result->render_offset.z - std::cos(result->view_yaw) * forward - camera_offset.z};
        anchor.unheld_base = unheld_base;
        anchor.head_offset = {result->render_offset.x - eye_offset.x + std::sin(result->view_yaw) * forward,
                              result->render_offset.y - eye_offset.y,
                              result->render_offset.z - eye_offset.z + std::cos(result->view_yaw) * forward};
        if (result->throw_shared) {
            anchor.rig_offset = B::Vec3{result->throw_root.x, result->throw_root.y, result->throw_root.z} - frame.t;
            throw_rig.Reset();
        } else {
            anchor.rig_offset = throw_rig.Step(frame.t, unheld_base, camera_offset,
                                               result->throw_weight, result->world_scale, now);
        }
        anchor.rig_held = result->throw_holding;
        // The renderer's test for his own parts' draws (vk_rasterizer_vr_draws.cpp): his origin,
        // and, only while it asks (a rigid piece near him), his bones of this tick's edited pose
        // (a piece is his only when it sits on one of them).
        VR::SetRecordPlayerPosition(result->record_id, {frame.t.x, frame.t.y, frame.t.z});
        // ... and the map he stands in (game_area.h: looks that belong to one area).
        if (const u8* const hunter = MainPlayer(); hunter != nullptr) {
            VR::GameArea::Publish(Read<u32>(hunter + VR::GameArea::PlayerMapOffset));
            VR::SetSwingSize(VR::FogImpulse::SwingSizeOf(HunterRightWeapon(hunter))); // (the fog's swing split)
            StrangeMoonTick(); // (... and whether the blood moon is up: bloodborne_frame_rate.h)
        }
        VR::GameArea::PublishHunter(frame.t.x, frame.t.y, frame.t.z);
        // ... and the walls round the lamps that light the fog near him (map_lights.h Reach).
        FogLampReachTick(frame.t.x, frame.t.y, frame.t.z);
        static_assert(VR::PlayerBoneCount == C::BoneCount);
        if (const PoseSide& pose_side = Pose(); pose_side.solved && VR::PlayerBonesWanted()) {
            std::array<B::QsTransform, C::BoneCount> model;
            if (B::LocalToModel(pose_side.locals.data(), C::Parents.data(), C::BoneCount,
                                model.data())) {
                std::array<VR::Vec3, VR::PlayerBoneCount> bones;
                for (int b = 0; b < C::BoneCount; ++b) {
                    const B::Vec3 w = B::RotateToWorld(frame, model[b].t);
                    bones[b] = {w.x, w.y, w.z};
                }
                VR::SetRecordPlayerBones(result->record_id, bones);
            }
        }
        // The lamp shadows' other casters (only while the renderer asks): live enemies' and
        // NPCs' hurtbox capsules within 15 m of him, nearest body first.
        if (VR::ShadowCastersWanted()) {
            [[maybe_unused]] const auto gather_t0 = std::chrono::steady_clock::now();
            static EnemyCapsules found; // Game:Main only (16 KB)
            VR::ShadowCasters casters;
            const float scale = result->world_scale > 0.0f ? result->world_scale : 1.0f;
            const size_t n = GatherEnemyCapsules(frame.t, 15.0f * scale, scale, found);
            u32 last_handle = ~0u;
            for (size_t i = 0; i < n && casters.capsule_count < VR::ShadowCasters::MaxCapsules; ++i) {
                if (found.handle[i] != last_handle) {
                    if (casters.body_count == VR::ShadowCasters::MaxBodies) {
                        break;
                    }
                    last_handle = found.handle[i];
                    casters.bodies[casters.body_count++] = {casters.capsule_count, 0u};
                }
                const auto& c = found.capsules[i];
                casters.capsules[casters.capsule_count++] = {{c.a.x, c.a.y, c.a.z}, {c.b.x, c.b.y, c.b.z}, c.radius};
                ++casters.bodies[casters.body_count - 1].count;
            }
            VR::SetRecordShadowCasters(result->record_id, casters);
            if constexpr (Common::Log::Enabled) {
                // (Tests: the gather's CPU time, game thread, a frame on average.)
                static u64 gather_ns = 0;
                static u32 gather_frames = 0;
                gather_ns += u64(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - gather_t0).count());
                if (++gather_frames == 900) {
                    LOG_INFO(Core, "VR lamp shadows casters: {:.1f} us a frame (game thread, 900 frames)",
                             double(gather_ns) / 900.0 / 1000.0);
                    gather_ns = 0;
                    gather_frames = 0;
                }
            }
        }
        anchor.head_k = {result->head_position.x, result->head_position.y, result->head_position.z};
        anchor.base_yaw = result->base_yaw;
        anchor.facing_turn_yaw = result->facing_turn_yaw;
        anchor.view_yaw = result->view_yaw;
        anchor.view_pitch = result->view_pitch;
        anchor.world_scale = result->world_scale;
        // The camera's base: the position minus your head's offset and the stereo eye
        // (render_offset) and the complete rig displacement, already applied to
        // Master. Only ordinary terrain/smoothing remains in the posture's dip.
        anchor.camera_dip = (position[1] - result->render_offset.y - anchor.rig_offset.y) -
                            (frame.t.y + vs.fp_eye_height_m * result->world_scale);
        if (result->world_scale > 0.0f) {
            // The late warp's floor under him (late_warp_motion, LateBodyShapes).
            VR::SetRecordFloorDip(result->record_id, anchor.camera_dip / result->world_scale);
        }
        ++r.anchors;
        r.eye_m = B::RotateToModel(frame, anchor.eye_rel);
        if (!r.anchor_logged) {
            r.anchor_logged = true;
            const auto& s = VR::GetSettings();
            LOG_INFO(Core,
                     "VR body: first anchor eye_m {} (expected about (0, {:.2f}, {:.2f}) plus your "
                     "head offset) chr {} yaw {:.1f} base_yaw {:.1f} eye {} aer {}",
                     Pos(r.eye_m),
                     VR::PlayerBody::StandingEyeM(VR::HeightEyeOffsetM(), s.fp_eye_height_m),
                     -s.fp_forward_m, Pos(frame.t),
                     B::ChrYaw(frame) / B::Deg, result->base_yaw / B::Deg, result->eye,
                     result->aer ? 1 : 0);
        }
    } else if (chr != nullptr) {
        // Keep the map and its fog current even when the game owns the camera. A flat
        // third-person game still needs the nearby lamp walls and mist ground measurements.
        VR::GameArea::Publish(Read<u32>(chr + VR::GameArea::PlayerMapOffset));
        StrangeMoonTick();
        if (w_ok && VR::FlatFirstPerson() && VR::GetDisplayMode() == VR::DisplayMode::Screen) {
            VR::GameArea::PublishHunter(frame.t.x, frame.t.y, frame.t.z);
            FogLampReachTick(frame.t.x, frame.t.y, frame.t.z);
        } else {
            FogStateFrame();
        }
    }
    if (!anchor.valid) throw_rig.Reset();
    B::PublishAnchor(anchor);
    ++r.ticks;
    if (LogLevel() == 0) {
        return;
    }
    if (w_ok) {
        Measure(r, chr, frame, now);
    }
    if (r.window_start == 0) {
        r.window_start = now;
    } else if (now - r.window_start >= WindowNs) {
        LogRender(r, now);
    }
}

bool ReadGripLabPose(GripLabPose& out) {
    u8* const chr = MainPlayer();
    if (!chr || !ReadWorld(chr, out.world)) return false;
    const char* why = "";
    const u8* pose = PoseNode(chr, why);
    if (!pose || Read<u8>(pose + OffsetPoseSync) == 0 ||
        Read<s32>(pose + 0x20) != C::BoneCount) return false;
    const auto* local = Read<const B::HkQsTransform*>(pose + OffsetPoseLocal);
    const auto* model = Read<const B::HkQsTransform*>(pose + 0x18);
    if (!Plausible(reinterpret_cast<const u8*>(local), 16) ||
        !Plausible(reinterpret_cast<const u8*>(model), 16)) return false;
    const auto copy = [](const B::HkQsTransform* from, auto& to) {
        for (int i = 0; i < C::BoneCount; ++i) {
            const auto x = B::FromHavok(from[i]);
            to[i] = {x.t.x, x.t.y, x.t.z, x.q.x, x.q.y, x.q.z, x.q.w,
                     x.s.x, x.s.y, x.s.z};
        }
    };
    copy(local, out.local);
    copy(model, out.model);
    return true;
}

} // namespace VR::Bloodborne
