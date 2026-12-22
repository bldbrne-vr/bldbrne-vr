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
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string>

#include "common/logging/log.h"
#include "core/vr/bloodborne_levers.h"
#include "core/vr/bloodborne_coop.h"
#include "core/vr/bloodborne_evasion.h"
#include "core/vr/bloodborne_melee.h"
#include "core/vr/body_channel.h"
#include "core/vr/summon_bell.h"
#include "core/vr/body_frame.h"
#include "core/vr/chest_open.h"
// Before hook_util.h: its xbyak brings <windows.h>, whose `near` macro would eat members here.
#include "core/vr/lever_acquisition.h"
#include "core/vr/lever_animation.h"
#include "core/vr/lever_audio.h"
#include "core/vr/hook_util.h"
#include "core/vr/lever_channel.h"
#include "core/vr/lever_models.h"
#include "core/vr/lever_pose_edit.h"
#include "core/vr/lever_settings.h"
#include "core/vr/lever_smack.h"
#include "core/vr/vr_session.h"

#include "core/vr/linux_game_memory.h"
#ifdef _WIN32
#include <windows.h>
#endif

namespace VR::Bloodborne {
namespace {

// Static 1.09 evidence: 13ADCC0 selects the first geometrically valid action; 13A4A30
// checks its permissions only after the normal interact button. 13AE600 receives the
// original event. Selection alone is NOT an eligible VR grab.
constexpr u64 SelectRva = 0x13AE171;
constexpr std::array<u8, 15> SelectBytes = {
    0x41, 0x89, 0x85, 0xA8, 0x00, 0x00, 0x00,       // mov [r13+A8], eax
    0x41, 0x80, 0xBD, 0x9C, 0x00, 0x00, 0x00, 0x00, // cmp byte [r13+9C], 0
};
// EMEVD ActionButton condition: unlike ObjAct selection this also offers prompts
// for disabled/already-used levers. r12 is the resolved target object (null for actors).
constexpr u64 ScriptPromptRva = 0x144E7A9;
constexpr std::array<u8, 15> ScriptPromptBytes = {
    0xC7, 0x44, 0x24, 0x08, 0, 0, 0, 0, 0xC7, 0x04, 0x24, 0, 0, 0, 0,
};
constexpr u64 PermissionRva = 0x13AE19A;
constexpr std::array<u8, 14> PermissionBytes = {
    0x48, 0x8B, 0x4D, 0x90,                         // mov rcx, [rbp-70]
    0x48, 0x8B, 0x8C, 0x19, 0x88, 0x00, 0x00, 0x00, // mov rcx, [rcx+rbx+88]
    0x84, 0xC0,                                     // test al, al
};
constexpr u64 EventRva = 0x13AE600;
constexpr std::array<u8, 20> EventBytes = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
    0x41, 0x54, 0x53, 0x48, 0x81, 0xEC, 0xA8, 0x01, 0x00, 0x00,
};
// The object pose job has completed here. The original call synchronizes model-space bones
// before rendering/collision consumers. Its relative call must be relocated explicitly.
constexpr u64 PoseRva = 0x15A434B;
constexpr std::array<u8, 19> PoseBytes = {
    0x48, 0x83, 0xC3, 0x38, 0x48, 0x89, 0xDF, 0xE8, 0xC9, 0x0B,
    0x12, 0xFF, 0x49, 0x8B, 0xBE, 0xA8, 0x02, 0x00, 0x00,
};
// Before the scheduler consumes pending indices, including when no prompt is selected.
constexpr u64 UpdateRva = 0x1CB4DD0;
constexpr std::array<u8, 17> UpdateBytes = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41,
    0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC, 0x38,
};
constexpr u64 SyncRva = 0x6C4F20;
constexpr std::array<u8, 16> SyncBytes = {
    0x80, 0x7F, 0x38, 0x00, 0x0F, 0x85, 0x83, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x07, 0x44, 0x8B, 0x40,
};
// Read directly by the x86-64 entry gate; only this opt-in diagnostic starts active.
static_assert(std::atomic<u8>::is_always_lock_free && sizeof(std::atomic<u8>) == 1);
std::atomic<u8> g_update_probe_active{0};
bool g_runtime_enabled{};
bool g_motion_test{};
bool g_diagnostics{};
constexpr u64 AcceptRva = 0x13AE370;
constexpr std::array<u8, 17> AcceptBytes = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41,
    0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC, 0x38,
};
constexpr u64 CheckRva = 0x13A4A30;
constexpr std::array<u8, 17> CheckBytes = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41,
    0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC, 0x48,
};
// The game's "may the player interact now" query: a bitmask of open menus, dialogs, talk and
// event states (zero when free). 13ADCC0 calls it every frame: any bit skips selection (13AE034),
// and these bits refuse the interact button (13ADDA0). Neither 13A4A30, 13AE370 nor 13AE600
// asks it. Past its static initialization (guard byte 5562888) it only reads menu state.
constexpr u64 BlockedRva = 0x176B7E0;
constexpr std::array<u8, 16> BlockedBytes = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56,
    0x53, 0x48, 0x83, 0xEC, 0x48, 0x4C, 0x8B, 0x3D,
};
constexpr u64 BlockedInitRva = 0x5562888;  // its static-initialization guard (nonzero: done)
constexpr u64 BlockedStateRva = 0x5562878; // the menu state it reads
constexpr u32 SelectBlocked = 0xFFFFFFFF;  // 13AE034: no action is selected
constexpr u32 AcceptBlocked = 0xFFFFFF37;  // 13ADDA0: the interact button is refused
// FD4 dependency invalidation, not the unrelated cloth publication at 1CA37B0.
constexpr u64 DirtyRva = 0x1D3C500;
constexpr std::array<u8, 16> DirtyBytes = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56,
    0x53, 0x50, 0x49, 0x89, 0xFF, 0x4C, 0x8D, 0x35,
};
constexpr u64 MatrixNodeVtableRva = 0x53A12B0;
std::atomic<u64> g_observed_object{};
std::atomic<s64> g_observe_until{};
s64 NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
constexpr u64 ObjectManRva = 0x553B168;
constexpr u64 ObjActManRva = 0x553B0F0;   // SprjWorldObjActMan: +0x20 blocks, +0x28 array (0xD8)
constexpr u64 WorldChrManRva = 0x553E878; // +0x60: the main player
// 13ADCC0 checks its actions against [[553E880]+0x108] when set, else WorldChrMan+0x60
// (13ADD23..13ADD62 and 13AE021..13AE030): the actor the selector passes as r15.
constexpr u64 SelectionActorRva = 0x553E880;
u8 *g_base{};
std::unique_ptr<Xbyak::CodeGenerator> g_code;

// Diagnostic-only reads must fail closed, including during map unloading. Plausible alone
// does not establish that a pointer is mapped. Windows is the current investigation host.
bool Copy(u64 address, void *out, size_t size) {
    if (address < 0x10000 || address >= 0x0000800000000000ULL ||
        size > 0x0000800000000000ULL - address) {
        return false;
    }
#ifdef _WIN32
    SIZE_T copied{};
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void *>(address), out,
                             size, &copied) &&
           copied == size;
#elif defined(__linux__)
    return VR::LinuxGameMemory::Copy(address, out, size);
#else
    return false;
#endif
}
template <typename T> bool ReadAt(u64 address, T &out) { return Copy(address, &out, sizeof(out)); }
template <typename T, size_t N> T Field(const std::array<u8, N> &bytes, size_t offset) {
    T out{};
    if (offset <= N && sizeof(T) <= N - offset) {
        std::memcpy(&out, bytes.data() + offset, sizeof(out));
    }
    return out;
}

// The ObjActParam rows of every measured lever model (core/vr/lever_models.h): o240001 in
// m24_00 / 01 / 02, o270003 in the Forbidden Woods, o250010 and o253010 in Cainhurst, o243005
// (row 100) in Central Yharnam, o342202 in the Hunter's Nightmare, o352000 / o352001 in the
// Research Hall (and its capstan o353010, row 3500110), o220005 in Hemwick, o260041 and o260040 in
// Mensis, o280001 in Yahar'gul, o321110 in Byrgenwerth and o360010 in the Fishing Hamlet (no
// Chalice Dungeon row). Keep the
// original parameter/event identity: each row keeps its own game action, the rig only moves the
// handle. A listed row is only a candidate: the prompt is replaced per instance, when that
// object's rig binds (core/vr/lever_prompt.h).
constexpr const auto &PhysicalLeverActions = VR::Lever::Actions;
bool PhysicalLeverAction(s32 id) {
    return VR::Lever::SupportedAction(id);
}

bool OperateAnimation(s32 anim) {
    // This is a diagnostic filter, NOT a lever classification: cannons and revival share IDs.
    return anim == 101150 || anim == 101151 || anim == 101200 || anim == 101230 || anim == 101240;
}

bool Object(u32 handle, u64 &address, std::array<u8, 0x2E0> &object) {
    if (handle == std::numeric_limits<u32>::max()) {
        return false;
    }
    u64 manager{}, blocks{}, objects{};
    s32 block_count{}, object_count{};
    const u32 block = (handle >> 20) & 0xFF;
    const u32 index = handle & 0xFFFFF;
    if (!ReadAt(reinterpret_cast<u64>(g_base) + ObjectManRva, manager) ||
        !ReadAt(manager + 0x20, block_count) || block_count <= 0 || block_count > 256 ||
        block >= static_cast<u32>(block_count) || !ReadAt(manager + 0x28, blocks) ||
        !Hook::Plausible(reinterpret_cast<u8 *>(blocks))) {
        return false;
    }
    const u64 entry = blocks + block * 0x1F8;
    if (!ReadAt(entry + 0xC8, object_count) || object_count <= 0 || object_count > 0x100000 ||
        index >= static_cast<u32>(object_count) || !ReadAt(entry + 0xD0, objects) ||
        !Hook::Plausible(reinterpret_cast<u8 *>(objects))) {
        return false;
    }
    address = objects + static_cast<u64>(index) * 0x2E0;
    return Copy(address, object.data(), object.size());
}
// Object's inverse: the handle of the map object at `address`, from the slot of the object
// manager's tables that holds it (max when none does).
u32 HandleOf(u64 address) {
    u64 manager{}, blocks{};
    s32 block_count{};
    if (!ReadAt(reinterpret_cast<u64>(g_base) + ObjectManRva, manager) ||
        !ReadAt(manager + 0x20, block_count) || block_count <= 0 || block_count > 256 ||
        !ReadAt(manager + 0x28, blocks) || !Hook::Plausible(reinterpret_cast<u8 *>(blocks)))
        return std::numeric_limits<u32>::max();
    for (s32 b = 0; b < block_count; ++b) {
        const u64 entry = blocks + static_cast<u64>(b) * 0x1F8;
        u64 objects{};
        s32 object_count{};
        if (!ReadAt(entry + 0xC8, object_count) || object_count <= 0 || object_count > 0x100000 ||
            !ReadAt(entry + 0xD0, objects) || address < objects || (address - objects) % 0x2E0)
            continue;
        const u64 index = (address - objects) / 0x2E0;
        if (index < static_cast<u64>(object_count))
            return (static_cast<u32>(b) << 20) | static_cast<u32>(index);
    }
    return std::numeric_limits<u32>::max();
}

namespace Chest {
void ArmLeadAt(u32 handle, s32 row, s32 clip, float start);
}

// Game-thread adapter. Kept behind the development switch until rendered interaction
// and original gameplay completion have been validated together.
namespace LiveLever {
namespace L = VR::Lever;
s64 NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
bool Writable(u64 address, size_t size) {
#ifdef _WIN32
    if (!size || address < 0x10000 || address >= 0x0000800000000000ULL ||
        size > 0x0000800000000000ULL - address)
        return false;
    const u64 end = address + size;
    while (address < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<void *>(address), &info, sizeof(info)) ||
            info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
            return false;
        const auto protection = info.Protect & 0xFF;
        if (protection != PAGE_READWRITE && protection != PAGE_WRITECOPY &&
            protection != PAGE_EXECUTE_READWRITE && protection != PAGE_EXECUTE_WRITECOPY)
            return false;
        const u64 next = reinterpret_cast<u64>(info.BaseAddress) + info.RegionSize;
        if (next <= address)
            return false;
        address = next;
    }
    return true;
#elif defined(__linux__)
    return VR::LinuxGameMemory::Writable(address, size);
#else
    return false;
#endif
}
struct Pose {
    u64 object{}, controller{}, node{}, skeleton{}, model{}, locals{}, models{}, flags{}, entry{};
    u64 matrix_node{}, mapping{};
    u32 handle{}; // the object's handle (a parked capstan's record names it)
    u32 count{}; // Havok bones: 4 (o240001's skeleton, o243005, ...) or 3 (o250010, o353010, ...)
    // The matrix provider's FLVER -> Havok table: one entry per FLVER bone (o260040: 2, o321110:
    // 4 over 3 Havok bones; a negative entry draws from no Havok bone).
    u32 map_count{};
    std::array<s16, L::MaxMeshBones> mesh_map{};
    std::array<float, 12> frame{};
    L::PoseBuffers Buffers() const {
        return {{reinterpret_cast<Body::HkQsTransform *>(locals), count},
                {reinterpret_cast<u32 *>(flags), count},
                *reinterpret_cast<u16 *>(node + 0x70)};
    }
};
struct Offer {
    u64 row{}, actor{}, block{}, param{};
    u32 handle{}, actor_handle{};
    s32 state{};
    s32 action{}; // its ObjActParam row id (a parked capstan's record keeps it)
    u64 generation{};
    s64 ns{};
    Pose pose{};
    L::BoneBinding binding{};
    L::Rig rig{};
    const L::Model *model{};
    float angle{};  // where its handle stands when offered: 0 at rest, a parked capstan's angle
    bool parked{};  // a parked capstan (`parked` below): the hold resumes its bone
    // A scripted lever (lever_models.h `button`): no action row; `row` holds its object's address,
    // `block`, `param` and `state` stay 0, and its completion answers its action button (Fire).
    bool scripted{};
};
Offer offer;
L::PoseEdit edit;
// The capstan the hand let go before its stop (lever_models.h Parked): written by Update and
// Unpark, read by Bind and Classify, all under the busy guard. Never set by motion-only rehearsal
// (its levers return to rest), whose Bind never reads it.
L::Parked parked;
// Below this a let-go capstan is at rest for every purpose: it is restored, not parked.
constexpr float ParkMinAngle = 0.5f * Body::Deg;
bool IsCapstan(const L::Model *model) { return model && model->motion == L::Motion::Capstan; }
u64 generation{}, attempted_completion{}, reported_completion{};
float logged_hold_angle{};
float applied_angle{};
L::Settle settling;
u64 settling_serial{};
s64 settling_ns{};
bool settling_commit{};
struct Dispatch {
    u64 block{};
    s32 index{-1};
    u32 actor{};
    bool active{}, seen{};
    // A Chalice lever struck into action (ServeSmack): its own clip plays from rest, as the
    // game's button plays it; a hand's pull already placed the lever and skips it.
    bool keep_clip{};
    // ... and goes on past its wait for the hunter's hand (Smack::ClipLeadS; Chest::ArmLeadAt,
    // as a door's): the struck lever's object, its row, the clip time it goes on to.
    u32 handle{0xFFFFFFFF};
    s32 action{};
    float lead{};
};
thread_local Dispatch dispatch;
// Only the synchronous event created by our own original acceptance call may be changed.
// B, remote receipt, other actors/rows, and later events keep their original record.
void RewriteEvent(u64 block, u64 record, u32 remote) {
    if (!dispatch.active || dispatch.seen || remote || block != dispatch.block)
        return;
    std::array<s32, 8> event{};
    if (!Copy(record, event.data(), sizeof(event)) || event[1] != dispatch.index ||
        static_cast<u32>(event[3]) != dispatch.actor || !Writable(record, sizeof(event)))
        return;
    event[4] = -1; // no hunter event animation (first person and hand control stay active)
    if (!dispatch.keep_clip)
        event[6] = -1; // the physical pull already placed the lever; do not replay its clip
    else if (dispatch.lead > 0.0f)
        Chest::ArmLeadAt(dispatch.handle, dispatch.action, event[6], dispatch.lead);
    event[7] = 2;  // original event's non-alignment path; mode 0 DOES align to its dummy
    std::memcpy(reinterpret_cast<void *>(record), event.data(), sizeof(event));
    dispatch.seen = true;
}
void ReportCompletion(const L::Command &command, bool accepted) {
    reported_completion = command.serial;
    L::Channel().RecordCompletion(
        {NowNs(), command.serial, command.id, command.generation, command.hand, accepted});
}
// The game's own interaction gate (BlockedRva) with `mask`: true while a menu, dialog, talk or
// event blocks interaction, and (fail closed) before the game has ever asked it.
bool InteractionBlocked(u32 mask) {
    u8 initialized{};
    u64 state{};
    if (!ReadAt(reinterpret_cast<u64>(g_base) + BlockedInitRva, initialized) || !initialized ||
        !ReadAt(reinterpret_cast<u64>(g_base) + BlockedStateRva, state) ||
        !Hook::Plausible(reinterpret_cast<u8 *>(state)))
        return true;
    using Query = u32(PS4_SYSV_ABI *)();
    return (reinterpret_cast<Query>(g_base + BlockedRva)() & mask) != 0;
}
// A scripted lever's prompt (lever_models.h `button`): the script-prompt gate bumps `seen` each
// pass the game offers it, hidden or not, which it does only while the hunter stands in its zone.
// Sampled under the busy guard (every tick of a scripted hold): true when it moved within `window`.
constexpr s64 ScriptArmNs = 750'000'000;  // armed and grabbable (CheckArmed asks twice a second)
constexpr s64 ScriptFireNs = 100'000'000; // a completed pull answers it: offered a few frames ago
u64 script_seen{};
s64 script_seen_ns{};
bool ScriptOffered(s64 now, s64 window) {
    const auto seen =
        std::atomic_ref<u64>(L::Channel().script_verdict.seen).load(std::memory_order_acquire);
    if (seen != script_seen) {
        script_seen = seen;
        script_seen_ns = now;
    }
    return script_seen_ns > 0 && now >= script_seen_ns && now - script_seen_ns <= window;
}
// A scripted lever's completion: the gate's next pass at its prompt answers its action button, as
// the game's own press there would (the condition its event script waits on is met: its cutscene
// and flags follow), only while the game offers that prompt now. Out of its zone, a completed pull
// returns to rest without an event. One answer: one the gate has not taken within ScriptTakeNs
// (the hunter left the zone in between) is withdrawn, never answered later.
constexpr s64 ScriptTakeNs = 250'000'000;
u64 fire_object{};
s64 fire_ns{};
bool Fire(const L::Command &command, s64 now) {
    const char *name = offer.model ? offer.model->name : "?";
    if (!offer.model || !L::Scripted(*offer.model) || !ScriptOffered(now, ScriptFireNs)) {
        ReportCompletion(command, false);
        LOG_INFO(Core, "VR lever development: complete handle={:#x} ({}) not dispatched: the game "
                       "does not offer its action button here now (the hunter is outside its zone)",
                 command.id, name);
        return false;
    }
    std::atomic_ref<u64>(L::Channel().script_verdict.fire)
        .store(offer.pose.object, std::memory_order_release);
    fire_object = offer.pose.object;
    fire_ns = now;
    ReportCompletion(command, true);
    VR::LeverAudio::PublishPull(now); // its clunk (core/vr/lever_audio.h)
    LOG_INFO(Core, "VR lever development: complete handle={:#x} generation={} ({}): its action "
                   "button {} is answered on the game's next pass",
             command.id, command.generation, name, offer.model->button);
    return true;
}
// Whether the gate took the answer (logged once), or withdraws it after ScriptTakeNs. Under the
// busy guard.
void ExpireFire(s64 now) {
    if (!fire_ns)
        return;
    std::atomic_ref<u64> fire(L::Channel().script_verdict.fire);
    auto pending = fire_object;
    if (fire.load(std::memory_order_acquire) == pending && now - fire_ns <= ScriptTakeNs)
        return;
    if (fire.compare_exchange_strong(pending, 0, std::memory_order_acq_rel))
        LOG_INFO(Core, "VR lever development: object {:#x}: its action button answer withdrawn, "
                       "not taken within {} ms (the hunter left its zone)",
                 fire_object, ScriptTakeNs / 1'000'000);
    else
        LOG_INFO(Core, "VR lever development: object {:#x}: the game took its action button "
                       "({:.0f} ms): its event runs",
                 fire_object, static_cast<double>(now - fire_ns) / 1e6);
    fire_ns = 0;
    fire_object = 0;
}
bool Complete(const L::Command &command) {
    attempted_completion = command.serial; // never retry an irreversible dispatch
    if (g_motion_test) {
        ReportCompletion(command, false); // motion rehearsal never dispatches a game event
        return false; // next scheduler tick restores the original pose
    }
    // The game's button path refuses the interact press on these bits (13ADDA0); so does the
    // hand's. A pull finished while a dialog or event opened returns to rest without an event.
    if (InteractionBlocked(AcceptBlocked)) {
        ReportCompletion(command, false);
        LOG_INFO(Core, "VR lever development: complete handle={:#x} not dispatched: the game "
                       "blocks interaction now",
                 command.id);
        return false;
    }
    if (offer.scripted)
        return Fire(command, NowNs());
    u64 rows{};
    u32 actor_handle{};
    if (!ReadAt(offer.block + 0x90, rows) || offer.row < rows ||
        !ReadAt(offer.actor + 8, actor_handle) || actor_handle != offer.actor_handle)
        return false;
    const auto index = static_cast<s32>((offer.row - rows) / 0x140);
    struct Scope {
        ~Scope() { dispatch = {}; }
    } scope;
    dispatch = {offer.block, index, actor_handle, true, false};
    using Accept = bool(PS4_SYSV_ABI *)(u64, s32, u32);
    const bool accepted =
        reinterpret_cast<Accept>(g_base + AcceptRva)(offer.block, index, actor_handle);
    const bool matched = dispatch.seen;
    ReportCompletion(command, accepted && matched);
    if (accepted && matched) {
        VR::LeverAudio::PublishPull(NowNs()); // its clunk (core/vr/lever_audio.h)
    }
    LOG_INFO(
        Core,
        "VR lever development: complete handle={:#x} generation={} event_matched={} accepted={}",
        command.id, command.generation, matched, accepted);
    return accepted && matched;
}

s64 offer_request{};
std::atomic_flag busy = ATOMIC_FLAG_INIT;
struct Guard {
    bool acquired{!busy.test_and_set(std::memory_order_acquire)};
    ~Guard() {
        if (acquired)
            busy.clear(std::memory_order_release);
    }
};

bool ReadPoseStorage(const std::array<u8, 0x2E0> &object, Pose &pose) {
    if (!L::AnimationAllowsRestCheck(Field<s32>(object, 0x208), Field<u64>(object, 0x290),
                                     Field<u32>(object, 0x20C),
                                     [](u64 at, auto& value) { return ReadAt(at, value); }))
        return false;
    pose.controller = Field<u64>(object, 0x290);
    pose.model = Field<u64>(object, 0x270);
    pose.entry = Field<u64>(object, 0x10);
    std::array<u8, 0x40> hka{};
    if (!ReadAt(pose.controller + 0x20, pose.node) ||
        !Copy(pose.node + 0x38, hka.data(), hka.size()))
        return false;
    // Object initialization 15A1C43 connects this existing matrix provider to the
    // pose node; 1D34460/1D34710 read its mapped model-space bones for the mesh.
    pose.matrix_node = Field<u64>(object, 0x2A0);
    pose.mapping = Field<u64>(object, 0x298);
    // The lever models have 2 to 4 Havok bones (core/vr/lever_models.h; the Chalice turning
    // levers 2); which mapping is a lever's own is checked with its names and rest pose in Bind.
    const s32 count = Field<s32>(hka, 0x10);
    if (count < 2 || count > static_cast<s32>(L::MaxBones) || Field<s32>(hka, 0x20) != count ||
        Field<s32>(hka, 0x30) != count)
        return false;
    pose.count = static_cast<u32>(count);
    std::array<u8, 0x80> matrix{};
    u64 map_data{};
    pose.map_count = 0;
    pose.mesh_map = {};
    // The table is read FLVER -> Havok (1D34460: a FLVER bone index below its count selects the
    // Havok bone it draws from), so its count is the mesh's bone count, not the skeleton's; Bind
    // compares the whole table with the model's.
    if (!Copy(pose.matrix_node, matrix.data(), matrix.size()) ||
        Field<u64>(matrix, 0) != reinterpret_cast<u64>(g_base) + MatrixNodeVtableRva ||
        Field<u64>(matrix, 0x60) != pose.node + 0x18 ||
        Field<u64>(matrix, 0x78) != pose.mapping ||
        !(Field<u8>(matrix, 0xC) & 1) || (pose.matrix_node & 7) ||
        !Writable(pose.matrix_node + 0x10, sizeof(u32)) ||
        !ReadAt(pose.mapping, pose.map_count) || pose.map_count == 0 ||
        pose.map_count > L::MaxMeshBones || !ReadAt(pose.mapping + 8, map_data) ||
        !Copy(map_data, pose.mesh_map.data(), pose.map_count * sizeof(s16)))
        return false;
    pose.skeleton = Field<u64>(hka, 0);
    pose.locals = Field<u64>(hka, 8);
    pose.models = Field<u64>(hka, 0x18);
    pose.flags = Field<u64>(hka, 0x28);
    if ((pose.locals & 15) || (pose.models & 15) || (pose.flags & 3) || (pose.node & 7) ||
        !Writable(pose.locals, pose.count * sizeof(Body::HkQsTransform)) ||
        !Writable(pose.models, pose.count * sizeof(Body::HkQsTransform)) ||
        !Writable(pose.flags, pose.count * sizeof(u32)) || !Writable(pose.node + 0x70, 2))
        return false;
    const auto sync = Field<u16>(hka, 0x38);
    if (sync != 0x0100 && sync != 0x0101)
        return false;
    std::memcpy(pose.frame.data(), object.data() + 0x240, sizeof(pose.frame));
    return true;
}
bool ReadPose(u32 handle, Pose &pose) {
    std::array<u8, 0x2E0> object{};
    pose.handle = handle;
    return Object(handle, pose.object, object) && ReadPoseStorage(object, pose);
}
// A skeleton with a measured model's bones that matches no model for its row (its mesh table, its
// root, its lever's rest or scale differ; or the lever is not at rest, used or mid-clip): logged
// once per model and row a session, with what the game holds, so the first run in the game shows
// whether the matching rules (the FLVER -> Havok table, the bone's own scale) hold there. Bounded:
// one line per listed (model, row) pair, from any thread.
std::array<std::atomic<bool>, L::Models.size() * 3> g_unmatched_logged{};
void LogUnmatched(const L::Skeleton &skeleton, const Pose &pose,
                  const std::array<Body::QsTransform, L::MaxBones> &locals, s32 action) {
    for (size_t m = 0; m < L::Models.size(); ++m) {
        const auto &model = L::Models[m];
        if (!L::SameBones(model, skeleton))
            continue;
        for (size_t a = 0; a < model.actions.size(); ++a) {
            // A scripted lever is bound with no row (action 0): logged in its first slot.
            const bool listed = L::Scripted(model)
                                    ? a == 0 && action == 0
                                    : model.actions[a] != 0 && model.actions[a] == action;
            if (!listed || g_unmatched_logged[m * 3 + a].exchange(true, std::memory_order_relaxed))
                continue;
            const auto &lever = locals[model.lever];
            // Every ancestor of the lever bone (the root alone for a lever stick; o353010's root
            // and column), as the game holds it.
            std::string ancestors;
            const auto chain = L::Chain(model);
            for (size_t i = 0; i < chain.n; ++i) {
                const auto &b = locals[chain.idx[i]];
                ancestors += fmt::format("{}{} t=({:.4f},{:.4f},{:.4f}) q=({:.4f},{:.4f},{:.4f},"
                                         "{:.4f}) s=({:.4f},{:.4f},{:.4f})",
                                         i ? "; " : "", model.bones[chain.idx[i]], b.t.x, b.t.y,
                                         b.t.z, b.q.x, b.q.y, b.q.z, b.q.w, b.s.x, b.s.y, b.s.z);
            }
            LOG_INFO(Core,
                     "VR lever: {} bones on row {} do not bind (logged once): mesh table {} "
                     "[{},{},{},{}] (the model's {} [{},{},{},{}]); {}; lever t=({:.4f},"
                     "{:.4f},{:.4f}) q=({:.5f},{:.5f},{:.5f},{:.5f}) s=({:.5f},{:.5f},{:.5f}) (rest "
                     "s=({:.5f},{:.5f},{:.5f}))",
                     model.name, action, pose.map_count, pose.mesh_map[0], pose.mesh_map[1],
                     pose.mesh_map[2], pose.mesh_map[3], model.mesh_count, model.mesh_map[0],
                     model.mesh_map[1], model.mesh_map[2], model.mesh_map[3], ancestors,
                     lever.t.x, lever.t.y, lever.t.z, lever.q.x, lever.q.y, lever.q.z,
                     lever.q.w, lever.s.x, lever.s.y, lever.s.z, model.rest_s.x, model.rest_s.y,
                     model.rest_s.z);
        }
    }
}
// The measured model this object is (core/vr/lever_models.h: names, parents, mesh mapping and
// rest pose all match), bound at its live rest; or the capstan parked here (StillParked: the bar
// as the hand left it), bound at its true rest with its angle; false for anything else, or a
// lever mid-clip. `angle`: where its handle stands (0 at rest). Callers hold the busy guard,
// except motion-only rehearsal's MotionRequest (it never parks a lever, and never reads the record).
bool Bind(const Pose &pose, L::BoneBinding &binding, L::Rig &rig, const L::Model **model = nullptr,
          s32 action = 0, float *angle = nullptr, bool *is_parked = nullptr) {
    u64 bones{}, parents{};
    s32 count{}, parent_count{};
    L::Skeleton skeleton{};
    skeleton.count = pose.count;
    skeleton.mesh_count = pose.map_count;
    skeleton.mesh_map = pose.mesh_map;
    if (pose.count > L::MaxBones || !ReadAt(pose.skeleton + 0x28, bones) ||
        !ReadAt(pose.skeleton + 0x30, count) || count != static_cast<s32>(pose.count) ||
        !ReadAt(pose.skeleton + 0x18, parents) || !ReadAt(pose.skeleton + 0x20, parent_count) ||
        parent_count != count || !Copy(parents, skeleton.parents.data(), pose.count * sizeof(s16)))
        return false;
    for (u32 i = 0; i < pose.count; ++i) {
        u64 name{};
        if (!ReadAt(bones + i * 16, name) ||
            !Copy(name & ~u64{1}, skeleton.names[i].data(), skeleton.names[i].size()))
            return false;
    }
    const auto local = pose.Buffers().locals;
    std::array<Body::QsTransform, L::MaxBones> locals{};
    for (u32 i = 0; i < pose.count; ++i)
        locals[i] = Body::FromHavok(local[i]);
    // The model's original rest pivot, orientation and scale; don't bind a clip's intermediate
    // pose. With the row's action, only a model measured and listed for that row.
    const std::span<const Body::QsTransform> live{locals.data(), pose.count};
    const L::Model *matched = nullptr;
    Body::QsTransform lever{};
    float at = 0.0f;
    // A capstan left turned by the hand first: bound at its true rest, standing at its angle. Its
    // record (the very bar, byte for byte, as the hand left it) wins over the rest match, whose 1.6
    // degrees would take a bar parked just off rest for a rest of its own.
    if (!g_motion_test &&
        (matched = L::StillParked(parked, skeleton, {local.data(), local.size()}, pose.object,
                                  pose.entry, pose.handle, action))) {
        lever = Body::FromHavok(parked.original);
        at = parked.angle;
    } else if ((matched = L::Match(skeleton, live, action))) {
        lever = locals[matched->lever];
    } else {
        LogUnmatched(skeleton, pose, locals, action);
        return false;
    }
    Body::ChrFrame world{};
    if (!Body::ChrFrameFromRows(pose.frame, world))
        return false;
    // Rigid FLVER (dynamic=0): the handle and shaft points are already in the lever bone's
    // local space (before its own scale, which the rig applies as the renderer does). The renderer
    // applies the mapped bone matrix directly. Subtracting the rest pivot here displaced both the
    // grab zone and the latched hand. The lever bone's parent: the object composed with every
    // ancestor (the root; o353010's root and column).
    binding = L::Binding(*matched, L::ParentWorld(*matched, live, {world.t, world.q, {1, 1, 1}}),
                         lever);
    const auto bound = L::BindRig(binding);
    if (!bound)
        return false;
    rig = *bound;
    if (model)
        *model = matched;
    if (angle)
        *angle = at;
    if (is_parked)
        *is_parked = at > 0.0f;
    return true;
}
bool SamePose(const Pose &a, const Pose &b) {
    if (a.object != b.object || a.controller != b.controller || a.node != b.node ||
        a.skeleton != b.skeleton || a.model != b.model || a.locals != b.locals ||
        a.models != b.models || a.flags != b.flags || a.entry != b.entry ||
        a.matrix_node != b.matrix_node || a.mapping != b.mapping || a.handle != b.handle ||
        a.count != b.count || a.map_count != b.map_count || a.mesh_map != b.mesh_map)
        return false;
    for (size_t i = 0; i < a.frame.size(); ++i)
        if (!std::isfinite(b.frame[i]) || std::abs(a.frame[i] - b.frame[i]) > 0.0001f)
            return false;
    return true;
}
bool Row(u64 row, u64 block, u64 &param, u32 &handle, s32 &state, s32 *id = nullptr) {
    std::array<u8, 0x140> action{};
    std::array<u8, 0x30> values{};
    u64 rows{};
    s32 count{};
    if (!ReadAt(block + 0x90, rows) || !ReadAt(block + 0x98, count) || count <= 0 ||
        count > 65536 || row < rows || (row - rows) % 0x140 ||
        (row - rows) / 0x140 >= static_cast<u32>(count) ||
        !Copy(row, action.data(), action.size()) || !PhysicalLeverAction(Field<s32>(action, 0x80)))
        return false;
    param = Field<u64>(action, 0x88);
    handle = Field<u32>(action, 0x58);
    state = Field<s32>(action, 0x5C);
    if (id)
        *id = Field<s32>(action, 0x80);
    return Copy(param, values.data(), values.size()) && OperateAnimation(Field<s32>(values, 0x0C));
}
bool Permitted(u64 row, u64 actor) {
    u64 controller{}, vtable{}, getter{}, actor_vtable{};
    if (!ReadAt(row + 0x90, controller) || !ReadAt(controller, vtable) ||
        !ReadAt(vtable + 0x58, getter) || !Hook::Plausible(reinterpret_cast<u8 *>(getter)) ||
        !ReadAt(actor, actor_vtable) || !Hook::Plausible(reinterpret_cast<u8 *>(actor_vtable)))
        return false;
    using Check = bool(PS4_SYSV_ABI *)(u64, u64);
    return reinterpret_cast<Check>(g_base + CheckRva)(row, actor);
}
void PublishOffer(s64 now) {
    offer.ns = now;
    L::Channel().PublishOffer(
        {now, {true, offer.handle, offer.generation, 0, 0, offer.rig, offer.angle}, offer_request});
}
void ClearOffer() {
    L::Channel().PublishOffer({});
    L::Channel().held_object.store(0, std::memory_order_release);
    offer = {};
}

// Per-instance prompt replacement (core/vr/lever_prompt.h), host side of the native gate: the
// demotions live in the channel (L::Channel().prompt_state), read and written under the guard.
// The armed lever: the bound lever the game selected last. A squeeze may reach for it while the
// player stays near it (the XR side's proximity rule, lever_prompt.h ArmMargin), after the hunter
// has left the game's prompt zone (the handle lies outside it); served from the scheduler hook.
// It is disarmed when its area or actor changes (cleared), and not armed while it is used,
// running, animating or physical levers are off (kept, re-checked while the player is near).
struct RecentLever {
    u64 row{}, block{}, actor{}, actor_vtable{}, blocks{}, rows{};
    u32 handle{}, actor_handle{};
    s32 block_count{}, row_count{}, state{};
    s64 ns{};
    L::Rig rig{};
    bool armed{};
    float angle{}; // where its handle stands (a parked capstan's bar)
    bool scripted{}; // a scripted lever: `row` holds its object's address, no block or rows
    bool chalice{};  // a Chalice lever (lever_smack.h): while armed, blows near it are looked at
};
RecentLever recent;
// The action-block array and this block's rows as the game has them now; the actor identity.
bool LiveIdentity(u64 row, u64 block, u64 actor, RecentLever &out) {
    u64 manager{};
    out = {};
    if (!ReadAt(reinterpret_cast<u64>(g_base) + ObjActManRva, manager) ||
        !ReadAt(manager + 0x20, out.block_count) || out.block_count <= 0 ||
        out.block_count > 256 || !ReadAt(manager + 0x28, out.blocks) || block < out.blocks ||
        (block - out.blocks) % 0xD8 ||
        (block - out.blocks) / 0xD8 >= static_cast<u64>(out.block_count) ||
        !ReadAt(block + 0x90, out.rows) || !ReadAt(block + 0x98, out.row_count) ||
        out.row_count <= 0 || out.row_count > 65536 || row < out.rows ||
        (row - out.rows) % 0x140 || (row - out.rows) / 0x140 >= static_cast<u64>(out.row_count) ||
        !ReadAt(actor, out.actor_vtable) || !Hook::Plausible(reinterpret_cast<u8 *>(out.actor_vtable)) ||
        !ReadAt(actor + 8, out.actor_handle) || out.actor_handle == 0xFFFFFFFF ||
        !ReadAt(row + 0x58, out.handle) || !ReadAt(row + 0x5C, out.state))
        return false;
    out.row = row;
    out.block = block;
    out.actor = actor;
    return true;
}
// A scripted lever's identity (lever_models.h `button`; no action tables): its object as the object
// manager's tables hold it (HandleOf) and the actor. `row` holds the object's address, its key for
// the armed lever and for demotions.
bool ScriptedIdentity(u64 object, u64 actor, RecentLever &out) {
    out = {};
    if (!actor || !ReadAt(actor, out.actor_vtable) ||
        !Hook::Plausible(reinterpret_cast<u8 *>(out.actor_vtable)) ||
        !ReadAt(actor + 8, out.actor_handle) || out.actor_handle == 0xFFFFFFFF)
        return false;
    out.handle = HandleOf(object);
    if (out.handle == std::numeric_limits<u32>::max())
        return false;
    out.row = object;
    out.actor = actor;
    out.scripted = true;
    return true;
}
bool Selectable(s32 state) { return state != 3 && state != 4; } // 13AE09A skips [Run] and [End]

// A refused physical attempt brings this lever's normal prompt and button back for a while.
// Callers hold the guard. Any thread: the verdict itself is only ever written on the selection
// thread, so the change reaches it through the prompt serial the native gate compares.
void Demote(u64 row, u32 handle, s64 until) {
    auto &channel = L::Channel();
    channel.prompt_state.Demote(row, handle, until);
    channel.PromptChanged(); // next selection pass reclassifies (and keeps the prompt)
}

// Out of reach or tall (lever_acquisition.h OutOfReach, Tall): the stem's lowest grip rises above
// the XR side's reach through the pull, or more than TallAboveFeetM over the hunter's feet. It
// keeps its prompt (Classify) and stays armed for a hand (Scan, CheckArmed). So does a Chalice
// turning lever (2026-11-26, of its bar: "it can be grabbed but it is too big too far to
// be pulled"): walking its bar a quarter turn round its hub asks for more room than most play
// spaces have. Logged once per lever instance (the last few remembered), with the heights, so a
// headset log shows why a lever kept its prompt. Under the busy guard.
std::array<u32, 4> reach_noted{0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
size_t reach_noted_next = 0;
bool BeyondReach(const L::Rig &rig, u32 handle, s32 action, const L::Model *model) {
    const float top = L::Channel().reach_top.load(std::memory_order_acquire);
    const bool out = L::OutOfReach(rig, top);
    // Tall and turning levers are the Chalice Dungeons' alone (no lever elsewhere is tall:
    // LeverModels.OnlyTheChaliceDoorLeversAreTall): nothing of it is worked out in the main game.
    const bool in_chalice = !out && L::Smack::InChalice();
    float tall = std::numeric_limits<float>::infinity(); // from the hunter's feet, as he stands
    if (in_chalice) {
        VR::Body::Anchor anchor{};
        if (VR::Body::LatestAnchor(anchor) && anchor.valid)
            tall = anchor.chr_t.y + L::TallAboveFeetM * anchor.world_scale;
    }
    const bool high = in_chalice && L::Tall(rig, tall);
    const bool turning = in_chalice && !high && model && model->motion == L::Motion::Capstan &&
                         L::Smack::Chalice(model->name);
    if (!out && !high && !turning)
        return false;
    if (std::find(reach_noted.begin(), reach_noted.end(), handle) == reach_noted.end()) {
        reach_noted[reach_noted_next] = handle;
        reach_noted_next = (reach_noted_next + 1) % reach_noted.size();
        LOG_INFO(Core, "VR lever: handle={:#x} row {} ({}) {}: its stem's lowest grip rises to "
                       "y={:.2f} through the pull, a hand reaches y={:.2f}, tall from y={:.2f} "
                       "(game units): the game's own prompt and button, and a hand may still pull it",
                 handle, action, model ? model->name : "?",
                 out ? "out of reach" : high ? "tall" : "a Chalice turning lever",
                 L::LowestGripTop(rig), top, tall);
    }
    return true;
}

// Native gate's host classifier: called on a different selected row/object, a legacy serial
// change, a prompt change or a due recheck. Hides the prompt only when this exact instance's
// rig binds, a hand can pull it now and reach its stem, and the game's tables hold it (or while
// it is held).
void Classify(u64 row, u64 actor, u64 block) {
    auto &channel = L::Channel();
    auto &verdict = channel.verdict;
    u32 handle = 0xFFFFFFFF;
    ReadAt(row + 0x58, handle);
    const auto fallback = channel.prompt_fallback.load(std::memory_order_acquire);
    const auto serial = channel.prompt_serial.load(std::memory_order_acquire);
    if (!L::NeedsClassify(verdict, row, handle, fallback, serial))
        return;
    Guard guard;
    if (!guard.acquired) {
        if (verdict.row == row && verdict.handle == handle)
            verdict.recheck = 1; // the scheduler owns the lever state now: ask again next pass
        return;
    }
    const auto ready = channel.hand_pull_ready.load(std::memory_order_acquire);
    const auto now = NowNs();
    const bool held = (edit.Owned() || channel.work.load(std::memory_order_acquire)) &&
                      offer.row == row && offer.handle == handle;
    u64 param{};
    u32 object{};
    s32 state{};
    Pose pose{};
    L::BoneBinding binding{};
    L::Rig rig{};
    RecentLever seen{};
    const L::Model *model = nullptr;
    const char *why = nullptr;
    s32 action{};
    float angle{};
    ReadAt(row + 0x80, action);
    if (!L::Enabled())
        why = "physical levers off";
    else if (!Row(row, block, param, object, state, &action))
        why = "not a listed lever row";
    else if (!ReadPose(object, pose))
        why = "object pose unavailable or animating";
    // (A held lever is off its rest by design: its verdict stays bound without a bind, and no
    // "does not bind" line is logged for a hand's own pull.)
    else if (!held && !Bind(pose, binding, rig, &model, action, &angle))
        why = "no rig measured for this model and row, or not at rest";
    else if (!L::Recent(ready, now, L::ReadyNs))
        why = "no hand can pull it now: virtual screen, third person, or body or hands untracked";
    else if (!held && BeyondReach(rig, handle, action, model))
        why = "out of reach: no hand takes its stem through the whole pull from where you stand";
    else if (!LiveIdentity(row, block, actor, seen))
        why = "not found in the game's action tables, so it cannot be armed";
    const bool binds = why == nullptr;
    const auto next = L::Decide(verdict, channel.prompt_state, row, handle, L::Enabled(), binds,
                                held, fallback, serial, now);
    // The capstan the hand parked, whose hand pull is over for now: its prompt given back (a
    // refused pull), a display mode no hand pulls in (the virtual screen, third person: the XR
    // side cleared its word, not merely late; it asks itself as it clears it) or physical levers
    // off. The game holds it unturned and its own button plays its clip from rest: its scheduler
    // puts the bar back at rest first (Unpark), so flat play sees it as the game does. A word
    // merely late (a tracking gap, the headset off) keeps it parked for the hand to carry on.
    if (!next.bound && !held && !g_motion_test && parked.model && parked.handle == handle &&
        (!L::Enabled() || ready == 0 || channel.prompt_state.Demoted(row, handle, now)))
        channel.RequestUnpark(now);
    if (next.bound && !held) {
        // binds: LiveIdentity filled `seen`. A hidden prompt always has an armed lever behind it.
        seen.ns = now;
        seen.rig = rig;
        seen.armed = true;
        seen.angle = angle;
        seen.chalice = L::Smack::InChalice() && model && L::Smack::Chalice(model->name);
        if (seen.chalice)
            L::Smack::Posted().NoteLeverNear(now);
        if (recent.row != seen.row || recent.handle != seen.handle || !recent.armed)
            LOG_INFO(Core, "VR lever: handle={:#x} armed: grabbable while you stay within "
                           "{:.1f} m of its hinge",
                     seen.handle, L::ArmMargin + Body::Length(rig.rest));
        recent = seen;
        // Where its handle is: arming, the reach tick and log (refreshed with each recheck).
        channel.PublishNearby({now, object, rig, true, angle});
    }
    if (next.bound != verdict.bound || next.row != verdict.row || next.handle != verdict.handle) {
        // Once per change of the selected lever or its verdict, never per frame.
        if (next.bound)
            LOG_INFO(Core, "VR lever: handle={:#x} row {} ({}): pulled by hand, prompt hidden",
                     handle, action, held ? "held" : model ? model->name : "?");
        else
            LOG_INFO(Core, "VR lever: handle={:#x} row {}: normal prompt kept ({})", handle, action,
                     why ? why
                     : channel.prompt_state.Demoted(row, handle, now)
                         ? "a refused pull: for now"
                         : "off");
    }
    verdict.handle = next.handle;
    verdict.recheck = next.recheck;
    verdict.bound = next.bound;
    verdict.fallback = next.fallback;
    verdict.serial = next.serial;
    verdict.row = next.row;
}

void Selected(u64 row, u64 actor, u64 block, const char *path = "selected") {
    if (!g_runtime_enabled)
        return;
    Guard guard;
    if (!guard.acquired || edit.Owned() || L::Channel().work.load(std::memory_order_acquire))
        return;
    const auto request = L::Channel().acquire.exchange(0, std::memory_order_acq_rel);
    if (!request)
        return;
    const auto now = NowNs();
    if (!L::Fresh(request, now))
        return;
    offer_request = request;
    Offer next{};
    next.row = row;
    next.actor = actor;
    next.block = block;
    const char *rejected = nullptr;
    // A refusal brings the prompt back for a while, except where the game offers no prompt
    // either (used or running) or where it is back already (B, an earlier refusal: not extended).
    bool demote = true;
    s32 action{};
    u32 instance = 0xFFFFFFFF;
    ReadAt(row + 0x58, instance);
    if (!g_motion_test && L::Channel().prompt_state.Demoted(row, instance, now)) {
        rejected = "its normal prompt and button are back for now (a refused pull)";
        demote = false;
    } else if (!Row(row, block, next.param, next.handle, next.state, &action))
        rejected = "unsupported or stale action row";
    else if (!g_motion_test && !Selectable(next.state)) { // rehearsal pulls used levers by design
        rejected = "action already running or used";
        demote = false;
    } else if (!ReadPose(next.handle, next.pose))
        rejected = "object pose unavailable or animating";
    else if (!Bind(next.pose, next.binding, next.rig, &next.model, action, &next.angle,
                   &next.parked))
        rejected = "unsupported rig or non-rest pose";
    else if (!g_motion_test && !Permitted(row, actor))
        rejected = "game permission denied";
    else if (!ReadAt(actor + 8, next.actor_handle) || next.actor_handle == 0xFFFFFFFF)
        rejected = "actor unavailable";
    next.action = action;
    if (rejected) {
        // One message per requested squeeze, never an idle scan or frame log.
        LOG_INFO(Core, "VR lever development: request={} ({}) rejected: {} handle={:#x} state={}",
                 request, path, rejected, instance, next.state);
        if (demote && !g_motion_test && instance != 0xFFFFFFFF)
            Demote(row, instance, now + L::RejectedNs);
        ClearOffer();
        L::Channel().PublishOffer({now, {}, request});
        return;
    }
    next.generation = offer.row == row && offer.actor == actor && offer.param == next.param &&
                              offer.handle == next.handle &&
                              offer.actor_handle == next.actor_handle &&
                              offer.state == next.state && SamePose(offer.pose, next.pose)
                          ? offer.generation
                          : ++generation;
    offer = next;
    PublishOffer(now);
    // One line per squeeze: the XR side's matching "resolution" line says whether the hand
    // reached this grip.
    const auto grip = L::HandleAt(offer.rig, offer.angle);
    LOG_INFO(Core,
             "VR lever development: offer request={} ({}) handle={:#x} generation={} model={} "
             "pivot=({:.3f},{:.3f},{:.3f}) grip=({:.3f},{:.3f},{:.3f}){}",
             request, path, offer.handle, offer.generation, offer.model ? offer.model->name : "?",
             offer.rig.pivot.x, offer.rig.pivot.y, offer.rig.pivot.z, grip.x, grip.y, grip.z,
             offer.parked ? fmt::format(" parked at {:.1f} degrees", offer.angle / Body::Deg)
                          : std::string{});
}

// Selected for the armed scripted lever (lever_models.h `button`): its object re-read and bound
// at rest, its prompt offered here (the hunter in its zone). No action row, state or permission:
// its event script decides whether its button is answered. The same request and replies.
void SelectedScripted(const RecentLever &seen, const char *path) {
    if (!g_runtime_enabled)
        return;
    Guard guard;
    if (!guard.acquired || edit.Owned() || L::Channel().work.load(std::memory_order_acquire))
        return;
    const auto request = L::Channel().acquire.exchange(0, std::memory_order_acq_rel);
    if (!request)
        return;
    const auto now = NowNs();
    if (!L::Fresh(request, now))
        return;
    offer_request = request;
    Offer next{};
    next.row = seen.row;
    next.actor = seen.actor;
    next.handle = seen.handle;
    next.scripted = true;
    const char *rejected = nullptr;
    bool demote = true;
    if (L::Channel().prompt_state.Demoted(seen.row, seen.handle, now)) {
        rejected = "its normal prompt and button are back for now (a refused pull)";
        demote = false;
    } else if (!ScriptOffered(now, ScriptArmNs)) {
        rejected = "the game does not offer its action button here (outside its zone)";
        demote = false;
    } else if (!ReadPose(seen.handle, next.pose) || next.pose.object != seen.row)
        rejected = "object pose unavailable or animating";
    else if (!Bind(next.pose, next.binding, next.rig, &next.model, 0, &next.angle, &next.parked) ||
             !L::Scripted(*next.model))
        rejected = "unsupported rig or non-rest pose";
    else if (!ReadAt(seen.actor + 8, next.actor_handle) ||
             next.actor_handle != seen.actor_handle)
        rejected = "actor unavailable";
    if (rejected) {
        LOG_INFO(Core, "VR lever development: request={} ({}) rejected: {} handle={:#x} (scripted)",
                 request, path, rejected, seen.handle);
        if (demote)
            Demote(seen.row, seen.handle, now + L::RejectedNs);
        ClearOffer();
        L::Channel().PublishOffer({now, {}, request});
        return;
    }
    next.generation = offer.scripted && offer.row == next.row && offer.handle == next.handle &&
                              offer.actor_handle == next.actor_handle &&
                              SamePose(offer.pose, next.pose)
                          ? offer.generation
                          : ++generation;
    offer = next;
    PublishOffer(now);
    const auto grip = L::HandleAt(offer.rig, offer.angle);
    LOG_INFO(Core,
             "VR lever development: offer request={} ({}) handle={:#x} generation={} model={} "
             "pivot=({:.3f},{:.3f},{:.3f}) grip=({:.3f},{:.3f},{:.3f}) (its action button {})",
             request, path, offer.handle, offer.generation, offer.model->name, offer.rig.pivot.x,
             offer.rig.pivot.y, offer.rig.pivot.z, grip.x, grip.y, grip.z, offer.model->button);
}

RecentLever ArmedLever() {
    Guard guard; // Classify (selection thread) writes it under the same guard
    return guard.acquired ? recent : RecentLever{};
}
// The armed lever's own action block, rows and object, and the actor, as the game has them now:
// unchanged since selection. Its block must still be a slot of the game's block array, holding
// the same rows; other blocks streaming in or out (the array's count) do not matter.
bool StillInPlace(const RecentLever &seen) {
    RecentLever live{};
    if (seen.scripted) // its object still in the same slot, the same actor
        return ScriptedIdentity(seen.row, seen.actor, live) && live.handle == seen.handle &&
               live.actor_vtable == seen.actor_vtable && live.actor_handle == seen.actor_handle;
    return LiveIdentity(seen.row, seen.block, seen.actor, live) && live.rows == seen.rows &&
           live.row_count == seen.row_count && live.handle == seen.handle &&
           live.actor_vtable == seen.actor_vtable && live.actor_handle == seen.actor_handle;
}
// A squeeze for the armed lever the scheduler will not serve gets its answer at once (not
// eligible), so the XR side returns it to ordinary controls instead of waiting it out.
void Unserved(s64 request, const char *why) {
    Guard guard;
    auto expected = request;
    if (!guard.acquired ||
        !L::Channel().acquire.compare_exchange_strong(expected, 0, std::memory_order_acq_rel))
        return; // busy (the next tick decides) or already answered
    L::Channel().PublishOffer({NowNs(), {}, request});
    LOG_INFO(Core, "VR lever development: request={} (armed) not served: {}", request, why);
}
// Nearby has one writer at a time: every publication happens under the busy guard.
void DisarmLocked(const RecentLever &seen, const char *why) { // the caller holds the guard
    if (recent.row != seen.row || recent.ns != seen.ns)
        return; // reselected meanwhile: that publication stands
    recent = {};
    L::Channel().PublishNearby({});
    LOG_INFO(Core, "VR lever: handle={:#x} disarmed: {}", seen.handle, why);
}
void Disarm(const RecentLever &seen, const char *why) {
    Guard guard;
    if (guard.acquired) // busy: the next check decides
        DisarmLocked(seen, why);
}

// Scheduler-hook service of a squeeze for the armed lever when the game does not have it selected
// in this frame: the hand reaches the handle from beside or behind the housing, outside the
// game's prompt zone (the XR side asks only while a squeezing hand reaches for it). Identity is
// re-read from the game's own tables (the same action block, rows and actor as when it was
// selected) and the game's interaction gate is asked as its selector does every frame (no menu,
// dialog, talk or event), before the ordinary resolver re-checks the row, state, a demotion, the
// rig at rest and the game's permission.
void ServiceArmed() {
    auto &channel = L::Channel();
    const auto request = channel.acquire.load(std::memory_order_acquire);
    if (!request || g_motion_test || !L::Enabled())
        return;
    const auto seen = ArmedLever();
    if (!seen.row || !L::Fresh(request, NowNs()))
        return;
    if (!StillInPlace(seen)) {
        Disarm(seen, "its area or the player changed");
        Unserved(request, "its area or the player changed");
        return;
    }
    // The selector selects nothing while any of these bits is set (13AE034). Not a refusal of the
    // lever: no demotion, the squeeze just keeps its ordinary use.
    if (InteractionBlocked(SelectBlocked)) {
        Unserved(request, "the game blocks interaction now (a menu, dialog, talk or event)");
        return;
    }
    if (seen.scripted)
        SelectedScripted(seen, "armed");
    else
        Selected(seen.row, seen.actor, seen.block, "armed");
}

// The actor 13ADCC0 runs its selection and permission checks for (its r15 at 13AE171/13AE195):
// [[553E880]+0x108] when set, else the main player (WorldChrMan +0x60); 0 when neither reads.
u64 SelectionActor() {
    u64 slot{}, actor{}, world{};
    if (ReadAt(reinterpret_cast<u64>(g_base) + SelectionActorRva, slot) && slot &&
        ReadAt(slot + 0x108, actor) && actor)
        return actor;
    if (ReadAt(reinterpret_cast<u64>(g_base) + WorldChrManRva, world) && world &&
        ReadAt(world + 0x60, actor))
        return actor;
    return 0;
}

// Proximity arming (lever_prompt.h ScanNs). The XR side asks a few times a second, only while a
// hand can pull and no armed lever is near, with where the head and hands are (game units). The
// game's prompt zone stands the hunter ~1.9 m in front of the hinge, where the handle is out of
// reach; a lever must not need the game to have selected it before a hand can take it. Every
// listed lever row in the game's own action tables whose object lies near is classified as the
// selection's classifier does: a listed row with an Operate Device param, unused, its normal
// prompt not given back for now (a refused pull), its object's pose readable and not
// animating, and a measured rig that binds at rest for this model and row. The nearest such lever
// the head or a hand is within its arm radius of becomes the armed lever, as a selected one does.
// No permission call and no write: a squeeze for it still goes through ServiceArmed (identity,
// the game's interaction gate, then the resolver's row, state, rig and the game's permission).
// A bound lever near but not yet within reach gets a note at most every ScanNoteNs: how far the
// head or a hand is from its hinge (a log then says why a lever did not arm).
constexpr float ScanObjectReach = 8.0f; // metres from its object: the levers worth binding
constexpr u32 ScanMaxRows = 8192;       // a bound on one scan's work, whatever the tables say
constexpr s64 ScanNoteNs = 2'000'000'000;
s64 scan_noted_ns{};
void Scan() {
    auto &channel = L::Channel();
    const auto request = channel.scan.exchange(0, std::memory_order_acq_rel);
    if (!request || g_motion_test || !L::Enabled())
        return;
    const auto now = NowNs();
    L::ScanRequest where{};
    if (!L::Fresh(request, now) || !channel.RequestedScan(where) || where.ns != request ||
        !std::isfinite(where.scale) || where.scale < 0.01f || where.scale > 100.0f ||
        !Body::IsFinite(where.head) ||
        !L::Recent(channel.hand_pull_ready.load(std::memory_order_acquire), now, L::ReadyNs))
        return;
    Guard guard;
    if (!guard.acquired || edit.Owned() || channel.work.load(std::memory_order_acquire))
        return; // busy, or a hold or its cleanup owns the lever state: the next scan decides
    const u64 actor = SelectionActor();
    u64 manager{}, blocks{};
    s32 block_count{};
    if (!actor || !ReadAt(reinterpret_cast<u64>(g_base) + ObjActManRva, manager) ||
        !ReadAt(manager + 0x20, block_count) || block_count <= 0 || block_count > 256 ||
        !ReadAt(manager + 0x28, blocks))
        return;
    const float to_m = 1.0f / where.scale;
    const L::Vec3 head = where.head * to_m;
    const std::array<L::Vec3, 2> hands{where.hands[0] * to_m, where.hands[1] * to_m};
    struct Found {
        u64 row{}, block{};
        u32 handle{};
        s32 action{};
        float distance{std::numeric_limits<float>::infinity()};
        L::Rig rig{}; // game units
        const L::Model *model{};
        float angle{}; // where its handle stands (a parked capstan's bar)
    } best, nearest; // the nearest within its arm radius; the nearest at all (the note)
    int best_beyond = 2; // best's out of reach (1) or not (0); 2: none yet
    const float reach_top = channel.reach_top.load(std::memory_order_acquire);
    u32 inspected = 0;
    constexpr s32 Chunk = 32; // rows read per copy: a block's table in a few reads
    std::array<u8, Chunk * 0x140> chunk{};
    for (s32 b = 0; b < block_count && inspected < ScanMaxRows; ++b) {
        const u64 block = blocks + static_cast<u64>(b) * 0xD8;
        u64 rows{};
        s32 row_count{};
        if (!ReadAt(block + 0x90, rows) || !ReadAt(block + 0x98, row_count) || row_count <= 0 ||
            row_count > 65536)
            continue;
        for (s32 first = 0; first < row_count && inspected < ScanMaxRows; first += Chunk) {
            const s32 n = std::min(Chunk, row_count - first);
            inspected += static_cast<u32>(n);
            if (!Copy(rows + static_cast<u64>(first) * 0x140, chunk.data(),
                      static_cast<size_t>(n) * 0x140))
                break;
            for (s32 i = 0; i < n; ++i) {
                if (!PhysicalLeverAction(
                        Field<s32>(chunk, static_cast<size_t>(i) * 0x140 + 0x80)))
                    continue;
                const u64 row = rows + static_cast<u64>(first + i) * 0x140;
                u64 param{};
                u32 handle{};
                s32 state{}, action{};
                if (!Row(row, block, param, handle, state, &action) || !Selectable(state) ||
                    channel.prompt_state.Demoted(row, handle, now))
                    continue;
                Pose pose{};
                std::array<u8, 0x2E0> object{};
                if (!Object(handle, pose.object, object))
                    continue;
                // Far objects are skipped before their skeleton is read.
                const L::Vec3 at = L::Vec3{Field<float>(object, 0x24C), Field<float>(object, 0x25C),
                                           Field<float>(object, 0x26C)} * to_m;
                L::Rig origin{};
                origin.pivot = at;
                if (!(L::ArmDistance(origin, head, true, hands, where.tracked) <= ScanObjectReach))
                    continue;
                L::BoneBinding binding{};
                L::Rig rig{};
                const L::Model *model = nullptr;
                float angle{};
                pose.handle = handle;
                // (Out of reach arms too: its prompt stays, Classify, and a hand may pull it.)
                if (!ReadPoseStorage(object, pose) ||
                    !Bind(pose, binding, rig, &model, action, &angle))
                    continue;
                const auto metres = L::Scaled(rig, to_m);
                const float reach = L::ScanReach(metres, head, hands, where.tracked);
                // One out of reach arms only when no lever a hand reaches is in arm's length:
                // arming it would stop the scans that find the reachable one.
                const int beyond = L::OutOfReach(rig, reach_top) ? 1 : 0;
                if (std::isfinite(reach) &&
                    (beyond < best_beyond || (beyond == best_beyond && reach < best.distance))) {
                    best = {row, block, handle, action, reach, rig, model, angle};
                    best_beyond = beyond;
                }
                const float away = L::ArmDistance(metres, head, true, hands, where.tracked);
                if (away < nearest.distance)
                    nearest = {row, block, handle, action, away, rig, model, angle};
            }
        }
    }
    if (!best.row && nearest.row && (scan_noted_ns == 0 || now - scan_noted_ns >= ScanNoteNs)) {
        scan_noted_ns = now;
        LOG_INFO(Core,
                 "VR lever scan: handle={:#x} row {} ({}) is the nearest hand-pulled lever, {:.2f} m "
                 "from the head or a hand (arms within {:.2f}) | head game ({:.2f},{:.2f},{:.2f})",
                 nearest.handle, nearest.action, nearest.model ? nearest.model->name : "?",
                 nearest.distance, L::ArmRadius(L::Scaled(nearest.rig, to_m)), where.head.x,
                 where.head.y, where.head.z);
    }
    // A Chalice lever near: a blow or a solid weapon's strike is looked at for the next while
    // (lever_smack.h LeverNear); elsewhere a swing wakes nothing.
    const bool in_chalice = L::Smack::InChalice(); // (elsewhere: no name compared, no note)
    const auto chalice = [in_chalice](const L::Model *m) {
        return in_chalice && m && L::Smack::Chalice(m->name);
    };
    if ((best.row && chalice(best.model)) ||
        (nearest.row && chalice(nearest.model) && nearest.distance <= L::Smack::NearM))
        L::Smack::Posted().NoteLeverNear(now);
    RecentLever seen{};
    if (!best.row || !LiveIdentity(best.row, best.block, actor, seen))
        return;
    seen.ns = now;
    seen.rig = best.rig;
    seen.armed = true;
    seen.angle = best.angle;
    seen.chalice = chalice(best.model);
    if (recent.row != seen.row || recent.handle != seen.handle || !recent.armed)
        LOG_INFO(Core,
                 "VR lever: handle={:#x} row {} ({}): armed by proximity, {:.2f} m from its "
                 "hinge, without the game selecting it: grabbable while you stay within {:.1f} m",
                 seen.handle, best.action, best.model ? best.model->name : "?", best.distance,
                 L::ArmRadius(L::Scaled(best.rig, to_m)));
    recent = seen;
    channel.PublishNearby({now, seen.handle, seen.rig, true, seen.angle});
}

// Twice a second while the player is near the armed lever (the XR side's request): is it still in
// place, selectable and at rest (or parked by the hand)? Republishes it (armed or not) or disarms
// it; never a grab. All of it under the busy guard: Bind reads the parked capstan's record, which
// a hold's cleanup writes (a busy guard skips this check; the XR side asks again).
void CheckArmed() {
    auto &channel = L::Channel();
    if (!channel.nearby_check.exchange(0, std::memory_order_acq_rel) || g_motion_test)
        return;
    Guard guard;
    if (!guard.acquired || edit.Owned() || channel.work.load(std::memory_order_acquire))
        return; // busy, or a hold owns it and re-validates every tick
    const auto seen = recent;
    if (!seen.row) {
        channel.PublishNearby({});
        return;
    }
    if (!StillInPlace(seen)) {
        DisarmLocked(seen, "its area or the player changed");
        return;
    }
    u64 param{};
    u32 handle{};
    s32 state{}, action{};
    Pose pose{};
    L::BoneBinding binding{};
    L::Rig rig{};
    float angle{};
    const L::Model *model = nullptr;
    const char *why = nullptr;
    const auto now = NowNs();
    if (!L::Enabled())
        why = "physical levers off";
    else if (seen.scripted) {
        // Its prompt offered here (the hunter in its zone): only there does its button answer.
        ExpireFire(now);
        if (!ReadPose(seen.handle, pose) || pose.object != seen.row)
            why = "animating";
        else if (!Bind(pose, binding, rig, &model, 0, &angle) || !L::Scripted(*model))
            why = "not at rest";
        else if (!ScriptOffered(now, ScriptArmNs))
            why = "the game does not offer its action button here (outside its zone)";
    } else if (!Row(seen.row, seen.block, param, handle, state, &action))
        why = "no longer a lever row";
    else if (!Selectable(state))
        why = "used or running";
    else if (!ReadPose(handle, pose))
        why = "animating";
    else if (!Bind(pose, binding, rig, &model, action, &angle))
        why = "not at rest";
    // Out of reach from where the hunter stands now: its prompt is the game's again (the
    // selection classifier keeps it), and it stays armed for a hand that does reach it (the
    // user, 2026-11-26: tall or unreachable levers are hand-pulled AND keep B). Logged once.
    if (!why)
        BeyondReach(rig, seen.handle, action, model);
    // a refused pull gave it back to the game's button: no hand pull meanwhile, so the
    // game's own pull never meets a held lever.
    if (!why && channel.prompt_state.Demoted(seen.row, seen.handle, now))
        why = "its normal prompt and button are back for now";
    const bool armed = why == nullptr;
    if (armed && seen.chalice) {
        // Still near it (the hunter's chest within NearM of its hinge; armed alone says nothing
        // of distance, and this check also answers every blow's wake): blows stay looked at.
        std::array<float, 3> feet{};
        if (VR::GameArea::Hunter(feet, 500) &&
            Body::Length(Body::Vec3{feet[0], feet[1] + 1.2f, feet[2]} - rig.pivot) <=
                L::Smack::NearM)
            L::Smack::Posted().NoteLeverNear(now);
    }
    if (recent.armed != armed)
        LOG_INFO(Core, "VR lever: handle={:#x} {}", seen.handle,
                 armed ? "armed again" : fmt::format("not grabbable now ({})", why));
    recent.armed = armed;
    if (armed) {
        recent.rig = rig;
        recent.angle = angle;
    }
    channel.PublishNearby({now, recent.handle, recent.rig, armed, recent.angle});
}
// The script-prompt gate's host classifier (lever_prompt.h ScriptVerdict), on the thread that runs
// the event scripts: the game offers action button `button` at `object` (a scripted lever's root
// bone named it; or the gate's verdict for it is due again). Hides its prompt and button only for
// a scripted lever (lever_models.h `button`) whose rig binds at rest there, on its own button, a
// hand able to pull it now and its prompt not given back by a refused pull; and arms it, as the
// selection classifier arms a row lever: its pull answers that button (Fire). Anything else keeps
// the game's prompt. Its zone is the game's own: it is offered only while the hunter stands there.
void ScriptPrompt(u64 object, u32 button) {
    auto &channel = L::Channel();
    auto &verdict = channel.script_verdict;
    const auto serial = channel.prompt_serial.load(std::memory_order_acquire);
    std::atomic_ref<u64>(verdict.seen).fetch_add(1, std::memory_order_acq_rel); // offered now
    Guard guard;
    if (!guard.acquired) { // the scheduler owns the lever state now: ask again next pass
        if (verdict.object != object || verdict.button != button)
            verdict.bound = 0;
        verdict.object = object;
        verdict.button = button;
        verdict.serial = serial;
        verdict.recheck = 1;
        return;
    }
    const auto now = NowNs();
    ExpireFire(now);
    ScriptOffered(now, 0);
    const auto ready = channel.hand_pull_ready.load(std::memory_order_acquire);
    const bool held = (edit.Owned() || channel.work.load(std::memory_order_acquire)) &&
                      offer.scripted && offer.row == object;
    Pose pose{};
    L::BoneBinding binding{};
    L::Rig rig{};
    const L::Model *model = nullptr;
    float angle{};
    RecentLever seen{};
    const char *why = nullptr;
    if (!L::Enabled())
        why = "physical levers off";
    else if (!ScriptedIdentity(object, SelectionActor(), seen))
        why = "not in the game's object tables, or no player";
    else if (!ReadPose(seen.handle, pose) || pose.object != object)
        why = "object pose unavailable or animating";
    else if (!held && (!Bind(pose, binding, rig, &model, 0, &angle) || !L::Scripted(*model)))
        why = "no rig measured for this model, or not at rest";
    else if (!held && model->button != static_cast<s32>(button))
        why = "another action button at it";
    else if (!L::Recent(ready, now, L::ReadyNs))
        why = "no hand can pull it now: virtual screen, third person, or body or hands untracked";
    else if (!held && BeyondReach(rig, seen.handle, static_cast<s32>(button), model))
        why = "out of reach: no hand takes its stem through the whole pull from where you stand";
    const auto next = L::Decide({}, channel.prompt_state, object, seen.handle, L::Enabled(),
                                why == nullptr, held, 0, serial, now);
    if (next.bound && !held) {
        seen.ns = now;
        seen.rig = rig;
        seen.armed = true;
        seen.angle = angle;
        if (recent.row != seen.row || recent.handle != seen.handle || !recent.armed)
            LOG_INFO(Core, "VR lever: handle={:#x} ({}) armed at its action button {}: grabbable "
                           "while you stay in its zone",
                     seen.handle, model->name, button);
        recent = seen;
        channel.PublishNearby({now, seen.handle, rig, true, angle});
    }
    if (next.bound != verdict.bound || object != verdict.object || button != verdict.button) {
        // Once per change of the offered lever or its verdict, never per pass.
        if (next.bound)
            LOG_INFO(Core, "VR lever: handle={:#x} action button {} ({}): pulled by hand, prompt "
                           "hidden",
                     seen.handle, button, held ? "held" : model->name);
        else
            LOG_INFO(Core, "VR lever: object {:#x} action button {}: normal prompt kept ({})",
                     object, button,
                     why                                                      ? why
                     : channel.prompt_state.Demoted(object, seen.handle, now) ? "a refused pull: for now"
                                                                              : "off");
    }
    verdict.object = object;
    verdict.button = button;
    verdict.serial = serial;
    verdict.recheck = next.recheck;
    verdict.bound = next.bound;
}
// Temporary rehearsal only: one bounded lookup on a fresh squeeze, independent of
// the game's selected prompt and row state. Never changes action state or permission.
void MotionRequest() {
    auto &channel = L::Channel();
    const auto request = channel.acquire.load(std::memory_order_acquire);
    if (!g_motion_test || !request || channel.work.load(std::memory_order_acquire))
        return;
    L::ProbeHands hands{};
    u64 manager{}, blocks{}, world{}, actor{};
    s32 count{};
    u64 best_row{}, best_block{};
    float best = std::numeric_limits<float>::max();
    float nearest = best;
    u32 matching{}, posed{}, bound{};
    if (L::Fresh(request, NowNs()) && channel.RequestedHands(hands) && hands.ns == request &&
        std::isfinite(hands.radius) && hands.radius > 0 && hands.radius <= 12 &&
        ReadAt(reinterpret_cast<u64>(g_base) + WorldChrManRva, world) &&
        ReadAt(world + 0x60, actor) &&
        ReadAt(reinterpret_cast<u64>(g_base) + ObjActManRva, manager) &&
        ReadAt(manager + 0x20, count) && count > 0 && count <= 256 &&
        ReadAt(manager + 0x28, blocks)) {
        u32 inspected{};
        for (s32 b = 0; b < count; ++b) {
            const u64 block = blocks + static_cast<u64>(b) * 0xD8;
            u64 rows{};
            s32 rows_count{};
            if (!ReadAt(block + 0x90, rows) || !ReadAt(block + 0x98, rows_count) ||
                rows_count < 0 || rows_count > 65536)
                continue;
            for (s32 r = 0; r < rows_count && inspected < 65536; ++r, ++inspected) {
                const u64 row = rows + static_cast<u64>(r) * 0x140;
                s32 type{};
                if (!ReadAt(row + 0x80, type) || !PhysicalLeverAction(type))
                    continue;
                u64 param{};
                u32 handle{};
                s32 state{};
                Pose pose{};
                L::BoneBinding binding{};
                L::Rig rig{};
                ++matching;
                if (!Row(row, block, param, handle, state) || !ReadPose(handle, pose))
                    continue;
                ++posed;
                if (!Bind(pose, binding, rig, nullptr, type))
                    continue;
                ++bound;
                for (int h = 0; h < 2; ++h) {
                    if (!hands.enabled[h] || !Body::IsFinite(hands.world[h]))
                        continue;
                    const float distance = Body::Length(L::ClosestGrip(rig, 0, hands.world[h]) - hands.world[h]);
                    nearest = std::min(nearest, distance);
                    if (distance <= hands.radius && distance < best) {
                        best = distance;
                        best_row = row;
                        best_block = block;
                    }
                }
            }
        }
    }
    auto expected = request;
    if (best_row) {
        Selected(best_row, actor, best_block);
    } else if (channel.acquire.compare_exchange_strong(expected, 0,
                                                       std::memory_order_acq_rel)) {
        channel.PublishOffer({NowNs(), {}, request});
        LOG_INFO(Core, "VR lever development: motion request={} rejected rows={} poses={} rigs={} "
                       "nearest={} radius={} hands=({}, {}) L=({},{},{}) R=({},{},{})",
                 request, matching, posed, bound, nearest, hands.radius,
                 hands.enabled[0], hands.enabled[1],
                 hands.world[0].x, hands.world[0].y, hands.world[0].z,
                 hands.world[1].x, hands.world[1].y, hands.world[1].z);
    }
}
void Retire(const L::Command &command) {
    if (command.kind == L::CommandKind::Complete && reported_completion != command.serial)
        ReportCompletion(command, false);
    edit.Forget();
    settling_serial = 0;
    ClearOffer();
    L::Channel().Retire(command.serial);
}
// A completed pull of a lever whose own clip stays at its stop (lever_models.h end_deg: the game
// shows it pulled from now on, and its script puts it there after a reload): the bone stays where
// the hand left it, at the stop. Ownership ends without restoring the rest pose (nothing animates
// the idle object; the clip was not replayed), and the offer retires.
void StayPulled(const L::Command &command) {
    LOG_INFO(Core, "VR lever development: handle={:#x} ({}) stays pulled, as its own clip leaves it",
             command.id, offer.model ? offer.model->name : "?");
    Retire(command);
}
// A capstan let go short of its stop, or one the game refused (lever_models.h Parked): its bar
// stays where the hand left it, never turned back. Ownership ends without restoring the rest pose
// (nothing animates the idle object), the bone is recorded byte for byte, and the offer retires;
// the lever still binds there (Bind: StillParked), so its prompt stays replaced and a new squeeze
// carries on from this angle. The armed lever's word now says where its bar is.
void Park(const L::Command &command, s64 now, const char *why) {
    // (A request made while the hold ran, as physical levers went off or the display mode left
    // the hand pull, stands: Unpark serves it now, and this bar goes back to rest.)
    parked = {offer.pose.object, offer.pose.entry, offer.handle, offer.model,
              edit.Original(), edit.Last(), applied_angle, offer.action};
    LOG_INFO(Core, "VR lever development: handle={:#x} ({}) parked at {:.1f} of {:.1f} degrees "
                   "({}): it stays there; a squeeze turns it on from there",
             command.id, offer.model ? offer.model->name : "?", applied_angle / Body::Deg,
             offer.binding.sweep / Body::Deg, why);
    if (recent.row == offer.row && recent.handle == offer.handle) {
        recent.angle = applied_angle;
        L::Channel().PublishNearby({now, recent.handle, recent.rig, recent.armed, recent.angle});
    }
    Retire(command);
}
// Where an accepted pull settles to: rest for a reusable lever, partway back for one whose own
// clip ends there (o321110, lever_models.h end_deg), within the offer's stops.
float SettledEnd() {
    const float end = offer.model ? L::EndAngle(*offer.model) : 0.0f;
    return std::clamp(end, 0.0f, std::max(0.0f, offer.binding.sweep));
}
// The game ended a hold the hand still had: why, once per hold (the XR side's end line follows).
u64 dropped_generation{};
void Dropped(const L::Command &command, const char *why) {
    if (command.kind != L::CommandKind::Hold || dropped_generation == command.generation)
        return;
    dropped_generation = command.generation;
    LOG_INFO(Core, "VR lever hold dropped by the game: handle={:#x} generation={} angle={:.3f}: {}",
             command.id, command.generation, command.angle, why);
}
// The scheduler queue `queue` that runs the object at `pose.entry` (the object `pose.object`, a
// slot of `objects`), as the game's own model refresh reads it: its slot index, capacity, index
// list, pending count and the entry's flags. Unreadable: the queue or the entry cannot be read;
// Mismatch: they disagree with the object or are not writable.
enum class Slot { Ok, Unreadable, Mismatch };
Slot QueueSlot(u64 queue, u64 objects, const Pose &pose, std::optional<L::UpdateQueue> &out) {
    std::array<u8, 0x20> q{};
    u16 index{};
    if (!Copy(queue, q.data(), q.size()) || !ReadAt(pose.entry + 8, index))
        return Slot::Unreadable;
    const auto capacity = Field<u32>(q, 0);
    const auto entries = Field<u64>(q, 8);
    const auto indices = Field<u64>(q, 0x18);
    if (capacity == 0 || capacity > 65536 || index >= capacity ||
        pose.entry != entries + static_cast<u64>(index) * 16 ||
        pose.object != objects + static_cast<u64>(index) * 0x2E0 || !Writable(queue + 0x10, 4) ||
        !Writable(pose.entry + 0xA, 4) || !Writable(indices, capacity * sizeof(u16)))
        return Slot::Mismatch;
    out.emplace(L::UpdateQueue{index,
                               capacity,
                               {reinterpret_cast<u16 *>(indices), capacity},
                               *reinterpret_cast<u32 *>(queue + 0x10),
                               *reinterpret_cast<u16 *>(pose.entry + 0xA),
                               *reinterpret_cast<u16 *>(pose.entry + 0xC)});
    return Slot::Ok;
}
// After a write to the lever bone's locals: sync the pose and queue its matrix provider.
void PublishPose(const Pose &pose) {
    using Sync = void(PS4_SYSV_ABI *)(u64);
    reinterpret_cast<Sync>(g_base + SyncRva)(pose.node + 0x38);
    // Match the game's compare/exchange gate: queue this matrix provider and its
    // dependants once. Do not dirty the animation source (which could resample a clip).
    auto& pending = *reinterpret_cast<u32*>(pose.matrix_node + 0x10);
    u32 idle = 0;
    if (std::atomic_ref<u32>(pending).compare_exchange_strong(idle, 1, std::memory_order_acq_rel)) {
        using Dirty = void(PS4_SYSV_ABI *)(u64);
        reinterpret_cast<Dirty>(g_base + DirtyRva)(pose.matrix_node);
    }
}
void Update(u64 queue, u64 objects) {
    if (!g_runtime_enabled)
        return;
    Guard guard;
    if (!guard.acquired)
        return;
    ExpireFire(NowNs());
    L::Command command{};
    if (!L::Channel().Read(command))
        return;
    if (offer.scripted)
        ScriptOffered(NowNs(), 0); // sampled every tick of its hold: Fire asks how recently
    Pose pose{};
    std::array<u8, 0x2E0> object{};
    if (!offer.handle || command.id != offer.handle || command.generation != offer.generation ||
        !Object(offer.handle, pose.object, object) || pose.object != offer.pose.object ||
        Field<u64>(object, 0x10) != offer.pose.entry) {
        Dropped(command, "its offer or object changed");
        Retire(command); // resolve live identity before using any saved entry address
        return;
    }
    pose.entry = Field<u64>(object, 0x10);
    u64 owner{};
    if (!ReadAt(pose.entry, owner)) {
        Dropped(command, "its scheduler entry is gone");
        Retire(command);
        return;
    }
    if (owner != queue)
        return; // other map queues do not inspect skeleton/provider/storage or permissions
    pose.handle = offer.handle;
    if (!ReadPoseStorage(object, pose) || !SamePose(offer.pose, pose)) {
        LOG_INFO(Core, "VR lever hold rejected: pose or identity changed");
        Retire(command);
        return;
    }
    std::optional<L::UpdateQueue> slot;
    switch (QueueSlot(queue, objects, pose, slot)) {
    case Slot::Unreadable:
        Dropped(command, "its scheduler queue is unreadable");
        Retire(command);
        return;
    case Slot::Mismatch:
        LOG_INFO(Core, "VR lever hold rejected: scheduler storage mismatch");
        Retire(command);
        return;
    case Slot::Ok:
        break;
    }
    const L::UpdateQueue refresh = *slot;
    const auto now = NowNs();
    u64 param{};
    u32 handle{};
    s32 state{};
    u32 actor_handle{};
    const bool angle_valid = command.angle >= 0 && command.angle <= offer.binding.sweep;
    // A capstan never moves on its own (lever_models.h Parked): let go short of its stop, refused
    // or cancelled, its bar stays where the hand left it. Motion-only rehearsal returns it to rest,
    // as every rehearsed lever.
    const bool capstan = IsCapstan(offer.model) && !g_motion_test;
    const bool wants_hold = command.kind == L::CommandKind::Hold;
    // A capstan parked at its stop (the game refused its completion) completes on the hand's very
    // first step: the release (Settle) can be the first command to reach the game, before any
    // hold. It takes the bone then, so that completion is not lost.
    const bool resume_settle =
        !edit.Owned() && offer.parked && command.kind == L::CommandKind::Settle;
    const bool wants_complete = command.kind == L::CommandKind::Complete && edit.Owned() &&
                                attempted_completion != command.serial &&
                                std::abs(command.angle - offer.binding.sweep) <= 0.001f;
    // Release/stale-input cleanup never needs another permission call or a live actor.
    const char *refused = nullptr;
    if (wants_hold || wants_complete || resume_settle) {
        if (!L::Fresh(command.ns, now))
            refused = "the hand's command went stale (no XR update within 150 ms)";
        else if (!angle_valid)
            refused = "its angle left the lever's stops";
        // (A scripted lever has no action row, state or permission: its event script decides.)
        else if (!offer.scripted &&
                 (!Row(offer.row, offer.block, param, handle, state) || param != offer.param ||
                  handle != offer.handle))
            refused = "its action row changed";
        else if (!offer.scripted && state != offer.state)
            refused = "its action state changed";
        else if (!ReadAt(offer.actor + 8, actor_handle) || actor_handle != offer.actor_handle)
            refused = "the player changed";
        else if (!offer.scripted && !g_motion_test && !Permitted(offer.row, offer.actor))
            refused = "the game's permission refused it";
    }
    const bool allowed = (wants_hold || wants_complete || resume_settle) && !refused;
    const bool hold = wants_hold && allowed;
    const bool complete = wants_complete && allowed;
    if (!edit.Owned()) {
        // A parked capstan's bone is taken as the hand left it (its record's bytes), with its
        // true rest kept for a later restore; any other lever's at its rest.
        const bool take = hold || (resume_settle && allowed);
        const bool owned =
            take && L::Fresh(offer.ns, now) && offer.model &&
            (offer.parked ? parked.model == offer.model && parked.object == offer.pose.object &&
                                parked.handle == offer.handle &&
                                edit.Resume(offer.binding, pose.Buffers(), offer.model->lever,
                                            parked.original, parked.last)
                          : edit.Begin(offer.binding, pose.Buffers(), offer.model->lever));
        if (!owned) {
            LOG_INFO(Core, "VR lever hold rejected: hold={} fresh={} pose ownership unavailable",
                     take, L::Fresh(offer.ns, now));
            Retire(command);
            return;
        }
        if (offer.parked) {
            parked = {}; // the hold owns the bar now; it parks again if let go short
            L::Channel().unpark.store(0, std::memory_order_release);
        }
        applied_angle = offer.angle;
        logged_hold_angle = command.angle;
        L::Channel().held_object.store(offer.pose.object, std::memory_order_release);
        // A lever whose verdict was not bound (taken from beside the housing before its recheck)
        // hides its prompt and button on the next selection pass, not a recheck later.
        L::Channel().PromptChanged();
        LOG_INFO(Core, "VR lever hold acquired: handle={:#x} hand={} angle={}{}",
                 command.id, command.hand, command.angle,
                 offer.parked ? fmt::format(" (resumed at {:.1f} degrees)", offer.angle / Body::Deg)
                              : std::string{});
    }
    const bool wants_settle = edit.Owned() &&
        (command.kind == L::CommandKind::Settle ||
         (command.kind == L::CommandKind::Complete && settling_serial == command.serial));
    if (wants_settle && settling_serial != command.serial) {
        // Where the hand let go: the last hold the game applied, or the release's own angle when
        // it is fresh and within the stops. The XR side's one command slot lets a release replace
        // holds the game has not read yet (a capstan turned to its stop sends its release at the
        // stop, after a last applied hold that may be degrees short); the XR side decided the
        // completion from that same angle. The settle still starts from what the game shows.
        const bool fresh = L::Fresh(command.ns, now) && angle_valid;
        const float released = fresh ? std::max(applied_angle, command.angle) : applied_angle;
        const bool commit =
            fresh && released / offer.binding.sweep >= L::CommitFor(offer.binding.motion);
        if (capstan && !commit && applied_angle > ParkMinAngle) {
            Park(command, now, "let go before its stop");
            return;
        }
        settling_serial = command.serial;
        settling_ns = now;
        settling_commit = commit;
        settling.Begin(applied_angle, offer.binding.sweep, settling_commit);
    }
    // A capstan's hold ended any other way (refused, stale, cancelled; or the game refused its
    // completion): parked where it is, never restored.
    if (capstan && edit.Owned() && !wants_settle && !hold && !complete &&
        applied_angle > ParkMinAngle) {
        if (refused)
            Dropped(command, refused);
        Park(command, now,
             refused                                  ? refused
             : attempted_completion == command.serial ? "the game refused its completion"
                                                      : "its hold ended");
        return;
    }
    float settle_angle{};
    if (wants_settle) {
        settle_angle = settling.Step(static_cast<float>(now - settling_ns) * 1e-9f);
        settling_ns = now;
    }
    const bool changed = wants_settle ? edit.Apply(settle_angle, pose.Buffers(), refresh)
                         : (hold || complete) ? edit.Apply(command.angle, pose.Buffers(), refresh)
                                              : edit.Restore(pose.Buffers(), refresh);
    if (!changed) {
        if (!edit.Owned()) {
            Dropped(command, "the game changed the lever's pose under the hold");
            Retire(command);
        }
        // A full queue leaves the pose untouched. Keep ownership/wake for a cleanup retry.
        return;
    }
    PublishPose(pose);
    if (wants_settle) {
        applied_angle = settle_angle;
        if (!settling.Done()) return;
        if (settling_commit) {
            // Revalidate immediately before the one irreversible dispatch. Permission
            // at grab time is not authority to activate a changed action later.
            const bool permitted = L::Enabled() &&
                (offer.scripted || (Row(offer.row, offer.block, param, handle, state) &&
                                    param == offer.param && handle == offer.handle &&
                                    state == offer.state)) &&
                ReadAt(offer.actor + 8, actor_handle) && actor_handle == offer.actor_handle &&
                (offer.scripted || g_motion_test || Permitted(offer.row, offer.actor));
            const bool accepted = permitted && Complete(command);
            if (reported_completion != command.serial) ReportCompletion(command, false);
            if (accepted && offer.model && L::StaysAtStop(*offer.model)) {
                StayPulled(command);
                return;
            }
            if (!accepted && capstan) {
                Park(command, now, "the game refused its completion"); // at its stop
                return;
            }
            // The original o240001 clip returns the handle to rest after activation (o321110's
            // stops partway back: end_deg). Return procedurally as well, without dispatching
            // twice or replaying a clip. A refused activation returns to rest.
            // PoseEdit relinquishes ownership if the game changes the pose meanwhile.
            settling_commit = false;
            settling.BeginTo(settle_angle, accepted ? SettledEnd() : 0.0f);
            return;
        }
        // The endpoint is rest (or where the model's own clip leaves it after an accepted pull):
        // the bone stays as the settle left it; no visible restoration snap.
        if (applied_angle > 0.001f)
            LOG_INFO(Core, "VR lever development: handle={:#x} ({}) stays at {:.1f} degrees, as "
                           "its own clip leaves it",
                     command.id, offer.model ? offer.model->name : "?", applied_angle / Body::Deg);
        Retire(command);
    } else if (hold) {
        applied_angle = command.angle;
        if (g_motion_test && std::abs(command.angle - logged_hold_angle) >= 0.1f) {
            logged_hold_angle = command.angle;
            const auto local =
                Body::FromHavok(pose.Buffers().locals[offer.model ? offer.model->lever : 1]);
            LOG_INFO(Core, "VR lever motion applied: handle={:#x} angle={} bone_q=({},{},{},{})",
                     command.id, command.angle, local.q.x, local.q.y, local.q.z, local.q.w);
        }
        L::Channel().RecordApplied({now, command.id, command.generation, command.angle});
        PublishOffer(now);
    } else if (complete) {
        applied_angle = command.angle;
        if (Complete(command)) {
            if (offer.model && L::StaysAtStop(*offer.model)) {
                StayPulled(command);
                return;
            }
            settling_serial = command.serial;
            settling_ns = now;
            settling_commit = false;
            settling.BeginTo(command.angle, SettledEnd());
        }
        // A rejected attempt remains awake for cleanup next tick, without redispatch (a capstan's
        // cleanup parks it at its stop).
    } else {
        if (refused)
            Dropped(command, refused);
        Retire(command);
    }
}
// The parked capstan whose hand pull is over for now (the XR side asks as physical levers are
// switched off or no display mode a hand pulls in is left; Classify as its prompt is given back by
// a refused pull): the game holds it unturned, and its own button plays its clip from rest.
// Its own scheduler puts the bar back at its true rest once, as a cancelled hold of any other lever
// would have, so flat play sees the capstan as the game holds it. Only the very bar as the hand
// left it (StillParked and Resume compare every byte); a record that no longer is (the game
// animating the bar, its object gone or reloaded) is dropped, writing nothing. A request its own
// scheduler does not serve within UnparkNs (its map not running, its queue full) lapses and the
// record stays: the hand can still carry on, and the next request tries again.
constexpr s64 UnparkNs = 2'000'000'000;
void Unpark(u64 queue, u64 objects) {
    auto &channel = L::Channel();
    auto request = channel.unpark.load(std::memory_order_acquire);
    if (!request)
        return;
    if (!g_runtime_enabled || g_motion_test) { // nothing parks: nothing to restore
        channel.unpark.compare_exchange_strong(request, 0, std::memory_order_acq_rel);
        return;
    }
    Guard guard;
    if (!guard.acquired)
        return; // busy: the next tick
    const auto now = NowNs();
    if (edit.Owned() || channel.work.load(std::memory_order_acquire)) {
        // A hold or its settle owns a lever: the request waits for it to end, its window starting
        // then (a capstan's hold that ends so parks the bar, and this then restores it).
        channel.unpark.compare_exchange_strong(request, now, std::memory_order_acq_rel);
        return;
    }
    const auto served = [&] {
        auto expected = request;
        channel.unpark.compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
    };
    const auto drop = [&](const char *why) {
        if (parked.model)
            LOG_INFO(Core, "VR lever: handle={:#x} ({}) parked bar not restored: {}",
                     parked.handle, parked.model->name, why);
        parked = {};
        served();
    };
    const auto lapse = [&](const char *why) {
        if (now - request <= UnparkNs)
            return; // the next tick tries again
        LOG_INFO(Core, "VR lever: handle={:#x} ({}) parked bar left parked for now: {}",
                 parked.handle, parked.model->name, why);
        served();
    };
    if (!parked.model) {
        served();
        return;
    }
    Pose pose{};
    std::array<u8, 0x2E0> object{};
    if (!Object(parked.handle, pose.object, object) || pose.object != parked.object ||
        Field<u64>(object, 0x10) != parked.entry) {
        drop("its object is gone");
        return;
    }
    u64 owner{};
    if (!ReadAt(parked.entry, owner)) {
        drop("its scheduler entry is gone");
        return;
    }
    if (owner != queue) {
        lapse("its map's scheduler did not run"); // other map queues leave it to its own
        return;
    }
    pose.handle = parked.handle;
    L::BoneBinding binding{};
    L::Rig rig{};
    const L::Model *model = nullptr;
    float angle{};
    bool is_parked{};
    std::optional<L::UpdateQueue> slot;
    if (!ReadPoseStorage(object, pose) ||
        !Bind(pose, binding, rig, &model, parked.action, &angle, &is_parked) || !is_parked ||
        model != parked.model) {
        drop("the game moved it since (it is the game's again)");
        return;
    }
    if (QueueSlot(queue, objects, pose, slot) != Slot::Ok) {
        drop("its scheduler storage changed");
        return;
    }
    if (!edit.Resume(binding, pose.Buffers(), model->lever, parked.original, parked.last)) {
        drop("its bar changed");
        return;
    }
    if (!edit.Restore(pose.Buffers(), *slot)) {
        edit.Forget(); // a full queue: nothing written
        lapse("its scheduler queue stayed full");
        return;
    }
    PublishPose(pose);
    LOG_INFO(Core, "VR lever: handle={:#x} ({}) parked bar back at rest from {:.1f} degrees: its "
                   "hand pull is over for now, and the game holds it unturned",
             parked.handle, model->name, angle / Body::Deg);
    if (recent.row && recent.handle == parked.handle) {
        recent.angle = 0.0f;
        channel.PublishNearby({now, recent.handle, recent.rig, recent.armed, 0.0f});
    }
    parked = {};
    served();
}

// Chalice levers struck into action (core/vr/lever_smack.h; the tester, 2026-11-26: "we make them
// smackable (weapon attack or being shot by the player = activation IF the lever can be
// activated)"): a blow of the right weapon's blade through a Chalice lever's stem or bar, or one of
// the player's shots along a clear line to it, operates it as the game's own button does: the
// game's acceptance with the hunter's animation and alignment left out (RewriteEvent) and the
// lever's own clip kept (Dispatch keep_clip), so it moves from rest and its event runs. Only while
// the game would let that lever be used now: its row selectable, its rig bound at rest, the game's
// own check (Permitted) passing and interaction not blocked. A turning lever the hand left
// part-turned (parked) is put back at rest first (Unpark), the blow waiting up to
// Smack::PendingNs for it. The Chalice levers near a blow or a shot are looked up then (no work
// while neither comes), and again after Smack::RescanNs. Game thread, under the busy guard.
// VR_LEVER_SMACK=0 (tests): none.
struct ChaliceLever {
    u64 row{}, block{};
    u32 handle{};
    s32 action{};
    L::Rig rig{};
    const L::Model *model{};
};
std::array<ChaliceLever, 16> chalice{};
std::array<float, 16> chalice_away{}; // each one's object from where the list was made
size_t chalice_count = 0;
s64 chalice_ns = 0;
Body::Vec3 chalice_at{};
float chalice_range = 0.0f;
u64 shot_seen = 0;
u64 blade_seen = 0;   // the inbox's blade serial read up to
u64 contact_seen = 0; // ... and its solid weapons' contacts
u32 struck_handle = 0xFFFFFFFF; // the lever the game last took from a strike, and when
s64 struck_ns = 0;
u32 refused_handle = 0xFFFFFFFF; // the lever a refusal was last logged for, and when
s64 refused_ns = 0;
struct PendingSmack {
    u64 row{}, block{};
    u32 handle{};
    s64 since{};
    const char *how{};
} pending_smack;

bool SmackEnabled() {
    static const bool on = [] {
        const char *v = std::getenv("VR_LEVER_SMACK");
        return v == nullptr || v[0] != '0';
    }();
    return on;
}

// The usable Chalice levers within `range` (game units) of `at`, their rigs bound at rest (or at
// a parked bar's true rest). Under the busy guard.
void ScanChalice(Body::Vec3 at, float range, s64 now) {
    chalice_count = 0;
    chalice_ns = now;
    chalice_at = at;
    chalice_range = range;
    u64 manager{}, blocks{};
    s32 block_count{};
    if (!ReadAt(reinterpret_cast<u64>(g_base) + ObjActManRva, manager) ||
        !ReadAt(manager + 0x20, block_count) || block_count <= 0 || block_count > 256 ||
        !ReadAt(manager + 0x28, blocks))
        return;
    u32 inspected = 0;
    constexpr s32 Chunk = 32;
    std::array<u8, Chunk * 0x140> rows_copy{};
    for (s32 b = 0; b < block_count && inspected < ScanMaxRows; ++b) {
        const u64 block = blocks + static_cast<u64>(b) * 0xD8;
        u64 rows{};
        s32 row_count{};
        if (!ReadAt(block + 0x90, rows) || !ReadAt(block + 0x98, row_count) || row_count <= 0 ||
            row_count > 65536)
            continue;
        for (s32 first = 0; first < row_count && inspected < ScanMaxRows; first += Chunk) {
            const s32 n = std::min(Chunk, row_count - first);
            inspected += static_cast<u32>(n);
            if (!Copy(rows + static_cast<u64>(first) * 0x140, rows_copy.data(),
                      static_cast<size_t>(n) * 0x140))
                break;
            for (s32 i = 0; i < n; ++i) {
                if (!PhysicalLeverAction(
                        Field<s32>(rows_copy, static_cast<size_t>(i) * 0x140 + 0x80)))
                    continue;
                const u64 row = rows + static_cast<u64>(first + i) * 0x140;
                u64 param{};
                u32 handle{};
                s32 state{}, action{};
                if (!Row(row, block, param, handle, state, &action) || !Selectable(state))
                    continue;
                Pose pose{};
                std::array<u8, 0x2E0> object{};
                if (!Object(handle, pose.object, object))
                    continue;
                const Body::Vec3 where{Field<float>(object, 0x24C), Field<float>(object, 0x25C),
                                       Field<float>(object, 0x26C)};
                const float away = Body::Length(where - at);
                if (!(away <= range))
                    continue;
                // A full list keeps the nearest (what a blow or a shot meets is near where it is).
                size_t slot = chalice_count;
                if (slot == chalice.size()) {
                    size_t farthest = 0;
                    for (size_t k = 1; k < chalice.size(); ++k)
                        if (chalice_away[k] > chalice_away[farthest])
                            farthest = k;
                    if (!(away < chalice_away[farthest]))
                        continue;
                    slot = farthest;
                }
                pose.handle = handle;
                L::BoneBinding binding{};
                L::Rig rig{};
                const L::Model *model = nullptr;
                if (!ReadPoseStorage(object, pose) ||
                    !Bind(pose, binding, rig, &model, action) || !model ||
                    !L::Smack::Chalice(model->name))
                    continue;
                chalice[slot] = {row, block, handle, action, rig, model};
                chalice_away[slot] = away;
                if (slot == chalice_count)
                    ++chalice_count;
            }
        }
    }
}

// Operates a struck Chalice lever as the game's own button would, if the game lets it be used now
// (re-checked here, just before the one irreversible acceptance). Under the busy guard.
// Whether the strike settled it (the game took it, or it waits for its bar to come back to rest);
// false: refused here (just struck, not usable, blocked, not permitted) and another lever the same
// blow met may be tried. A refusal is logged once a second per lever, not every pass of a swing.
bool Strike(const ChaliceLever &lever, const char *how, s64 now) {
    auto &channel = L::Channel();
    const char *name = lever.model ? lever.model->name : "?";
    if (lever.handle == struck_handle && now - struck_ns < L::Smack::StruckAgainNs)
        return false; // taken a moment ago: not again from the same swing (whatever its row says)
    const auto refused = [&](const char *why) {
        if (lever.handle != refused_handle || now - refused_ns > 1'000'000'000) {
            refused_handle = lever.handle;
            refused_ns = now;
            LOG_INFO(Core, "VR lever: handle={:#x} ({}) struck by {}: {}", lever.handle, name, how,
                     why);
        }
        return false;
    };
    u64 param{};
    u32 handle{};
    s32 state{}, action{};
    if (!Row(lever.row, lever.block, param, handle, state, &action) || handle != lever.handle ||
        !Selectable(state))
        return refused("not usable now (used or running)");
    if (parked.model && parked.handle == lever.handle) {
        channel.RequestUnpark(now);
        pending_smack = {lever.row, lever.block, lever.handle, now, how};
        LOG_INFO(Core, "VR lever: handle={:#x} ({}) struck by {}: its part-turned bar goes back "
                       "to rest first",
                 lever.handle, name, how);
        return true;
    }
    // As strict as the game's own selection (its prompt and B): what it would not offer, a blow
    // or a shot does not do either.
    if (InteractionBlocked(SelectBlocked))
        return refused("the game blocks interaction now");
    const u64 actor = SelectionActor();
    u32 actor_handle{};
    u64 rows{};
    if (!actor || !ReadAt(actor + 8, actor_handle) || actor_handle == 0xFFFFFFFF ||
        !ReadAt(lever.block + 0x90, rows) || lever.row < rows)
        return false;
    if (!Permitted(lever.row, actor))
        return refused("the game does not permit it now");
    const auto index = static_cast<s32>((lever.row - rows) / 0x140);
    struct Scope {
        ~Scope() { dispatch = {}; }
    } scope;
    dispatch = {lever.block, index,  actor_handle, true,
                false,       true,   lever.handle, action,
                L::Smack::ClipLeadS(lever.model ? lever.model->name : nullptr)};
    using Accept = bool(PS4_SYSV_ABI *)(u64, s32, u32);
    const bool accepted =
        reinterpret_cast<Accept>(g_base + AcceptRva)(lever.block, index, actor_handle);
    const bool matched = dispatch.seen;
    LOG_INFO(Core, "VR lever: handle={:#x} row {} ({}) struck by {}: accepted={} event_matched={}",
             lever.handle, action, name, how, accepted, matched);
    // The list is stale now (its row runs): a later blow or shot looks again.
    chalice_count = 0;
    if (accepted) {
        struck_handle = lever.handle;
        struck_ns = now;
    }
    return true;
}

void ServeSmack() {
    namespace S = L::Smack;
    // Outside the Chalice Dungeons: nothing (the inbox takes no posts there either).
    if (!S::InChalice()) {
        pending_smack = {};
        return;
    }
    auto &channel = L::Channel();
    auto &inbox = S::Posted();
    if (!SmackEnabled() || !g_runtime_enabled || g_motion_test || !L::Enabled())
        return;
    const s64 now = NowNs();
    // Every blade sample since the last look, each a blow when fresh and fast.
    std::array<S::BladePair, S::Inbox::Ring> samples{};
    u64 latest = blade_seen;
    const size_t count = inbox.BladesSince(blade_seen, samples, latest);
    const auto swung = [now](const S::Blade &b) {
        return b.ns != 0 && now >= b.ns && now - b.ns <= S::BladeFreshNs &&
               Body::Length(b.tip_vel) >= S::MinTipSpeedMps;
    };
    const S::Blade *last_blow = nullptr;
    for (size_t k = 0; k < count; ++k)
        if (swung(samples[k].now))
            last_blow = &samples[k].now;
    const bool blow = last_blow != nullptr;
    // The newest shot and solid weapon's strike, while fresh (one older is taken and dropped: a
    // pass that could not serve it must not replay it later).
    S::Shot shot{};
    u64 serial = shot_seen;
    const bool fired = inbox.NewShot(serial, shot) && now >= shot.ns &&
                       now - shot.ns <= S::ShotFreshNs;
    // A solid weapon stopped by something: a blow when that is a Chalice lever's own body.
    S::Contact contact{};
    u64 contact_serial = contact_seen;
    const bool knocked = inbox.NewContact(contact_serial, contact) && now >= contact.ns &&
                         now - contact.ns <= S::ShotFreshNs;
    if (!blow && !fired && !knocked && !pending_smack.row) {
        blade_seen = latest;
        shot_seen = serial;
        contact_seen = contact_serial;
        return;
    }
    Guard guard;
    if (!guard.acquired || edit.Owned() || channel.work.load(std::memory_order_acquire)) {
        // A hand's hold owns the levers (or another thread has them): a shot waits a tick; the
        // gate is asked to come back for it.
        channel.RequestNearbyCheck(now);
        return;
    }
    blade_seen = latest;
    shot_seen = serial;
    contact_seen = contact_serial;
    // A blow waiting for its parked turning lever's bar to come back to rest.
    if (pending_smack.row) {
        if (now - pending_smack.since > S::PendingNs) {
            LOG_INFO(Core, "VR lever: handle={:#x} struck by {}: its bar did not come back to rest "
                           "in time; strike it again",
                     pending_smack.handle, pending_smack.how);
            pending_smack = {};
        } else if (!(parked.model && parked.handle == pending_smack.handle)) {
            const auto waited = pending_smack;
            pending_smack = {};
            Pose pose{};
            std::array<u8, 0x2E0> object{};
            u64 param{};
            u32 handle{};
            s32 state{}, action{};
            L::BoneBinding binding{};
            L::Rig rig{};
            const L::Model *model = nullptr;
            if (Row(waited.row, waited.block, param, handle, state, &action) &&
                handle == waited.handle && Object(handle, pose.object, object) &&
                (pose.handle = handle, ReadPoseStorage(object, pose)) &&
                Bind(pose, binding, rig, &model, action) && model && S::Chalice(model->name))
                Strike({waited.row, waited.block, handle, action, rig, model}, waited.how, now);
            else
                LOG_INFO(Core, "VR lever: handle={:#x} struck by {}: back at rest, but no longer "
                               "usable or bound; dropped",
                         waited.handle, waited.how);
        }
    }
    if (pending_smack.row)
        channel.RequestNearbyCheck(now); // back next frame until its bar is at rest
    if (!blow && !fired && !knocked)
        return;
    // A shot's list reaches its range from the gun (the blade near the hunter within it).
    const Body::Vec3 at = fired ? shot.start : blow ? last_blow->tip : contact.point;
    const float range = (fired ? S::ShotRangeM : S::BladeReachM) + 3.0f;
    // (The list reaches 3 m past the blade's reach: it holds while the tip stays within 3 m.)
    if (chalice_ns == 0 || now - chalice_ns > S::RescanNs || chalice_range < range ||
        Body::Length(at - chalice_at) > 3.0f)
        ScanChalice(at, range, now);
    // A blow settles at the first lever that takes it; one refused (used, blocked) leaves the
    // others it met to try.
    for (size_t k = 0; blow && k < count; ++k) {
        if (!swung(samples[k].now))
            continue;
        for (size_t i = 0; i < chalice_count; ++i) {
            if (S::BladeStrikes(S::Strikeable(chalice[i].rig), samples[k].now,
                                samples[k].before) &&
                Strike(chalice[i], "a blow", now))
                return;
        }
    }
    for (size_t i = 0; knocked && i < chalice_count; ++i) {
        if (S::OwnBody(S::Strikeable(chalice[i].rig), contact.point, 1.0f, S::ContactBodyM) &&
            Strike(chalice[i], "a blow on its body", now))
            return;
    }
    if (fired) {
        size_t best = chalice_count;
        float nearest = std::numeric_limits<float>::infinity();
        for (size_t i = 0; i < chalice_count; ++i) {
            const auto hit = S::ShotStrikes(S::Strikeable(chalice[i].rig), shot);
            if (hit && *hit < nearest) {
                nearest = *hit;
                best = i;
            }
        }
        if (best == chalice_count)
            return;
        // A clear line to it: no wall, floor or door in between (the map's own collision), short
        // of the lever's own body (S::OwnBody: what the line meets that near the stem is the
        // lever, such as the door levers' wheel rim). No collision to ask: no strike.
        const float length = Body::Length(shot.dir);
        const Body::Vec3 dir = shot.dir * (1.0f / std::max(length, 1e-6f));
        const Body::Vec3 short_of = shot.start + dir * std::max(nearest - 0.15f, 0.0f);
        if (nearest > 0.2f) {
            namespace E = VR::Bloodborne;
            Body::Vec3 normal{};
            float fraction = 0.0f;
            const auto sweep = E::SweepMapSphere(shot.start, short_of, 0.02f, normal, fraction);
            const Body::Vec3 met = shot.start + (short_of - shot.start) * fraction;
            const bool own =
                sweep == E::MapSweep::Hit && S::OwnBody(S::Strikeable(chalice[best].rig), met);
            if (sweep == E::MapSweep::Unavailable || (sweep == E::MapSweep::Hit && !own)) {
                LOG_INFO(Core, "VR lever: handle={:#x} ({}) in a shot's line {:.1f} away, but {}",
                         chalice[best].handle, chalice[best].model->name, nearest,
                         sweep == E::MapSweep::Unavailable
                             ? "the map's collision is not there to ask"
                             : "something stands in between");
                return;
            }
        }
        // An enemy in the line first takes the game's bullet: never the lever behind it (live
        // enemies' hurt capsules round the line, read on this thread, the game's main loop).
        static EnemyCapsules foes; // 16 KB, the object update's thread only
        const float before_lever = std::max(nearest - 0.15f, 0.0f);
        if (before_lever > 0.2f &&
            GatherEnemyCapsules(shot.start + dir * (before_lever * 0.5f),
                                before_lever * 0.5f + 0.5f, 1.0f, foes) > 0 &&
            S::EnemyInTheWay(shot.start, shot.start + dir * before_lever, foes.capsules.data(),
                             std::min(foes.count, EnemyCapsules::Max))) {
            LOG_INFO(Core, "VR lever: handle={:#x} ({}) in a shot's line {:.1f} away, but an "
                           "enemy stands in front of it",
                     chalice[best].handle, chalice[best].model->name, nearest);
            return;
        }
        Strike(chalice[best], "a shot", now);
    }
}
} // namespace LiveLever

void Observe(const char *stage, u64 row, u64 actor, s32 allowed,
             const std::array<s32, 8> *event = nullptr) {
    std::array<u8, 0x140> action{};
    std::array<u8, 0x30> param{};
    if (!Copy(row, action.data(), action.size()) ||
        !Copy(Field<u64>(action, 0x88), param.data(), param.size()) ||
        !OperateAnimation(Field<s32>(param, 0x0C))) {
        return;
    }
    const auto handle = Field<u32>(action, 0x58);
    const auto param_id = Field<s32>(action, 0x80);
    const auto state = Field<s32>(action, 0x5C);
    if (allowed < 0 && !event) {
        // Periodic snapshots capture changes while the candidate stays selected, keeping the
        // ordinary per-frame selection path inexpensive when the probe is enabled.
        thread_local u64 last_row{};
        thread_local u32 last_handle{};
        thread_local s32 last_param{}, last_state{};
        thread_local std::chrono::steady_clock::time_point last_time{};
        const auto now = std::chrono::steady_clock::now();
        if (row == last_row && handle == last_handle && param_id == last_param &&
            state == last_state && now - last_time < std::chrono::seconds(1)) {
            return;
        }
        last_row = row;
        last_handle = handle;
        last_param = param_id;
        last_state = state;
        last_time = now;
    }
    std::array<u8, 0x2E0> object{};
    u64 object_address{};
    const bool object_ok = Object(handle, object_address, object);
    LOG_INFO(Core,
             "VR lever probe: {} row={:#x} actor={:#x} handle={:#x} param={} state={} "
             "permission={} player_anim={} param_10={} controller={:#x} kick_event={} "
             "object_ok={} object={:#x} object_208={} pos=({:.4f},{:.4f},{:.4f})",
             stage, row, actor, handle, param_id, state, allowed, Field<s32>(param, 0x0C),
             Field<s32>(param, 0x10), Field<u64>(action, 0x90), Field<s32>(action, 0x0C), object_ok,
             object_address, Field<s32>(object, 0x208), Field<float>(object, 0x24C),
             Field<float>(object, 0x25C), Field<float>(object, 0x26C));
    if (object_ok) {
        g_observe_until.store(NowMs() + 8000, std::memory_order_relaxed);
        g_observed_object.store(object_address, std::memory_order_release);
        LOG_INFO(
            Core,
            "VR lever probe: object basis=({:.4f},{:.4f},{:.4f}) "
            "({:.4f},{:.4f},{:.4f}) ({:.4f},{:.4f},{:.4f})",
            Field<float>(object, 0x240), Field<float>(object, 0x244), Field<float>(object, 0x248),
            Field<float>(object, 0x250), Field<float>(object, 0x254), Field<float>(object, 0x258),
            Field<float>(object, 0x260), Field<float>(object, 0x264), Field<float>(object, 0x268));
    }
    if (event) {
        LOG_INFO(Core, "VR lever probe: event words={:x},{:x},{:x},{:x},{:x},{:x},{:x},{:x}",
                 (*event)[0], (*event)[1], (*event)[2], (*event)[3], (*event)[4], (*event)[5],
                 (*event)[6], (*event)[7]);
    }
}

void PS4_SYSV_ABI Pose(u64 object, u64 node) noexcept {
    try {
        // Discover idle instances too: requiring a selected prompt would hide the very pose
        // updates needed to establish whether a resting lever can follow a held hand.
        // Cache per object, not per thread globally, so one rig cannot starve another.
        struct Observation {
            u64 object{};
            s64 next{};
        };
        thread_local std::array<Observation, 64> observations{};
        const auto now = NowMs();
        auto &observation = observations[(object >> 5) % observations.size()];
        if (observation.object == object && now < observation.next) {
            return;
        }
        observation = {object, now + 1000};
        u64 skeleton{}, locals{}, bones{};
        s32 local_count{}, bone_count{}, animation{};
        // A bounded callback sample distinguishes an inactive hook from unsupported rigs.
        // This runs only in the explicitly enabled diagnostic build path.
        static std::atomic<u32> samples{};
        if (samples.fetch_add(1, std::memory_order_relaxed) < 8) {
            ReadAt(node + 0x38, skeleton);
            ReadAt(node + 0x48, local_count);
            ReadAt(skeleton + 0x30, bone_count);
            LOG_INFO(Core,
                     "VR lever probe: pose callback object={:#x} node={:#x} "
                     "skeleton={:#x} locals={} bones={}",
                     object, node, skeleton, local_count, bone_count);
        }
        if (!ReadAt(node + 0x38, skeleton) || !ReadAt(node + 0x40, locals) ||
            !ReadAt(node + 0x48, local_count) || local_count != 4 ||
            !ReadAt(skeleton + 0x28, bones) || !ReadAt(skeleton + 0x30, bone_count) ||
            bone_count != 4 || !ReadAt(object + 0x208, animation)) {
            return;
        }
        std::array<std::array<float, 12>, 4> transforms{};
        if (!Copy(locals, transforms.data(), sizeof(transforms))) {
            return;
        }
        // Bind by verified names: the FLVER and Havok orders differ for the last two bones.
        constexpr std::array<const char *, 4> expected = {"o240001", "o240001_00", "o240001_01",
                                                          "o240001_02"};
        for (size_t i = 0; i < expected.size(); ++i) {
            u64 name{};
            std::array<char, 16> text{};
            if (!ReadAt(bones + i * 16, name) || !Copy(name & ~u64{1}, text.data(), text.size()) ||
                std::strncmp(text.data(), expected[i], text.size()) != 0) {
                return;
            }
        }
        const bool selected = object == g_observed_object.load(std::memory_order_acquire) &&
                              now <= g_observe_until.load(std::memory_order_relaxed);
        observation.next = now + (selected ? 100 : 5000);
        std::array<float, 12> frame{};
        if (Copy(object + 0x240, frame.data(), sizeof(frame))) {
            LOG_INFO(Core,
                     "VR lever probe: rig object={:#x} selected={} pos=({:.4f},{:.4f},{:.4f}) "
                     "basis=({:.4f},{:.4f},{:.4f}) ({:.4f},{:.4f},{:.4f}) ({:.4f},{:.4f},{:.4f})",
                     object, selected, frame[3], frame[7], frame[11], frame[0], frame[1], frame[2],
                     frame[4], frame[5], frame[6], frame[8], frame[9], frame[10]);
        }
        for (size_t i = 0; i < transforms.size(); ++i) {
            const auto &t = transforms[i];
            LOG_INFO(Core,
                     "VR lever probe: pose object={:#x} node={:#x} anim={} bone={} "
                     "t=({:.5f},{:.5f},{:.5f}) q=({:.5f},{:.5f},{:.5f},{:.5f}) "
                     "s=({:.5f},{:.5f},{:.5f})",
                     object, node, animation, expected[i], t[0], t[1], t[2], t[4], t[5], t[6], t[7],
                     t[8], t[9], t[10]);
        }
    } catch (...) {
    }
}

namespace Chest {
void ServeLead();
}

void PS4_SYSV_ABI UpdateObjects(u64 queue, u64 objects) noexcept {
    try {
        LiveLever::MotionRequest();
        LiveLever::Update(queue, objects);
        LiveLever::Unpark(queue, objects);
        // (CheckArmed takes the nearby check first: a come-back that ServeSmack asks for below
        // stays set for the next frame.)
        LiveLever::CheckArmed();
        LiveLever::ServeSmack(); // Chalice levers struck by a blow or a shot (lever_smack.h)
        LiveLever::Scan();
        LiveLever::ServiceArmed();
        Chest::ServeLead();
    } catch (...) {
    }
    if (!g_diagnostics)
        return;
    // Development probe only. After its bounded sample, do not inspect game memory.
    // Production pose work must be gated by an owned hold or its one-shot cleanup.
    static std::atomic<u32> samples{};
    if (samples.load(std::memory_order_relaxed) >= 8) {
        return;
    }
    try {
        // Validate this boundary in the actual game before enabling physical writes here.
        // An empty queue is still a tick: release/stale-command recovery must not depend
        // on the owned lever already being animated or selected by the prompt checker.
        u32 capacity{}, count{};
        u64 entries{}, indices{};
        if (!ReadAt(queue, capacity) || capacity == 0 || capacity > 65536 ||
            !ReadAt(queue + 0x10, count) || count > capacity || !ReadAt(queue + 8, entries) ||
            !ReadAt(queue + 0x18, indices) || !Hook::Plausible(reinterpret_cast<u8 *>(objects)) ||
            !Hook::Plausible(reinterpret_cast<u8 *>(entries)) ||
            !Hook::Plausible(reinterpret_cast<u8 *>(indices))) {
            return;
        }
        const auto sample = samples.fetch_add(1, std::memory_order_relaxed);
        if (sample >= 7) {
            g_update_probe_active.store(0, std::memory_order_release);
        }
        if (sample < 8) {
            LOG_INFO(Core,
                     "VR lever probe: update queue={:#x} objects={:#x} "
                     "capacity={} pending={}",
                     queue, objects, capacity, count);
        }
    } catch (...) {
    }
}

void PS4_SYSV_ABI Selected(u64 row, u64 actor, u64 block) noexcept {
    try {
        s32 action{};
        if (g_runtime_enabled && ReadAt(row + 0x80, action) && PhysicalLeverAction(action)) {
            LiveLever::Classify(row, actor, block);
            // Only a lever whose own rig binds takes the squeeze here; any other leaves it to
            // the armed lever (the scheduler hook's ServiceArmed).
            auto &verdict = VR::Lever::Channel().verdict;
            u32 handle{};
            if (!g_motion_test && verdict.bound && verdict.row == row &&
                ReadAt(row + 0x58, handle) && verdict.handle == handle)
                LiveLever::Selected(row, actor, block);
        }
        if (g_diagnostics)
            Observe("candidate", row, actor, -1);
    } catch (...) {
        // Diagnostics must never unwind into guest code.
    }
}
void PS4_SYSV_ABI ScriptPrompt(u64 object, u32 button) noexcept {
    try {
        if (g_runtime_enabled)
            LiveLever::ScriptPrompt(object, button);
    } catch (...) {
    }
}
void PS4_SYSV_ABI Permission(u64 row, u64 actor, u32 allowed) noexcept {
    try {
        Observe("permission", row, actor, allowed != 0);
    } catch (...) {
    }
}
// Chests, coffins, doors and gates in first-person VR (core/vr/chest_open.h): the main player's own
// event record for one is changed before the game reads it: no hunter animation, no walk onto it,
// the lid's or the door's own clip kept.
namespace Chest {
namespace C = VR::ChestOpen;
// The main player's handle (WorldChrMan +0x60, its +0x08); 0xFFFFFFFF when unreadable.
u32 MainPlayerHandle() {
    u64 world{}, player{};
    u32 handle{};
    if (!ReadAt(reinterpret_cast<u64>(g_base) + WorldChrManRva, world) ||
        !ReadAt(world + 0x60, player) || !Hook::Plausible(reinterpret_cast<u8 *>(player)) ||
        !ReadAt(player + 8, handle))
        return 0xFFFFFFFF;
    return handle;
}

// The door whose own clip goes on past its wait for the hunter's push (C::LeadStart): armed from
// its event, served from the object update once its new clip has started (the object's clip slot
// changed) and played its first frame. The flag lets the update skip everything while no door
// waits (read by the update's native gate too); the event and the update are both on the game's
// main thread.
struct Lead {
    u32 handle{0xFFFFFFFF}; // the door's object
    u32 slot{};             // its clip slot (+0x20C) when its event came: its new clip's differs
    s32 clip{-1};           // the event's object clip (logs)
    s32 row{};
    float start{};
    s64 armed_ns{};
    bool lever{}; // a struck Chalice lever's (ArmLeadAt), not a door's
};
Lead g_lead;
std::atomic<u8> g_lead_armed{};
// Its clip starts within a frame or two of its event; a door whose clip never did is let go.
constexpr s64 LeadWindowNs = 3'000'000'000;

void ArmLead(u32 handle, s32 row, s32 clip) {
    const float start = C::LeadStart(row, clip);
    u64 address{};
    std::array<u8, 0x2E0> object{};
    if (start <= 0.0f || handle == 0xFFFFFFFF || !Object(handle, address, object))
        return;
    g_lead = {handle, Field<u32>(object, 0x20C), clip, row, start, LiveLever::NowNs()};
    g_lead_armed.store(1, std::memory_order_release);
}

// A Chalice lever struck into action (LiveLever::Strike, from its event): its own clip waits
// for the hunter's hand on it before it moves (lever_smack.h ClipLeadS), and goes on from `start`
// as a door's does, so the blow or the shot moves it at once.
void ArmLeadAt(u32 handle, s32 row, s32 clip, float start) {
    u64 address{};
    std::array<u8, 0x2E0> object{};
    if (!(start > 0.0f) || handle == 0xFFFFFFFF || !Object(handle, address, object))
        return;
    g_lead = {handle, Field<u32>(object, 0x20C), clip, row, start, LiveLever::NowNs(), true};
    g_lead_armed.store(1, std::memory_order_release);
}

// The Havok control of the clip in the object's slot, as the game reaches it to set a clip's time
// (0x15A28A0, 0x1844060): the controller at +0x290, its slots at +8, 0x78 bytes each, picked by
// the low half of +0x20C and checked by the whole of it; a playing slot's +0x4C is not 0; the
// control at the slot's +8, the clip's time at its +0xC.
bool ClipControl(const std::array<u8, 0x2E0> &object, u64 &control) {
    const u64 controller = Field<u64>(object, 0x290);
    const u32 slot_handle = Field<u32>(object, 0x20C);
    u32 count{}, identity{}, active{};
    u64 slots{};
    if (!Hook::Plausible(reinterpret_cast<u8 *>(controller)) || !ReadAt(controller, count) ||
        (slot_handle & 0xFFFF) >= count || !ReadAt(controller + 8, slots) ||
        !Hook::Plausible(reinterpret_cast<u8 *>(slots)))
        return false;
    const u64 slot = slots + static_cast<u64>(slot_handle & 0xFFFF) * 0x78;
    return ReadAt(slot, identity) && identity == slot_handle && ReadAt(slot + 0x4C, active) &&
           active != 0 && ReadAt(slot + 8, control) &&
           Hook::Plausible(reinterpret_cast<u8 *>(control), 4);
}

// The object update (every game frame): the armed door's clip goes on to its start, once.
void ServeLead() {
    if (!g_lead_armed.load(std::memory_order_acquire))
        return;
    const Lead lead = g_lead;
    const auto drop = [&](const char *why) {
        g_lead_armed.store(0, std::memory_order_release);
        LOG_INFO(Core, "VR open: {} clip of row {} left as the game made it ({})",
                 lead.lever ? "lever" : "door", lead.row, why);
    };
    if (LiveLever::NowNs() - lead.armed_ns > LeadWindowNs)
        return drop("its clip never started");
    u64 address{}, control{};
    std::array<u8, 0x2E0> object{};
    if (!Object(lead.handle, address, object))
        return drop("its object is gone");
    if (Field<u32>(object, 0x20C) == lead.slot || Field<s32>(object, 0x208) < 0)
        return; // its own clip has not started yet
    float time{};
    if (!ClipControl(object, control) || !ReadAt(control + 0xC, time) || !std::isfinite(time) ||
        !(time > 0.0f))
        return; // not playing yet, or its first frame (and any sound at 0 s) still to come
    if (!C::MoveOn(time, lead.start))
        return drop("its clip is past its wait already");
    if (!LiveLever::Writable(control + 0xC, sizeof(float)))
        return drop("its clip's time cannot be written");
    std::memcpy(reinterpret_cast<void *>(control + 0xC), &lead.start, sizeof(float));
    g_lead_armed.store(0, std::memory_order_release);
    LOG_INFO(Core,
             "VR open: {} clip {} (event clip {}) of row {} went on from {:.2f} s to {:.2f} s "
             "(its wait for the hunter's {})",
             lead.lever ? "lever" : "door", Field<s32>(object, 0x208), lead.clip, lead.row, time,
             lead.start, lead.lever ? "hand" : "push");
}

void RewriteEvent(u64 block, u64 record, u32 remote) {
    if (remote)
        return; // another player's: the game's own
    // One read decides for every other object action: the hunter's animation the game is about
    // to play (its ObjActParam row's, as the mock showed for every kind).
    C::Record event{};
    if (!Copy(record, event.data(), sizeof(event)))
        return;
    const C::Kind kind = C::KindOf(event[C::EvHunterAnim]);
    if (kind == C::Kind::None || static_cast<u32>(event[C::EvActor]) != MainPlayerHandle())
        return; // not a chest or a door, or not the hunter's own (an NPC's): the game's own
    const VR::Settings &settings = VR::GetSettings();
    const C::Reason reason = C::Decide(settings.vr_interactions,
                                       {.vr_enabled = VR::IsEnabled(),
                                        .display_auto = VR::GetDisplayMode() == VR::DisplayMode::Auto,
                                        .immersive = VR::IsImmersive(),
                                        .first_person = VR::IsFirstPerson(),
                                        .flat = VR::CinematicFlat()});
    const bool writable =
        reason == C::Reason::Instant && LiveLever::Writable(record, sizeof(event));
    if (writable) {
        const C::Record ours = C::Rewrite(event);
        std::memcpy(reinterpret_cast<void *>(record), ours.data(), sizeof(ours));
    }
    // Its action row (bounded reads): the ObjActParam id and the object's handle.
    s32 count{}, action{};
    u64 rows{};
    u32 handle{0xFFFFFFFF};
    if (ReadAt(block + 0x98, count) && count > 0 && count <= 65536 && event[C::EvIndex] >= 0 &&
        event[C::EvIndex] < count && ReadAt(block + 0x90, rows) &&
        Hook::Plausible(reinterpret_cast<u8 *>(rows))) {
        const u64 row = rows + static_cast<u64>(event[C::EvIndex]) * 0x140;
        ReadAt(row + 0x80, action);
        ReadAt(row + 0x58, handle);
    }
    if (writable && kind == C::Kind::Door)
        ArmLead(handle, action, event[C::EvObjectClip]);
    if constexpr (Common::Log::Enabled) {
        LOG_INFO(Core,
                 "VR open: {} param {} handle {:#x} (hunter animation a000_{}): {} | event {} {} "
                 "{} {:#x} {} {} {} {}",
                 C::KindName(kind), action, handle, event[C::EvHunterAnim],
                 reason == C::Reason::Instant && !writable
                     ? "its event cannot be changed: the game's animation"
                     : C::WhyAnimated(reason),
                 event[0], event[1], event[2], static_cast<u32>(event[3]), event[4], event[5],
                 event[6], event[7]);
    }
}
} // namespace Chest

void PS4_SYSV_ABI Event(u64 block, u64 record, u32 remote) noexcept {
    try {
        LiveLever::RewriteEvent(block, record, remote);
        Chest::RewriteEvent(block, record, remote);
        if (!g_diagnostics)
            return;
        std::array<s32, 8> event{};
        s32 count{};
        u64 rows{};
        if (!Copy(record, event.data(), sizeof(event)) || !ReadAt(block + 0x98, count) ||
            count <= 0 || count > 65536 || event[1] < 0 || event[1] >= count ||
            !ReadAt(block + 0x90, rows) || !Hook::Plausible(reinterpret_cast<u8 *>(rows))) {
            return;
        }
        // Receipt does not prove the event succeeded. Remote receipt also does not imply
        // that the local permission checker ran. Retain -1 ("unknown") in both cases.
        Observe(remote ? "event_remote" : "event_local", rows + static_cast<u64>(event[1]) * 0x140,
                0, -1, &event);
    } catch (...) {
    }
}
} // namespace

void InstallLeverProbe(VAddr base, u64 size) {
    InstallSummonBell(base,size);
    InstallCoop(base, size);
    const char *enabled = std::getenv("VR_LEVER_PROBE");
    const char *physical = std::getenv("VR_LEVER_PHYSICAL_TEST");
    const char *motion = std::getenv("VR_LEVER_MOTION_TEST");
    const bool motion_test = motion && std::strcmp(motion, "1") == 0;
    // Install for ordinary VR launches, even if the live setting starts off: the
    // user can turn it on in-game. An explicit zero retains the diagnostic-only escape hatch.
    const bool runtime_enabled = motion_test || !physical || std::strcmp(physical, "0") != 0;
    const bool diagnostics = enabled && std::strcmp(enabled, "1") == 0;
    if ((!runtime_enabled && !diagnostics) || g_code || !base) {
        return;
    }
    // Copy and Writable have Windows and Linux versions (linux_game_memory.h). Linux once stopped
    // here, so physical levers never installed there and only the button worked.
#if !defined(_WIN32) && !defined(__linux__)
    LOG_WARNING(Core, "VR lever probe: safe game-memory reads need Windows or Linux");
    return;
#endif
    auto *module = reinterpret_cast<u8 *>(base);
    if (size < (motion_test ? WorldChrManRva : ObjectManRva) + sizeof(u64) ||
        std::memcmp(module + ScriptPromptRva, ScriptPromptBytes.data(), ScriptPromptBytes.size()) != 0 ||
        std::memcmp(module + SelectRva, SelectBytes.data(), SelectBytes.size()) != 0 ||
        std::memcmp(module + PermissionRva, PermissionBytes.data(), PermissionBytes.size()) != 0 ||
        std::memcmp(module + EventRva, EventBytes.data(), EventBytes.size()) != 0 ||
        std::memcmp(module + UpdateRva, UpdateBytes.data(), UpdateBytes.size()) != 0 ||
        std::memcmp(module + PoseRva, PoseBytes.data(), PoseBytes.size()) != 0 ||
        std::memcmp(module + SyncRva, SyncBytes.data(), SyncBytes.size()) != 0) {
        LOG_WARNING(Core, "VR lever probe: 1.09 signature mismatch; probe not installed");
        return;
    }
    if (runtime_enabled &&
        (size < BlockedInitRva + sizeof(u64) ||
         std::memcmp(module + AcceptRva, AcceptBytes.data(), AcceptBytes.size()) != 0 ||
         std::memcmp(module + CheckRva, CheckBytes.data(), CheckBytes.size()) != 0 ||
         std::memcmp(module + BlockedRva, BlockedBytes.data(), BlockedBytes.size()) != 0 ||
         std::memcmp(module + DirtyRva, DirtyBytes.data(), DirtyBytes.size()) != 0)) {
        LOG_WARNING(Core, "VR lever development: accept/permission/interaction/matrix-update "
                          "signature mismatch; disabled");
        return;
    }
    try {
        auto code = std::make_unique<Xbyak::CodeGenerator>(16384);
        // The gates outgrew rel8: every label jump is near (rel32), never "label is too far".
        code->setDefaultJmpNEAR(true);
        using namespace Xbyak::util;
        // Generate the same exact allowlist used by row validation and rehearsal
        // discovery. No host call or range match that could include other devices.
        const auto reject_other_action = [&](Xbyak::Label &reject) {
            Xbyak::Label supported;
            for (const auto action : PhysicalLeverActions) {
                code->cmp(dword[rax + 0x80], action);
                code->je(supported);
            }
            code->jmp(reject);
            code->L(supported);
        };
        // Both the cheap selection gate and the acquisition callback converge here.
        // 13ADCC0 uses 9D to offer next frame's prompt and 9C to accept this
        // frame's button. Clear both only while on, for a listed lever action whose exact
        // instance (this row and its object handle) the host found its rig binds for, with a
        // hand able to pull it (core/vr/lever_prompt.h). Any other selected action, a lever model
        // without a rig on a shared row, a demoted lever, or any lever while no hand can pull
        // (virtual screen, third person, untracked) keeps the game's prompt and button.
        static_assert(std::atomic<bool>::is_always_lock_free && sizeof(std::atomic<bool>) == 1);
        static_assert(std::atomic<u64>::is_always_lock_free && sizeof(std::atomic<u64>) == 8);
        auto &verdict = Lever::Channel().verdict;
        const auto verdict_at = reinterpret_cast<u64>(&verdict);
        void *selection_finish = const_cast<u8 *>(code->getCurr());
        code->mov(dword[r13 + 0xA8], eax);
        if (runtime_enabled) {
            Xbyak::Label original_prompt;
            code->lea(rsp, ptr[rsp - 128]);
            code->push(rax);
            code->push(rdx);
            code->mov(rax, reinterpret_cast<u64>(&Lever::physical_levers));
            code->cmp(byte[rax], 0);
            code->je(original_prompt);
            code->mov(rax, ptr[rbp - 0x70]);
            code->add(rax, ptr[rbp - 0x78]);
            reject_other_action(original_prompt);
            code->mov(rdx, verdict_at);
            code->cmp(qword[rdx + offsetof(Lever::PromptVerdict, row)], rax);
            code->jne(original_prompt);
            code->mov(eax, dword[rax + 0x58]);
            code->cmp(dword[rdx + offsetof(Lever::PromptVerdict, handle)], eax);
            code->jne(original_prompt);
            code->cmp(byte[rdx + offsetof(Lever::PromptVerdict, bound)], 0);
            code->je(original_prompt);
            code->mov(byte[r13 + 0x9C], 0);
            code->mov(byte[r13 + 0x9D], 0);
            code->mov(qword[r13 + 0xA0], -1);
            code->mov(dword[r13 + 0xA8], 0);
            code->L(original_prompt);
            code->pop(rdx);
            code->pop(rax);
            code->lea(rsp, ptr[rsp + 128]);
        }
        code->cmp(byte[r13 + 0x9C], 0);
        code->db(0xFF); code->db(0x25); code->dd(0);
        code->dq(base + SelectRva + SelectBytes.size());
        void *selected_callback = Hook::EmitHostCallStubWith(
            *code, reinterpret_cast<void *>(&Selected), SelectBytes.data(), 0,
            reinterpret_cast<u64>(selection_finish), [](auto &c) {
                c.mov(rdi, ptr[rbp - 0x70]);
                c.add(rdi, ptr[rbp - 0x78]);
                c.mov(rsi, r15);
                c.mov(rdx, r13);
            });
        // No per-frame host call: recognize the already-selected action's parameter, then
        // reuse the host's verdict for this row and object. The host classifies a different
        // row/object, a legacy serial change, a prompt change (prompt_serial) or a due recheck
        // (about once a second), and resolves
        // bones/permission for a grip request. Only a bound lever advances the cheap hint.
        code->align(16);
        void *selected = const_cast<u8 *>(code->getCurr());
        Xbyak::Label selection_resume, selection_call, selection_not_lever;
        code->lea(rsp, ptr[rsp - 128]);
        code->pushfq();
        code->push(rax);
        code->push(rdx);
        code->push(rcx);
        code->mov(rax, ptr[rbp - 0x70]);
        code->add(rax, ptr[rbp - 0x78]);
        reject_other_action(selection_not_lever);
        if (runtime_enabled) {
            code->mov(rdx, reinterpret_cast<u64>(&Lever::physical_levers));
            code->cmp(byte[rdx], 0);
            code->je(selection_not_lever);
            code->mov(rdx, verdict_at);
            code->cmp(qword[rdx + offsetof(Lever::PromptVerdict, row)], rax);
            code->jne(selection_call);
            code->mov(ecx, dword[rax + 0x58]);
            code->cmp(dword[rdx + offsetof(Lever::PromptVerdict, handle)], ecx);
            code->jne(selection_call);
            code->mov(rcx, reinterpret_cast<u64>(&Lever::Channel().prompt_fallback));
            code->mov(rcx, qword[rcx]);
            code->cmp(qword[rdx + offsetof(Lever::PromptVerdict, fallback)], rcx);
            code->jne(selection_call);
            // A refused pull, a hold or the XR side's readiness changed (any thread): ask.
            code->mov(rcx, reinterpret_cast<u64>(&Lever::Channel().prompt_serial));
            code->mov(rcx, qword[rcx]);
            code->cmp(qword[rdx + offsetof(Lever::PromptVerdict, serial)], rcx);
            code->jne(selection_call);
            // 1 -> 0 (due) and 0 -> wrap both ask the host, which treats either as due
            // (lever_prompt.h NeedsClassify); nothing but this gate counts it down.
            code->sub(word[rdx + offsetof(Lever::PromptVerdict, recheck)], 1);
            code->jbe(selection_call);
            code->cmp(byte[rdx + offsetof(Lever::PromptVerdict, bound)], 0);
            code->je(selection_not_lever);
            code->mov(rdx, reinterpret_cast<u64>(&Lever::Channel().selected_hint));
            code->lock();
            code->inc(qword[rdx]);
            code->mov(rdx, reinterpret_cast<u64>(&Lever::Channel().acquire));
            code->cmp(qword[rdx], 0);
            code->jne(selection_call);
        }
        code->L(selection_not_lever);
        if (diagnostics)
            code->jmp(selection_call);
        else
            code->jmp(selection_resume);
        code->L(selection_call);
        code->pop(rcx);
        code->pop(rdx);
        code->pop(rax);
        code->popfq();
        code->lea(rsp, ptr[rsp + 128]);
        code->db(0xFF); code->db(0x25); code->dd(0);
        code->dq(reinterpret_cast<u64>(selected_callback));
        code->L(selection_resume);
        code->pop(rcx);
        code->pop(rdx);
        code->pop(rax);
        code->popfq();
        code->lea(rsp, ptr[rsp + 128]);
        code->db(0xFF); code->db(0x25); code->dd(0);
        code->dq(reinterpret_cast<u64>(selection_finish));
        void *permission = Hook::EmitHostCallStubWith(
            *code, reinterpret_cast<void *>(&Permission), PermissionBytes.data(),
            PermissionBytes.size(), base + PermissionRva + PermissionBytes.size(), [](auto &c) {
                c.movzx(edx, al);
                c.mov(rdi, ptr[rbp - 0x70]);
                c.add(rdi, rbx);
                c.mov(rsi, r15);
            });
        void *event = Hook::EmitHostCallStubWith(
            *code, reinterpret_cast<void *>(&Event), EventBytes.data(), EventBytes.size(),
            base + EventRva + EventBytes.size(), [](auto &) {});
        void *update_callback = Hook::EmitHostCallStubWith(
            *code, reinterpret_cast<void *>(&UpdateObjects), UpdateBytes.data(), UpdateBytes.size(),
            base + UpdateRva + UpdateBytes.size(), [](auto &) {});
        // Inactive: one byte check, no host callback, SIMD saves or game-memory reads.
        // Preserve flags, rax and the SysV red zone on both branches.
        code->align(16);
        void *update = const_cast<u8 *>(code->getCurr());
        Xbyak::Label inactive, active;
        code->lea(rsp, ptr[rsp - 128]);
        code->pushfq();
        code->push(rax);
        code->mov(rax, reinterpret_cast<u64>(&g_update_probe_active));
        code->cmp(byte[rax], 0);
        code->jne(active);
        // A door opened without the hunter, its clip still to go on past its wait (ServeLead).
        code->mov(rax, reinterpret_cast<u64>(&Chest::g_lead_armed));
        code->cmp(byte[rax], 0);
        code->jne(active);
        if (runtime_enabled) {
            code->mov(rax, reinterpret_cast<u64>(&Lever::Channel().work));
            code->cmp(byte[rax], 0);
            code->jne(active);
            // A pending squeeze (one per grip press near the armed lever, cleared by its reply
            // or the XR side's 100 ms timeout) may be for a lever the hunter has stepped away
            // from the prompt zone of: the scheduler serves it (ServiceArmed). Near the armed
            // lever the XR side also asks twice a second whether it still is (CheckArmed).
            code->mov(rax, reinterpret_cast<u64>(&Lever::Channel().acquire));
            code->cmp(qword[rax], 0);
            code->jne(active);
            code->mov(rax, reinterpret_cast<u64>(&Lever::Channel().nearby_check));
            code->cmp(qword[rax], 0);
            code->jne(active);
            // A few times a second while no armed lever is near: the proximity scan (Scan).
            code->mov(rax, reinterpret_cast<u64>(&Lever::Channel().scan));
            code->cmp(qword[rax], 0);
            code->jne(active);
            // Once, when a parked capstan's hand pull is over for now: its bar back at rest
            // (Unpark, on the scheduler that runs it).
            code->mov(rax, reinterpret_cast<u64>(&Lever::Channel().unpark));
            code->cmp(qword[rax], 0);
            code->jne(active);
            // (A blow or a shot at a Chalice lever comes in through the nearby check above:
            // lever_smack.h Inbox::Wake. No check of its own here.)
        }
        code->jmp(inactive);
        code->L(active);
        code->pop(rax);
        code->popfq();
        code->lea(rsp, ptr[rsp + 128]);
        code->db(0xFF);
        code->db(0x25);
        code->dd(0);
        code->dq(reinterpret_cast<u64>(update_callback));
        code->L(inactive);
        code->pop(rax);
        code->popfq();
        code->lea(rsp, ptr[rsp + 128]);
        for (const auto instruction : UpdateBytes) {
            code->db(instruction);
        }
        code->db(0xFF);
        code->db(0x25);
        code->dd(0);
        code->dq(base + UpdateRva + UpdateBytes.size());
        // Relay preserves the original sync call's register effects and its following load.
        // Calling through RIP memory does not add an extra rax clobber before the original.
        code->align(16);
        void *relay = const_cast<u8 *>(code->getCurr());
        code->db(0xFF);
        code->db(0x15);
        code->dd(2); // call qword [rip+2]
        code->db(0xEB);
        code->db(8); // skip the embedded address after the call returns
        code->dq(base + SyncRva);
        code->mov(rdi, ptr[r14 + 0x2A8]);
        code->db(0xFF);
        code->db(0x25);
        code->dd(0);
        code->dq(base + PoseRva + PoseBytes.size());
        void *pose =
            Hook::EmitHostCallStubWith(*code, reinterpret_cast<void *>(&Pose), PoseBytes.data(), 7,
                                       reinterpret_cast<u64>(relay), [](auto &c) {
                                           c.mov(rdi, r14);
                                           c.mov(rsi, rbx);
                                       });
        // Inspect only the object the game has already resolved and found in range for this
        // script prompt (an EMEVD action button: a used lever's "Device is not currently
        // operable", a lift's call, a scripted lever's pull). r14 is the condition: its +0x28 the
        // ActionButtonParam row, its +0x10 bit 0 met (144E7D4 sets it when the button is pressed
        // at the shown prompt). Ordinary launches hide it on the lever a physical hold or settle
        // owns right now (a used or unrigged lever has no hand pull, so it keeps the game's prompt
        // and button), and on a scripted lever (lever_models.h `button`: no ObjActParam row, its
        // event script waits on this button) the host classifier finds a hand can pull, whose
        // completed pull answers its button once (`fire`). Its verdict (lever_prompt.h
        // ScriptVerdict) asks the host only for a new scripted object or button (its root bone
        // names it: one 8-byte compare per scripted model), a prompt change or a due recheck.
        // Motion-only rehearsal (which pulls used levers by hand) hides it on the o240001
        // skeleton, as before.
        void *script_prompt = nullptr;
        if (runtime_enabled && !motion_test) {
            using SV = Lever::ScriptVerdict;
            const auto script_at = reinterpret_cast<u64>(&Lever::Channel().script_verdict);
            Xbyak::Label original, suppress, decide, bound, answer, other, ask;
            // Back from the host classifier: its verdict for this very object and button.
            code->align(16);
            void *script_finish = const_cast<u8 *>(code->getCurr());
            code->pushfq();
            code->push(rax);
            code->push(rdx);
            code->mov(rdx, script_at);
            code->cmp(qword[rdx + offsetof(SV, object)], r12);
            code->jne(original);
            code->mov(eax, dword[r14 + 0x28]);
            code->cmp(dword[rdx + offsetof(SV, button)], eax);
            code->jne(original);
            code->jmp(decide);
            void *script_callback = Hook::EmitHostCallStubWith(
                *code, reinterpret_cast<void *>(&ScriptPrompt), ScriptPromptBytes.data(), 0,
                reinterpret_cast<u64>(script_finish), [](auto &c) {
                    c.mov(rdi, r12);
                    c.mov(esi, dword[r14 + 0x28]);
                });
            code->align(16);
            script_prompt = const_cast<u8 *>(code->getCurr());
            code->pushfq();
            code->push(rax);
            code->push(rdx);
            code->mov(rax, reinterpret_cast<u64>(&Lever::physical_levers));
            code->cmp(byte[rax], 0);
            code->je(original);
            code->test(r12, r12);
            code->jz(original);
            code->mov(rdx, script_at);
            code->cmp(qword[rdx + offsetof(SV, object)], r12);
            code->jne(other);
            code->mov(eax, dword[r14 + 0x28]);
            code->cmp(dword[rdx + offsetof(SV, button)], eax);
            code->jne(other);
            // The scripted lever the host decided, its prompt offered now (the hunter in its
            // zone): a completed pull's answer first; a hold hides it; a prompt change or a due
            // recheck asks the host (as the selection gate's countdown does).
            code->lock();
            code->inc(qword[rdx + offsetof(SV, seen)]);
            code->cmp(qword[rdx + offsetof(SV, fire)], r12);
            code->je(answer);
            code->mov(rax, reinterpret_cast<u64>(&Lever::Channel().held_object));
            code->cmp(qword[rax], r12);
            code->je(suppress);
            code->mov(rax, reinterpret_cast<u64>(&Lever::Channel().prompt_serial));
            code->mov(rax, qword[rax]);
            code->cmp(qword[rdx + offsetof(SV, serial)], rax);
            code->jne(ask);
            code->sub(word[rdx + offsetof(SV, recheck)], 1);
            code->jbe(ask);
            code->jmp(bound);
            code->L(decide);
            code->cmp(qword[rdx + offsetof(SV, fire)], r12);
            code->je(answer);
            code->L(bound);
            code->cmp(byte[rdx + offsetof(SV, bound)], 0);
            code->je(original);
            code->jmp(suppress);
            // Its button answered once, as the game's own press at the prompt (144E7D4).
            code->L(answer);
            code->mov(qword[rdx + offsetof(SV, fire)], 0);
            code->pop(rdx);
            code->pop(rax);
            code->popfq();
            code->or_(byte[r14 + 0x10], 1);
            code->db(0xFF); code->db(0x25); code->dd(0);
            code->dq(base + 0x144E7D9);
            // Any other object: the lever a hold owns (a row lever's used-lever prompt), or a
            // scripted lever's root bone, which asks the host.
            code->L(other);
            code->mov(rax, reinterpret_cast<u64>(&Lever::Channel().held_object));
            code->cmp(qword[rax], r12);
            code->je(suppress);
            code->mov(rax, ptr[r12 + 0x290]); // animation controller
            code->test(rax, rax);
            code->jz(original);
            code->mov(rax, ptr[rax + 0x20]); // pose node
            code->test(rax, rax);
            code->jz(original);
            code->mov(rax, ptr[rax + 0x38]); // skeleton
            code->test(rax, rax);
            code->jz(original);
            code->cmp(dword[rax + 0x30], 3);
            code->jb(original);
            code->cmp(dword[rax + 0x30], static_cast<u32>(Lever::MaxBones));
            code->ja(original);
            code->mov(rax, ptr[rax + 0x28]); // bones
            code->test(rax, rax);
            code->jz(original);
            code->mov(rax, ptr[rax]); // hkStringPtr root bone name
            code->and_(rax, -2);
            code->test(rax, rax);
            code->jz(original);
            for (const auto &m : Lever::Models) {
                if (!Lever::Scripted(m))
                    continue;
                u64 root{}; // its name and NUL in one qword (WellFormed: at most 7 characters)
                std::memcpy(&root, m.bones[0], Lever::NameLength(m.bones[0]) + 1);
                code->mov(rdx, root);
                code->cmp(qword[rax], rdx);
                code->je(ask);
            }
            code->L(original);
            code->pop(rdx);
            code->pop(rax);
            code->popfq();
            code->db(ScriptPromptBytes.data(), ScriptPromptBytes.size());
            code->db(0xFF); code->db(0x25); code->dd(0);
            code->dq(base + ScriptPromptRva + ScriptPromptBytes.size());
            code->L(ask);
            code->pop(rdx);
            code->pop(rax);
            code->popfq();
            code->db(0xFF); code->db(0x25); code->dd(0);
            code->dq(reinterpret_cast<u64>(script_callback));
            code->L(suppress);
            code->pop(rdx);
            code->pop(rax);
            code->popfq();
            code->db(0xFF); code->db(0x25); code->dd(0);
            code->dq(base + 0x144E7D9); // normal no-interaction epilogue
        } else if (runtime_enabled) {
            code->align(16);
            script_prompt = const_cast<u8 *>(code->getCurr());
            Xbyak::Label original, suppress;
            code->pushfq();
            code->push(rax);
            code->push(rdx);
            code->mov(rax, reinterpret_cast<u64>(&Lever::physical_levers));
            code->cmp(byte[rax], 0);
            code->je(original);
            code->test(r12, r12);
            code->jz(original);
            code->mov(rax, ptr[r12 + 0x290]); // animation controller
            code->test(rax, rax);
            code->jz(original);
            code->mov(rax, ptr[rax + 0x20]); // pose node
            code->test(rax, rax);
            code->jz(original);
            code->mov(rax, ptr[rax + 0x38]); // skeleton
            code->test(rax, rax);
            code->jz(original);
            code->cmp(dword[rax + 0x30], 4);
            code->jne(original);
            code->mov(rax, ptr[rax + 0x28]); // bones
            code->test(rax, rax);
            code->jz(original);
            code->mov(rax, ptr[rax]); // hkStringPtr root bone name
            code->and_(rax, -2);
            code->test(rax, rax);
            code->jz(original);
            code->mov(rdx, 0x003130303034326FULL); // "o240001\0"
            code->cmp(qword[rax], rdx);
            code->je(suppress);
            code->L(original);
            code->pop(rdx);
            code->pop(rax);
            code->popfq();
            code->db(ScriptPromptBytes.data(), ScriptPromptBytes.size());
            code->db(0xFF); code->db(0x25); code->dd(0);
            code->dq(base + ScriptPromptRva + ScriptPromptBytes.size());
            code->L(suppress);
            code->pop(rdx);
            code->pop(rax);
            code->popfq();
            code->db(0xFF); code->db(0x25); code->dd(0);
            code->dq(base + 0x144E7D9); // normal no-interaction epilogue
        } else {
            code->align(16);
            script_prompt = const_cast<u8 *>(code->getCurr());
            code->db(ScriptPromptBytes.data(), ScriptPromptBytes.size());
            code->db(0xFF); code->db(0x25); code->dd(0);
            code->dq(base + ScriptPromptRva + ScriptPromptBytes.size());
        }
        code->ready();
        Hook::FlushCode(const_cast<u8 *>(code->getCode()), code->getSize());
        if (!Hook::MakeWritable(module + ScriptPromptRva, ScriptPromptBytes.size()) ||
            !Hook::MakeWritable(module + SelectRva, SelectBytes.size()) ||
            !Hook::MakeWritable(module + PermissionRva, PermissionBytes.size()) ||
            !Hook::MakeWritable(module + EventRva, EventBytes.size()) ||
            !Hook::MakeWritable(module + UpdateRva, UpdateBytes.size()) ||
            !Hook::MakeWritable(module + PoseRva, PoseBytes.size())) {
            LOG_WARNING(Core, "VR lever probe: cannot patch code; probe not installed");
            return;
        }
        g_base = module;
        g_runtime_enabled = runtime_enabled;
        g_motion_test = motion_test;
        g_diagnostics = diagnostics;
        g_update_probe_active.store(diagnostics ? 1 : 0, std::memory_order_release);
        g_code = std::move(code); // Own every stub before publishing any jump.
        Hook::WriteJump(module + ScriptPromptRva, ScriptPromptBytes.size(), script_prompt);
        Hook::WriteJump(module + SelectRva, SelectBytes.size(), selected);
        if (diagnostics)
            Hook::WriteJump(module + PermissionRva, PermissionBytes.size(), permission);
        Hook::WriteJump(module + EventRva, EventBytes.size(), event);
        Hook::WriteJump(module + UpdateRva, UpdateBytes.size(), update);
        if (diagnostics)
            Hook::WriteJump(module + PoseRva, PoseBytes.size(), pose);
        if (runtime_enabled) {
            Lever::Channel().motion_test.store(motion_test, std::memory_order_relaxed);
            Lever::Channel().installed.store(true, std::memory_order_release);
            if (motion_test)
                LOG_WARNING(Core, "VR levers: MOTION ONLY: permission bypass enabled; gameplay events disabled");
            else
                LOG_INFO(Core, "VR levers: physical interaction installed; controlled by physical_levers");
        }
        if (diagnostics)
            LOG_INFO(Core, "VR lever probe: candidate, permission and event diagnostics installed");
    } catch (const Xbyak::Error &error) {
        LOG_ERROR(Core, "VR lever probe: code generation failed ({})", error.what());
    }
}
} // namespace VR::Bloodborne
