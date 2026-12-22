// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <xbyak/xbyak.h>

#include "common/logging/log.h"
#include "common/singleton.h"
#include "core/file_sys/fs.h"
#include "core/vr/amygdalan_hook.h"
#include "core/vr/beast_claw_movement.h"
#include "core/vr/burial_dash.h"
#include "core/vr/bloodborne_coop.h"
#include "core/vr/bloodborne_facing.h"
#include "core/vr/bloodborne_melee.h"
#include "core/vr/bloodborne_motion.h"
#include "core/vr/bloodborne_push.h"
#include "core/vr/bloodborne_ragdoll.h"
#include "core/vr/bloodborne_transform.h"
#include "core/vr/dodge_steer.h"
#include "core/vr/hook_util.h"
#include "core/vr/push_policy.h"
#include "core/vr/ragdoll_kill.h"
#include "core/vr/rifle_spear.h"
#include "core/vr/saif_haste.h"
#include "core/vr/sever_model.h"
#include "core/vr/shield_bash.h"
#include "core/vr/vr_session.h"

namespace VR::Bloodborne {

namespace {

using Hook::Plausible;
using Hook::Read;
namespace P = VR::Push;
namespace R = VR::Ragdoll;
namespace S = VR::Sever;

// The ChrCtrl update, after `call [rax+0xC0]` (the frame's root-motion delta into ChrCtrl +0x150):
//   0x151463c: call qword [rax+0xC0]
//   0x1514642: vmovaps xmm6, [r13+0x150]     <- the site (15 bytes, no rip-relative)
//   0x151464b: vdpps xmm1, xmm6, xmm6, 0x7F
//   0x1514651: ...                           <- back
constexpr u64 CheckRva = 0x151463C;
constexpr std::array<u8, 21> CheckSig = {
    0xFF, 0x90, 0xC0, 0x00, 0x00, 0x00,                   // call qword [rax+0xC0]
    0xC4, 0xC1, 0x78, 0x28, 0xB5, 0x50, 0x01, 0x00, 0x00, // vmovaps xmm6, [r13+0x150]
    0xC4, 0xE3, 0x49, 0x40, 0xCE, 0x7F,                   // vdpps xmm1, xmm6, xmm6, 0x7F
};
constexpr u64 SiteRva = 0x1514642;
constexpr size_t SiteLen = 15;
constexpr u32 OffsetCtrlOwner = 0x08;
constexpr u32 OffsetCtrlWorld = 0x90; // three float4 rows {R row i, t_i}
constexpr u32 OffsetCtrlDelta = 0x150; // float4: the frame's movement (m)
constexpr u32 OffsetChrId = 0x74;      // s32 (2000 = c2000)
constexpr u32 OffsetHandle = 0x08;
constexpr u32 OffsetNpcParam = 0x70;   // s32: its NpcParam row
constexpr u32 OffsetChrCtrl = 0x58;
// The damage result of a hit (the final-damage detour's rcx; as core/vr/bloodborne_ragdoll.cpp).
constexpr u32 ResDamageLevel = 0x1C; // s32: the row's dmgLevel (the hit reaction)
constexpr u32 ResKnockback = 0x54;   // f32: its knockbackDist (m)
constexpr u32 ResBehaviorId = 0x38;
constexpr u32 ResAtkParam = 0x3C;
constexpr u32 ResHand = 0x44;
constexpr u32 ResCategory = 0x13E;
constexpr u32 ResBullet = 0x14C;
constexpr u32 ResHitPosition = 0x180;
constexpr u32 OffsetChrModules = 0x3B0;
constexpr u32 OffsetTimeActModule = 0x18;
constexpr u32 OffsetDataModule = 0x20;
constexpr u32 OffsetPhysicsModule = 0x68;
constexpr u32 OffsetPhysicsYaw = 0x1D4;
constexpr u32 OffsetHp = 0xF8;
constexpr u32 OffsetStamina = 0x134;
constexpr u32 OffsetTimeActRing = 0x20;
constexpr u32 OffsetTimeActWrite = 0xC0;
// WorldChrMan (the test's walk; as core/vr/bloodborne_sever.cpp).
constexpr u64 WorldChrManRva = 0x553E878;
constexpr u32 OffsetMgrBlocks = 0x08;
constexpr u32 OffsetBlocksCount = 0x18;
constexpr u32 OffsetMgrChrSets = 0x850;
constexpr u32 OffsetSetEntries = 0x08;
constexpr u32 ChrEntrySize = 0x38;
constexpr s32 MaxBlocks = 64;
constexpr s32 MaxSetCount = 4096;

struct Slot {
    const u8* chr{nullptr};
    float dx{0.0f}, dz{0.0f};
    float metres{0.0f}, seconds{0.0f};
    s64 start_ns{0}; // the order (the hit)
    s64 push_ns{0};  // the push begins (a yielding one: once decided)
    bool decided{false};
    bool yields{false}; // core/vr/push_policy.h YieldOf decides it from what the character does
    float sideways_dx{0.0f}, sideways_dz{0.0f}, sideways_metres{0.0f};
    float away_x{0.0f}, away_z{0.0f}; // unit, or none
    bool seen{false};                 // its first update since the order: `from` is set
    s32 updates{0};                   // its updates since the order
    std::array<float, 3> from{};      // where it was then
    float mx{0.0f}, mz{0.0f}; // the direction first asked for (the log's "moved along")
    float done{0.0f};         // applied so far (m)
    s32 frames{0};
    s32 anim_from{0};
};

u8* g_base = nullptr;
bool g_installed = false;
std::unique_ptr<Xbyak::CodeGenerator> g_code;
std::array<u8, SiteLen> g_original{};
std::atomic<u8> g_active{0}; // the stub's flag: a push runs
static_assert(sizeof(g_active) == 1);
std::mutex g_mutex;
std::array<Slot, 8> g_slots{};
// The stub's second slot holds the hunter for dodge steering or Beast Claw strides.
// PushUpdate arms it for the relevant clips only.
std::atomic<u64> g_steer_chr{0};
// When PushUpdate last armed it: a slot left over (the hunter unloaded, his memory reused by an
// NPC hunter, who plays the same quicksteps) is never followed.
std::atomic<s64> g_steer_arm_ns{0};
// Only the exact pull verified by the player update may replace a stride.
std::atomic<s64> g_burial_arm_ns{0};
// The Saif's haste (StartSaifHaste): its end (steady clock ns; 0 none). While it runs PushUpdate
// arms the steer's slot for the hunter, so the stub hands his steps to OnMoveDelta.
std::atomic<s64> g_haste_until{0};
// (Logs) this haste's steps: how many were stretched, the metres walked and the metres added.
struct HasteTally {
    u32 steps{0};
    float walked{0.0f}, added{0.0f};
};
// (Written by the stub's slow path and PushUpdate, which may run on different threads; only while
// a haste runs and after it ends: a log, nothing reads it to decide.)
HasteTally g_haste_tally{};
struct SteerInput {
    float x{0.0f}, y{0.0f};
    float max_deg{0.0f}, rate_deg_s{0.0f};
    s64 ns{0};
};
std::mutex g_steer_mutex;
SteerInput g_steer_in{};
std::atomic<bool> g_steer_on{false};
int g_steer_log = 1; // VR_DODGE_STEER_LOG (logs builds: every steered dodge once; 2 every frame; 0 off)
constexpr s64 SteerFreshNs = 150'000'000;
constexpr float SteerPushed = 0.35f; // the stick past this counts as pointing
// How the ChrCtrl's own frame turns right (DodgeSteer::Turn) [MOCK 2026-12-20].
constexpr float SteerRightSign = 1.0f;
bool g_trace = false;
bool g_hit_push = true; // VR_HIT_PUSH=0 (tests): the hits' pushes decided and logged, not made
bool g_strong = P::StrongHitsPush; // the stake's and the hammer's pushes (VR_HIT_PUSH_STRONG=0/1)
// VR_HIT_PUSH_TEST (tests; every enemy the mock can fetch is staggered and thrown back by these
// blows): "shrug" takes the hit reaction and the knock-back out of a pushing hit's damage record,
// so the enemy shrugs the blow off as one with its poise up does; "inplace" makes the reaction
// the smallest flinch (damage level 8, no knock-back: a strong reaction's throw is in its own
// animation, the record's knock-back alone changes nothing), so it flinches where it stands as a
// big one does.
int g_test_reaction = 0; // 1 shrug, 2 inplace
constexpr float TraceTailS = 1.5f; // VR_PUSH_TRACE: a slot is traced this long

// NpcParam's hit capsules by row id (the game's gameparam; core/vr/sever_model.h LoadNpcSizes):
// read once by a worker, then never changed nor freed.
using SizeTable = std::unordered_map<std::int32_t, S::NpcSize>;
std::atomic<const SizeTable*> g_sizes{nullptr};
std::atomic<bool> g_sizes_started{false};

void LoadSizes() {
    try {
        auto table = std::make_unique<SizeTable>();
        const char* const path = "/app0/dvdroot_ps4/param/gameparam/gameparam.parambnd.dcx";
        auto* const mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
        const std::optional<std::vector<u8>> file = mnt->ReadFile(path);
        const S::ModelError e = file ? S::LoadNpcSizes(*file, *table) : S::ModelError::Read;
        if (e != S::ModelError::None) {
            LOG_WARNING(Core, "VR push: the enemies' sizes not read ({}): every enemy takes a "
                              "half push",
                        S::ModelErrorName(e));
            return;
        }
        LOG_INFO(Core, "VR push: the enemies' sizes read ({} rows)", table->size());
        g_sizes.store(table.release(), std::memory_order_release);
    } catch (const std::exception& error) {
        LOG_WARNING(Core, "VR push: the enemies' sizes not read ({})", error.what());
    }
}

// How much of a push this character takes for its size (push_policy.h SizeShare), with the
// capsule it was judged by (0 / 0: not known).
float SizeShareOf(const u8* chr, S::NpcSize& size) {
    size = {};
    const SizeTable* const table = g_sizes.load(std::memory_order_acquire);
    if (table == nullptr) {
        return P::UnknownShare;
    }
    const auto it = table->find(Read<s32>(chr + OffsetNpcParam));
    if (it == table->end()) {
        return P::UnknownShare;
    }
    size = it->second;
    return P::SizeShare(size.radius, size.height);
}

} // namespace

float PushSizeOf(const u8* chr, float& radius) {
    S::NpcSize size{};
    const float share = chr != nullptr ? SizeShareOf(chr, size) : P::UnknownShare;
    radius = std::isfinite(size.radius) && size.radius > 0.0f ? size.radius : 0.0f;
    return share;
}

namespace {

s64 NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

u8* Module(const u8* chr, u32 offset) {
    u8* const bag = Read<u8*>(chr + OffsetChrModules);
    return Plausible(bag) ? Read<u8*>(bag + offset) : nullptr;
}

std::array<float, 3> CtrlPos(const u8* ctrl) {
    return {Read<float>(ctrl + OffsetCtrlWorld + 0x0C), Read<float>(ctrl + OffsetCtrlWorld + 0x1C),
            Read<float>(ctrl + OffsetCtrlWorld + 0x2C)};
}

s32 AnimOf(const u8* chr, bool require_valid_index = false) {
    const u8* const timeact = Module(chr, OffsetTimeActModule);
    if (!Plausible(timeact)) {
        return -1;
    }
    const s32 write = Read<s32>(timeact + OffsetTimeActWrite);
    if (require_valid_index && (write < 0 || write >= 10)) return -1;
    const u32 at = static_cast<u32>(((write % 10) + 9) % 10);
    return Read<s32>(timeact + OffsetTimeActRing + 16 * at);
}

s32 HpOf(const u8* chr) {
    const u8* const data = Module(chr, OffsetDataModule);
    return Plausible(data) ? Read<s32>(data + OffsetHp) : -1;
}

// Fast at first, settling: a shove.
float EaseOut(float t) {
    const float u = 1.0f - std::clamp(t, 0.0f, 1.0f);
    return 1.0f - u * u;
}

void RecountLocked() {
    u8 n = 0;
    for (const Slot& s : g_slots) {
        n += s.chr != nullptr ? 1 : 0;
    }
    g_active.store(n, std::memory_order_release);
}

// End only this character's push when a hold, death or another physics response takes over.
void EndPushOf(const u8* chr) {
    std::scoped_lock lock{g_mutex};
    for (Slot& s : g_slots) {
        if (s.chr == chr) {
            LOG_INFO(Core, "VR push: c{} ends its push ({:.2f} of {:.2f} m made)",
                     Read<s32>(chr + OffsetChrId), s.done, s.metres);
            s = {};
            RecountLocked();
            return;
        }
    }
}

// Game thread, from the existing dodge steer stub for the armed hunter only. The clip
// can change between the player update and the controller consuming its movement.
void AdjustHunterStep(const u8* chr, u8* ctrl, s64 now) {
    namespace DS = VR::DodgeSteer;
    struct State {
        DS::Steer steer{};
        s32 anim{-1};
        float clip{0.0f};
        s64 last_ns{0};
        s32 frames{0}, bent_frames{0};
        float sx{0.0f}, sz{0.0f}; // the game's own steps summed (ChrCtrl's frame): its travel
        float travel{0.0f}; // metres this dodge (the log's)
        float stick_deg{0.0f};
        bool pushed{false};
    };
    static State st{};
    static s32 logged = 0;
    const s32 anim = AnimOf(chr, true);
    float clip = 0.0f;
    const bool steerable = DS::ClipAngle(anim, clip);
    if (st.anim != -1 && (anim != st.anim || !steerable || now - st.last_ns > SteerFreshNs)) {
        if constexpr (Common::Log::Enabled) {
            if (g_steer_log > 0 || (std::abs(st.steer.off) > 0.5f && logged < 5)) {
                ++logged;
                LOG_INFO(Core,
                         "VR dodge steer: a{} (it travels {:.0f} deg) bent {:.1f} deg, {} of {} "
                         "frames, {:.2f} m; the stick last {:.0f} deg{}",
                         st.anim, st.clip, st.steer.off, st.bent_frames, st.frames, st.travel,
                         st.stick_deg, st.pushed ? "" : " (let go)");
            }
        }
        st = {};
    }
    if (!steerable) {
        // Finish the preceding dodge above, even if the next step is a claw stride.
        if (!VR::BeastClaw::WalkingOrRunning(anim) || !TransformedBeastClaw(chr)) return;
        float x = Read<float>(ctrl + OffsetCtrlDelta);
        float z = Read<float>(ctrl + OffsetCtrlDelta + 2 * sizeof(float));
        if (VR::BeastClaw::BoostStride(anim, x, z)) {
            std::memcpy(ctrl + OffsetCtrlDelta, &x, sizeof(x));
            std::memcpy(ctrl + OffsetCtrlDelta + 2 * sizeof(float), &z, sizeof(z));
        }
        return;
    }
    float dt = 0.0f;
    if (st.anim == -1) {
        st.anim = anim;
        st.clip = clip;
    } else {
        dt = std::clamp(static_cast<float>(now - st.last_ns) * 1e-9f, 0.0f, 0.1f);
    }
    st.last_ns = now;
    ++st.frames;
    float dx = Read<float>(ctrl + OffsetCtrlDelta);
    float dz = Read<float>(ctrl + OffsetCtrlDelta + 2 * sizeof(float));
    if (!std::isfinite(dx) || !std::isfinite(dz)) {
        return;
    }
    st.travel += std::hypot(dx, dz);
    st.sx += dx;
    st.sz += dz;
    clip = DS::TravelDeg(st.sx, st.sz, clip);
    st.clip = clip;
    SteerInput in;
    {
        std::scoped_lock lock{g_steer_mutex};
        in = g_steer_in;
    }
    const FacingReading fr = LatestFacing();
    float yaw = 0.0f;
    if (now - in.ns > SteerFreshNs || !(in.max_deg > 0.0f) || !fr.valid ||
        now - fr.steady_ns > SteerFreshNs || !PhysicsYawNow(yaw)) {
        return; // no first-person VR view or no fresh stick: the game's step
    }
    const bool pushed = std::hypot(in.x, in.y) > SteerPushed;
    const float stick_deg =
        pushed ? DS::Wrap180((fr.stick_yaw + std::atan2(in.x, in.y) - yaw) * 57.2957795f) : 0.0f;
    const float off = st.steer.Step(pushed, stick_deg, clip, in.max_deg, in.rate_deg_s, dt);
    st.pushed = pushed;
    if (pushed) {
        st.stick_deg = stick_deg;
    }
    if constexpr (Common::Log::Enabled) {
        if (g_steer_log > 1) {
            LOG_INFO(Core,
                     "VR dodge steer: a{} frame {} dt {:.4f}: step ({:.4f}, {:.4f}) at {:.0f} deg "
                     "in its frame; stick {:.0f} deg of him{}; bend {:.2f}; at ({:.3f}, {:.3f}) "
                     "yaw {:.1f}",
                     anim, st.frames, dt, dx, dz, std::atan2(dx, dz) * 57.2957795f, stick_deg,
                     pushed ? "" : " (let go)", off, CtrlPos(ctrl)[0], CtrlPos(ctrl)[2],
                     yaw * 57.2957795f);
        }
    }
    if (std::abs(off) > 0.01f) {
        DS::Turn(dx, dz, off, SteerRightSign);
        std::memcpy(ctrl + OffsetCtrlDelta, &dx, sizeof(dx));
        std::memcpy(ctrl + OffsetCtrlDelta + 2 * sizeof(float), &dz, sizeof(dz));
        ++st.bent_frames;
    }
}

// The Saif's haste on the hunter's own step of the frame (core/vr/saif_haste.h): his walk and run
// go Scale times as far while it runs. Game thread, from the stub for the armed character only.
void HasteOwnStep(const u8* chr, u8* ctrl) {
    const s64 until = g_haste_until.load(std::memory_order_relaxed);
    if (until == 0) {
        return;
    }
    const float scale = VR::SaifHaste::StepScale(until, NowNs(), AnimOf(chr, true));
    if (scale == 1.0f) {
        return;
    }
    float dx = Read<float>(ctrl + OffsetCtrlDelta);
    float dz = Read<float>(ctrl + OffsetCtrlDelta + 2 * sizeof(float));
    if (!std::isfinite(dx) || !std::isfinite(dz)) {
        return;
    }
    const float step = std::hypot(dx, dz);
    ++g_haste_tally.steps;
    g_haste_tally.walked += step * scale;
    g_haste_tally.added += step * (scale - 1.0f);
    dx *= scale;
    dz *= scale;
    std::memcpy(ctrl + OffsetCtrlDelta, &dx, sizeof(dx));
    std::memcpy(ctrl + OffsetCtrlDelta + 2 * sizeof(float), &dz, sizeof(dz));
}

// Pre-collision, like a stride. No Circle input, native roll, stamina or combat state.
bool BurialStep(const u8* chr, u8* ctrl, s64 now) {
    namespace BD = VR::BurialDash;
    const auto start = BD::dash.Start();
    if (!start || g_burial_arm_ns.load(std::memory_order_acquire) != start) return false;
    const auto* physics = Module(chr, OffsetPhysicsModule);
    if (!Plausible(physics) || !BD::Grounded(AnimOf(chr, true)) ||
        !TransformedBurialBlade(chr) || HpOf(chr) <= 0) {
        BD::dash.Cancel(start);
        return false;
    }
    float x = Read<float>(ctrl + OffsetCtrlDelta);
    float z = Read<float>(ctrl + OffsetCtrlDelta + 2 * sizeof(float));
    if (!BD::dash.Step(start, now, Read<float>(physics + OffsetPhysicsYaw), x, z)) return false;
    std::memcpy(ctrl + OffsetCtrlDelta, &x, sizeof(x));
    std::memcpy(ctrl + OffsetCtrlDelta + 2 * sizeof(float), &z, sizeof(z));
    return true;
}

// The stub's slow path: this ChrCtrl's delta for the frame is in +0x150.
void PS4_SYSV_ABI OnMoveDelta(u8* ctrl) {
    if (!Plausible(ctrl)) {
        return;
    }
    u8* const chr = Read<u8*>(ctrl + OffsetCtrlOwner);
    if (chr == nullptr) {
        return;
    }
    if (reinterpret_cast<u64>(chr) == g_steer_chr.load(std::memory_order_acquire)) {
        const s64 now = NowNs();
        if (now - g_steer_arm_ns.load(std::memory_order_relaxed) <= SteerFreshNs) {
            if (!BurialStep(chr, ctrl, now)) {
                AdjustHunterStep(chr, ctrl, now);
                HasteOwnStep(chr, ctrl);
            }
        } else {
            g_steer_chr.store(0, std::memory_order_release);
        }
        if (g_active.load(std::memory_order_acquire) == 0) {
            return;
        }
    }
    // Keep gravity, turning and the enemy's animation clock. Only its planar step is held: none,
    // or (a Rifle Spear pin) toward where the spear's point keeps its wound.
    if (ArmHoldsStandingMovement(chr, ctrl)) {
        if (g_active.load(std::memory_order_acquire) != 0) EndPushOf(chr);
        float dx = 0.f, dz = 0.f;
        if (StandingFollow follow{}; ArmStandingFollow(chr, follow)) {
            const auto pos = CtrlPos(ctrl);
            float wx = 0.f, wz = 0.f;
            VR::RifleSpear::FollowStep(follow.x - pos[0], follow.z - pos[2], follow.scale, wx, wz);
            // The delta is in the character's own frame (below: the push's): the world step
            // turned into it. Written as the world's until 2026-12-07: the pinned enemy stepped
            // off at its facing's angle to where it was sent, the gap grew and it circled away at
            // 8 cm an update ("they jerk around", "jumped around"; 1.7 m in 0.3 s in the mock on
            // c2630 placed at yaw 45). An enemy caught with no gap to close never stepped, which
            // is why some holds, and big enemies', were steady.
            if (const u8* const physics = Module(chr, OffsetPhysicsModule); Plausible(physics)) {
                const float yaw = Read<float>(physics + OffsetPhysicsYaw);
                const float cy = std::cos(yaw), sy = std::sin(yaw);
                dx = wx * cy - wz * sy;
                dz = wx * sy + wz * cy;
            }
            // (Logs, 2026-12-07: pinned enemies "jumped around" in the headset, 1.5 m off in half
            // a second with the hold on: its own step, the step given, where it is, each update.)
            if constexpr (Common::Log::Enabled) {
              if (g_trace) // (VR_PUSH_TRACE: a line an update is work of its own)
                LOG_INFO(Core, "VR push hold: c{} own step ({:.3f}, {:.3f}) -> ({:.3f}, {:.3f}); at "
                               "({:.2f}, {:.2f}, {:.2f}), {:.2f} m from its place, a{}",
                         Read<s32>(chr + OffsetChrId), Read<float>(ctrl + OffsetCtrlDelta),
                         Read<float>(ctrl + OffsetCtrlDelta + 2 * sizeof(float)), dx, dz, pos[0],
                         pos[1], pos[2], std::hypot(follow.x - pos[0], follow.z - pos[2]),
                         AnimOf(chr));
            }
        }
        std::memcpy(ctrl + OffsetCtrlDelta, &dx, sizeof(dx));
        std::memcpy(ctrl + OffsetCtrlDelta + 2 * sizeof(float), &dz, sizeof(dz));
        return;
    }
    const s64 now = NowNs();
    std::scoped_lock lock{g_mutex};
    for (Slot& s : g_slots) {
        if (s.chr != chr) {
            continue;
        }
        const u8* const physics = Module(chr, OffsetPhysicsModule);
        if (!Plausible(physics)) {
            break;
        }
        const auto pos = CtrlPos(ctrl);
        if (!s.seen) {
            s.seen = true;
            s.from = pos;
            if constexpr (Common::Log::Enabled) {
                s.anim_from = AnimOf(chr); // (the log's)
            }
        }
        if (s.updates < 1000) {
            ++s.updates;
        }
        if (!s.decided && !s.yields) {
            s.decided = true;
            s.push_ns = s.start_ns;
        } else if (!s.decided) {
            // What the character does after the hit decides the push (push_policy.h YieldOf).
            const float since = static_cast<float>(now - s.start_ns) * 1e-9f;
            const float moved =
                (pos[0] - s.from[0]) * s.away_x + (pos[2] - s.from[2]) * s.away_z;
            const s32 anim = AnimOf(chr);
            const P::Yield yield = P::YieldOf(since, s.updates, P::ReactionClip(anim), moved);
            if (yield != P::Yield::Wait) {
                s.decided = true;
                s.push_ns = now;
                const float ordered = s.metres;
                if (yield == P::Yield::Sideways) {
                    s.dx = s.sideways_dx;
                    s.dz = s.sideways_dz;
                    s.metres = s.sideways_metres;
                } else if (yield == P::Yield::Rest) {
                    s.metres = P::RestMetres(s.metres, moved);
                }
                if (!(s.metres > 0.0f)) {
                    s.metres = 0.0f;
                    s.seconds = 0.0f; // nothing left: the slot ends now
                }
                LOG_INFO(Core, "VR push: c{} {} {:.2f} s and {} updates after the hit (clip {}, "
                               "moved {:.2f} m away by the game): of the {:.2f} m push {:.2f} m {}",
                         Read<s32>(chr + OffsetChrId),
                         yield == P::Yield::Whole      ? "shrugged the hit off"
                         : yield == P::Yield::Sideways ? "is thrown back by the hit itself"
                                                       : "flinched where it stood",
                         since, s.updates, anim, moved, ordered, s.metres,
                         yield == P::Yield::Sideways ? "sideways is left" : "is made");
            }
        }
        float t = 0.0f, step = 0.0f;
        if (s.decided) {
            t = s.seconds > 0.0f
                    ? std::clamp(static_cast<float>(now - s.push_ns) * 1e-9f / s.seconds, 0.0f,
                                 1.0f)
                    : 1.0f;
            const float target = s.metres * EaseOut(t);
            step = target - s.done;
            s.done = target;
        }
        // The delta is in the character's own frame (measured 2026-11-29 on c2710: local -Z is
        // its facing; world = lx * (cos yaw, -sin yaw) + lz * (sin yaw, cos yaw), the yaw its
        // physics module's): the world push turned into it.
        const float yaw = Read<float>(physics + OffsetPhysicsYaw);
        std::array<float, 4> d{};
        std::memcpy(d.data(), ctrl + OffsetCtrlDelta, sizeof(d));
        [[maybe_unused]] const std::array<float, 4> own = d; // (the trace's)
        if (step != 0.0f) {
            const float cy = std::cos(yaw), sy = std::sin(yaw);
            const float wx = s.dx * step, wz = s.dz * step;
            d[0] += wx * cy - wz * sy;
            d[2] += wx * sy + wz * cy;
            std::memcpy(ctrl + OffsetCtrlDelta, d.data(), sizeof(d));
        }
        // (Tests, VR_PUSH_TRACE: the slot lives on TraceTailS after its start, moving nothing more,
        // so the trace also shows where the game's own reaction takes the character.)
        const bool tail = g_trace && now - s.start_ns < static_cast<s64>(TraceTailS * 1e9f);
        const bool over = s.decided && t >= 1.0f && !tail;
        if constexpr (Common::Log::Enabled) {
            ++s.frames;
            if (g_trace) {
                LOG_INFO(Core,
                         "VR push: TEST f{} t {:.2f} step {:.4f} own ({:.4f}, {:.4f}, {:.4f}) pos "
                         "({:.3f}, {:.3f}, {:.3f}) yaw {:.3f} anim {} hp {}",
                         s.frames, t, step, own[0], own[1], own[2], pos[0], pos[1], pos[2], yaw,
                         AnimOf(chr), HpOf(chr));
            }
            if (over) {
                const float moved = (pos[0] - s.from[0]) * s.mx + (pos[2] - s.from[2]) * s.mz;
                const float across = (pos[0] - s.from[0]) * s.mz - (pos[2] - s.from[2]) * s.mx;
                LOG_INFO(Core,
                         "VR push: c{} moved {:.2f} m along the push first asked for and {:.2f} m "
                         "across it (pushed {:.2f} m; before its last frame) in {} frames, clip {} "
                         "-> {}",
                         Read<s32>(chr + OffsetChrId), moved, across, s.done, s.frames,
                         s.anim_from, AnimOf(chr));
            }
        }
        if (over) {
            s = {};
            RecountLocked();
        }
        break;
    }
}

float EnvF(const char* name, float fallback) {
    const char* const v = std::getenv(name);
    return v != nullptr ? static_cast<float>(std::atof(v)) : fallback;
}

// TEST: the nearest live character within `range` of the hunter.
const u8* NearestChr(const u8* player, std::array<float, 3> me, float range, s32 only_chr,
                     std::array<float, 3>& at) {
    const u8* const mgr = Read<const u8*>(g_base + WorldChrManRva);
    const u8* const blocks = Plausible(mgr) ? Read<const u8*>(mgr + OffsetMgrBlocks) : nullptr;
    if (!Plausible(blocks)) {
        return nullptr;
    }
    const u8* best = nullptr;
    float best_d2 = range * range;
    const s32 nblocks = std::clamp(Read<s32>(blocks + OffsetBlocksCount) + 2, 0, MaxBlocks);
    for (s32 b = 0; b < nblocks; ++b) {
        const u8* const set = Read<const u8*>(mgr + OffsetMgrChrSets + 8 * static_cast<u32>(b));
        if (!Plausible(set)) {
            continue;
        }
        const s32 count = std::clamp(Read<s32>(set), 0, MaxSetCount);
        const u8* const entries = Read<const u8*>(set + OffsetSetEntries);
        if (!Plausible(entries)) {
            continue;
        }
        for (s32 i = 0; i < count; ++i) {
            const u8* const chr = Read<const u8*>(entries + ChrEntrySize * static_cast<u32>(i));
            if (!Plausible(chr) || chr == player) {
                continue;
            }
            const s32 id = Read<s32>(chr + OffsetChrId);
            if (id <= 0 || (only_chr > 0 && id != only_chr) || HpOf(chr) <= 0) {
                continue;
            }
            const u8* const ctrl = Read<const u8*>(chr + 0x58);
            if (!Plausible(ctrl) || Read<const u8*>(ctrl + OffsetCtrlOwner) != chr) {
                continue;
            }
            const auto p = CtrlPos(ctrl);
            const float d2 = (p[0] - me[0]) * (p[0] - me[0]) + (p[1] - me[1]) * (p[1] - me[1]) +
                             (p[2] - me[2]) * (p[2] - me[2]);
            if (std::isfinite(d2) && d2 < best_d2) {
                best = chr;
                best_d2 = d2;
                at = p;
            }
        }
    }
    return best;
}

} // Anonymous namespace

bool PushChr(const u8* chr, float dir_x, float dir_z, float metres, float seconds) {
    PushOrder order{};
    order.dir_x = dir_x;
    order.dir_z = dir_z;
    order.metres = metres;
    order.seconds = seconds;
    return PushChr(chr, order);
}

bool PushChr(const u8* chr, const PushOrder& order) {
    if (!g_installed || chr == nullptr) {
        return false;
    }
    const float len = std::hypot(order.dir_x, order.dir_z);
    if (!(len > 1e-4f) || !std::isfinite(order.metres) || !std::isfinite(order.seconds)) {
        return false;
    }
    // (The sideways push and "away": unit directions, or none.)
    const float side_len = std::hypot(order.sideways_x, order.sideways_z);
    const bool side_ok = std::isfinite(side_len) && side_len > 1e-4f &&
                         std::isfinite(order.sideways_metres) && order.sideways_metres > 0.0f;
    const float away_len = std::hypot(order.away_x, order.away_z);
    const bool away_ok = std::isfinite(away_len) && away_len > 1e-4f;
    std::scoped_lock lock{g_mutex};
    Slot* take = nullptr;
    for (Slot& s : g_slots) {
        if (s.chr == chr) {
            take = &s;
            break;
        }
        if (s.chr == nullptr && take == nullptr) {
            take = &s;
        }
    }
    if (take == nullptr) {
        return false;
    }
    *take = {};
    take->chr = chr;
    take->dx = order.dir_x / len;
    take->dz = order.dir_z / len;
    take->mx = take->dx;
    take->mz = take->dz;
    take->metres = order.metres;
    take->seconds = std::max(order.seconds, 0.0f);
    take->start_ns = NowNs();
    take->yields = order.yields;
    if (side_ok) {
        take->sideways_dx = order.sideways_x / side_len;
        take->sideways_dz = order.sideways_z / side_len;
        take->sideways_metres = order.sideways_metres;
    }
    if (away_ok) {
        take->away_x = order.away_x / away_len;
        take->away_z = order.away_z / away_len;
    }
    RecountLocked();
    return true;
}

void ArcadeKnockback(u8* res, u8* player, u8* target) {
    const float scale = Assists::live.PushScale();
    // Never another hunter's (HitPush: the same class as our own).
    if (scale == 1.0f || res == nullptr || !Plausible(player) || !Plausible(target) ||
        target == player || Read<u8*>(target) == Read<u8*>(player)) {
        return;
    }
    const float knock = Read<float>(res + ResKnockback);
    if (const float further = P::KnockbackAt(knock, scale); further != knock) {
        std::memcpy(res + ResKnockback, &further, sizeof(further));
        LOG_INFO(Core, "VR push: Arcade mode: knock-back {:.2f} -> {:.2f} m", knock, further);
    }
}

void HitPush(u8* res, u8* player, u8* target, float damage) {
    if (!g_installed || res == nullptr || !Plausible(player) || !Plausible(target) ||
        target == player) {
        return;
    }
    // Co-op: never another hunter (the same class as our own: a partner standing in a swing).
    if (Read<u8*>(target) == Read<u8*>(player)) {
        return;
    }
    // A hit that kills (any of the hunter's: a swing, a shot) ends a push still running on its
    // target: a kill is the ragdoll's. Nothing read while no push runs.
    if (g_active.load(std::memory_order_acquire) != 0 && std::isfinite(damage) && damage > 0.0f) {
        if (const s32 before = HpOf(target); before > 0 && !P::Survives(before, damage)) {
            EndPushOf(target);
        }
    }
    // The right weapon's own attack (no bullet, no left hand), or a shield's bash (the left hand's
    // punch with a shield in it: core/vr/shield_bash.h): two reads for any other hit.
    const s32 hand = Read<s32>(res + ResHand);
    const s32 bullet = Read<s32>(res + ResBullet);
    // (Its damage record may carry either hand: the left punch's attack is made through the
    // native hand selection. The left hit step marked it.)
    ShieldBashHit bash_hit{};
    const bool bash = bullet == R::NoBullet && ShieldBashHitOf(res, bash_hit);
    const bool bash_charged = bash && bash_hit.charged;
    if (!bash && (hand != R::HandRight || bullet != R::NoBullet)) {
        return;
    }
    MeleeHitInfo info{};
    // (A hit by the hammer's head carries another handle than its swing's: by its row then.)
    const bool swing =
        !bash && (MeleeHitInfoOf(res, info) || (g_strong && MeleeHitInfoByRowOf(res, info)));
    P::Hit hit = P::Hit::None;
    if (bash) {
        hit = bash_charged ? P::Hit::ShieldBashCharged : P::Hit::ShieldBash;
    } else if (R::IsStakeBlast(Read<s32>(res + ResBehaviorId), Read<s32>(res + ResAtkParam), bullet, hand,
                        Read<u8>(res + ResCategory))) {
        hit = P::Hit::StakeBlast;
    } else if (swing && info.grind) {
        hit = P::Hit::WheelGrind;
    } else if (swing) {
        hit = P::HammerHit(info.weapon_variation, info.form_b, info.transform, info.heavy,
                           info.charged, info.judged_light);
    }
    const bool hammer = swing && info.weapon_variation == P::KirkhammerVariation &&
                        info.form_b && !info.transform && info.serial != 0 &&
                        P::HammerAttackRow(Read<s32>(res + ResBehaviorId)) &&
                        Read<u8>(res + ResCategory) == R::CategoryRightWeapon;
    // A body the living ragdoll holds (a hammer knockdown, the Amygdalan Arm's pull) is that
    // one's to move: no second knockdown and no push, whatever the weapon (the Wheel's grind or
    // the stake's blast on an enemy lying limp from the hammer, after a switch).
    if ((hammer || hit != P::Hit::None) &&
        ArmHookTargetSlot()->load(std::memory_order_acquire) == reinterpret_cast<u64>(target)) {
        if (bash) {
            LOG_INFO(Core, "VR push: {}: no push (the living ragdoll holds it)", P::HitName(hit));
        }
        return;
    }
    if (hammer && g_hit_push && g_strong) {
        const float chance = info.blade ? P::HammerKnockdownChance(info.tip_peak, info.arc_deg,
            info.charged, info.heavy, info.judged_light, info.knockdown_scale) : 0.f;
        if (chance > 0.f && R::HitDamage(damage) > 0 && P::Survives(HpOf(target), damage)) {
            const float roll = P::HammerRoll(info.serial, Read<u32>(target + OffsetHandle));
            // (Logs: why a hammer blow that lives knocks down or not; once per swing and enemy.)
            LOG_INFO(Core, "VR: hammer blow #{} on c{}: knockdown chance {:.2f} (tip {:.1f} m/s, arc {:.0f} "
                           "deg, {}), roll {:.2f}{}",
                     info.serial, Read<s32>(target + OffsetChrId), chance, info.tip_peak, info.arc_deg,
                     info.charged ? "charged" : info.heavy ? "heavy" : "light", roll,
                     roll < chance ? ": by its weight next" : ": no knockdown");
            if (roll < chance) {
                const VR::Body::Vec3 point = Read<VR::Body::Vec3>(res + ResHitPosition);
                const auto velocity = R::BladeVelocityAt(info.base, info.tip, info.base_vel,
                                                         info.tip_vel, point);
                if (TryHammerKnockdown(player, target, point, velocity, chance, roll)) {
                    if (g_active.load(std::memory_order_acquire) != 0) EndPushOf(target);
                    return;
                }
            }
        }
    }
    if (hit == P::Hit::None || (P::StrongHit(hit) && !g_strong)) {
        return;
    }
    // The same swing's other part has killed it (its HP is not taken off yet, so this part still
    // reads as survived): the body is the kill ragdoll's, as for a push that was already running.
    if (RagdollKillPending(target)) {
        if (bash) {
            LOG_INFO(Core, "VR push: {}: no push (its kill ragdoll has the body)", P::HitName(hit));
        }
        return;
    }
    const u8* const own_ctrl = Read<const u8*>(player + OffsetChrCtrl);
    const u8* const ctrl = Read<const u8*>(target + OffsetChrCtrl);
    if (!Plausible(own_ctrl) || !Plausible(ctrl) ||
        Read<const u8*>(ctrl + OffsetCtrlOwner) != target) {
        if (bash) {
            LOG_INFO(Core, "VR push: {}: no push (no movement controller)", P::HitName(hit));
        }
        return;
    }
    const auto me = CtrlPos(own_ctrl), at = CtrlPos(ctrl);
    // Where the blow was going: the hammer's head at the hit; the stake along its own line.
    const P::Shove shove = P::ShoveOf(hit);
    float max_off_deg = shove.max_off_deg;
    VR::Body::Vec3 drive{};
    bool drive_ok = false;
    if (shove.swing_dir && info.blade) {
        if (hit == P::Hit::StakeBlast) {
            const VR::Body::Vec3 line = info.tip - info.base;
            const float len = VR::Body::Length(line);
            if (std::isfinite(len) && len > 0.05f) {
                max_off_deg = P::StakeSteeringLimit(at[0] - me[0], at[2] - me[2], line.x, line.z);
                drive = line * (5.0f / len); // (a line has no speed: any over DriveMinSpeed)
                drive_ok = max_off_deg > 0.0f;
            }
        } else {
            const VR::Body::Vec3 point{Read<float>(res + ResHitPosition),
                                       Read<float>(res + ResHitPosition + 4),
                                       Read<float>(res + ResHitPosition + 8)};
            drive = R::BladeVelocityAt(info.base, info.tip, info.base_vel, info.tip_vel, point);
            drive_ok = VR::Body::IsFinite(drive);
        }
    }
    const P::Dir dir = P::Direction(at[0] - me[0], at[2] - me[2], drive_ok, drive.x, drive.y,
                                    drive.z, max_off_deg);
    S::NpcSize size{};
    float share = SizeShareOf(target, size);
    // A shield moves a big enemy only with the hunter's Strength behind it (PlayerGameData +0x58,
    // as the Amygdalan Arm's tether reads it).
    s32 strength = 0;
    float force = 1.0f;
    if (bash) {
        const u8* const data = Read<const u8*>(player + 0x3C0);
        strength = Plausible(data) ? Read<s32>(data + 0x58) : 0;
        // How big it is for this Strength, times how hard the bash was (its speed, the Strength).
        force = VR::ShieldBash::Force(bash_hit.hand_mps, strength, bash_charged);
        share = VR::ShieldBash::Share(size.radius, size.height, strength) * force;
    }
    const s32 hp = HpOf(target);
    const P::Plan plan = P::PlanOf(hit, hp, damage, share, dir, at[0] - me[0], at[2] - me[2]);
    PushOrder order{};
    order.dir_x = plan.dir.x;
    order.dir_z = plan.dir.z;
    // (Arcade mode: 10% further.)
    const float arcade = Assists::live.PushScale();
    order.metres = plan.metres * arcade;
    order.seconds = plan.seconds;
    order.yields = plan.yields;
    order.sideways_x = plan.sideways.dir.x;
    order.sideways_z = plan.sideways.dir.z;
    order.sideways_metres = plan.sideways.metres * arcade;
    order.away_x = plan.away.x;
    order.away_z = plan.away.z;
    const bool pushed = plan.push && g_hit_push && PushChr(target, order);
    if (g_test_reaction != 0 && plan.push && plan.yields) {
        const float no_knock = 0.0f;
        std::memcpy(res + ResKnockback, &no_knock, sizeof(no_knock));
        const s32 level = g_test_reaction == 1 ? 0 : 8;
        std::memcpy(res + ResDamageLevel, &level, sizeof(level));
    }
    if constexpr (Common::Log::Enabled) {
        const float away = std::hypot(at[0] - me[0], at[2] - me[2]);
        const float off =
            away > 1e-4f && dir.Valid()
                ? std::acos(std::clamp((dir.x * (at[0] - me[0]) + dir.z * (at[2] - me[2])) / away,
                                       -1.0f, 1.0f)) *
                      180.0f / 3.14159265f
                : 0.0f;
        LOG_INFO(Core,
                 "VR push: {} on c{} (HP {}, damage {:.0f}; capsule {:.2f} x {:.2f} m -> size "
                 "share {:.2f}) at {:.2f} m: {}{:.2f} m over {:.2f} s, {:.0f} deg off straight "
                 "back ({}){}{}",
                 P::HitName(hit), Read<s32>(target + OffsetChrId), hp, damage, size.radius,
                 size.height, share, away,
                 pushed                         ? "pushed "
                 : plan.push && !g_hit_push     ? "push held back (VR_HIT_PUSH=0) "
                 : plan.push                    ? "NOT pushed (no free slot) "
                 : !(damage > 0.0f) || hp <= 0  ? "no push (the hit took nothing) "
                 : !P::Survives(hp, damage)     ? "no push (it does not live) "
                 : !dir.Valid()                 ? "no push (no direction) "
                 : !(share > 0.0f)              ? "no push (too big) "
                                                : "no push (too small to make) ",
                 plan.metres, plan.seconds, off,
                 drive_ok ? fmt::format("the blow going ({:.1f}, {:.1f}, {:.1f}) m/s", drive.x,
                                        drive.y, drive.z)
                          : std::string{"no blade: straight back"},
                 plan.yields ? fmt::format("; once it is seen what the hit itself does to it "
                                           "({:.2f} m sideways if that throws it back)",
                                           plan.sideways.metres)
                             : std::string{},
                 bash ? fmt::format("; Strength {} moves {:.2f} m^2 whole, the bash at {:.1f} m/s: "
                                    "{:.0f}% of its whole shove",
                                    strength, VR::ShieldBash::Capacity(strength),
                                    bash_hit.hand_mps, force * 100.0f)
                      : std::string{});
        // (Tests: with the push held back, a push of nothing still traces where the game's own
        // reaction takes it.)
        if (plan.push && !g_hit_push && g_trace) {
            PushChr(target, plan.dir.x, plan.dir.z, 0.0f, 1.0f);
        }
    }
}

void PushUpdate(u8* player) {
    if (!g_installed) {
        return;
    }
    if (!g_sizes_started.load(std::memory_order_relaxed) &&
        !g_sizes_started.exchange(true, std::memory_order_acq_rel)) {
        std::thread(LoadSizes).detach(); // once: the file's read and inflate, off the game thread
    }
    const s64 now = NowNs();
    if (g_active.load(std::memory_order_acquire) != 0) {
        // A character that stopped updating (unloaded, dead and removed): its push ends.
        std::scoped_lock lock{g_mutex};
        bool ended = false;
        for (Slot& s : g_slots) {
            if (s.chr != nullptr &&
                now - s.start_ns >
                    static_cast<s64>((s.seconds + 1.5f + (g_trace ? TraceTailS : 0.0f)) * 1e9f)) {
                LOG_INFO(Core, "VR push: a push ended unfinished ({:.2f} of {:.2f} m, {} frames)",
                         s.done, s.metres, s.frames);
                s = {};
                ended = true;
            }
        }
        if (ended) {
            RecountLocked();
        }
    }
    // Reuse the dodge steer's main-player slot. In beast form the same hook scales
    // walking/running steps only, before collision and before any external push; and while the
    // Saif's haste runs (HasteOwnStep: his walk and run only).
    {
        namespace BC = VR::BeastClaw;
        const bool steer = g_steer_on.load(std::memory_order_relaxed);
        const bool beast = MeleePhysicalWanted() && TransformedBeastClaw(player) &&
                           VR::CurrentPlayStyle() == VR::PlayStyle::Style::Motion &&
                           VR::IsFirstPerson() && VR::IsImmersive() && !CoopPlainPeer() &&
                           !VR::CinematicActive();
        namespace BD = VR::BurialDash;
        // The hook compares the armed timestamp to the live press, so an
        // expired arm needs no write on an ordinary game tick.
        const auto start = BD::dash.Start();
        const s32 anim = (steer || beast || start) && Plausible(player) ? AnimOf(player, true) : -1;
        bool scythe = false;
        if (start) {
            scythe = now - start <= BD::Duration + BD::Fresh && BD::Grounded(anim) &&
                     MeleePhysicalWanted() && TransformedBurialBlade(player) &&
                     VR::CurrentPlayStyle() == VR::PlayStyle::Style::Motion &&
                     VR::IsFirstPerson() && VR::IsImmersive() && !CoopPlainPeer() &&
                     !VR::CinematicActive() && !VR::IsGameMenuOpen() && !VR::MenuPanelActive();
            if (scythe) {
                const auto effects = LatestDashEffects();
                if (effects.valid && now - effects.steady_ns < BD::Fresh &&
                    (effects.dodge || (effects.jump_valid && effects.jump_ns == effects.jump_read_ns))) {
                    scythe = false;
                }
            }
            if (scythe) {
                g_burial_arm_ns.store(start, std::memory_order_release);
            } else {
                BD::dash.Cancel(start);
            }
        }
        // Site A, outside any effect-list walk. Only the game thread touches the player.
        BC::leap.Service(now, [&] {
            if (!beast || VR::IsGameMenuOpen() || VR::MenuPanelActive()) return false;
            const auto* data = Module(player, OffsetDataModule);
            if (!Plausible(data) ||
                !BC::CanLeap(anim, Read<s32>(data + OffsetHp), Read<s32>(data + OffsetStamina))) {
                return false;
            }
            const auto dash = LatestDashEffects();
            if (dash.valid && now >= dash.steady_ns && now - dash.steady_ns < BC::Leap::MaxAge) {
                if (dash.dodge || (dash.jump_valid && dash.jump_ns == dash.jump_read_ns)) {
                    return false; // including a jump or landing blended with a locomotion clip
                }
                if (dash.dash) return true; // 391 becomes 390 when the sprint is released
            }
            return AddPlayerEffect(player, BC::JumpWindow);
        });
        float clip = 0.0f;
        s64 haste = g_haste_until.load(std::memory_order_relaxed);
        if (haste != 0 && !VR::SaifHaste::Active(haste, NowNs()) &&
            g_haste_until.compare_exchange_strong(haste, 0)) {
            LOG_INFO(Core, "VR saif: the haste is over: {} walk / run steps went further, {:.2f} m "
                           "walked, {:.2f} m of it the haste's",
                     g_haste_tally.steps, g_haste_tally.walked, g_haste_tally.added);
            g_haste_tally = {};
        }
        const bool hasted =
            Plausible(player) &&
            VR::SaifHaste::Active(g_haste_until.load(std::memory_order_relaxed), NowNs());
        const bool arm = (steer && VR::DodgeSteer::ClipAngle(anim, clip)) ||
                         (beast && BC::WalkingOrRunning(anim)) || hasted || scythe;
        if (arm) {
            g_steer_arm_ns.store(NowNs(), std::memory_order_relaxed);
        }
        g_steer_chr.store(arm ? reinterpret_cast<u64>(player) : 0, std::memory_order_release);
    }
    // TEST (VR_PUSH_TEST=<metres>).
    static const float metres = EnvF("VR_PUSH_TEST", 0.0f);
    if (metres == 0.0f || !Plausible(player)) {
        return;
    }
    static const float seconds = EnvF("VR_PUSH_TEST_S", 0.25f);
    static const float every_s = EnvF("VR_PUSH_TEST_EVERY_S", 3.0f);
    static const float range = EnvF("VR_PUSH_TEST_RANGE_M", 6.0f);
    static const s32 only_chr = static_cast<s32>(EnvF("VR_PUSH_TEST_CHR", 0.0f));
    static s64 next_ns = 0;
    struct Result {
        const u8* chr{nullptr};
        std::array<float, 3> from{};
        float dx{0.0f}, dz{0.0f};
        s64 at_ns{0};
    };
    static Result result{};
    const u8* const own_ctrl = Read<const u8*>(player + 0x58);
    if (!Plausible(own_ctrl)) {
        return;
    }
    if (result.chr != nullptr && now >= result.at_ns) {
        // Where it ended up (a little after the push, on the game thread).
        const u8* const ctrl = Read<const u8*>(result.chr + 0x58);
        if (Plausible(ctrl) && Read<const u8*>(ctrl + OffsetCtrlOwner) == result.chr) {
            const auto p = CtrlPos(ctrl);
            LOG_INFO(Core,
                     "VR push: TEST result: moved {:.3f} m along the push, {:.3f} m across, "
                     "{:.3f} m up; clip {} hp {}",
                     (p[0] - result.from[0]) * result.dx + (p[2] - result.from[2]) * result.dz,
                     (p[0] - result.from[0]) * result.dz - (p[2] - result.from[2]) * result.dx,
                     p[1] - result.from[1], AnimOf(result.chr), HpOf(result.chr));
        }
        result = {};
    }
    if (now < next_ns) {
        return;
    }
    next_ns = now + 200'000'000;
    const auto me = CtrlPos(own_ctrl);
    std::array<float, 3> at{};
    const u8* const chr = NearestChr(player, me, range, only_chr, at);
    if (chr == nullptr) {
        return;
    }
    float dx = at[0] - me[0], dz = at[2] - me[2];
    const float gap = std::hypot(dx, dz);
    if (!(gap > 0.05f)) {
        return;
    }
    dx /= gap;
    dz /= gap;
    if (PushChr(chr, dx, dz, metres, seconds)) {
        next_ns = now + static_cast<s64>(every_s * 1e9f);
        result = {chr, at, dx, dz, now + static_cast<s64>((seconds + 0.4f) * 1e9f)};
        LOG_INFO(Core,
                 "VR push: TEST c{} at {:.2f} m: {:.2f} m over {:.2f} s along ({:.2f}, {:.2f}); "
                 "clip {} hp {}",
                 Read<s32>(chr + OffsetChrId), gap, metres, seconds, dx, dz, AnimOf(chr),
                 HpOf(chr));
    }
}

bool PushInstalled() { return g_installed; }

void SetDodgeStick(float x, float y, float max_deg, float rate_deg_s) {
    const bool on = std::isfinite(x) && std::isfinite(y) && max_deg > 0.0f && rate_deg_s > 0.0f;
    {
        std::scoped_lock lock{g_steer_mutex};
        g_steer_in = {on ? x : 0.0f, on ? y : 0.0f, on ? max_deg : 0.0f, on ? rate_deg_s : 0.0f,
                      NowNs()};
    }
    g_steer_on.store(on, std::memory_order_relaxed);
}

void InstallPush(VAddr base, u64 size) {
    if (g_code || size <= SiteRva + SiteLen) {
        return;
    }
    auto* const module = reinterpret_cast<u8*>(base);
    if (std::memcmp(module + CheckRva, CheckSig.data(), CheckSig.size()) != 0) {
        LOG_WARNING(Core, "VR push: not installed (the character move at {:#x} does not match: "
                          "{}): no pushes",
                    CheckRva, Hook::HexBytes(module + CheckRva, CheckSig.size()));
        return;
    }
    u8* const site = module + SiteRva;
    std::memcpy(g_original.data(), site, SiteLen);
    if (!Hook::MakeWritable(site, SiteLen)) {
        LOG_ERROR(Core, "VR push: could not make {:#x} writable; not installed", SiteRva);
        return;
    }
    const u64 back = reinterpret_cast<u64>(site + SiteLen);
    try {
        g_code = std::make_unique<Xbyak::CodeGenerator>(2048);
        auto& c = *g_code;
        using namespace Xbyak::util;
        void* const slow = Hook::EmitHostCallStubWith(
            c, reinterpret_cast<void*>(&OnMoveDelta), g_original.data(), SiteLen, back,
            [](Xbyak::CodeGenerator& g) { g.mov(Xbyak::util::rdi, Xbyak::util::r13); });
        // The entry: no push running (the usual frame) costs a flag test, no host call.
        c.align(16);
        void* const entry = const_cast<u8*>(c.getCurr());
        Xbyak::Label busy, idle, steer;
        c.lea(rsp, ptr[rsp - 128]); // the guest's red zone
        c.pushf();
        c.push(rax);
        c.mov(rax, reinterpret_cast<u64>(&g_active));
        c.cmp(byte[rax], 0);
        c.jne(busy);
        { // Standing holds are shared by the Amygdalan Arm and Rifle Spear.
            c.mov(rax, reinterpret_cast<u64>(ArmStandingTargetSlot()));
            c.mov(rax, qword[rax]);
            c.test(rax, rax);
            c.jz(steer);
            c.cmp(rax, qword[r13 + OffsetCtrlOwner]);
            c.je(busy);
        }
        c.L(steer);
        { // The hunter through a steered dodge or a transformed Beast Claw stride.
            c.mov(rax, reinterpret_cast<u64>(&g_steer_chr));
            c.mov(rax, qword[rax]);
            c.test(rax, rax);
            c.jz(idle);
            c.cmp(rax, qword[r13 + OffsetCtrlOwner]);
            c.je(busy);
        }
        c.L(idle);
        c.pop(rax);
        c.popf();
        c.lea(rsp, ptr[rsp + 128]);
        for (const u8 b : g_original) {
            c.db(b);
        }
        c.db(0xFF); // jmp qword [rip+0]; dq back
        c.db(0x25);
        c.dd(0);
        c.dq(back);
        c.L(busy);
        c.pop(rax);
        c.popf();
        c.lea(rsp, ptr[rsp + 128]);
        c.db(0xFF); // jmp qword [rip+0]; dq slow
        c.db(0x25);
        c.dd(0);
        c.dq(reinterpret_cast<u64>(slow));
        c.ready();
        Hook::WriteJump(site, SiteLen, entry);
    } catch (const Xbyak::Error& error) {
        LOG_ERROR(Core, "VR push: code emission failed ({}); not installed", error.what());
        g_code.reset();
        return;
    }
    g_base = module;
    g_trace = std::getenv("VR_PUSH_TRACE") != nullptr;
    if (const char* v = std::getenv("VR_DODGE_STEER_LOG"); v != nullptr) {
        g_steer_log = std::atoi(v);
    }
    if (const char* v = std::getenv("VR_HIT_PUSH"); v != nullptr && v[0] == '0') {
        g_hit_push = false;
    }
    if (const char* v = std::getenv("VR_HIT_PUSH_STRONG"); v != nullptr && v[0] != '\0') {
        g_strong = v[0] != '0';
    }
    if (const char* v = std::getenv("VR_HIT_PUSH_TEST"); v != nullptr) {
        g_test_reaction = v[0] == 's' ? 1 : v[0] == 'i' ? 2 : 0;
    }
    g_installed = true;
    LOG_INFO(Core, "VR push: installed at {:#x} (a live character can be pushed with no hit "
                   "reaction)",
             SiteRva);
}

void StartSaifHaste() {
    if (!g_installed) {
        return; // no hook to make him faster: no haste
    }
    const s64 now = NowNs();
    const s64 before = g_haste_until.load(std::memory_order_relaxed);
    g_haste_until.store(VR::SaifHaste::Until(VR::SaifHaste::Active(before, now) ? before : 0, now),
                        std::memory_order_relaxed);
    LOG_INFO(Core, "VR saif: a kill: walking and running x{:.2f} for {:.0f} s{}",
             VR::SaifHaste::Scale, VR::SaifHaste::DurationNs * 1e-9,
             VR::SaifHaste::Active(before, now) ? " (again)" : "");
}

} // namespace VR::Bloodborne
