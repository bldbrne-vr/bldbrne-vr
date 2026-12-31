// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#include "core/vr/coop_boss.h"
#include "core/vr/coop_health.h"
#include "core/vr/coop_turn.h"
#include "core/vr/coop_stagger.h"
#include "core/memory.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <xbyak/xbyak.h>

#include "common/logging/log.h"
#include "common/render_diagnostic.h"
#include "core/vr/bloodborne_deflect.h"
#include "core/vr/bloodborne_gun.h"
#include "core/vr/rifle_spear.h"
#include "core/vr/bloodborne_melee.h"
#include "core/vr/bloodborne_headshot.h"
#include "core/vr/boss_target.h"
#include "core/vr/bloodborne_push.h"
#include "core/vr/bloodborne_ragdoll.h"
#include "core/vr/bloodborne_seamless.h"
#include "core/vr/bloodborne_tuning.h"
#include "core/vr/bloodborne_visceral_pull.h"
#include "core/vr/visceral_pull.h"
#include "core/vr/body_channel.h"
#include "core/vr/dual_blade_lean.h"
#include "core/vr/bow.h"
#include "core/vr/gun_aim.h"
#include "core/vr/health_bonus.h"
#include "core/vr/outgoing_damage.h"
#include "core/vr/hit_direction.h"
#include "core/vr/hook_util.h"
#include "core/vr/molotov_burst_damage.h"
#include "core/vr/moonlight.h"
#include "core/vr/vr_session.h"

namespace VR::Bloodborne {

namespace {

using Hook::Plausible;
using Hook::Read;

// SpEffectMgr::GetMaxHpRateProduct(mgr rdi, bool sel sil) -> xmm0 (max HP = base x product).
constexpr u64 MaxHpRateRva = 0x17E46E0;
constexpr std::array<u8, 31> MaxHpRateSig = {
    0x55,                                           // push rbp
    0x48, 0x89, 0xE5,                               // mov rbp, rsp
    0x53,                                           // push rbx
    0x50,                                           // push rax
    0x48, 0x8B, 0x57, 0x08,                         // mov rdx, [rdi+8]
    0xC5, 0xFA, 0x10, 0x05, 0x86, 0x2C, 0x14, 0x03, // vmovss xmm0, [rip+0x3142C86] (1.0f)
    0xC5, 0xF8, 0x28, 0xE0,                         // vmovaps xmm4, xmm0  <- resume
    0x48, 0x85, 0xD2,                               // test rdx, rdx
    0x0F, 0x84, 0xB5, 0x00, 0x00, 0x00,             // jz
};
constexpr size_t MaxHpRatePatchLen = 18;  // through the vmovss
constexpr size_t MaxHpRateReplayLen = 10; // the position-independent part, replayed verbatim
constexpr u64 OneConstRva = 0x4927378;    // the f32 1.0 the replaced vmovss loads

// Chr damage function 0x1A2A770: the final float HP damage in xmm1 right before it is truncated
// into res+0x22C. The signature starts 20 bytes before the site.
constexpr u64 DamageFinalRva = 0x1A2BC9F;
constexpr u64 DamageFinalResumeRva = 0x1A2BCB1;
constexpr size_t DamageFinalLead = 20;
constexpr size_t DamageFinalLen = 18;
constexpr std::array<u8, 38> DamageFinalSig = {
    0xE8, 0x10, 0xFD, 0xB4, 0xFF,                   // call 0x157B9A0 (target factor)
    0x48, 0x89, 0xD9,                               // mov rcx, rbx
    0xC5, 0xFA, 0x10, 0x8D, 0xC0, 0xFC, 0xFF, 0xFF, // vmovss xmm1, [rbp-0x340]
    0xC5, 0xF2, 0x59, 0xC8,                         // vmulss xmm1, xmm1, xmm0
    0xC5, 0xFA, 0x2C, 0xC1,                         // vcvttss2si eax, xmm1  <- site
    0x89, 0x81, 0x2C, 0x02, 0x00, 0x00,             // mov [rcx+0x22C], eax
    0xC5, 0xFA, 0x10, 0x85, 0x30, 0xFD, 0xFF, 0xFF, // vmovss xmm0, [rbp-0x2D0]
};
// Proofs that [rbp-0x318] is the attacking ChrIns at the site.
constexpr u64 CalcDamageRva = 0x1A2A770;
constexpr std::array<u8, 42> CalcDamageSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48,
    0x81, 0xEC, 0x28, 0x04, 0x00, 0x00, 0x44, 0x89, 0x85, 0xD0, 0xFC, 0xFF, 0xFF, 0x89,
    0x8D, 0xE0, 0xFC, 0xFF, 0xFF, 0x48, 0x89, 0xD1, 0x49, 0x89, 0xF5, 0x49, 0x89, 0xFE,
};
constexpr u64 AttackerStoreRva = 0x1A2AA92; // mov [rbp-0x318], r13
constexpr std::array<u8, 7> AttackerStoreSig = {0x4C, 0x89, 0xAD, 0xE8, 0xFC, 0xFF, 0xFF};
constexpr u64 AttackerUseRva = 0x1A2BB82; // mov rdx, [rbp-0x318]
constexpr std::array<u8, 7> AttackerUseSig = {0x48, 0x8B, 0x95, 0xE8, 0xFC, 0xFF, 0xFF};
constexpr u64 JumpInRva = 0x1A2BC63; // vmovss xmm1, [rbp-0x340]; jmp short -> the site
constexpr std::array<u8, 10> JumpInSig = {0xC5, 0xFA, 0x10, 0x8D, 0xC0, 0xFC, 0xFF, 0xFF, 0xEB, 0x32};
constexpr s32 AttackerSlot = -0x318;

// ChrIns::IsMainPlayer: its lea r14, [rip+disp] proves the WorldChrMan global.
constexpr u64 IsMainPlayerRva = 0x18C2D00;
constexpr std::array<u8, 24> IsMainPlayerSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x56, 0x53, 0x48, 0x89, 0xFB, 0x4C, 0x8D,
    0x35, 0x67, 0xBB, 0xC7, 0x03, 0x49, 0x8B, 0x06, 0x48, 0x85, 0xC0, 0x75,
};
constexpr size_t IsMainPlayerLeaDisp = 13;
constexpr size_t IsMainPlayerLeaEnd = 17;
constexpr u64 WorldChrManRva = 0x553E878;

constexpr u32 OffsetMainPlayer = 0x60;  // WorldChrMan -> main PlayerIns*
constexpr u64 CoopEnemyInsVtableRva = 0x538EBC0; // (as bloodborne_melee.cpp)
constexpr u32 OffsetSpEffects = 0x1C8;  // PlayerIns -> SpEffect manager*
constexpr u32 OffsetChrModules = 0x3B0; // PlayerIns -> modules, +0x20 = ChrDataModule
constexpr u32 OffsetDataModule = 0x20;
constexpr u32 OffsetPlayerGameData = 0x3C0;
constexpr u32 OffsetHp = 0xF8;
constexpr u32 OffsetMaxHp = 0xFC;
static_assert(OffsetMaxHp == OffsetHp + sizeof(s32));
constexpr u32 OffsetBaseMaxHp = 0x100;
constexpr u32 OffsetTrackMaxHp = 0x104;
constexpr u32 OffsetPgdMaxHp = 0x18;
constexpr u32 OffsetPgdBaseMaxHp = 0x1C;
constexpr u32 OffsetPgdVitality = 0x40;

// Damage result (rcx at the site).
constexpr u32 ResHand = 0x44; // -1 right weapon, -2 left weapon
constexpr u32 ResAttackType = 0x34;
constexpr u32 ResBehaviorId = 0x38;
constexpr u32 ResAtkParam = 0x3C; // (+0x40 is the isPc word)
constexpr u32 ResBullet = 0x14C;
constexpr u32 ResWeapon = 0x15C;
constexpr u32 ResTarget = 0x1E8;
constexpr s32 HandLeft = -2;

using MaxHpRateFn = float(PS4_SYSV_ABI*)(void* manager, bool sel);

u8* g_base = nullptr;
std::unique_ptr<Xbyak::CodeGenerator> g_code;

// HP bonus (the stub reads g_hp_mult through its address).
float g_hp_mult = 1.0f;
// Arcade mode as g_hp_mult has it: a switch keeps the health's share (PlanHealthChange keep_share).
bool g_hp_arcade = false;

// Co-op: while every player supports the HP hello, maximum health is raised through the
// same product (defaults: bosses +66%, the others +44%). The stub
// looks at g_coop_hp_on alone (0: nothing more); the table is the pose tick's (CoopEnemyHpTick).
alignas(8) std::atomic<u32> g_coop_hp_on{0};
Coop::HpRates g_coop_rates;
Coop::Boss::PartRates g_part_rates; // pose thread only, cleared before every 2 Hz scan
bool g_coop_turn_layout = false;

// Same active SpEffect node layout and skip mask as bloodborne_held.cpp.
// Ambiguous or malformed chains are unsafe to normalize during a phase change.
Coop::NativePartyHp NativeCoopHp(const u8* manager) {
    using Native = Coop::NativePartyHp;
    if (!Plausible(manager))
        return Native::Unknown;
    auto result = Native::None;
    auto* node = Read<u8*>(manager + 0x08);
    for (unsigned i = 0; i < 512 && Plausible(node); ++i) {
        if (!(Read<u32>(node + 0x1c) & 0x800C0003)) {
            const auto id = Read<s32>(node + 0x40);
            if (id == 7500 || id == 7501) {
                const auto* row = Read<const u8*>(node + 0x48);
                if (result != Native::None || !Plausible(row, 4))
                    return Native::Unknown;
                result = Coop::NativeEffect(id, Read<float>(row + 0x10));
            }
        }
        node = Read<u8*>(node + 0x58);
    }
    return node ? Native::Unknown : result;
}

float PS4_SYSV_ABI CoopEnemyHpMult(u64 manager, u64 caller, float product) {
    const auto rate = g_coop_rates.Find(manager);
    if (!rate)
        return 1.0f;
    const bool part = rate->normalize && Coop::Boss::IsPartCaller(caller - reinterpret_cast<u64>(g_base));
    return rate->Multiplier(product, part, [manager] {
        return NativeCoopHp(reinterpret_cast<const u8*>(manager));
    });
}
std::atomic<u64> g_hp_calls{0};
MaxHpRateFn g_max_hp_rate = nullptr; // trampoline into the original
bool g_hp_installed = false;
bool g_hp_log = false;
bool g_hp_autotest = false;

// Off-hand damage.
float g_offhand_mult = 1.0f;
bool g_offhand_installed = false;
bool g_flat_damage_only = false;
int g_offhand_log = 0;
bool g_offhand_dry = false;
std::atomic<u64> g_hits_player{0};
std::atomic<u64> g_boosted{0};
std::atomic<u64> g_skipped_hand{0};
std::atomic<u64> g_skipped_target{0};
std::atomic<u64> g_suppressed{0};
std::atomic<u8*> g_last_target{nullptr}; // the last character the main player hit (tests)
std::atomic<s64> g_last_target_ns{0};
// Damage calculations that hit the main player (the hit vignette: core/vr/bloodborne_heal.cpp).
std::atomic<u32> g_taken{0};
std::atomic<s64> g_taken_ns{0};
// The main player's bullets that hit another character with damage (the presenter's hit ticks):
// his left-hand gun's (hand -2 with a behaviour id) and his thrown items' (no behaviour id).
std::atomic<u32> g_gun_hits{0};
std::atomic<u32> g_spray_hits{0};
std::atomic<u32> g_thrown_hits{0};

using Clock = std::chrono::steady_clock;

struct HitCheck {
    u8* target{};
    s32 hp_before{};
    s32 damage{};
    u32 updates{};
};
std::mutex g_hit_mutex;
HitCheck g_hit_check{};
Clock::time_point g_rate_window{};
u32 g_rate_count = 0;

u8* MainPlayer() {
    u8* const world = Read<u8*>(g_base + WorldChrManRva);
    if (!Plausible(world)) {
        return nullptr;
    }
    u8* const player = Read<u8*>(world + OffsetMainPlayer);
    return Plausible(player) ? player : nullptr;
}

u8* DataModule(u8* chr) {
    if (!Plausible(chr)) {
        return nullptr;
    }
    u8* const modules = Read<u8*>(chr + OffsetChrModules);
    if (!Plausible(modules)) {
        return nullptr;
    }
    u8* const data = Read<u8*>(modules + OffsetDataModule);
    return Plausible(data) ? data : nullptr;
}

s32 ChrHp(u8* chr) {
    u8* const data = DataModule(chr);
    return data != nullptr ? Read<s32>(data + OffsetHp) : -1;
}

// Rate limit for the per-hit lines: 20 per second.
bool HitLineAllowed() {
    const auto now = Clock::now();
    if (now - g_rate_window >= std::chrono::seconds(1)) {
        g_rate_window = now;
        g_rate_count = 0;
    }
    if (g_rate_count >= 20) {
        g_suppressed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    ++g_rate_count;
    return true;
}

// Directional hit feedback (core/vr/hit_direction.h): where a hit on the hunter came from. The
// damage result's hit position (+0x180, as the map hit's), the characters' physics positions
// (module bag +0x68, owner +0x08, position +0x1E0) and the view's heading of the latest
// first-person frame (the body anchor).
constexpr u32 ResHitPosition = 0x180;
constexpr u32 OffsetPhysicsModule = 0x68;
constexpr u32 OffsetModuleOwner = 0x08;
constexpr u32 OffsetPhysicsPosition = 0x1E0;
constexpr s64 HitDirViewMaxAgeNs = 500'000'000;
std::mutex g_dir_mutex; // one writer of HitDir::Channel at a time
u32 g_dir_serial = 0;
Clock::time_point g_dir_window{};
u32 g_dir_lines = 0;

bool ChrPosition(u8* chr, HitDir::V3& out) {
    if (!Plausible(chr)) {
        return false;
    }
    u8* const mods = Read<u8*>(chr + OffsetChrModules);
    u8* const physics = Plausible(mods) ? Read<u8*>(mods + OffsetPhysicsModule) : nullptr;
    if (!Plausible(physics) || Read<u8*>(physics + OffsetModuleOwner) != chr) {
        return false;
    }
    out = {Read<float>(physics + OffsetPhysicsPosition),
           Read<float>(physics + OffsetPhysicsPosition + 4),
           Read<float>(physics + OffsetPhysicsPosition + 8)};
    return HitDir::Finite(out);
}

void NoteHitDirection(u8* res, u8* player, u8* attacker) {
    HitDir::Sample s{};
    s.center_ok = ChrPosition(player, s.center);
    s.hit = {Read<float>(res + ResHitPosition), Read<float>(res + ResHitPosition + 4),
             Read<float>(res + ResHitPosition + 8)};
    s.hit_ok = true;
    s.attacker_ok = attacker != player && ChrPosition(attacker, s.attacker);
    const HitDir::Resolved r = HitDir::Resolve(s);
    const s64 now = VR::Body::SteadyNowNs();
    VR::Body::Anchor anchor{};
    const bool view_ok = VR::Body::LatestAnchor(anchor) && anchor.valid &&
                         now - anchor.steady_ns <= HitDirViewMaxAgeNs;
    HitDir::Event e{};
    e.steady_ns = now;
    e.source = static_cast<u8>(r.source);
    e.view_ok = view_ok && r.source != HitDir::Source::None;
    e.world_yaw = r.world_yaw;
    e.view_yaw = view_ok ? anchor.view_yaw : 0.0f;
    e.azimuth = e.view_ok ? HitDir::Azimuth(r.world_yaw, anchor.view_yaw) : 0.0f;
    e.distance = r.distance;
    std::scoped_lock lock{g_dir_mutex};
    e.serial = ++g_dir_serial;
    HitDir::Channel().Store(e);
    const auto clock = Clock::now();
    if (clock - g_dir_window >= std::chrono::seconds(1)) {
        g_dir_window = clock;
        g_dir_lines = 0;
    }
    if (++g_dir_lines > 10) {
        return;
    }
    // Both candidates (the hit position and the attacker) with their side, for the logs.
    const auto candidate = [&](bool ok, const HitDir::V3& p, HitDir::Source source, float min_h,
                               float max_h, float max_dy) -> std::string {
        if (!ok || !s.center_ok) {
            return "-";
        }
        const HitDir::Resolved c = HitDir::FromPoint(s.center, p, source, min_h, max_h, max_dy);
        const std::string at = fmt::format("({:.2f},{:.2f},{:.2f})", p.x, p.y, p.z);
        if (c.source == HitDir::Source::None) {
            return at + " not used";
        }
        return view_ok ? fmt::format("{} {:.2f} away, az {:+.0f} deg", at, c.distance,
                                     HitDir::Azimuth(c.world_yaw, anchor.view_yaw) / HitDir::Deg)
                       : fmt::format("{} {:.2f} away, yaw {:.0f} deg", at, c.distance,
                                     c.world_yaw / HitDir::Deg);
    };
    LOG_INFO(Core,
             "VR hit dir: #{} from {}{} | hit point {} | attacker {} | hunter ({:.2f},{:.2f},{:.2f}) "
             "view yaw {}",
             e.serial, HitDir::SourceName(r.source),
             e.view_ok ? fmt::format(" ({}, az {:+.0f} deg)", HitDir::SideName(e.azimuth),
                                     e.azimuth / HitDir::Deg)
                       : std::string{r.source != HitDir::Source::None ? " (no view)" : ""},
             candidate(true, s.hit, HitDir::Source::HitPoint, HitDir::HitPointMinOffset,
                       HitDir::HitPointMaxOffset, HitDir::HitPointMaxHeight),
             candidate(s.attacker_ok, s.attacker, HitDir::Source::Attacker,
                       HitDir::AttackerMinDistance, HitDir::AttackerMaxDistance, 1e9f),
             s.center.x, s.center.y, s.center.z,
             view_ok ? fmt::format("{:.0f} deg", anchor.view_yaw / HitDir::Deg)
                     : std::string{"unknown"});
}

// Inspect only a co-op hit on the player. If the world is changing or an
// actor is no longer readable, leave the game's damage alone.
Coop::Hitter CoopAttacker(const u8* attacker) {
    namespace T = Coop::Turn;
    using Coop::Hitter;
    Hitter by = Hitter::Other;
    const auto base = reinterpret_cast<uintptr_t>(g_base);
    Core::Memory::Instance()->TryVisitCpuRanges([&](auto read, auto) {
        const auto chr = T::Object(read, reinterpret_cast<uintptr_t>(attacker), T::NpcParam + 8);
        if (T::Read<uintptr_t>(chr, 0) != base + CoopEnemyInsVtableRva)
            return false;
        if (Coop::Stagger::MappedBoss(T::Read<u32>(chr, 0x70))) {
            by = Hitter::Boss;
            return true;
        }
        const u32 handle = T::Read<u32>(chr, 8);
        const auto slot = T::Object(read, base + BossTarget::MenuRva, 8);
        if (slot.empty())
            return false;
        if (const auto menu = T::Read<uintptr_t>(slot, 0); handle && menu) {
            const auto bars = T::Object(read, menu, 0x165c + 2 * 0x14 + sizeof(u32));
            if (bars.empty())
                return false;
            for (u32 i = 0; i < 3; ++i) {
                if (T::Read<u32>(bars, 0x165c + i * 0x14) == handle) {
                    by = Hitter::Boss;
                    return true;
                }
            }
        }
        if (!g_coop_turn_layout)
            return false;
        const auto param = T::Object(read, T::Read<uintptr_t>(chr, T::NpcParam), T::ParamRow + 8);
        const auto row = T::Object(read, T::Read<uintptr_t>(param, T::ParamRow),
                                   Coop::Stagger::RewardFlags + 1, 4);
        if (row.empty())
            return false;
        // Hostile hunters can have the reward flag too.
        by = row[Coop::Stagger::Team] == 23 && (row[Coop::Stagger::RewardFlags] & 0x10)
                 ? Hitter::Boss : Hitter::Enemy;
        return true;
    });
    return by;
}

void PS4_SYSV_ABI OffhandDamageHook(u8* res, u8* saved_ymm, u8* attacker) {
    if (g_flat_damage_only && !Coop::CurrentDifficulty().RaisesDamage())
        return;
    u8* const player = MainPlayer();
    if (player == nullptr) {
        return;
    }
    float* const damage = reinterpret_cast<float*>(saved_ymm + 32); // xmm1, low lane
    u8* const target = Read<u8*>(res + ResTarget);
    if (target == player) {
        const auto policy = Coop::CurrentDifficulty();
        if (policy.RaisesDamage() && Plausible(attacker))
            *damage = Coop::IncomingDamage(*damage, CoopAttacker(attacker), policy);
    }
    if (g_flat_damage_only)
        return; // Flat co-op never invokes VR weapon, blocking or hit feedback code.
    if (target == player && std::isfinite(*damage) && *damage > 0.0f) {
        if (ArmBlocksIncomingHit(attacker, player)) {
            *damage = 0.f;
            return;
        }
        // A hit on the hunter (an enemy's attack, a bullet, an explosion, his own Molotov): the
        // HP drop the player update sees next is a hit (the hit vignette), not a drain. Where it
        // came from first (directional hit feedback), so it is there when the hit is counted.
        if (const auto& vs = VR::GetSettings();
            vs.hit_vignette_directional || vs.hit_haptics_directional) {
            NoteHitDirection(res, player, attacker);
        }
        const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             Clock::now().time_since_epoch()).count();
        Moonlight::HunterHit(now, *damage);
        g_taken_ns.store(now, std::memory_order_relaxed);
        g_taken.fetch_add(1, std::memory_order_release);
    }
    if (attacker != player) {
        if (g_offhand_log >= 2 && target == player) {
            std::scoped_lock lock{g_hit_mutex};
            if (HitLineAllowed()) {
                LOG_INFO(Core, "VR dmg: TAKEN atk={} hand={} dmg {:.2f}",
                         Read<s32>(res + ResAtkParam), Read<s32>(res + ResHand), *damage);
            }
        }
        return;
    }
    g_hits_player.fetch_add(1, std::memory_order_relaxed);
    if (target != player && std::isfinite(*damage) && *damage > 0.0f &&
        Read<s32>(res + ResBullet) != -1) {
        // A bullet of his hitting a character: his gun's (the left weapon's behaviour) or a
        // thrown item's (a knife, a Molotov, a pebble: hand -1, no behaviour id).
        const s32 bid = Read<s32>(res + ResBehaviorId);
        if (Read<s32>(res + ResHand) == HandLeft && bid != -1) {
            // Attribute by the projectile's behaviour even if the hunter has switched guns.
            const bool spray = Gun::GunOfBehavior(bid).family == Gun::Family::Sprayer;
            (spray ? g_spray_hits : g_gun_hits).fetch_add(1, std::memory_order_release);
        } else if (bid == -1) {
            g_thrown_hits.fetch_add(1, std::memory_order_release);
        }
    }
    // The interactive visceral (core/vr/bloodborne_visceral_pull.h): a throw's first damage
    // teaches its rip time; any visceral's rip starts riposte_style's burst.
    if (target != player && std::isfinite(*damage) && *damage > 0.0f) {
        RiposteOnDamage(player, target, Read<s32>(res + ResBullet));
        if (VisceralPullOnDamage(player, target, Read<s32>(res + ResBullet))) {
            *damage *= VR::Melee::Pull::MistimedDamageScale;
        }
    }
    g_last_target.store(target, std::memory_order_relaxed);
    g_last_target_ns.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                               Clock::now().time_since_epoch())
                               .count(),
                           std::memory_order_relaxed);
    // A physical swing's hit (core/vr/bloodborne_melee.h): scaled by the blade's speed there.
    // Apply before melee feedback and lethal-hit classification; never scale self damage.
    *damage = OutgoingDamage::Scale(*damage,
        OutgoingDamage::live_percent.load(std::memory_order_relaxed),
        attacker == player, Plausible(target) && target != player);
    // The hunter's Bowblade arrows (bow_damage_pct).
    bool spear_shot = false; // the Rifle Spear's shot into its pinned enemy's wound
    if (std::isfinite(*damage) && *damage > 0.0f) {
        const s32 bid = Read<s32>(res + ResBehaviorId);
        const bool bullet = Read<s32>(res + ResBullet) != -1;
        const bool other_target = Plausible(target) && target != player;
        *damage *= VR::Bow::ArrowDamageScale(bid, bullet, attacker == player, other_target,
                                             VR::Bow::GetBowSettings());
        *damage *= GunBowOverDamage(bid, bullet, attacker == player, other_target, target);
        if (bullet && other_target && bid >= 101000000 && bid < 101001000) {
            *damage = RifleSpear::PelletDamage(*damage, bid, Read<s32>(res + ResBullet),
                                               Read<s32>(res + ResHand), Read<s32>(res + ResAtkParam));
            spear_shot = SpearShotDamage(target, bid, *damage);
        }
    }
    const float raw = *damage;
    DualBlades::LeanHit blade_hit{};
    s64 saif_swing_ns = 0;
    const bool swing = MeleeDamage(res, target, damage, blade_hit, saif_swing_ns);
    // melee_kill_ragdoll (core/vr/bloodborne_ragdoll.h): a lethal right-hand weapon attack arms
    // its target's instant ragdoll.
    if (!g_offhand_dry) *damage = MoonlightOnPlayerHit(res, player, *damage);
    *damage = RagdollOnPlayerHit(res, player, *damage, spear_shot);
    const float before = *damage;
    const s32 hand = Read<s32>(res + ResHand);
    const bool left = hand == HandLeft;
    const bool other = target != player;
    const bool boost = left && other && std::isfinite(before) && before > 0.0f;
    float after = before;
    if (boost) {
        after = std::min(before * g_offhand_mult, 2.0e9f);
        if (!g_offhand_dry) {
            *damage = after;
        }
        g_boosted.fetch_add(1, std::memory_order_relaxed);
    } else if (!left) {
        g_skipped_hand.fetch_add(1, std::memory_order_relaxed);
    } else {
        g_skipped_target.fetch_add(1, std::memory_order_relaxed);
    }
    const float burst_damage = Quick::BurstDamage::Scale(
        after, {Read<s32>(res + ResBullet), Read<s32>(res + ResBehaviorId), hand,
                attacker == player, target == player},
        Quick::GetQuickSettings());
    const bool burst = std::isfinite(after) && burst_damage != after;
    after = burst_damage;
    if (burst && !g_offhand_dry) {
        *damage = after;
    }
    if (other && !g_offhand_dry) {
        std::array<char, 64> bullet_head;
        *damage = GunHeadshotDamage(res, target, *damage, bullet_head);
        if (bullet_head[0] && Plausible(target)) {
            SeverGunHeadshot(res, target, *damage, bullet_head);
        }
        after = *damage;
    }
    // Beast Claw dismemberment (core/vr/sever_policy.h): the final damage decides a kill; it is
    // cut by chance, the stronger the swing the surer (core/vr/bloodborne_sever.cpp; VR_SEVER=0:
    // never).
    if (other) {
        // The native damage result truncates to whole HP. Corpses, scenery and zero-damage
        // contacts cannot earn the reward; a lethal cut against a living target can.
        if (saif_swing_ns) StartSaifHaste(saif_swing_ns, ChrHp(target), *damage);
        if (blade_hit.swing_ns && std::isfinite(*damage) && *damage >= 1.0f && ChrHp(target) > 0) {
            DualBlades::lean_charge.Hit(blade_hit, VR::Body::SteadyNowNs() / 1'000'000);
        }
        // A Saw Spear pin's enemy stays on the point, unless this hit kills it (the final damage:
        // asked before the left hand's bonus and the headshot's until 2026-12-21, a hit those made
        // deadly lost its throw).
        if (attacker == player && Plausible(target)) {
            SteadyPinnedHit(res, target, *damage);
        }
        SeverOnPlayerHit(res, player, *damage);
        // A strong hit the enemy lives through drives it back (core/vr/bloodborne_push.h): the
        // final damage decides whether it lives.
        HitPush(res, player, target, *damage);
        ArcadeKnockback(res, player, target);
    }
    // A blast the blade sent back hitting its shooter (bloodborne_deflect.cpp): felt in the hand.
    if (other && Read<s32>(res + ResBullet) != -1 && std::isfinite(*damage) && *damage > 0.0f) {
        DeflectOnDamage(target, Read<s32>(res + ResBullet), *damage);
    }
    if (g_offhand_log == 0) {
        return;
    }
    std::scoped_lock lock{g_hit_mutex};
    const s32 target_hp = ChrHp(target);
    const s32 applied = static_cast<s32>(g_offhand_dry ? before : after);
    if (boost || burst) {
        g_hit_check = {target, target_hp, applied, 0};
    }
    if (!HitLineAllowed()) {
        return;
    }
    LOG_INFO(Core,
             "VR dmg: HIT #{} type={} atk={} bid={} hand={} bullet={} wep={} tgt={} tgtHp={} "
             "dmg {:.2f}->{:.2f} int {}->{} x{:.3f} {}",
             g_hits_player.load(std::memory_order_relaxed), Read<s32>(res + ResAttackType),
             Read<s32>(res + ResAtkParam), Read<s32>(res + ResBehaviorId), hand,
             Read<s32>(res + ResBullet), Read<s32>(res + ResWeapon), fmt::ptr(target), target_hp,
             raw, after, static_cast<s32>(raw), static_cast<s32>(after),
             boost ? g_offhand_mult : (raw > 0.0f ? after / raw : 1.0f),
             burst   ? (g_offhand_dry ? "AIRBURST(dry)" : "AIRBURST")
             : boost ? (g_offhand_dry ? "BOOST(dry)" : "BOOST")
             : swing ? "SWING"
             : !left ? "skip(hand)"
                     : "skip(target)");
}

bool ProvesWorldChrMan(const u8* module) {
    if (std::memcmp(module + IsMainPlayerRva, IsMainPlayerSig.data(), IsMainPlayerSig.size()) !=
        0) {
        return false;
    }
    s32 displacement{};
    std::memcpy(&displacement, module + IsMainPlayerRva + IsMainPlayerLeaDisp,
                sizeof(displacement));
    return IsMainPlayerRva + IsMainPlayerLeaEnd + static_cast<s64>(displacement) == WorldChrManRva;
}

// jmp qword [rip+0]; dq target
void EmitAbsoluteJump(Xbyak::CodeGenerator& c, u64 target) {
    c.db(0xFF);
    c.db(0x25);
    c.dd(0);
    c.dq(target);
}

bool InstallHpBonus(u8* module, u64 size, int pct, bool wcm_ok) {
    u8* const site = module + MaxHpRateRva;
    const bool sig_ok = size > OneConstRva + sizeof(u32) &&
                        std::memcmp(site, MaxHpRateSig.data(), MaxHpRateSig.size()) == 0;
    const bool one_ok = sig_ok && Read<u32>(module + OneConstRva) == 0x3F800000u;
    if (!sig_ok || !one_ok || !wcm_ok) {
        LOG_WARNING(Core, "VR hp: not installed (sig {}, one {}, WorldChrMan {}); live bytes: {}",
                    sig_ok ? "ok" : "MISMATCH", one_ok ? "ok" : "MISMATCH",
                    wcm_ok ? "ok" : "MISMATCH",
                    size > MaxHpRateRva + MaxHpRateSig.size()
                        ? Hook::HexBytes(site, MaxHpRateSig.size())
                        : std::string("out of range"));
        return false;
    }
    g_hp_mult = 1.0f + static_cast<float>(pct) / 100.0f;

    using namespace Xbyak::util;
    auto& c = *g_code;
    // Trampoline: the replaced prologue, the RIP-relative load re-emitted, back to the original.
    c.align(16);
    auto* const tramp = const_cast<u8*>(c.getCurr());
    Xbyak::Label one;
    for (size_t i = 0; i < MaxHpRateReplayLen; ++i) {
        c.db(MaxHpRateSig[i]);
    }
    c.vmovss(xmm0, ptr[rip + one]);
    EmitAbsoluteJump(c, reinterpret_cast<u64>(site + MaxHpRatePatchLen));
    c.L(one);
    c.dd(0x3F800000u);

    // Entry: call the original, then scale the product for the main player's manager only.
    c.align(16);
    auto* const entry = const_cast<u8*>(c.getCurr());
    Xbyak::Label done, other;
    c.push(rbx); // rsp is 16-byte aligned at the call below
    c.mov(rbx, rdi);
    c.mov(rax, reinterpret_cast<u64>(tramp));
    c.call(rax);
    c.mov(rax, reinterpret_cast<u64>(module + WorldChrManRva));
    c.mov(rax, ptr[rax]);
    c.test(rax, rax);
    c.jz(done);
    c.mov(rax, ptr[rax + OffsetMainPlayer]);
    c.test(rax, rax);
    c.jz(done);
    c.cmp(rbx, ptr[rax + OffsetSpEffects]);
    c.jne(other);
    c.mov(rax, reinterpret_cast<u64>(&g_hp_mult));
    c.vmulss(xmm0, xmm0, ptr[rax]);
    c.mov(rax, reinterpret_cast<u64>(&g_hp_calls));
    c.lock();
    c.inc(qword[rax]);
    c.jmp(done);
    c.L(other);
    // Co-op: another character's manager, only while the enemies' boost is on.
    c.mov(rax, reinterpret_cast<u64>(&g_coop_hp_on));
    c.cmp(dword[rax], 0);
    c.je(done);
    c.sub(rsp, 16);
    c.vmovss(ptr[rsp], xmm0); // SysV passes the native product as the first float argument in xmm0.
    c.mov(rdi, rbx);
    c.mov(rsi, ptr[rsp + 24]); // Original return address above 16-byte scratch and saved rbx.
    c.mov(rax, reinterpret_cast<u64>(&CoopEnemyHpMult));
    c.call(rax);
    c.vmulss(xmm0, xmm0, ptr[rsp]);
    c.add(rsp, 16);
    c.L(done);
    c.pop(rbx);
    c.ret();
    c.ready();

    if (!Hook::MakeWritable(site, MaxHpRatePatchLen)) {
        LOG_ERROR(Core, "VR hp: could not make 0x17E46E0 writable; not installed");
        return false;
    }
    g_max_hp_rate = reinterpret_cast<MaxHpRateFn>(tramp);
    Hook::WriteJump(site, MaxHpRatePatchLen, entry);
    LOG_INFO(Core,
             "VR hp: installed at {:#x} pct={} mult={:.3f} (sig ok, one ok, WorldChrMan ok)",
             MaxHpRateRva, pct, g_hp_mult);
    return true;
}

bool InstallOffhandDamage(u8* module, u64 size, int pct, bool wcm_ok) {
    // Physical melee scales its swings' hits here too (core/vr/bloodborne_melee.h).
    const bool melee = !g_flat_damage_only && MeleePhysicalWanted();
    // The kill ragdoll classifies every hit here too (core/vr/bloodborne_ragdoll.h).
    const bool ragdoll = !g_flat_damage_only && RagdollWanted();
    const bool burst = !g_flat_damage_only && Quick::BurstDamage::Enabled(Quick::GetQuickSettings());
    // Keep the signature-checked damage hook available for live outgoing-damage changes,
    // including when all other damage assists start disabled.
    pct = std::max(pct, 0);
    if (size <= WorldChrManRva + 8) {
        LOG_WARNING(Core, "VR dmg: eboot too small ({:#x}); off-hand bonus not installed", size);
        return false;
    }
    const auto matches = [module](u64 rva, const auto& signature) {
        return std::memcmp(module + rva, signature.data(), signature.size()) == 0;
    };
    const bool sig_ok = matches(DamageFinalRva - DamageFinalLead, DamageFinalSig);
    const bool prologue_ok = matches(CalcDamageRva, CalcDamageSig);
    const bool slot_ok = matches(AttackerStoreRva, AttackerStoreSig) &&
                         matches(AttackerUseRva, AttackerUseSig);
    const bool jump_ok = matches(JumpInRva, JumpInSig);
    const auto verdict = [](bool ok) { return ok ? "ok" : "MISMATCH"; };
    if (!sig_ok || !prologue_ok || !slot_ok || !jump_ok || !wcm_ok) {
        LOG_WARNING(Core,
                    "VR dmg: off-hand bonus not installed (sig {}, prologue {}, attacker slot {}, "
                    "jump-in {}, WorldChrMan {}); live bytes: {}",
                    verdict(sig_ok), verdict(prologue_ok), verdict(slot_ok), verdict(jump_ok),
                    verdict(wcm_ok),
                    Hook::HexBytes(module + DamageFinalRva - DamageFinalLead,
                                   DamageFinalSig.size()));
        return false;
    }
    g_offhand_mult = 1.0f + static_cast<float>(pct) / 100.0f;
    u8* const site = module + DamageFinalRva;

    using namespace Xbyak::util;
    auto& c = *g_code;
    void* const host = Hook::EmitHostCallStub(
        c, reinterpret_cast<void*>(&OffhandDamageHook), DamageFinalSig.data() + DamageFinalLead,
        DamageFinalLen, reinterpret_cast<u64>(module + DamageFinalResumeRva), rcx, &rax);
    // rax is dead at the site (the replayed vcvttss2si writes it): load the attacker into it
    // while rbp is still the guest frame.
    c.align(16);
    auto* const entry = const_cast<u8*>(c.getCurr());
    c.mov(rax, ptr[rbp + AttackerSlot]);
    c.jmp(host, Xbyak::CodeGenerator::T_NEAR);
    c.ready();

    if (!Hook::MakeWritable(site, DamageFinalLen)) {
        LOG_ERROR(Core, "VR dmg: could not make 0x1A2BC9F writable; not installed");
        return false;
    }
    Hook::WriteJump(site, DamageFinalLen, entry);
    LOG_INFO(Core,
             "VR dmg: offhand +{}% installed at {:#x} (sig ok, prologue ok, attacker slot ok, "
             "jump-in ok, WorldChrMan ok) mult={:.3f}{}{}{}{}",
             pct, DamageFinalRva, g_offhand_mult, melee ? ", physical melee's hits too" : "",
             ragdoll ? ", the kill ragdoll's blows too" : "",
             burst ? ", shot Molotov airburst damage too" : "", g_offhand_dry ? " DRYRUN" : "");
    return true;
}

// --- Logs (main player's update thread) ---

struct HpState {
    u8* player{};
    u32 first_updates{};
    s32 base{}, max{}, hp{}, track{};
    float mult{};
    s32 vitality{};
    Clock::time_point last_state{};
    // Autotest.
    int autotest_phase{}; // 0 wait for full HP, 1 waiting 15 s, 2 off, 3 on again, 4 done
    Clock::time_point autotest_at{};
    u32 autotest_lines{};
};
HpState g_hp{};
Clock::time_point g_last_stats{};

s32 ExpectedMaxHp(s32 base, float product) {
    const float scaled = product * g_hp_mult;
    const float value = static_cast<float>(base) * scaled;
    return std::max(1, static_cast<s32>(value));
}

void LogHp(u8* player, const char* tag) {
    u8* const data = DataModule(player);
    u8* const pgd = Read<u8*>(player + OffsetPlayerGameData);
    u8* const manager = Read<u8*>(player + OffsetSpEffects);
    if (data == nullptr || !Plausible(manager)) {
        return;
    }
    const s32 base = Read<s32>(data + OffsetBaseMaxHp);
    const s32 max = Read<s32>(data + OffsetMaxHp);
    const float p0 = g_max_hp_rate(manager, false);
    const float p1 = g_max_hp_rate(manager, true);
    const s32 expect = ExpectedMaxHp(base, p0);
    LOG_INFO(Core,
             "VR hp: {} player={} base={} max={} hp={} track={} P0={:.4f} P1={:.4f} mult={:.3f} "
             "expect={} {} pgdBase={} pgdMax={} vit={} boosted_calls={}",
             tag, fmt::ptr(player), base, max, Read<s32>(data + OffsetHp),
             Read<s32>(data + OffsetTrackMaxHp), p0, p1, g_hp_mult, expect,
             expect == max ? "ok" : "MISMATCH",
             Plausible(pgd) ? Read<s32>(pgd + OffsetPgdBaseMaxHp) : -1,
             Plausible(pgd) ? Read<s32>(pgd + OffsetPgdMaxHp) : -1,
             Plausible(pgd) ? Read<s32>(pgd + OffsetPgdVitality) : -1,
             g_hp_calls.load(std::memory_order_relaxed));
}

void HpUpdate(u8* player) {
    u8* const data = DataModule(player);
    if (data == nullptr) {
        return;
    }
    const auto now = Clock::now();
    if (player != g_hp.player) {
        g_hp = {};
        g_hp.player = player;
        g_hp.last_state = now;
    }
    const s32 base = Read<s32>(data + OffsetBaseMaxHp);
    const s32 max = Read<s32>(data + OffsetMaxHp);
    const s32 hp = Read<s32>(data + OffsetHp);
    const s32 track = Read<s32>(data + OffsetTrackMaxHp);
    u8* const pgd = Read<u8*>(player + OffsetPlayerGameData);
    const s32 vitality = Plausible(pgd) ? Read<s32>(pgd + OffsetPgdVitality) : -1;

    if (g_hp_log) {
        if (g_hp.first_updates < 5) {
            ++g_hp.first_updates;
            LogHp(player, g_hp.first_updates == 1 ? "PLAYER new" : "PLAYER");
        } else if (base != g_hp.base || max != g_hp.max || g_hp_mult != g_hp.mult ||
                   now - g_hp.last_state >= std::chrono::seconds(10)) {
            if (base != g_hp.base && vitality == g_hp.vitality) {
                LOG_WARNING(Core, "VR hp: WARN base {}->{} changed without a Vitality change",
                            g_hp.base, base);
            }
            LogHp(player, "STATE");
            g_hp.last_state = now;
        }
        if (hp < g_hp.hp && max > 0 && g_hp.first_updates >= 5) {
            const s32 lost = g_hp.hp - hp;
            LOG_INFO(Core, "VR hp: HIT hp {}->{} (-{} = {:.1f}% of max {})", g_hp.hp, hp, lost,
                     100.0f * static_cast<float>(lost) / static_cast<float>(max), max);
        }
    }

    if (g_hp_autotest) {
        switch (g_hp.autotest_phase) {
        case 0:
            if (max > 0 && hp == max) {
                g_hp.autotest_phase = 1;
                g_hp.autotest_at = now + std::chrono::seconds(15);
                LOG_INFO(Core, "VR hp: AUTOTEST full HP; turning the bonus off in 15 s");
            }
            break;
        case 1:
        case 2:
            if (now >= g_hp.autotest_at) {
                const bool off = g_hp.autotest_phase == 1;
                g_hp_mult = off ? 1.0f
                                : 1.0f + static_cast<float>(
                                             VR::GetSettings().player_hp_bonus_pct) /
                                             100.0f;
                g_hp.autotest_phase = off ? 2 : 3;
                g_hp.autotest_at = now + std::chrono::seconds(5);
                g_hp.autotest_lines = 0;
                LOG_INFO(Core, "VR hp: AUTOTEST bonus {} (mult {:.3f})", off ? "OFF" : "ON",
                         g_hp_mult);
            } else if (g_hp.autotest_phase == 2 && g_hp.autotest_lines < 5) {
                ++g_hp.autotest_lines;
                LogHp(player, "AUTOTEST off");
            }
            break;
        case 3:
            if (g_hp.autotest_lines < 5) {
                ++g_hp.autotest_lines;
                LogHp(player, "AUTOTEST on");
            } else {
                g_hp.autotest_phase = 4;
                LOG_INFO(Core, "VR hp: AUTOTEST done");
            }
            break;
        default:
            break;
        }
    }

    g_hp.base = base;
    g_hp.max = max;
    g_hp.hp = hp;
    g_hp.track = track;
    g_hp.mult = g_hp_mult;
    g_hp.vitality = vitality;
}

void OffhandUpdate() {
    {
        std::scoped_lock lock{g_hit_mutex};
        if (g_hit_check.target != nullptr && ++g_hit_check.updates <= 5) {
            const s32 hp = ChrHp(g_hit_check.target);
            const s32 expected = std::max(0, g_hit_check.hp_before - g_hit_check.damage);
            if (hp == expected || g_hit_check.updates == 5) {
                LOG_INFO(Core, "VR dmg: VERIFY tgt={} hp {}->{} expected {} {}",
                         fmt::ptr(g_hit_check.target), g_hit_check.hp_before, hp, expected,
                         hp == expected ? "ok" : "MISMATCH (or other hits)");
                g_hit_check = {};
            }
        }
    }
    const auto now = Clock::now();
    if (now - g_last_stats >= std::chrono::seconds(10)) {
        g_last_stats = now;
        LOG_INFO(Core,
                 "VR dmg: STATS hits_player={} boosted={} skipped_hand={} skipped_target={} "
                 "suppressed={}",
                 g_hits_player.load(std::memory_order_relaxed),
                 g_boosted.load(std::memory_order_relaxed),
                 g_skipped_hand.load(std::memory_order_relaxed),
                 g_skipped_target.load(std::memory_order_relaxed),
                 g_suppressed.load(std::memory_order_relaxed));
    }
}

} // Anonymous namespace

void InstallTuning(VAddr base, u64 size) {
    if (g_code) {
        return;
    }
    const auto& settings = VR::GetSettings();
    auto* const module = reinterpret_cast<u8*>(base);
    const bool wcm_ok = size > WorldChrManRva + 8 && ProvesWorldChrMan(module);
    g_base = module;
    InitHeadshots(base, size);
    g_hp_log = std::getenv("VR_HP_LOG") != nullptr;
    g_hp_autotest = std::getenv("VR_HP_AUTOTEST") != nullptr;
    if (const char* level = std::getenv("VR_OFFHAND_LOG")) {
        g_offhand_log = std::clamp(std::atoi(level), 0, 2);
        if (g_offhand_log == 0) {
            g_offhand_log = 1;
        }
    }
    g_offhand_dry = std::getenv("VR_OFFHAND_DRYRUN") != nullptr;
    try {
        g_code = std::make_unique<Xbyak::CodeGenerator>(2048);
        // (Assists: the player's bonus, with Arcade mode's on top from the start, so a load is at full HP.)
        g_hp_installed = InstallHpBonus(module, size, Assists::live.HpBonus(), wcm_ok);
        g_hp_arcade = Assists::live.Arcade();
        g_offhand_installed =
            InstallOffhandDamage(module, size, settings.offhand_damage_pct, wcm_ok);
    } catch (const Xbyak::Error& error) {
        LOG_ERROR(Core, "VR tuning: code emission failed ({}); nothing installed",
                  error.what());
    }
    InstallCoopEnemyHp(base, size); // co-op (TRIAL): the enemies' health with a partner
    InstallSeamless(base, size);    // co-op: a boss kill keeps the session
}

void TuningUpdate(u8* player) {
    if (player == nullptr) {
        return;
    }
    if (g_hp_installed) {
        if (!g_hp_autotest) {
            const float multiplier = Assists::live.HpMultiplier();
            const bool arcade = Assists::live.Arcade();
            if (g_hp_mult != multiplier) {
                u8* const data = DataModule(player);
                u8* const manager = Read<u8*>(player + OffsetSpEffects);
                if (data != nullptr && Plausible(manager)) {
                    const s32 current_hp = Read<s32>(data + OffsetHp);
                    const auto change = Assists::PlanHealthChange(
                        Read<s32>(data + OffsetBaseMaxHp), g_max_hp_rate(manager, false),
                        g_hp_mult, multiplier, current_hp,
                        Read<s32>(data + OffsetTrackMaxHp), arcade != g_hp_arcade);
                    if (change) {
                        // (A raise only for an Arcade switch: its share of the new max.)
                        if (change->current < current_hp ||
                            (arcade != g_hp_arcade && change->current > current_hp)) {
                            std::memcpy(data + OffsetHp, &change->current, sizeof(s32));
                        }
                        std::memcpy(data + OffsetTrackMaxHp, &change->tracked_max, sizeof(s32));
                        LOG_INFO(Core, "VR hp: live multiplier {:.3f}{} (hp {} -> {})", multiplier,
                                 arcade != g_hp_arcade ? (arcade ? ", Arcade" : ", Truthful") : "",
                                 current_hp, std::max(0, change->current));
                        g_hp_mult = multiplier;
                        g_hp_arcade = arcade;
                    }
                }
            }
        }
        if (g_hp_log || g_hp_autotest) {
            HpUpdate(player);
        }
    }
    if (g_offhand_installed && g_offhand_log > 0) {
        OffhandUpdate();
    }
}

bool IsHpBonusInstalled() {
    return g_hp_installed;
}

bool IsOffhandDamageInstalled() {
    return g_offhand_installed;
}

u8* LastPlayerHitTarget(s64& steady_ns) {
    steady_ns = g_last_target_ns.load(std::memory_order_relaxed);
    return g_last_target.load(std::memory_order_relaxed);
}

u32 PlayerDamageEvents(s64& last_steady_ns) {
    const u32 count = g_taken.load(std::memory_order_acquire);
    last_steady_ns = g_taken_ns.load(std::memory_order_relaxed);
    return count;
}

RangedHits PlayerRangedHits() {
    return {g_gun_hits.load(std::memory_order_acquire),
            g_thrown_hits.load(std::memory_order_acquire),
            g_spray_hits.load(std::memory_order_acquire)};
}

// ---- Co-op: the enemies' health while a partner is here (TRIAL) ---------------------------------
namespace {
constexpr u64 CoopBossMenuRva = BossTarget::MenuRva;       // the three boss bars' handles (as the melee's)
bool g_coop_boss_layout = false;
Coop::HpPolicy g_local_policy{66, 44};

void CoopHpSetup(u8* module, u64 size) {
    static bool done = false;
    if (done) {
        return;
    }
    done = true;
    g_coop_boss_layout = BossTarget::Verified(module, size);
    g_coop_turn_layout = Coop::Turn::Verified(module, size);
    // The v1 hello's bonuses, for older builds: none (coop_difficulty.h has the numbers of ours). The
    // old vr.ini coop_boss_hp_pct / coop_enemy_hp_pct are retired. VR_COOP_HP=<boss %>,<enemy %> for
    // tests.
    int boss = 0, enemy = 0;
    if (const char* env = std::getenv("VR_COOP_HP")) {
        int b, e;
        if (std::sscanf(env, "%d,%d", &b, &e) == 2) {
            boss = b;
            enemy = e;
        }
    }
    g_local_policy = {static_cast<u16>(std::clamp(boss, 0, 300)),
                      static_cast<u16>(std::clamp(enemy, 0, 300))};
}
} // namespace

bool CanApplyCoopHp() {
    return g_hp_installed && g_coop_boss_layout;
}

Coop::HpPolicy LocalCoopHpPolicy(std::size_t confirmed_guests) {
    // The native HP product may already include encounter-specific co-op effects.
    // Keep additive party scaling experimental until live boss tests measure both.
    static const bool per_guest = [] {
        const char* v = std::getenv("VR_COOP_HP_PER_GUEST");
        return v && std::strcmp(v, "1") == 0;
    }();
    return Coop::PartyHp(g_local_policy, confirmed_guests, per_guest);
}

namespace {
// Ordinary enemies, on the same 2 Hz tick as health. A busy mapping lock
// or an unavailable world does not consume a restoration pass.
void CoopTurnTick(unsigned percent) {
    namespace T = Coop::Turn;
    static T::Restoration restore;
    static int told = -1;
    if (!g_coop_turn_layout || !g_base || !restore.Needed(percent))
        return;
    T::Counts counts;
    const auto base = reinterpret_cast<uintptr_t>(g_base);
    const bool scanned = Core::Memory::Instance()->TryVisitCpuRanges([&](auto read, auto write) {
        return T::Scan(base, base + WorldChrManRva, base + CoopEnemyInsVtableRva, percent, counts,
                       read, write);
    });
    restore.Finish(percent, scanned, counts.written);
    if (counts.written && told != static_cast<int>(percent)) {
        told = static_cast<int>(percent);
        LOG_INFO(Core, "VR coop: enemies turn at {}% ({} awake, {} changed, {} left alone)",
                 percent, counts.awake, counts.written, counts.other);
    }
}
} // namespace

void CoopStaggerTick(unsigned classic_guests) {
    static Coop::Stagger::Table table;
    auto difficulty = Coop::CurrentDifficulty();
    if (!difficulty.guests && classic_guests) {
        difficulty = Coop::PolicyFor(Coop::Difficulty::Custom, classic_guests);
    }
    const unsigned guests = difficulty.guests;
    static Coop::DifficultyPolicy last{};
    if (last.preset != difficulty.preset || last.guests != difficulty.guests) {
        constexpr const char* names[] = {"Classic", "Normal", "Hard", "Nightmare"};
        Common::RenderDiagnostic::WriteCoop(fmt::format(
            "difficulty {} ({} confirmed guests)", names[static_cast<unsigned>(difficulty.preset)],
            difficulty.guests));
        last = difficulty;
    }
    Coop::Boss::Tick(g_base, CanApplyCoopHp(), difficulty, g_part_rates);
    CoopTurnTick(CanApplyCoopHp() ? difficulty.turning : 100);
    if ((!guests && !table.Active()) || !CanApplyCoopHp() || !g_base) return;
    // SoloParamRepository, as in bloodborne_lamps.cpp. Read the live table
    // again on each co-op health tick. Contention/loading retries next tick.
    Core::Memory::Instance()->TryVisitCpuRanges([&](auto read, auto write) {
        const auto repo = Read<uintptr_t>(g_base + 0x5540340);
        return table.Tick(repo, guests, read, write, difficulty.preset);
    });
}

void CoopEnemyHpTick(const Coop::HpPolicy* policy) {
    static Coop::EnemyHpScaling scaling;
    static Coop::BossHpHistory history;
    g_part_rates.count = 0;
    // `prev_on`: the boost as the last pass left it; `after`: passes still to run once it went off
    // (the healths brought back), then idle. (A review, 2026-12-09: the first form armed the
    // countdown on every pass and never went idle.)
    static bool prev_on = false;
    static int after = 0;
    if (!g_hp_installed || g_base == nullptr) {
        return;
    }
    static const bool hp_log = [] {
        const char* v = std::getenv("VR_COOP_HP_LOG");
        return v && std::strcmp(v, "1") == 0;
    }();
    static unsigned ticks = 0;
    const bool periodic = hp_log && ++ticks % 20 == 0;
    const bool on = policy && (policy->boss || policy->enemy);
    const bool probe_only = !on && !prev_on && after <= 0;
    if (probe_only && (!periodic || !g_coop_boss_layout)) {
        return; // Idle except for opt-in, read-only measurements of native boss HP.
    }
    if (!on && prev_on) {
        // A load may temporarily remove WorldChrMan. Stop consulting its old managers now;
        // the restoration passes resume once the native enemy list exists again.
        g_coop_hp_on.store(0, std::memory_order_release);
    }
    u8* const mgr = Read<u8*>(g_base + WorldChrManRva);
    u8* const blocks = Plausible(mgr) ? Read<u8*>(mgr + 0x08) : nullptr;
    if (!Plausible(blocks)) {
        g_coop_hp_on.store(0, std::memory_order_release); // No stale manager lookups during a load.
        history.SetWorld(0);
        return;
    }
    history.SetWorld(reinterpret_cast<u64>(mgr));
    const auto next = on ? *policy : Coop::HpPolicy{};
    scaling.Remember(next);
    const bool normalize = scaling.Normalizes();
    if (on)
        g_coop_rates.Begin();
    std::array<u32, 3> boss{};
    if (const u8* const menu = g_coop_boss_layout ? Read<const u8*>(g_base + CoopBossMenuRva) : nullptr;
        Plausible(menu)) {
        for (size_t i = 0; i < 3; ++i) {
            boss[i] = Read<u32>(menu + 0x165c + i * 0x14);
        }
    }
    u32 n = 0;
    int bosses = 0, raised = 0, lowered = 0, odd = 0;
    const s32 block_count = std::clamp(Read<s32>(blocks + 0x18), 0, 62);
    for (s32 block = 0; block < block_count + 2; ++block) {
        u8* const set = Read<u8*>(mgr + 0x850 + 8 * block);
        if (!Plausible(set)) {
            continue;
        }
        const s32 count = Read<s32>(set);
        u8* const entries = Read<u8*>(set + 0x08);
        if (count <= 0 || count > 0x4000 || !Plausible(entries)) {
            continue;
        }
        for (s32 slot = 0; slot < count; ++slot) {
            u8* const chr = Read<u8*>(entries + 0x38 * slot);
            if (!Plausible(chr) || Read<u8*>(chr) != g_base + CoopEnemyInsVtableRva) {
                continue;
            }
            u8* const data = DataModule(chr);
            const u64 manager = Read<u64>(chr + OffsetSpEffects);
            if (data == nullptr || !Plausible(reinterpret_cast<u8*>(manager))) {
                continue;
            }
            const u32 handle = Read<u32>(chr + 0x08);
            const s32 hp = Read<s32>(data + OffsetHp);
            const s32 max = Read<s32>(data + OffsetMaxHp);
            if (hp <= 0 || max <= 0) {
                continue;
            }
            const bool boss_bar = handle && (handle == boss[0] || handle == boss[1] || handle == boss[2]);
            if (probe_only && !boss_bar)
                continue;
            // Native co-op effects can outlive a boss bar across a phase change.
            const auto native = normalize ? NativeCoopHp(reinterpret_cast<u8*>(manager))
                                          : Coop::NativePartyHp::None;
            const bool native_boss = native == Coop::NativePartyHp::One || native == Coop::NativePartyHp::Two;
            const bool is_boss = boss_bar || (next.normalize_native &&
                (native_boss || Coop::Stagger::MappedBoss(Read<u32>(chr + 0x70))));
            const s32 base = Read<s32>(data + OffsetBaseMaxHp);
            const float product = g_max_hp_rate(reinterpret_cast<void*>(manager), false);
            if (is_boss && next.normalize_native && Coop::Stagger::LimbBoss(Read<u32>(chr + 0x70)))
                g_part_rates.Add(handle, product, native);
            const Coop::BossHpHistory::Actor actor{manager, reinterpret_cast<u64>(data), handle, base};
            auto change = scaling.Plan(base, product, {hp, max}, is_boss, on, native);
            if (!change && history.Matches(actor, max))
                change = scaling.Plan(base, product, {hp, max}, is_boss, on, native, true);
            if (!change) {
                ++odd;
            } else if (!probe_only && change->max != max &&
                       Coop::ReplaceHealth(data + OffsetHp, {hp, max}, *change)) {
                ++(change->max > max ? raised : lowered);
                if (is_boss || history.Matches(actor, max))
                    history.Remember(actor, on ? change->max : 0);
            }
            if (hp_log && is_boss && (periodic || (change && change->max != max))) {
                Common::RenderDiagnostic::WriteCoop(fmt::format(
                    "boss {:x} base={} native_rate={:.5f} normalized_effect={} bonus={}%, live={}/{} target={}/{} recognized={}",
                    handle, base, product, !next.normalize_native ? 0 :
                        native == Coop::NativePartyHp::One ? 7500 : native == Coop::NativePartyHp::Two ? 7501 : 0,
                    next.boss, hp, max, change ? change->hp : hp,
                    change ? change->max : max, change.has_value()));
            }
            if (on && change && g_coop_rates.Insert(manager,
                    {product, is_boss ? next.boss : next.enemy, next.boss, native, next.normalize_native})) {
                bosses += is_boss;
                ++n;
            }
        }
    }
    if (probe_only)
        return;
    if (on)
        g_coop_rates.Publish();
    g_coop_hp_on.store(on ? 1 : 0, std::memory_order_release);
    static u32 told_n = ~0u;
    static int told_bosses = -1;
    if (on != prev_on || raised + lowered > 0 || (on && (n != told_n || bosses != told_bosses)) ||
        periodic) {
        told_n = n;
        told_bosses = bosses;
        LOG_INFO(Core, "VR coop HP: the boost is {}: {} enemies ({} of them bosses); most health raised on {}, "
                       "brought back on {}, {} with a number that is not the game's sum (left alone)",
                 on ? "on" : "off", n, bosses, raised, lowered, odd);
    }
    if (on) {
        prev_on = true;
        after = 0;
        return;
    }
    // (A few more passes after it goes off, for enemies that wake late; then idle.)
    if (prev_on) {
        after = 6;
    }
    prev_on = false;
    if (--after == 0) {
        scaling = {}; // Don't carry a previous room's recognized maxima into another session.
        history.SetWorld(0);
    }
}

void InstallCoopEnemyHp(VAddr base, u64 size) {
    auto* const module = reinterpret_cast<u8*>(base);
    if (module == nullptr) {
        return;
    }
    if (!g_hp_installed) {
        // Flat builds need the HP product and incoming enemy hit hooks only.
        const bool wcm_ok = size > WorldChrManRva + 8 && ProvesWorldChrMan(module);
        g_base = module;
        try {
            if (!g_code) {
                g_code = std::make_unique<Xbyak::CodeGenerator>(2048);
            }
            g_hp_installed = InstallHpBonus(module, size, 0, wcm_ok);
            if (g_hp_installed && !VR::IsEnabled() && !g_offhand_installed) {
                g_flat_damage_only = true;
                g_offhand_installed = InstallOffhandDamage(module, size, 0, wcm_ok);
            }
        } catch (const Xbyak::Error& error) {
            LOG_ERROR(Core, "VR coop HP: code emission failed ({})", error.what());
        }
    }
    if (g_hp_installed) {
        CoopHpSetup(module, size);
    }
}

} // namespace VR::Bloodborne
