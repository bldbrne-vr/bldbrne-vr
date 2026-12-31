// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// Seamless co-op. Only while every player of the session runs a build of ours with it on (a
// 4-byte side packet, coop_pose.h EncodeSeamless); otherwise every game does what the plain game
// does. One exception: with Seamless co-op on, bells work where an area's boss is dead whoever the
// other player is (LiftBellRule, the user's choice 2026-12-12). Follows the findings of BBSC
// (github.com/CLSAMG22/BBSC, GPL-2.0-or-later), whose revive steps are ported here; every site
// was checked against the game file (CUSA03173 1.09).
//
// Step 1, a boss kill keeps the session. The boss clear is a chain of Lua steps:
//   BlockClear2 (0x13849A0): rewards, the boss bar reset, every member's slot marked "leaving"
//     (0x14EB860 -> GameData [0x553B130] +0xA9 + slot*2), event flags 4047 / 4000 / 4092 and
//     MenuMan +0x2F0 set.
//   BlockClear2_1 (0x1385470): with partners ([[GameMan]+0x16F8]+8 > 0) schedules BlockClear2_2 on
//     host and guest; with none the host runs SoloBlockClear (0x13859F0), whose Stop ends it.
//   BlockClear2_2 (0x1385760): the guest's reward, then BlockClear2_3 and BlockClear2_3Leave.
//   BlockClear2_3Leave (0x13858A0): CSMultiPlayMan::Stop (0x1ED07A0) + the remote cleanup.
//   BlockClear2_3 (0x1385930): MenuMan +0x2F0 = 0; host: flags 4047 / 4000 cleared; guest (chr
//     type 1): death pending, forced placement and the load home (0x1332BC0, 0x13CDE30).
// Kept: everyone skips _3Leave, the guest skips _3 and gets its unlocking part here instead.
//
// Step 2, a death keeps the session while a partner is up. The death script's last step
// (SoloPlayDeath_2 0x1381DE0 / PartyGhostDeath_2 0x13824C0, the guest's) still runs (its echo
// drop, its "YOU DIED"), but its reload call (0x13CDE30 at 0x1381EDE / 0x1382663) is skipped. The
// host's own death handler 0x18C49F0 removes every member and marks every slot leaving (calls at
// 0x18C4D7D / 0x18C4DAC / 0x18C4DBA): skipped. On a guest the host's death runs HostDead
// (0x1381870) and HostDead_1 (0x1381A60: the trip home): skipped while the guest is up. After a
// short wait the dead player gets up beside his partner: the local-player steps of the game's event
// revive 0x13CBAD0 without its Stop (BBSC's BbscRespawnInPlace). In a boss fight he stays down
// while a living partner's boss bar is up. Everyone down: the reload the step would have made.
// The partners' games stand his copy up again (BBSC's TickBbscRemoteRevive). The game's death
// script runs once a load, so a second death in the same load is caught by a watchdog.

#include "core/vr/bloodborne_seamless.h"
#include "core/vr/bloodborne_solo.h"
#include "core/vr/session_pause.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <vector>
#include <mutex>
#include <span>
#include <string>
#include <fmt/format.h>
#include <xbyak/xbyak.h>

#include "common/logging/log.h"
#include "common/render_diagnostic.h"
#include "core/libraries/network/sockets.h"
#include "core/libraries/np/friends/friends_coop.h"
#include "core/libraries/np/np_matching2/room_authority.h"
#include "core/memory.h"
#include "core/vr/coop_boss_ai.h"
#include "core/vr/coop_disconnect.h"
#include "core/vr/coop_down.h"
#include "core/vr/coop_guest_return.h"
#include "core/vr/coop_landing.h"
#include "core/vr/coop_flat_assist.h"
#include "core/vr/free_camera.h"
#include "core/vr/loading_tips.h"
#include "core/vr/coop_walls.h"
#include "core/vr/coop_early_hello.h"
#include "core/vr/bloodborne_evasion.h"
#include "core/vr/bloodborne_givekit.h"
#include "core/vr/bloodborne_heal.h"
#include "core/vr/bloodborne_menu.h"
#include "core/vr/bloodborne_vrtile.h"
#include "core/vr/bloodborne_pickup.h"
#include "core/vr/coop_cleric.h"
#include "core/vr/coop_loot.h"
#include "core/vr/coop_pickup.h"
#include "core/vr/bloodborne_coop.h"
#include "core/vr/visceral_clearance.h"
#include "core/vr/coop_password.h"
#include "core/vr/hook_util.h"
#include "core/vr/bloodborne_lamps.h"
#include "core/vr/lamp_travel.h"
#include "core/vr/near_code.h"
#include "core/vr/vr_session.h"

namespace VR::Bloodborne {
namespace {

using Hook::Plausible;
using Hook::Read;

constexpr u64 WorldChrRva = 0x553E878;  // +0x60: the main player; +0x30 / +0x38: the players
constexpr u64 GameManRva = 0x5556678;   // +0x08: loading; +0x16F8: the head count; +0x1520..
constexpr u64 GameDataRva = 0x553B130;  // +0x10: the slot records (0x6A0 each); +0x70; +0xA9
constexpr u64 MenuManRva = 0x5562878;   // +0x2F0 / +0x2DC: locks; +0x165C + i*0x14: boss bars
constexpr u64 EventStateRva = 0x553B0D8; // SetEventFlag panics while this or the flag man is null
constexpr u64 EventFlagManRva = 0x553B100;
constexpr u64 EventManRva = 0x553B108;  // [+0x10] +8: the event request (4: the death reload)
constexpr u64 LuaEventManRva = 0x553B0C8; // [+8] +0x8D: the Lua load wait
constexpr u64 SetEventFlagRva = 0x132E5A0;
constexpr u64 PickRespawnRva = 0x1332BC0;  // (unused, point): where a reload goes
constexpr u64 ReloadRva = 0x13CDE30;       // the death / warp reload (StageTransition)
constexpr u64 PlayAnimRva = 0x1A19F60, IdleWildRva = 0x4992C40; // (behaviour, L"Idle_wild")
constexpr u64 SetHpRva = 0x18BCD40;        // (chr, hp)
constexpr u64 RoleTableRva = 0x553D750;    // 0x80 bytes per role: +0x40..+0x4C the farewells (text ids)
constexpr u64 PhysicsResetRva = 0x18BCF30; // (chr, 1): a remote copy's place from its transform
constexpr u64 SessionRva = 0x5540290;    // +0x124: 3 = we host a session, 6 = we are a guest
constexpr u64 RulesRva = 0x553D6D0;      // +0x84: the summon reload phase (3: a load stays in it)
constexpr u64 MultiPlayManRva = 0x5540230; // +0x10..+0x18: the member tasks
constexpr u64 SetStateRva = 0x1E52560;   // (task, state): 4 = FirstSyncWait (re-creates his body)
constexpr u64 MemberIdEqualsRva = 0xCA1C70;
constexpr u64 RestoreTypeRva = 0x553B188; // [+4]: the type a phantom gets back at home
constexpr u64 SetPlaceMapRva = 0x156CF10, SetPlacePosRva = 0x156CF20, SetPlaceRotRva = 0x156CF40,
              SetPlaceWarpRva = 0x156CF60; // the forced (summoned) placement a load spawns at
constexpr s64 Second = 1'000'000'000;
constexpr s64 UnlockNs = 20 * Second;
constexpr s64 DeathUnlockNs = 15 * Second;
constexpr s64 KeptLatchNs = 60 * Second; // BlockClear2_1 to its last step: a few seconds
// Down this long from the moment his HP hit 0, then up where he died (the user, 2026-12-14: "if
// they die elsewhere, they stay down for 12 seconds, and 12 seconds later they get back up from
// the point where they died, if they fell off a cliff they spawn near the other player"); 15 s
// since (the user, later that day), 16 s since 2026-12-16 ("we should make the time be 16 seconds
// (up from 15)"); never sooner than ReviveAfterStepNs after the death step (its
// body must have run on a dead player). Up with 30% of his HP ("when we get up, we should have 30%
// of health"); after everyone fell, at the host's lamp, all of it (as the game's own death).
constexpr s32 UpHpPercent = 30;
constexpr s64 ReviveAfterStepNs = 1 * Second;
constexpr s64 RepeatDeathNs = 3'500'000'000; // a death with no step of its own (same load)
// Everyone down (the user, 2026-12-14: "If all players die, respawn back at the lamp and world and
// boss get cleared"): the host's own death reload after WipeAfterNs, kept as a session's load; each
// guest waits for it, gets up and follows him there (a load of the map: its enemies back too).
constexpr s64 WipeAfterNs = 3 * Second;

enum Tag : int {
    ClearFirst, ClearLeave, ClearHome, // step 1
    StepSolo, StepGhost, HostDead, HostDead1, BossFailed, // entries
    ReloadSolo, ReloadGhost, KickRemove, KickTwin, KickLeaving, // call sites
    StageEntry, CharCreate, LampEntry, // step 3: every load; a load made our character; a lamp
    StopStage, StopHelper, StopUpdate, StopFlow, StopTaskDtor, StopMatch, // CSMultiPlayMan::Stop
    CleanStage, CleanHelper, CleanUpdate, CleanMatch, DropTasks, // their cleanups
    EventText, // the game's multiplayer notes on screen (0x1BFFE80: text id, 0)
    ReturnHome, // restore the visiting hunter's placement and character type
    TagCount
};
enum class Kind { Entry, Call, Jmp }; // Jmp: a tail call (a skip returns from its function)
struct Site {
    u64 rva;
    Kind kind;
    std::array<u8, 14> sig; // Entry: the first 6 bytes are replayed; Call: E8 rel32
    u64 target;             // Call: where the call went
    const char* name;
};
constexpr std::array<Site, TagCount> Sites{{
    {0x1385470, Kind::Entry, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x89, 0xF3}, 0, "BlockClear2_1"},
    {0x13858A0, Kind::Entry, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x48, 0x8B, 0x05, 0xC7}, 0, "BlockClear2_3Leave"},
    {0x1385930, Kind::Entry, {0x55, 0x48, 0x89, 0xE5, 0x53, 0x50, 0x48, 0x8B, 0x05, 0x3B, 0xCF, 0x1D, 0x04, 0xC7}, 0, "BlockClear2_3"},
    {0x1381DE0, Kind::Entry, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x49, 0x89, 0xFE, 0x48}, 0, "SoloPlayDeath_2"},
    {0x13824C0, Kind::Entry, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x49, 0x89, 0xFE, 0x48}, 0, "PartyGhostDeath_2"},
    {0x1381870, Kind::Entry, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x50, 0x49, 0x89, 0xF6, 0x49}, 0, "HostDead"},
    {0x1381A60, Kind::Entry, {0x55, 0x48, 0x89, 0xE5, 0x53, 0x50, 0x48, 0x8D, 0x05, 0x6B, 0x96, 0x1B, 0x04, 0x48}, 0, "HostDead_1"},
    {0x138B2D0, Kind::Entry, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x89, 0xF3}, 0, "Failed_BossAreaMission"},
    {0x1381EDE, Kind::Call, {0xE8, 0x4D, 0xBF, 0x04, 0x00}, 0x13CDE30, "SoloPlayDeath_2 reload"},
    {0x1382663, Kind::Call, {0xE8, 0xC8, 0xB7, 0x04, 0x00}, 0x13CDE30, "PartyGhostDeath_2 reload"},
    {0x18C4D7D, Kind::Call, {0xE8, 0x2E, 0x00, 0x59, 0x00}, 0x1E54DB0, "host death: RemoveMember"},
    {0x18C4DAC, Kind::Call, {0xE8, 0x9F, 0x02, 0x59, 0x00}, 0x1E55050, "host death: the second list"},
    {0x18C4DBA, Kind::Call, {0xE8, 0xA1, 0x6A, 0xC2, 0xFF}, 0x14EB860, "host death: slots leaving"},
    {0x13CDE30, Kind::Entry, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x50}, 0, "StageTransition"},
    {0x178D9C0, Kind::Entry, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48}, 0, "a load makes the character"},
    {0x13CDF30, Kind::Entry, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x83, 0xEC, 0x38, 0x89}, 0, "lamp travel"},
    {0x13CDEF6, Kind::Call, {0xE8, 0xA5, 0x28, 0xB0, 0x00}, 0x1ED07A0, "StageTransition: Stop"},
    {0x13CDDF5, Kind::Call, {0xE8, 0xA6, 0x29, 0xB0, 0x00}, 0x1ED07A0, "stage helper: Stop"},
    {0x193C657, Kind::Call, {0xE8, 0x44, 0x41, 0x59, 0x00}, 0x1ED07A0, "stage update: Stop"},
    {0x1939876, Kind::Call, {0xE8, 0x25, 0x6F, 0x59, 0x00}, 0x1ED07A0, "stage flow: Stop"},
    {0x19471B1, Kind::Call, {0xE8, 0xEA, 0x95, 0x58, 0x00}, 0x1ED07A0, "stage task end: Stop"},
    {0x13809B7, Kind::Call, {0xE8, 0xE4, 0xFD, 0xB4, 0x00}, 0x1ED07A0, "OnMatchingCheck: Stop"},
    {0x13CDF17, Kind::Call, {0xE8, 0xF4, 0x0D, 0x1F, 0x00}, 0x15BED10, "StageTransition: cleanup"},
    {0x13CDE26, Kind::Jmp, {0xE9, 0xE5, 0x0E, 0x1F, 0x00}, 0x15BED10, "stage helper: cleanup"},
    {0x193C689, Kind::Call, {0xE8, 0x82, 0x26, 0xC8, 0xFF}, 0x15BED10, "stage update: cleanup"},
    {0x13809E8, Kind::Jmp, {0xE9, 0x23, 0xE3, 0x23, 0x00}, 0x15BED10, "OnMatchingCheck: cleanup"},
    {0x1947207, Kind::Call, {0xE8, 0x24, 0xD6, 0x50, 0x00}, 0x1E54830, "stage task end: member tasks"},
    {0x1BFFE80, Kind::Entry, {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48}, 0, "event text"},
    {0x138A4A0, Kind::Entry, {0x55, 0x48, 0x89, 0xE5, 0x53, 0x50, 0x48, 0x8D, 0x05, 0x1B, 0x0C, 0x1B, 0x04, 0x48}, 0, "return to own world"},
}};
constexpr std::size_t Replayed = 6;

u8* g_base = nullptr;
// A code address the game's own (a vtable slot read from a character being torn down may not be).
bool InEboot(u64 a) {
    return g_base != nullptr && a > reinterpret_cast<u64>(g_base) && a - reinterpret_cast<u64>(g_base) < 0x5700000;
}
std::unique_ptr<Xbyak::CodeGenerator> g_code;
// Set by Decide for the stub: skip the step (return at once) or the call (return 0).
std::array<u8, TagCount> g_skip{};

std::atomic<bool> g_active{false}; // every player here keeps sessions (SeamlessNotePeers)
std::mutex g_seen_mutex;
std::array<VR::Coop::SeamlessSeen, 8> g_seen{};

// Game thread from here on (the Lua steps, the death handler and the coop tick all run on it).
VR::Coop::PartnerLife g_life{}; // the partners' last words (SeamlessNotePeers)
s64 g_kept_until = 0;     // BlockClear2_1 kept this clear: its later steps follow
s64 g_unlock_until = 0;   // the unlock window after a kept clear
bool g_unlock_guest = false;
s64 g_death_unlock_until = 0; // after a revive (ours or a partner's), the death's locks
bool g_flag4047_done = false;
s64 g_unlock_next = 0;
u8* g_count_fix = nullptr; // the head count set for one boss clear, put back on the next tick
s32 g_count_old = 0, g_count_set = 0;

// One death of ours, kept.
struct Death {
    bool kept{};
    bool step{};      // its death step ran (the reload's destination is picked)
    bool boss{};      // a boss fight when he died
    bool fall{};
    bool unsupported{}; // failed footing check without a native fall flag
    bool placed{}; // still down, waiting for the game to process the move off the death plane
    CoopDown::ReviveTimer timer{};
    s64 wipe_since{};
    s64 apart_since{}; // no living partner in this world to get up beside (his load, or gone)
    int tries{};
    bool told_wait{};
    bool wipe{};       // everyone down: back at the host's lamp together (a guest waits for his load)
    s64 wipe_at{};     // (the wipe began)
    u8 wipe_loads{};   // (a guest: the host's load count then; his next one is the trip to the lamp)
    bool wipe_all{};   // everyone fell (up with all his HP, as the game's death); else 30%
};
Death g_death{};
// Where he last stood alive (DeathTick, every game update in VR, every 0.5 s on the flat screen):
// where he gets up after a death that was not a fall.
struct Spot {
    bool valid{};
    std::array<float, 4> pos{}, rot{};
};
Spot g_alive_spot{}, g_death_spot{};
void ResetVials(bool keep_receipts = false);
void DeclineHeals();
void ClearEarlyAid();
CoopVial::Queue<CoopVial::Heal, 3> g_heals;
void ApplyEarlyVials(s64 now, bool reject = false);
// Blood Vials given to us while down before our countdown began (the death step comes a few
// seconds after 0 HP: mock vial1 12-14, a vial in that gap was lost): apply once the countdown starts.
int g_early_vials = 0;
// The bell can reach us between losing our last HP and the death step.
// Keep only the identity of the hit, never a projectile or a live area.
CoopDown::PendingBells g_early_bells;
void ApplyChoirBell(s64 now);
// Down, we saw everyone else down too (their words), at any moment since we fell: a trip of the
// host's then is his reload after the wipe (up with all our HP), not a lamp of his (30%).
bool g_saw_all_down = false;
s64 g_dead_since = 0;          // the main player at 0 HP since (the watchdog)
u8 g_dead_loads = 0;           // (a guest: the host's kept-load count when we fell; a trip of his since: we follow)
s64 g_step_ns = 0;             // the last death step's start
// No death step comes for our next death in this load: a death was kept since the last load (the
// script does not run twice), or we are a guest and a boss was cleared in it (it does not run at
// all then: found 2026-12-24, a guest who died after the boss lay there for good).
bool g_kept_this_load = false;
s64 g_bar_seen_ns = 0, g_boss_failed_ns = 0;
bool g_host_dead_told = false;
bool g_kick_told = false;

// Keep the session history for teardown/recovery even after a new player or a
// timeout suspends permission to carry it through another load.
VR::Coop::SeamlessParty g_party;
bool g_session = false;
bool g_latched = false;
bool g_death_pair = false; // surviving pair, never enough to authorize boss clears
bool g_no_latch = false; // a guest whose host left for his Dream: that session ends as in the game
s64 g_unlatch_since = 0;
bool g_keep_crossing = false; // paired stage update calls on the game thread
bool g_keep_load = false;     // this load keeps the session (StageTransition's entry decided)
bool g_vanilla_reload = false; // our own ReloadNow: the session ends as in the game
bool g_was_loading = false;
s64 g_load_end_ns = 0;
// The hunter a kept load left behind (StageEntry), and when: a new one of ours ends that load too.
// A lamp of the same map (the VR lamp menu's travel, Central Yharnam to the Great Bridge, run
// 2026-12-13) is a load the loading flag is never seen up for: it was never counted, and the guest
// never followed.
// The player update also checks this marker before returning a declined vial.
std::atomic<u8*> g_load_from{nullptr};
s64 g_load_from_at = 0;
bool g_reinsert_pending = false;
s64 g_alive_since = 0;
u8 g_loads = 0;               // loads finished in this session (the host's count goes to guests)
std::atomic<bool> g_kept_flag{false}; // SeamlessKept(), any thread
s64 g_keep_until = 0;                 // a kept load's tail (its Stop sites may come late)
// The host's last word (receive thread writes under g_seen_mutex).
VR::Coop::HostTravel g_host;
// Only a successful lamp action can tag the next kept stage transition.
// The pending action and received announcement are under g_seen_mutex.
VR::Coop::LampTrip g_lamp_pending{}, g_lamp_sent{}, g_lamp_received{};
s64 g_lamp_at{}, g_lamp_sent_at{}, g_lamp_received_at{};
// The guest's following.
VR::Coop::GuestFollow g_follow{};
// The room's host while we are a guest in his room, (addr << 16) | port in network order, from
// the game's room authority (game thread, twice a second): his world and whereabouts are taken
// from him alone (a late packet of another game, or of a session before this one, is not his).
std::atomic<u64> g_host_ep{0};
// The host's word number, his whereabouts and his dream word alike: a dream word older than his
// last whereabouts (a late one of the session before a rejoin) is not taken (code review 12-12).
std::atomic<u8> g_follow_seq{0};
// Our room (the game's room authority, game thread, twice a second; 0 when in none): the host's
// words carry it, a guest takes only those of the room he is in.
std::atomic<u64> g_room_id{0};
s64 g_last_regroup = 0;
std::atomic<u64> g_regroup_room{0};
std::atomic<s64> g_regroup_time{0};
std::atomic<const char*> g_regroup_notice{nullptr};
std::atomic<u64> g_guest_clears{};
// A host's Dream trip: how many players we were (ours too), so his bell rings until all are back.
int g_rejoin_party = 2;
u64 g_rejoin_origin = 0; // lost Friends room, zero for a Dream trip
s64 g_confirm_guests_at = 0;
VR::Coop::HostRejoinWait g_host_wait{};
bool g_rejoin_met = false; // a partner back already (said once)
s32 g_saved_type = -1, g_saved_restore = -1;
bool g_type_swapped = false;

// The guest's own-world save snapshot, kept out of PartyGhostDeath_2's reach (BBSC: it frees it,
// the reload home would rebuild it; a kept death does not go home).
struct Stash {
    bool held{};
    u32 v1690{};
    u64 v1698{};
    u32 v16b0{};
    u64 v16b8{};
};
Stash g_stash{};

s64 NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool LocalOn() {
    static const bool on = [] {
        if (const char* v = std::getenv("VR_COOP_SEAMLESS"); v != nullptr && *v != 0) {
            return std::strcmp(v, "0") != 0;
        }
        return VR::GetSettings().coop_seamless;
    }();
    return on;
}

template <typename T>
void Write(u8* address, T value) {
    std::memcpy(address, &value, sizeof(T));
}

u8* GameMan() {
    return Read<u8*>(g_base + GameManRva);
}

u8* MainPlayer() {
    u8* const world = Read<u8*>(g_base + WorldChrRva);
    return Plausible(world) ? Read<u8*>(world + 0x60) : nullptr;
}

s32 LocalType() {
    u8* const chr = MainPlayer();
    return Plausible(chr) ? Read<s32>(chr + 0x78) : -1;
}

u8* ChrData(u8* chr) {
    u8* const mods = Plausible(chr) ? Read<u8*>(chr + 0x3B0) : nullptr;
    return Plausible(mods) ? Read<u8*>(mods + 0x20) : nullptr;
}

s32 ChrHp(u8* chr) {
    u8* const data = ChrData(chr);
    return Plausible(data) ? Read<s32>(data + 0xF8) : -1;
}

bool MainAlive() {
    return ChrHp(MainPlayer()) > 0;
}

bool Loading() {
    u8* const man = GameMan();
    return !Plausible(man) || man[0x08] != 0;
}

bool BarUp() {
    u8* const menu = Read<u8*>(g_base + MenuManRva);
    if (!Plausible(menu)) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        const u32 boss = Read<u32>(menu + 0x165C + i * 0x14);
        if (boss != 0 && boss != 0xFFFFFFFF) {
            return true;
        }
    }
    return false;
}

void SetFlag(u32 flag, u8 value) {
    if (Read<u64>(g_base + EventStateRva) == 0 || Read<u64>(g_base + EventFlagManRva) == 0) {
        return;
    }
    using SetEventFlag = u64(PS4_SYSV_ABI*)(u64, u32, u8);
    reinterpret_cast<SetEventFlag>(g_base + SetEventFlagRva)(0, flag, value);
}

// The players of this world (WorldChrMan's list), the main one first or not at all.
template <typename F>
void ForEachPlayer(F&& f) {
    u8* const world = Read<u8*>(g_base + WorldChrRva);
    if (!Plausible(world)) {
        return;
    }
    const s32 count = Read<s32>(world + 0x30);
    u8* const entries = Read<u8*>(world + 0x38);
    if (count <= 0 || count > 64 || !Plausible(entries)) {
        return;
    }
    for (s32 i = 0; i < count; ++i) {
        u8* const chr = Read<u8*>(entries + 0x38 * i);
        if (Plausible(chr)) {
            f(chr);
        }
    }
}

struct Transform {
    std::array<float, 4> pos{}, rot{};
};

// [[[[chr+0x58]+8]+0x3B0]+0x68]: +0x1E0 position, +0x1D0 rotation (BBSC ReadCharacterTransform;
// the block the game's physics reset 0x18BCF30 reads).
bool ReadTransform(u8* chr, Transform& t) {
    u8* p = Plausible(chr) ? Read<u8*>(chr + 0x58) : nullptr;
    for (const u32 offset : {0x08u, 0x3B0u, 0x68u}) {
        p = Plausible(p) ? Read<u8*>(p + offset) : nullptr;
    }
    if (!Plausible(p)) {
        return false;
    }
    std::memcpy(t.pos.data(), p + 0x1E0, 16);
    std::memcpy(t.rot.data(), p + 0x1D0, 16);
    bool zero = true;
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(t.pos[i]) || std::abs(t.pos[i]) > 20000.0f) {
            return false;
        }
        zero = zero && t.pos[i] == 0.0f;
    }
    return !zero;
}

// Us and our co-op partners here (hosts and guests, not invaders): a Dream trip's party.
int CoopPlayers() {
    int players = 0;
    ForEachPlayer([&](u8* chr) {
        const s32 type = Read<s32>(chr + 0x78);
        players += type == 0 || type == 1;
    });
    return players;
}

// Snapshot the live allies only when a placement is due. Don't keep
// character pointers across a load or the two steps of a fall revival.
struct Partners {
    std::array<Transform, VR::Coop::MaxGuests> hunters{}; // the host first, if he is up
    unsigned count{};
    bool host{};
    // Where the others stand, for a place beside the host.
    std::array<CoopLanding::Position, VR::Coop::MaxGuests> spots{};
    std::span<const CoopLanding::Position> BesideHost() {
        unsigned n = 0;
        for (unsigned i = 1; host && i < count; ++i)
            spots[n++] = hunters[i].pos;
        return std::span<const CoopLanding::Position>(spots).first(n);
    }
};

Partners LivingPartners() {
    Partners out{};
    u8* const main = MainPlayer();
    ForEachPlayer([&](u8* chr) {
        if (chr == main || out.count == out.hunters.size())
            return;
        const s32 type = Read<s32>(chr + 0x78);
        if (type != 0 && type != 1)
            return;
        u8* const control = Read<u8*>(chr + 0x58);
        if (!Plausible(control) || (Read<u16>(control + 0x114) & 1) || ChrHp(chr) <= 0 ||
            !ReadTransform(chr, out.hunters[out.count]))
            return;
        if (type == 0) {
            out.host = true;
            if (out.count)
                std::swap(out.hunters[0], out.hunters[out.count]);
        }
        ++out.count;
    });
    return out;
}

void StashSnapshot() {
    u8* const g = GameMan();
    if (g_stash.held || !Plausible(g) || g[0x1592] != 0) {
        return; // in his own world there is nothing to keep
    }
    g_stash = {true, Read<u32>(g + 0x1690), Read<u64>(g + 0x1698), Read<u32>(g + 0x16B0),
               Read<u64>(g + 0x16B8)};
    Write<u64>(g + 0x1698, 0); // the step frees only what is not null
    Write<u64>(g + 0x16B8, 0);
    LOG_INFO(Core, "VR seamless: the guest's own-world snapshot kept out of the death step");
}

void RestoreSnapshot() {
    u8* const g = GameMan();
    if (!g_stash.held || !Plausible(g)) {
        return;
    }
    const Stash s = g_stash;
    g_stash = {};
    if (Read<u64>(g + 0x1698) == 0 && Read<u64>(g + 0x16B8) == 0) {
        Write<u32>(g + 0x1690, s.v1690);
        Write<u64>(g + 0x1698, s.v1698);
        Write<u32>(g + 0x16B0, s.v16b0);
        Write<u64>(g + 0x16B8, s.v16b8);
        LOG_INFO(Core, "VR seamless: the guest's own-world snapshot put back");
    } else {
        LOG_WARNING(Core, "VR seamless: the snapshot slots were refilled meanwhile; not put back");
    }
}

// The reload the death step would have made (point_picked: the step chose where already). keep: the
// host's reload after everyone fell, a load of the session as a lamp trip is (the guests follow).
void ReloadNow(bool point_picked, const char* why, bool keep = false) {
    RestoreSnapshot();
    g_vanilla_reload = !keep; // (StageTransition's entry: else this load ends the session as usual)
    LOG_INFO(Core, "VR seamless: the death reload after all ({}{})", why, keep ? ", the session kept" : "");
    if (!point_picked) {
        using Pick = void(PS4_SYSV_ABI*)(u64, s32);
        reinterpret_cast<Pick>(g_base + PickRespawnRva)(0, -1);
    }
    using Reload = void(PS4_SYSV_ABI*)();
    reinterpret_cast<Reload>(g_base + ReloadRva)();
    // "Death pending": with it the load makes the new hunter whole. The game's death steps set it
    // here (0x1381EF9), but a death without its step has none, and the revive before this death
    // cleared it: he arrived at his lamp dead and died there again. (Not the other mark, +0x1520:
    // it sends the pick above to a stored place, which only a guest's trip has.)
    if (u8* const data = Read<u8*>(g_base + GameDataRva); Plausible(data)) {
        data[0x70] = 1;
    }
}

void ArmDeathUnlock(s64 now) {
    g_death_unlock_until = now + DeathUnlockNs;
    g_flag4047_done = false;
    g_unlock_next = 0;
}

// The character's own warp (vtable +0x5F8), its transform also in GameMan +0x1450 / +0x1460.
void WarpTo(u8* g, u8* chr, u64 warp, const Transform& at) {
    alignas(16) std::array<float, 4> pos = at.pos, rot = at.rot;
    pos[3] = 1.0f;
    rot[3] = 0.0f;
    std::memcpy(g + 0x1450, pos.data(), 16);
    std::memcpy(g + 0x1460, rot.data(), 16);
    using Warp = void(PS4_SYSV_ABI*)(u8*, float*, float*, u32);
    reinterpret_cast<Warp>(warp)(chr, pos.data(), rot.data(), 1);
    chr[0x1E1] |= 2; // (the warp's own "warped" bit, as every other warp of ours)
}

bool LandingFloor(float x, float y, float z, float& ground) {
    Body::Vec3 normal{};
    float t{};
    constexpr float radius = 0.08f;
    if (SweepMapSphere({x, y + 0.7f, z}, {x, y - 0.7f, z}, radius, normal, t) !=
            MapSweep::Hit || t <= 0 || normal.y < 0.8f) {
        return false;
    }
    ground = y + 0.7f - 1.4f * t - radius;
    return true;
}

template <bool Travel = false>
bool LandingNear(CoopLanding::Position& pos, std::span<const CoopLanding::Position> occupied = {}) {
    const Body::Vec3 partner{pos[0], pos[1] + 0.9f, pos[2]};
    const auto clear = [&](float x, float y, float z) {
        return MapSpherePathClear(partner, {x, y + 0.9f, z}, 0.28f) &&
               MapSpherePathClear({x, y + 0.36f, z}, {x, y + 1.55f, z}, 0.28f);
    };
    // Prefer different sides when guests arrive together, even before the
    // others' positions have reached this client, including a returning guest in seat 5.
    return CoopLanding::Find(pos, LandingFloor, clear, occupied,
                             g_party.landing_order, Travel);
}

// The local-player steps of the game's event revive 0x13CBAD0 without its Stop (BBSC
// BbscRespawnInPlace, its order and fields), beside a living partner (or where he lies).
bool Revive(const char* why, const Partners& partners,
            const CoopLanding::Position* destination = nullptr) {
    u8* const g = GameMan();
    if (!Plausible(g) || g[0x08] != 0 || !Plausible(Read<u8*>(g_base + LuaEventManRva))) {
        return false; // a load or the title under way
    }
    u8* const chr = MainPlayer();
    u8* const world = Read<u8*>(g_base + WorldChrRva);
    u8* const control = Plausible(chr) ? Read<u8*>(chr + 0x58) : nullptr;
    u8* const mods = Plausible(chr) ? Read<u8*>(chr + 0x3B0) : nullptr;
    if (!Plausible(world) || !Plausible(control) || !Plausible(mods) ||
        (Read<u64>(control + 0x280) == 0 && Read<u64>(control + 0x80) == 0)) {
        return false; // not a physical character (the revive's own guard)
    }
    // The Great Bridge death plane leaves GameMan +0x1523 clear. Reusing the
    // last living transform there revives the guest inside the kill volume.
    if (!g_death.placed || g_death.wipe) {
        const bool native_fall = g_death.fall && !g_death.unsupported;
        g_death.fall = CoopLanding::NeedsPartner(g_death.wipe, native_fall, g_death_spot.valid,
                                                 g_death_spot.pos, LandingFloor);
        g_death.unsupported = g_death.fall && !native_fall;
    }
    Transform at{};
    const char* where = "beside his partner";
    if (destination) {
        // The native selector has already prepared the warp for the new map.
        at.pos = *destination;
        where = "loading beside the host";
    } else if (g_death.fall) {
        if (!CoopLanding::BesidePartner(at, partners.hunters, partners.count, LandingNear<true>)) {
            // An airborne last sample is not itself a landing. Only use nearby
            // verified footing, never the unsupported point or an explicit fall.
            if (!g_death.unsupported || !g_death_spot.valid)
                return false;
            at.pos = g_death_spot.pos;
            at.rot = g_death_spot.rot;
            if (!LandingNear<true>(at.pos))
                return false;
            where = "on checked ground near his last position";
        }
    } else if (g_death_spot.valid) {
        at.pos = g_death_spot.pos;
        at.rot = g_death_spot.rot;
        where = "where he died";
    } else if (partners.count) {
        at = partners.hunters[0];
    } else {
        if (!ReadTransform(chr, at))
            return false;
        where = "where he fell";
    }
    u8* const vtable = Read<u8*>(chr);
    const u64 warp = Plausible(vtable) ? Read<u64>(vtable + 0x5F8) : 0;
    const u64 reset = Plausible(vtable) ? Read<u64>(vtable + 0xA8) : 0;
    if (!InEboot(warp) || !InEboot(reset)) {
        return false;
    }
    if (g_death.fall) {
        if (!g_death.placed) {
            // The game can still kill a hunter on the first update after leaving
            // the death plane. Move while down, then recheck before restoring HP.
            WarpTo(g, chr, warp, at);
            g_death.placed = true;
            return false;
        }
        Transform landed{};
        if (!ReadTransform(chr, landed) || !(std::abs(landed.pos[1] - at.pos[1]) < 1.5f) ||
            !(std::abs(landed.pos[0] - at.pos[0]) < 1.5f) ||
            !(std::abs(landed.pos[2] - at.pos[2]) < 1.5f)) {
            // The move has not taken or the partner has left this level.
            // Keep the hunter down and use the existing bounded retry.
            g_death.placed = false;
            return false;
        }
    }
    // 1. opacity and scale back; 2. the warp.
    Write<u64>(chr + 0x208, 0x3F8000003F800000ull);
    if (!destination)
        WarpTo(g, chr, warp, at);
    // 3. out of the death animation.
    u8* const behaviour = Read<u8*>(mods + 0x30);
    if (Plausible(behaviour) && behaviour[0x384] != 0) {
        using Anim = void(PS4_SYSV_ABI*)(u8*, const u8*);
        reinterpret_cast<Anim>(g_base + PlayAnimRva)(behaviour, g_base + IdleWildRva);
    }
    // 4. the state reset, full HP, the death flags, drawn again.
    using Reset = void(PS4_SYSV_ABI*)(u8*);
    reinterpret_cast<Reset>(reset)(chr);
    // A death volume can leave gravity disabled until the next map load.
    // Restore it once on the local hunter, after landing and before HP.
    if (g_death.fall)
        chr[0x1E1] = CoopLanding::AfterRevive(chr[0x1E1], true);
    if (u8* const data = ChrData(chr); Plausible(data)) {
        using SetHp = void(PS4_SYSV_ABI*)(u8*, s32);
        const s32 max_hp = Read<s32>(data + 0xFC);
        const s32 hp_percent = destination && g_death.wipe_all ? 100 : UpHpPercent;
        reinterpret_cast<SetHp>(g_base + SetHpRva)(chr, std::max(1, max_hp * hp_percent / 100));
    }
    if (u8* const flags = Read<u8*>(control + 0x38); Plausible(flags)) {
        flags[0x48] &= 0xFC;
    }
    world[0x68] = 0;
    u8* const draw = Read<u8*>(mods + 0x58);
    if (u8* const state = Plausible(draw) ? Read<u8*>(draw + 0x28) : nullptr; Plausible(state)) {
        state[0x0C] = 1;
    }
    Write<u16>(control + 0x114, static_cast<u16>(Read<u16>(control + 0x114) & 0xFFFE));
    // 5. what the skipped reload resets: the death globals, the event state, the request 4
    //    (every later map change waits on it), flag 4000 (the death script's own "done" mark).
    //    Before a guest's trip both marks of his death step (0x13824C0) must be there: this one for
    //    the place, the game data's "death pending" so that the load makes the new hunter whole. A
    //    death without its step (g_kept_this_load) has none, and he arrived at the host's lamp
    //    dead (2026-12-24, four hunters down after a boss).
    g[0x1520] = destination ? 1 : 0;
    if (u8* const data = Read<u8*>(g_base + GameDataRva); destination && Plausible(data)) {
        data[0x70] = 1;
    }
    g[0x1522] = 0;
    g[0x1523] = 0;
    g[0x1524] = 0;
    if (u8* const state = Read<u8*>(g_base + EventStateRva); Plausible(state, 4)) {
        Write<s32>(state, 0);
    }
    if (u8* const man = Read<u8*>(g_base + EventManRva); Plausible(man)) {
        u8* const request = Read<u8*>(man + 0x10);
        if (Plausible(request) && Read<s32>(request + 8) == 4) {
            Write<s32>(request + 8, 0);
        }
    }
    SetFlag(4000, 0);
    RestoreSnapshot();
    ArmDeathUnlock(NowNs());
    LOG_INFO(Core, "VR seamless: up again ({}), {} at ({:.2f}, {:.2f}, {:.2f}), hp {}", why, where,
             at.pos[0], at.pos[1], at.pos[2], ChrHp(chr));
    return true;
}

s32 SessionState() {
    u8* const s = Read<u8*>(g_base + SessionRva);
    return Plausible(s) ? Read<s32>(s + 0x124) : -1;
}

u32 CurrentMap() {
    u8* const chr = MainPlayer();
    return Plausible(chr) ? Read<u32>(chr + 0x3F8) & 0xFFFF0000u : 0;
}

// The member tasks (MultiPlayMan [0x5540230] +0x10 .. +0x18), at most 16.
template <typename F>
void ForEachTask(F&& f) {
    u8* const man = Read<u8*>(g_base + MultiPlayManRva);
    if (!Plausible(man)) {
        return;
    }
    u8* const begin = Read<u8*>(man + 0x10);
    u8* const end = Read<u8*>(man + 0x18);
    if (!Plausible(begin) || end < begin || end - begin > 16 * 8) {
        return;
    }
    for (u8* slot = begin; slot < end; slot += 8) {
        if (u8* const task = Read<u8*>(slot); Plausible(task)) {
            f(task);
        }
    }
}

// The compare at 0xCA1C70 reads [id+8] and calls through that object's vtable (BBSC: check it all).
bool ValidMemberId(u8* id) {
    u8* const lock = Plausible(id) ? Read<u8*>(id + 0x08) : nullptr;
    u8* const vtable = Plausible(lock) ? Read<u8*>(lock) : nullptr;
    return Plausible(vtable);
}

bool TaskHasBody(u8* task) {
    using Equals = bool(PS4_SYSV_ABI*)(u8*, u8*);
    const auto equals = reinterpret_cast<Equals>(g_base + MemberIdEqualsRva);
    bool found = false;
    if (!ValidMemberId(task + 0xC8)) {
        return true; // (cannot tell: leave it alone)
    }
    ForEachPlayer([&](u8* chr) {
        found = found || (ValidMemberId(chr + 0x3D8) && equals(chr + 0x3D8, task + 0xC8));
    });
    return found;
}

// A member task in play (mode 1 or 2) whose hunter is gone (a load destroyed him): start its
// creation again (BBSC: +0xED |= 1 and SetState(task, 4), FirstSyncWait). only_stuck: only tasks
// waiting in CreateWait (6 / 6), the self-heal.
int RestartBodiless(bool only_stuck) {
    using SetState = void(PS4_SYSV_ABI*)(u8*, s32);
    const auto set_state = reinterpret_cast<SetState>(g_base + SetStateRva);
    int restarted = 0;
    ForEachTask([&](u8* task) {
        const s32 mode = Read<s32>(task + 0xE8);
        const s32 now_state = Read<s32>(task + 0x50), next_state = Read<s32>(task + 0x54);
        if ((mode != 1 && mode != 2) || now_state >= 9 ||
            (only_stuck && (now_state != 6 || next_state != 6)) || TaskHasBody(task)) {
            return;
        }
        task[0xED] |= 1;
        set_state(task, 4);
        ++restarted;
    });
    return restarted;
}

// A guest's load keeps his phantom type: the slot's pending type and the type a phantom gets
// back at home are his (BBSC: else the game rebuilds him as a host, type 0).
void KeepGuestType() {
    const s32 type = LocalType();
    if (type <= 0) {
        return;
    }
    if (u8* const slots = Read<u8*>(g_base + GameDataRva); Plausible(slots)) {
        Write<s32>(slots + 0x8C, type);
    }
    if (u8* const record = Read<u8*>(g_base + RestoreTypeRva); Plausible(record) && !g_type_swapped) {
        g_saved_restore = Read<s32>(record + 4);
        Write<s32>(record + 4, type);
        g_type_swapped = true;
    }
    g_saved_type = type;
}

// See GuestRoles. The host's PC alone is enough for his world; a guest's own puts it right for the
// others too.
void RolesTick() {
    // A Dream trip or character change has already forgotten this party, but
    // the native game can still report its old session during teardown.
    if (g_no_latch)
        return;
    const s32 state = SessionState();
    auto* const roles = g_party.RolesFor(state, g_session);
    if (!roles)
        return;
    u8* const data = Read<u8*>(g_base + GameDataRva);
    if (!Plausible(data))
        return;
    const auto keep = [&](std::size_t seat, u8* player) {
        if (!Plausible(player))
            return;
        const bool guest = VR::Coop::GuestRoles::Guest(Read<s32>(player + 0xA4), state == 3);
        const s32 role = roles->Lost(seat, Read<s32>(player + 0x10), guest, Read<s32>(player + 0x5D8));
        if (role == 0)
            return;
        Write<s32>(player + 0x5D8, role);
        static int told = 0; // (once a trip; never a line a frame, should the game insist)
        if (told < 50) {
            ++told;
            LOG_INFO(Core, "VR seamless: {} role {} put back after a load", seat < 4 ? "a guest's" : "our", role);
            Common::RenderDiagnostic::WriteCoop(
                fmt::format("{} role put back after a load", seat < 4 ? "a guest's" : "our"));
        }
    };
    if (u8* const others = Read<u8*>(data + 0x10); Plausible(others)) {
        for (std::size_t i = 0; i < 4; ++i)
            keep(i, others + i * 0x6A0);
    }
    // A guest's farewell can come when his hunter is gone already: the game then reads the host's row,
    // whose farewells are blank ("?ActionEventInfo?"). A cooperator's stand in for them.
    static bool farewells = false;
    if (!std::exchange(farewells, true)) {
        for (const u32 at : {0x40u, 0x44u, 0x48u}) {
            if (u8* const text = g_base + RoleTableRva + at; Read<s32>(text) == 0)
                Write<s32>(text, Read<s32>(text + VR::Coop::GuestRoles::Cooperator * 0x80));
        }
    }
    if (const u8* const g = GameMan(); state == 6 && Plausible(g) && !g[0x1592])
        keep(4, Read<u8*>(data + 0x08));
}

// The marks of a trip home that does not happen (0x1316640 and its like): they lock the player. A
// death sets the same ones, and takes care of them itself.
void ClearTripHome() {
    if (!MainAlive())
        return;
    SetFlag(4047, 0);
    if (u8* const state = Read<u8*>(g_base + EventStateRva); Plausible(state, 4) && Read<s32>(state) == 2)
        Write<s32>(state, 0);
    if (u8* const man = Read<u8*>(g_base + LuaEventManRva); Plausible(man)) {
        if (u8* const lua = Read<u8*>(man + 8); Plausible(lua))
            lua[0x8D] = 0;
    }
}

void PutTypeBack() {
    // (Only while still a guest in a session: back home as the host of his own world, he stays 0.)
    if (g_saved_type > 0 && LocalType() != g_saved_type && SessionState() == 6) {
        if (u8* const slots = Read<u8*>(g_base + GameDataRva); Plausible(slots)) {
            if (u8* const local = Read<u8*>(slots + 0x08); Plausible(local)) {
                Write<s32>(local + 0xA4, g_saved_type);
            }
        }
        if (u8* const chr = MainPlayer(); Plausible(chr)) {
            Write<s32>(chr + 0x78, g_saved_type);
        }
        LOG_INFO(Core, "VR seamless: our phantom type put back ({})", g_saved_type);
    }
    if (g_type_swapped) {
        if (u8* const record = Read<u8*>(g_base + RestoreTypeRva); Plausible(record)) {
            Write<s32>(record + 4, g_saved_restore);
        }
        g_type_swapped = false;
    }
    g_saved_type = -1;
}

VR::CoopDown::Transition g_transition;
bool g_to_nightmare = false;

void ApplyWorld(const char* why, u32 destination = 0);

// The guest's load into the host's map at his place (BBSC RequestBbscSessionWarp): the forced
// placement block, its setters, the selector, the summon reload phase 3, the load.
bool FollowLoad(const VR::Coop::Follow& to, bool last_try, bool revive = false) {
    u8* const g = GameMan();
    if (!Plausible(g)) {
        return false;
    }
    std::array<float, 4> pos{to.x, to.y, to.z, 1.0f};
    // Use a checked offset when the destination is already streamed. On a
    // different map only the native load can bring in the collision mesh.
    if (CurrentMap() == to.map) {
        auto partners = LivingPartners();
        if (!LandingNear<true>(pos, partners.BesideHost())) {
            // A streamed but obstructed destination is unsafe. Give the host
            // time to move. For an unstreamed area the native load comes first.
            Transform own{};
            if (!ReadTransform(MainPlayer(), own))
                return false;
            const float dx = own.pos[0] - to.x, dy = own.pos[1] - to.y, dz = own.pos[2] - to.z;
            const bool distant = dx * dx + dy * dy + dz * dz > 30.f * 30.f;
            const auto fallback = CoopLanding::TravelFallback(pos, distant, last_try, LandingFloor);
            if (fallback == CoopLanding::Fallback::Wait)
                return false;
            if (fallback == CoopLanding::Fallback::Host)
                LOG_INFO(Core, "VR seamless: no clear ground beside the host: last try, his own spot");
        }
    }
    const std::array<float, 4> rot{0.0f, to.heading, 0.0f, 0.0f};
    Write<u32>(g + 0x14C4, to.map);
    std::memcpy(g + 0x14D0, pos.data(), 16);
    std::memcpy(g + 0x14E0, rot.data(), 16);
    using Setter = void(PS4_SYSV_ABI*)(const void*);
    using Raise = void(PS4_SYSV_ABI*)();
    reinterpret_cast<Setter>(g_base + SetPlacePosRva)(g + 0x14D0);
    reinterpret_cast<Setter>(g_base + SetPlaceRotRva)(g + 0x14E0);
    reinterpret_cast<Setter>(g_base + SetPlaceMapRva)(g + 0x14C4);
    reinterpret_cast<Raise>(g_base + SetPlaceWarpRva)();
    using Select = bool(PS4_SYSV_ABI*)(u64, s32);
    // The selector replaces the death step's choice. On timeout, let the
    // game choose its normal respawn again.
    if (revive)
        g_death.step = false;
    const bool selected = reinterpret_cast<Select>(g_base + PickRespawnRva)(0, -1);
    if (!selected || Read<u32>(g + 0x0C) != to.map) {
        g[0x1520] = 0; // (no load follows: a leftover would send the next one there)
        LOG_WARNING(Core, "VR seamless: follow: the game picked map {:#x}, not {:#x}; no load",
                    Read<u32>(g + 0x0C), to.map);
        return false;
    }
    // Never stand a guest back up in a death volume while waiting for a
    // safe load. Only apply the host's world once the destination is accepted.
    if (revive && !Revive(g_death.wipe_all ? "everyone was down" : "host travelled while down",
                          {}, &pos)) {
        g[0x1520] = 0;
        return false;
    }
    ApplyWorld("before the follow load", to.map);
    if (u8* const rules = Read<u8*>(g_base + RulesRva); Plausible(rules)) {
        Write<s32>(rules + 0x84, 3);
    }
    g_to_nightmare = (CurrentMap() >> 24) == 24 && (to.map >> 24) == 34;
    if (g_latched && SessionState() == 6 && LocalType() == 1 && !g[0x1592])
        GuestReturn::Arm({Read<u32>(g + 0x1490), to.map, Read<u32>(g + 0x1528)});
    else
        GuestReturn::Arm();
    KeepGuestType();
    LOG_INFO(Core, "VR seamless: following the host into map {:#x} at ({:.1f}, {:.1f}, {:.1f})",
             to.map, pos[0], pos[1], pos[2]);
    using Reload = void(PS4_SYSV_ABI*)();
    reinterpret_cast<Reload>(g_base + ReloadRva)();
    return true;
}

// Our own warp in this map (the character's own warp, as the revive does).
bool WarpTo(const std::array<float, 4>& p) {
    u8* const chr = MainPlayer();
    u8* const vtable = Plausible(chr) ? Read<u8*>(chr) : nullptr;
    const u64 warp = Plausible(vtable) ? Read<u64>(vtable + 0x5F8) : 0;
    Transform own{};
    if (!InEboot(warp) || !ReadTransform(chr, own)) {
        return false;
    }
    alignas(16) std::array<float, 4> pos{p[0], p[1], p[2], 1.0f}, rot = own.rot;
    rot[3] = 0.0f;
    using Warp = void(PS4_SYSV_ABI*)(u8*, float*, float*, u32);
    reinterpret_cast<Warp>(warp)(chr, pos.data(), rot.data(), 1);
    chr[0x1E1] |= 2;
    return true;
}

// ---- The host's world state for the guest (step 3b) -------------------------------------------
// The game keeps every event flag in SprjEventFlagMan [0x553B100]: +0x1C flags a group (1000),
// +0x20 bytes a group (125), +0x24 groups, +0x28 their storage, +0x38 a std::map key -> node
// {+0x20 key, +0x28 kind (1: index into the storage at +0x30, 2: pointer at +0x30)} (BBSC, read
// against 0x13CF0E0 / 0x13CFD80 / 0x13CFCC0). The game keeps most of Yharnam loaded at once and
// every loaded block runs its events on the LOCAL flags, so a guest's copy of an area the host has
// cleared would kill the host's dead boss again in front of him (BBSC's testers, 2026-10-17). The
// host sends every block of every area in turn (coop_pose.h WorldChunk: kinds 1 / 6 / 7, never
// the item pickups), four blocks a second for 20 s after a map change or a new partner, then one;
// a guest writes the host's into his live table right before a follow load and when any load makes
// his character, before the new map's events run. His save is written from his own world's
// snapshot while he is a guest (0x156AA50, GameMan +0x1592 == 0), as in plain co-op.
u8* FlagGroup(u32 key) {
    u8* const man = Read<u8*>(g_base + EventFlagManRva);
    if (!Plausible(man) || Read<u32>(man + 0x1C) != 1000 || Read<u32>(man + 0x20) != VR::Coop::FlagGroupBytes) {
        return nullptr;
    }
    u8* const head = Read<u8*>(man + 0x38);
    if (!Plausible(head)) {
        return nullptr;
    }
    // MSVC std::map: node +0 left, +8 parent (the root, in the head), +0x10 right, +0x19 is-nil.
    u8* node = Read<u8*>(head + 0x08);
    u8* found = head;
    for (int depth = 0; depth < 64 && Plausible(node) && node[0x19] == 0; ++depth) {
        if (key <= Read<u32>(node + 0x20)) {
            found = node;
            node = Read<u8*>(node);
        } else {
            node = Read<u8*>(node + 0x10);
        }
    }
    if (found == head || Read<u32>(found + 0x20) != key) {
        return nullptr;
    }
    u8* storage = nullptr;
    switch (Read<s32>(found + 0x28)) {
    case 1: {
        const u32 slot = Read<u32>(found + 0x30);
        if (slot >= Read<u32>(man + 0x24)) {
            return nullptr;
        }
        storage = Read<u8*>(man + 0x28) + static_cast<u64>(slot) * VR::Coop::FlagGroupBytes;
        break;
    }
    case 2:
        storage = Read<u8*>(found + 0x30);
        break;
    default:
        return nullptr;
    }
    return Plausible(storage, 1) ? storage : nullptr;
}

bool SharedArea(u32 map) {
    const u32 area = map >> 24;
    return area != 21 && area != 29; // (the Dream is each player's own; Chalice maps are shared ids)
}

void SendBlock(u32 map, u16 snap, u8 sky) {
    std::array<u8, VR::Coop::WorldHeader + VR::Coop::ChunkGroups * VR::Coop::FlagGroupBytes> wire{};
    for (std::size_t first = 0; first < VR::Coop::BlockGroups; first += VR::Coop::ChunkGroups) {
        VR::Coop::WorldChunk c{map, snap, static_cast<u8>(first),
                               static_cast<u8>(std::min(VR::Coop::ChunkGroups, VR::Coop::BlockGroups - first))};
        c.room = static_cast<u32>(g_room_id.load(std::memory_order_relaxed));
        for (std::size_t i = 0; i < c.count; ++i) {
            if (u8* const g = FlagGroup(VR::Coop::BlockGroupKey(map, first + i)); g != nullptr) {
                std::memcpy(c.groups[i].data(), g, VR::Coop::FlagGroupBytes);
                c.present |= static_cast<u8>(1u << i);
            }
        }
        if (first + c.count == VR::Coop::BlockGroups) {
            c.present |= static_cast<u8>(sky << 6);
        }
        if (const std::size_t n = VR::Coop::EncodeWorld(c, wire.data(), wire.size()); n != 0) {
            Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(n));
        }
    }
}

void WorldSendTick(s64 now, int partners) {
    static u32 map_seen = 0;
    static std::vector<u32> blocks;
    static std::size_t next = 0;
    static s64 burst_until = 0, next_at = 0;
    static int partners_seen = 0;
    static u16 snap = 0;
    if (!g_latched || SessionState() != 3 || LocalType() != 0 || partners <= 0 || Loading()) {
        partners_seen = std::min(partners_seen, std::max(partners, 0));
        return;
    }
    if (now < next_at) {
        return;
    }
    next_at = now + Second;
    const u32 map = CurrentMap();
    if (map != map_seen) {
        map_seen = map;
        blocks.clear();
        next = 0;
        for (u32 area = 20; area <= 40; ++area) {
            for (u32 b = 0; b < 10; ++b) {
                const u32 candidate = (area << 24) | (b << 16);
                if (candidate != map && SharedArea(candidate) &&
                    FlagGroup(VR::Coop::BlockGroupKey(candidate, 0)) != nullptr) {
                    blocks.push_back(candidate);
                }
            }
        }
        burst_until = now + 20 * Second;
    }
    if (partners > partners_seen) {
        burst_until = now + 20 * Second; // a new partner needs every block before his next load
    }
    partners_seen = partners;
    const u8* const global = map && SharedArea(map) ? FlagGroup(9) : nullptr;
    const u8 sky = global ? VR::Coop::SkyCode(global[100]) : 0;
    const std::size_t per = std::min<std::size_t>(now < burst_until ? 4 : 1, blocks.size());
    for (std::size_t k = 0; k < per; ++k) {
        SendBlock(blocks[next++ % blocks.size()], ++snap, sky);
    }
    if (SharedArea(map)) {
        SendBlock(map, ++snap, sky);
    }
    static u32 told = 0;
    if (told != map) {
        told = map;
        LOG_INFO(Core, "VR seamless: our world state goes to the partner: this block and {} others",
                 blocks.size());
    }
}

// The guest's copy of the host's blocks (receive thread fills, game thread writes).
struct BlockSnap {
    u32 room{}; // (the host's room it came from: a snapshot never mixes chunks of two rooms)
    u16 snap{};
    u8 chunks{};
    u8 sky{};
    u32 present{};
    std::array<std::array<u8, VR::Coop::FlagGroupBytes>, VR::Coop::BlockGroups> groups{};
    s64 at{};
};
std::mutex g_world_mutex;
std::map<u32, BlockSnap> g_world_assembling, g_world_ready;

// Only the network thread publishes. Consume on the game thread, never in
// the packet handler. A follow load also checks the latest complete snapshot.
VR::Coop::HostSky g_sky;
std::atomic<bool> g_sky_pending{false};

void WorldChunkIn(const VR::Coop::WorldChunk& c, s64 now, u64 from, u64 room) {
    std::lock_guard lock(g_world_mutex);
    // ForgetSession may have cleared the tables while we waited for the lock.
    if (from != g_host_ep.load() || room != g_room_id.load() || !SharedArea(c.map))
        return;
    // (A late chunk of an older snapshot neither replaces a newer whole one nor breaks the one
    // being put together. A whole one past ApplyWorld's 120 s no longer counts: the 16-bit
    // number may have wrapped since.)
    if (const auto ready = g_world_ready.find(c.map); ready != g_world_ready.end() && ready->second.room == c.room &&
        now - ready->second.at <= VR::Coop::WorldHistoryNs && !VR::Coop::NewerSnap(c.snap, ready->second.snap)) {
        return;
    }
    BlockSnap& a = g_world_assembling[c.map];
    const bool stale = now - a.at > VR::Coop::WorldHistoryNs || a.room != c.room;
    if (a.chunks != 0 && !stale && a.snap != c.snap && !VR::Coop::NewerSnap(c.snap, a.snap)) {
        return;
    }
    if (a.snap != c.snap || a.chunks == 0 || stale) {
        a = BlockSnap{};
        a.room = c.room;
        a.snap = c.snap;
        a.at = now; // (when it was begun; made whole, when it was finished)
    }
    for (std::size_t i = 0; i < c.count; ++i) {
        a.groups[c.first + i] = c.groups[i];
        if ((c.present >> i) & 1) {
            a.present |= 1u << (c.first + i);
        }
    }
    if (c.first + c.count == VR::Coop::BlockGroups && c.count == 6) {
        a.sky = c.present >> 6;
    }
    a.chunks |= static_cast<u8>(1u << (c.first / VR::Coop::ChunkGroups));
    if (a.chunks == (1u << VR::Coop::BlockChunks) - 1) {
        a.at = now;
        if (g_sky.Observe(a.room, a.snap, a.sky, now))
            g_sky_pending.store(true, std::memory_order_release);
        g_world_ready[c.map] = a;
        g_world_assembling.erase(c.map);
    }
}

// Under g_world_mutex. The live flag table belongs to the host only
// while GameMan holds our own world's separate save snapshot.
void ApplySky(s64 now, u32 room) {
    if (const u8 sky = g_sky.ForRoom(room, now)) {
        if (u8* const global = FlagGroup(9)) {
            global[100] = VR::Coop::WithSky(global[100], sky);
            if (g_sky.TakeRise())
                g_transition.Queue(sky == 2 ? VR::CoopDown::Kind::Nightfall
                                           : VR::CoopDown::Kind::BloodMoon, now);
        }
    }
}

void SkyTick(s64 now) {
    if (!g_sky_pending.load(std::memory_order_acquire) ||
        SessionState() != 6 || LocalType() != 1 || Loading() || !MainAlive() ||
        ReturningToTitle())
        return;
    const u32 map = CurrentMap();
    if (!map || !SharedArea(map))
        return;
    u8* const gm = GameMan();
    if (!Plausible(gm) || gm[0x1592] != 0)
        return;
    std::lock_guard lock(g_world_mutex);
    g_sky_pending.store(false, std::memory_order_relaxed);
    // Amelia's night event watches these flags while the map is running.
    // Leave the Blood Moon to the next load, after Rom's cinematic.
    if (g_sky.sky == 2)
        ApplySky(now, static_cast<u32>(g_room_id.load()));
}

void ApplyWorld(const char* why, u32 destination) {
    // (Only in the host's world: GameMan +0x1592 is 0 there, as StashSnapshot reads it. In his own
    // world these flags would go into his own save.)
    u8* const gm = GameMan();
    if (!g_latched || SessionState() != 6 || !Plausible(gm) || gm[0x1592] != 0) {
        return;
    }
    const s64 now = NowNs();
    int blocks = 0, groups = 0, changed = 0;
    std::lock_guard lock(g_world_mutex);
    const u32 room = static_cast<u32>(g_room_id.load(std::memory_order_relaxed));
    for (const auto& [map, s] : g_world_ready) {
        if (now - s.at > VR::Coop::WorldHistoryNs || !SharedArea(map) || s.room != room) {
            continue; // (old, the Dream's or a Chalice's, or of a room before this one)
        }
        ++blocks;
        for (std::size_t i = 0; i < VR::Coop::BlockGroups; ++i) {
            if ((s.present >> i) & 1) {
                if (u8* const g = FlagGroup(VR::Coop::BlockGroupKey(map, i)); g != nullptr) {
                    if (std::memcmp(g, s.groups[i].data(), VR::Coop::FlagGroupBytes) != 0) {
                        std::memcpy(g, s.groups[i].data(), VR::Coop::FlagGroupBytes);
                        ++changed;
                    }
                    ++groups;
                }
            }
        }
    }
    // Yahar'gul checks the Blood Moon once when its door events start.
    // At character creation the current hunter may not have a map yet.
    if (!destination)
        destination = Read<u32>(gm + 0x0C);
    if (destination && SharedArea(destination))
        ApplySky(now, room);
    LOG_INFO(Core, "VR seamless: the host's world state written here ({}): {} blocks, {} flag groups, "
                   "{} of them different from ours",
             why, blocks, groups, changed);
}

// A host whose game counts no partner at the clear runs the solo clear, which ends the session
// (BBSC saw it after a Dream trip, 2026-10-20). With members in the session the count is set for
// this one call and put back on the next tick.
void GuardHeadCount(s32 type) {
    u8* const man = GameMan();
    u8* const pop = Plausible(man) ? Read<u8*>(man + 0x16F8) : nullptr;
    if (type != 0 || !Plausible(pop)) {
        return;
    }
    const s32 coop = Read<s32>(pop + 0x08);
    const s32 invaders = std::max(Read<s32>(pop + 0x0C), 0);
    const s32 guests = Read<s32>(pop + 0x18) - 1 - invaders;
    if (coop > 0 || guests <= 0 || guests > 3) {
        return;
    }
    Write<s32>(pop + 0x08, guests);
    g_count_fix = pop;
    g_count_old = coop;
    g_count_set = guests;
    LOG_WARNING(Core, "VR seamless: the game counts {} partner(s) at the boss clear with {} in the "
                      "session: set to {} for the clear (at 0 it runs the solo clear, which ends it)",
                coop, guests, guests);
}

bool Together(bool death_pair = false);
bool CanKeepSession(s64 now);

// The death step began: keep this death if a partner is up in this world. (Not the side channel
// alone: friends stay linked between two worlds after a Dream trip, and a lone death there was
// kept, "up again where he fell" with no penalty: soak 2026-12-11.)
void OnDeathStep(bool ghost, s64 now) {
    g_step_ns = now;
    // (A partner loading has no body here: a host's reload after everyone fell, his death step
    // before ours. The party still holds him: kept too, stress 12-14.)
    if (!Together() && !(g_latched && CanKeepSession(now))) {
        g_death = {};
        LOG_INFO(Core, "VR seamless: death ({}): {}: the game's own reload",
                 ghost ? "guest" : "host or alone",
                 !g_active.load(std::memory_order_relaxed) ? "not seamless" : "no partner in this world");
        return;
    }
    // (Nobody else up: kept too, and DeathTick's wipe takes everyone back to the host's lamp.)
    u8* const g = GameMan();
    g_death.kept = true;
    g_death.step = true;
    g_death.boss = now - g_bar_seen_ns < 10 * Second || now - g_boss_failed_ns < 10 * Second;
    g_death.unsupported = false;
    g_death.fall = Plausible(g) && g[0x1523] != 0;
    if (!g_death.wipe)
        g_death.timer.Start(g_dead_since != 0 ? g_dead_since : now);
    g_death.timer.Defer(now + ReviveAfterStepNs);
    g_kept_this_load = true;
    if (ghost) {
        StashSnapshot();
    }
    if (!g_life.any_alive) {
        LOG_INFO(Core, "VR seamless: death kept ({}): nobody else is up: all back to the host's lamp",
                 ghost ? "guest" : "host");
        return; // (DeathTick writes the wipe's note)
    }
    LOG_INFO(Core, "VR seamless: death kept ({}{}{}): no reload, up again {}",
             ghost ? "guest" : "host", g_death.boss ? ", a boss fight: after the boss" : "",
             g_death.fall ? ", a fall" : "", g_death.fall ? "beside the partner" : "where he died");
    if (!g_death.wipe) {
        Common::RenderDiagnostic::WriteCoop(g_death.boss ? "we died in a boss fight: down until the boss falls"
            : fmt::format("death step: up {} in {:.1f} s", g_death.fall ? "beside our partner" : "where we fell",
                          std::max<s64>(g_death.timer.until - now, 0) / 1e9));
    }
}

// ---- Each player's own Hunter's Dream, and back together (step 3c) ----------------------------
// A host's load into the Dream ends the session as in the game (StageEntry) after telling the
// guest ('B','F' dream); the guest lets his game send him home and goes on to his own Dream, where
// he levels up with his own Doll and save (the user, 2026-12-11). When the host leaves his Dream
// by a lamp, his friends hear of that lamp over the friends relay (there is no game link between
// two worlds); the guest travels to the same lamp in his own world when he has it lit, and both
// bells ring by themselves (the game's bell effects 9000 / 9005 on the hunter, no animation, no
// Insight) every 10 s for up to 5 minutes until the summon is made. Facts from Lantern (the
// effects, the character's add-effect call at vtable +0x3F0, the remove call 0x17E1D90).
constexpr u32 DreamLamp = 2102950;
constexpr u32 ChaliceArea = 29;
constexpr s32 HostBell = 9000, GuestBell = 9005;
constexpr u64 RemoveEffectRva = 0x17E1D90;
constexpr std::array<u8, 14> RemoveEffectSig{0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x50};
constexpr u64 GetEventFlagRva = 0x1399BF0; // (unused, flag) -> bool
bool g_rejoin = false, g_rejoin_host = false; // we left a kept session for the Dream
// After a rejoin with no summon: until then, the next Dream exit may still bring us together.
s64 g_rejoin_until = 0;
// (And never longer than 30 minutes from the Dream trip: a host who stays in his Dream, or stops
// playing, does not send his guest to a lamp, or ring his own bell, an hour later.)
s64 g_rejoin_since = 0;
VR::Coop::DisconnectWatch g_disconnect;
bool g_expected_end = false;
// The last kept session's room, our role in it and when it ended (whatever the cause): a partner
// who saw it end as a drop sends a "drop" note naming the room, and we then ring too (players,
// 2026-12-14: "once a player got booted, they got booted to their own world": only the side that
// saw the drop rang, so the other never searched).
u64 g_last_room = 0;
bool g_last_host = false;
s64 g_last_end_at = 0;
constexpr s64 DropNoteWindowNs = 120'000'000'000;
bool Rejoining(s64 now) {
    return g_rejoin && now - g_rejoin_since < 30 * 60 * Second && (g_rejoin_until == 0 || now < g_rejoin_until);
}
bool g_guest_to_dream = false;                // home first, then our own Dream
u32 g_exit_lamp = 0;
s64 g_exit_at = 0;
s32 g_ring = 0;   // the bell to ring once out in the world
s64 g_ring_since = 0, g_ring_next = 0;

bool Settled(s64 now) {
    return !Loading() && MainAlive() && g_alive_since != 0 && now - g_alive_since > 3 * Second;
}
// A rejoin's bell: 1 s after we stand (the user, 2026-12-15: "Can we make it feel seamless?"; the
// game's own sign and search take their 5 s and 3 s after it, mock dream1: 3 s of ours were spare).
bool RingReady(s64 now) {
    return !Loading() && MainAlive() && g_alive_since != 0 && now - g_alive_since > Second;
}

u8* EffectNode(u8* chr, s32 id) {
    u8* const fx = Plausible(chr) ? Read<u8*>(chr + 0x1C8) : nullptr;
    u8* node = Plausible(fx) ? Read<u8*>(fx + 8) : nullptr;
    for (int n = 0; n < 256 && Plausible(node); ++n, node = Read<u8*>(node + 0x58)) {
        if (Read<s32>(node + 0x40) == id) {
            return node;
        }
    }
    return nullptr;
}

bool RingBell(s32 id) {
    u8* const chr = MainPlayer();
    const s32 type = Plausible(chr) ? Read<s32>(chr + 0x78) : -1;
    if (ChrHp(chr) <= 0 || type < 0 || type > 31 || ((0x3006u >> type) & 1) != 0) {
        return false; // (dead, or a phantom already)
    }
    if (EffectNode(chr, id) != nullptr) {
        return true;
    }
    u8* const vtable = Read<u8*>(chr);
    const u64 add = Plausible(vtable) ? Read<u64>(vtable + 0x3F0) : 0;
    if (!InEboot(add)) {
        return false;
    }
    using Add = void(PS4_SYSV_ABI*)(u8*, u64, u8*, u64, u64, u64, u64, float, float, float, float, float);
    reinterpret_cast<Add>(add)(chr, static_cast<u64>(id), chr, 0, 1, 0, 0, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f);
    return EffectNode(chr, id) != nullptr;
}

void SilenceBell(s32 id) {
    u8* const chr = MainPlayer();
    u8* const node = EffectNode(chr, id);
    if (node == nullptr || std::memcmp(g_base + RemoveEffectRva, RemoveEffectSig.data(), RemoveEffectSig.size()) != 0) {
        return;
    }
    using Remove = void(PS4_SYSV_ABI*)(u8*, u8*, u64);
    reinterpret_cast<Remove>(g_base + RemoveEffectRva)(Read<u8*>(chr + 0x1C8), node, 1);
}

// "Allow connections" (vr.ini coop_allow_joins, the VR page's Co-op tab; the user, 2026-12-13: "ON
// any player using their bell + password can join. To make it easier without requiring the
// madman's knowledge"): out in the world, with room for one more, our Beckoning Bell rings by
// itself (the rejoin's effect 9000: no animation, no Insight), looked at again every 10 s. Quiet
// in the Hunter's Dream, under a boss bar (it is taken away there), as a phantom (RingBell), while
// a rejoin rings its own bell, and with the game offline. Bells rung by hand work as before.
constexpr bool AllowJoinsShown = false; // (hidden and off for now, see SeamlessNotePeers)
bool g_allow_rang = false;
s64 g_allow_next = 0;
void AllowJoinsTick(s64 now) {
    u8* const man = GameMan();
    const bool on = VR::GetSettings().coop_allow_joins && Plausible(man) && Read<u8>(man + 0x1590) != 0;
    const char* quiet = !on                         ? "Allow connections off"
                        : !Settled(now)             ? "loading or down"
                        : BarUp()                   ? "a boss fight"
                        : CurrentMap() >> 24 == 21  ? "the Hunter's Dream"
                        : g_ring != 0               ? "a rejoin rings"
                        : CoopPlayers() > static_cast<int>(VR::Coop::MaxGuests) ? "the world is full"
                                                    : nullptr;
    if (quiet != nullptr) {
        if (g_allow_rang) {
            g_allow_rang = false;
            if (!on || BarUp()) {
                SilenceBell(HostBell); // (a load or the Dream ends it by itself)
            }
            LOG_INFO(Core, "VR seamless: Allow connections: our bell is quiet ({})", quiet);
            Common::RenderDiagnostic::WriteCoop(fmt::format("Allow connections: our bell is quiet ({})", quiet));
        }
        return;
    }
    if (now < g_allow_next) {
        return;
    }
    g_allow_next = now + 10 * Second;
    if (RingBell(HostBell) && !g_allow_rang) {
        g_allow_rang = true;
        LOG_INFO(Core, "VR seamless: Allow connections: our Beckoning Bell rings by itself");
        Common::RenderDiagnostic::WriteCoop("Allow connections: our Beckoning Bell rings by itself");
    }
}

// Where the area's boss is dead the game gives the player a negative bell area (the Great Bridge
// after the Cleric Beast: -241109) and its bells do nothing: no search, no sign (soak 2026-12-11,
// a Dream rejoin at the Great Bridge made no bell request at all). With Seamless co-op on, the
// game's bell and summon decisions take such an area as allowed, for our rejoin bells and for the
// bells a player rings himself. Sites and meanings from BBSC (CLS_AMG, GPL-2.0-or-later,
// as read from it: its "eight game-owned Bell and status decisions" and the
// summon builder's four). With the first four alone the sign went down and the host's
// search found it every 10 s, but no summon was made (mock gbell1, 12-12). Of the item menu's four
// we take one, narrower than BBSC's: theirs also let the Beckoning Bell ring in the Hunter's Dream
// and the Small Resonant Bell skip every later check (a phantom already, the Dream); the Small
// Resonant Bell's menu check already asks the responder area check below.
// Our replacements keep every instruction start of the original (and the original keeps every one
// of ours), so a thread on any of these bytes when the switch flips still meets whole instructions.
struct BellEdit {
    const char* name;
    u64 rva;
    u8 size;
    std::array<u8, 16> original, lifted;
};
constexpr std::array<BellEdit, 9> BellEdits{{
    // The item menu's check 0x0157F200, the Beckoning Bell (goods 200): an area out of range
    // (negative: a boss dead; ja after cmp ebx,999999) skipped the area table and came out blocked
    // (0x0157F95E). It now jumps to 0x0157F944 instead, where items without an area rule store
    // "not blocked" (the same two stores as the allowed result at 0x0157F962). Areas in range
    // (the Hunter's Dream among them) still ask the table.
    {"beckoning menu area", 0x0157F8C8, 6, {0x0F, 0x87, 0x90, 0x00, 0x00, 0x00}, {0x0F, 0x87, 0x76, 0x00, 0x00, 0x00}},
    // The active bell updater 0x01506820: unsigned "area > limit" becomes signed (77 ja -> 7F jg),
    {"active bell range", 0x015068BB, 2, {0x77, 0x4A}, {0x7F, 0x4A}},
    // and its area flag result: blocked gives the Bell X (effect 9004); mov bl,al / xor bl,1
    // becomes mov bl,1 / a 3-byte nop.
    {"active bell area", 0x015068FC, 5, {0x88, 0xC3, 0x80, 0xF3, 0x01}, {0xB3, 0x01, 0x0F, 0x1F, 0x00}},
    // The responder search's area check 0x0191A750 (the Small Resonant Bell's sign): the native
    // table result kept for a negative area (sbb cl,cl / and cl,al -> jge fail / mov cl,al).
    {"responder area", 0x0191A8C3, 6, {0x18, 0xC9, 0x20, 0xC1, 0xEB, 0x02}, {0x7D, 0x04, 0x88, 0xC1, 0xEB, 0x02}},
    // The SOS status producer 0x0186FE40 (the Beckoning Bell's search): test al,al / mov r13d,-1 /
    // cmove r13d,ebx / shr r13d,31 (blocked or negative area = restricted) becomes r13d = 0:
    // nop2 / nop6 / nop4 / xor r13d,r13d (with a cs prefix to fill the shr's 4 bytes).
    {"sos status area", 0x018700D3, 16,
     {0x84, 0xC0, 0x41, 0xBD, 0xFF, 0xFF, 0xFF, 0xFF, 0x44, 0x0F, 0x44, 0xEB, 0x41, 0xC1, 0xED, 0x1F},
     {0x66, 0x90, 0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00, 0x0F, 0x1F, 0x40, 0x00, 0x2E, 0x45, 0x31, 0xED}},
    // The summon builder 0x01874710: the area/event validator's "boss dead" result (jne) and the
    // negative table event (js) no longer reject; each 6-byte jump becomes one 6-byte nop.
    {"summon boss dead", 0x018749E8, 6, {0x0F, 0x85, 0x48, 0x01, 0x00, 0x00}, {0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00}},
    {"summon negative event", 0x018749F0, 6, {0x0F, 0x88, 0x40, 0x01, 0x00, 0x00}, {0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00}},
    // The sign's area against ours (area / 10, signed): -241109 at the Great Bridge against the
    // sign's 241100 from the wire. The candidate check (jne -> one 6-byte nop) and the builder's
    // repeat of it (je -> jmp).
    {"sign area", 0x014B714A, 6, {0x0F, 0x85, 0xC0, 0x03, 0x00, 0x00}, {0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00}},
    {"summon area", 0x01874B79, 2, {0x74, 0x0D}, {0xEB, 0x0D}},
}};
int g_bell_rule = -1; // -1 not checked yet, 0 the game's, 1 lifted, 2 cannot (other bytes)

// Game thread (SeamlessNotePeers), the one that runs the bell updater and the SOS status.
void LiftBellRule(bool lift) {
    if (g_bell_rule == 2 || g_bell_rule == (lift ? 1 : 0) || g_base == nullptr) {
        return;
    }
    if (g_bell_rule < 0) {
        for (const auto& e : BellEdits) {
            const u8* const at = g_base + e.rva;
            if (std::memcmp(at, e.original.data(), e.size) != 0 && std::memcmp(at, e.lifted.data(), e.size) != 0) {
                LOG_WARNING(Core, "VR seamless: the game's bell code at {:#x} ({}) is not as expected ({}): "
                                  "bells keep the game's rule where a boss is dead",
                            e.rva, e.name, Hook::HexBytes(at, e.size));
                g_bell_rule = 2;
                return;
            }
            if (!Hook::MakeWritable(g_base + e.rva, e.size)) {
                LOG_WARNING(Core, "VR seamless: the bell code at {:#x} cannot be written", e.rva);
                g_bell_rule = 2;
                return;
            }
        }
    }
    for (const auto& e : BellEdits) {
        std::memcpy(g_base + e.rva, (lift ? e.lifted : e.original).data(), e.size);
        Hook::FlushCode(g_base + e.rva, e.size);
    }
    if (g_bell_rule >= 0 || lift) {
        LOG_INFO(Core, "VR seamless: bells {}", lift ? "work where a boss is dead (Seamless co-op)"
                                                     : "keep the game's rule again");
    }
    g_bell_rule = lift ? 1 : 0;
}

// The Beckoning Bell greyed out in the item menu where the area's boss is dead (the user,
// 2026-12-13: "I have 13 insight, why am I not able to ring the beckoning bell?? ... it's grayed
// out"). Past the range check above, the menu asks the area table (0x0131D7B0), and for an area
// whose boss is beaten the table's event flag (m28: 2800, set by the boss's completion) says
// blocked: the result is flipped at 0x0157F960 (xor al,1 -> "blocked"). As in shadp2p
// ("Beckoning inventory area flag ... Bell-only blocked
// result becomes allowed"), that becomes xor eax,eax: allowed. Only out in the world: in the
// Hunter's Dream (map 21) the game's rule stays, so no one is summoned into another's Dream. Both
// forms are one 2-byte instruction, so a thread on these bytes meets a whole instruction.
constexpr u64 BeckonFlagRva = 0x0157F960;
constexpr std::array<u8, 2> BeckonFlagOriginal{0x34, 0x01}, BeckonFlagLifted{0x31, 0xC0};
int g_beckon_flag = -1; // -1 not checked yet, 0 the game's, 1 lifted, 2 cannot (other bytes)

// Game thread (SeamlessNotePeers), the one that runs the item menu's checks.
void LiftBeckonFlag(bool lift) {
    if (g_beckon_flag == 2 || g_beckon_flag == (lift ? 1 : 0) || g_base == nullptr) {
        return;
    }
    u8* const at = g_base + BeckonFlagRva;
    if (g_beckon_flag < 0) {
        if (std::memcmp(at, BeckonFlagOriginal.data(), 2) != 0 && std::memcmp(at, BeckonFlagLifted.data(), 2) != 0) {
            LOG_WARNING(Core, "VR seamless: the Beckoning Bell's menu check at {:#x} is not as expected ({}): "
                              "it keeps the game's rule", BeckonFlagRva, Hook::HexBytes(at, 2));
            g_beckon_flag = 2;
            return;
        }
        if (!Hook::MakeWritable(at, 2)) {
            LOG_WARNING(Core, "VR seamless: the Beckoning Bell's menu check cannot be written");
            g_beckon_flag = 2;
            return;
        }
    }
    std::memcpy(at, (lift ? BeckonFlagLifted : BeckonFlagOriginal).data(), 2);
    Hook::FlushCode(at, 2);
    LOG_INFO(Core, "VR seamless: the Beckoning Bell {}", lift ? "rings where an area's boss is dead"
                                                              : "keeps the game's rule (the Hunter's Dream)");
    Common::RenderDiagnostic::WriteCoop(lift ? "the Beckoning Bell can ring where an area's boss is dead"
                                             : "the Beckoning Bell keeps the game's rule here (the Hunter's Dream)");
    g_beckon_flag = lift ? 1 : 0;
}

// The Small Resonant Bell greyed out, or its sign and summon dropped, where an area's boss is dead
// (players, 2026-12-14: "the small resonant bell sometimes doesn't work"; the user: "resonant bell
// should be able to be used EVERYWHERE"). The responder check 0x0191A750 takes |area|, looks up the
// boss-dead event flag in its own table (0x047301B0: the Beckoning table's 2x00 flags plus 5) and
// returns blocked when it is set; the "responder area" edit above only covers a negative area. Its
// four callers (the item menu for goods 205 and 225, the bell updater's Small Resonant branch,
// the guest accepting a summon, the host's sign candidates) all read this one result: `xor al,1`
// at 0x0191A8BA becomes `mov al,1` (not blocked). One 2-byte instruction either way; the flag is
// still read. Only out in the world, as LiftBeckonFlag: the Dream's own row (flag 2105) keeps the
// game's rule.
constexpr u64 ResonantFlagRva = 0x0191A8BA;
constexpr std::array<u8, 2> ResonantFlagOriginal{0x34, 0x01}, ResonantFlagLifted{0xB0, 0x01};
int g_resonant_flag = -1; // -1 not checked yet, 0 the game's, 1 lifted, 2 cannot (other bytes)
void LiftResonantFlag(bool lift) {
    if (g_resonant_flag == 2 || g_resonant_flag == (lift ? 1 : 0) || g_base == nullptr) {
        return;
    }
    u8* const at = g_base + ResonantFlagRva;
    if (g_resonant_flag < 0) {
        if (std::memcmp(at, ResonantFlagOriginal.data(), 2) != 0 &&
            std::memcmp(at, ResonantFlagLifted.data(), 2) != 0) {
            LOG_WARNING(Core, "VR seamless: the Small Resonant Bell's area check at {:#x} is not as "
                              "expected ({}): it keeps the game's rule", ResonantFlagRva, Hook::HexBytes(at, 2));
            g_resonant_flag = 2;
            return;
        }
        if (!Hook::MakeWritable(at, 2)) {
            LOG_WARNING(Core, "VR seamless: the Small Resonant Bell's area check cannot be written");
            g_resonant_flag = 2;
            return;
        }
    }
    std::memcpy(at, (lift ? ResonantFlagLifted : ResonantFlagOriginal).data(), 2);
    Hook::FlushCode(at, 2);
    LOG_INFO(Core, "VR seamless: the Small Resonant Bell {}", lift ? "rings where an area's boss is dead"
                                                                    : "keeps the game's rule (the Hunter's Dream)");
    Common::RenderDiagnostic::WriteCoop(lift ? "the Small Resonant Bell can ring where an area's boss is dead"
                                             : "the Small Resonant Bell keeps the game's rule here (the Hunter's Dream)");
    g_resonant_flag = lift ? 1 : 0;
}

// A third guest (the user, 2026-12-23: "Let's make multiplayer support up to 4 hunters in total.
// Host + 3"). The game's session holds five, and its summon builder takes three cooperators
// (0x01874C2B, against the summon manager's +0x1FC = 3). But a host's search asks for co-op signs
// only while one of two co-op slots of the status table (0x0186FE40) is free:
//   0x018723AF: jne past the co-op request with both taken; now to the next instruction;
//   0x0187304A and 0x01879382 (the host's two ways to pick a sign): with both taken the co-op
//   kinds are masked out (mov esi, 0xFFF7FF7F); now none are.
// Found by BBSC's play tests with four players (CLS_AMG); checked in the game's code here. Only while
// the party has room: with three guests the game's own rule ends the search again. Each write
// changes single bytes that make a whole instruction either way.
constexpr std::array<BellEdit, 3> PartyEdits{{
    {"co-op sign search", 0x018723AF, 2, {0x75, 0x4E}, {0x75, 0x00}},
    {"sign kinds, search", 0x0187304A, 5, {0xBE, 0x7F, 0xFF, 0xF7, 0xFF}, {0xBE, 0xFF, 0xFF, 0xFF, 0xFF}},
    {"sign kinds, pick", 0x01879382, 5, {0xBE, 0x7F, 0xFF, 0xF7, 0xFF}, {0xBE, 0xFF, 0xFF, 0xFF, 0xFF}},
}};
int g_party_rule = -1; // -1 not checked yet, 0 the game's, 1 room for a third guest, 2 cannot
void OpenParty(bool open) {
    if (g_party_rule == 2 || g_party_rule == (open ? 1 : 0) || g_base == nullptr) {
        return;
    }
    if (g_party_rule < 0) {
        for (const auto& e : PartyEdits) {
            u8* const at = g_base + e.rva;
            if ((std::memcmp(at, e.original.data(), e.size) != 0 && std::memcmp(at, e.lifted.data(), e.size) != 0) ||
                !Hook::MakeWritable(at, e.size)) {
                LOG_WARNING(Core, "VR seamless: the game's code at {:#x} ({}) is not as expected ({}): at most "
                                  "two guests", e.rva, e.name, Hook::HexBytes(at, e.size));
                Common::RenderDiagnostic::WriteCoop("this game file allows two guests at most");
                g_party_rule = 2;
                return;
            }
        }
    }
    for (const auto& e : PartyEdits) {
        const auto& to = open ? e.lifted : e.original;
        for (u8 i = 0; i < e.size; ++i) {
            std::atomic_ref<u8>(g_base[e.rva + i]).store(to[i], std::memory_order_relaxed);
        }
        Hook::FlushCode(g_base + e.rva, e.size);
    }
    LOG_INFO(Core, "VR seamless: {}", open ? "our bell also finds a third guest" : "the party is full (four hunters)");
    g_party_rule = open ? 1 : 0;
}

// Our guests by the game's own count.
int Guests() {
    const u8* const man = GameMan();
    const u8* const count = Plausible(man) ? Read<const u8*>(man + 0x16F8) : nullptr;
    return Plausible(count) ? Read<s32>(count + 0x08) : 0;
}

// The Beckoning Bell costs no Insight (the user, 2026-12-14, VR and flat): its goods rows (200, and
// the twin 201) carry the cost in EquipParamGoods.consumeHeroPoint (u8, row + 0x38), which both the
// menu's grey-out (0x157FA51: cost > Insight) and the use's deduction (0x18C92BB) read. Set to 0
// in memory once the params are up; nothing else carries the field. A row whose value is not the
// game's 1 (a mod's) is left alone. Looked at again now and then in case the params reload.
constexpr u64 BellGoodsRowRva = 0x1F1E3D0;
constexpr std::array<u8, 32> BellGoodsRowSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x41, 0x89, 0xF4, 0x49, 0x89,
    0xFE, 0x31, 0xC9, 0x45, 0x85, 0xE4, 0x0F, 0x88, 0xF2, 0x00, 0x00, 0x00, 0x4C, 0x8D, 0x3D, 0x4D,
};
constexpr u32 GoodsConsumeInsight = 0x38;
struct BellGoodsRowOut {
    s32 id;
    u32 pad;
    u8* row;
};
using BellGoodsRowFn = void(PS4_SYSV_ABI*)(BellGoodsRowOut* out, s32 goods);
void FreeBeckonInsight(s64 now) {
    static int sig = -1; // -1 unchecked, 0 differs, 1 ours
    static s64 next = 0;
    static bool done_logged = false;
    // Once the rows have been found (whatever their cost: ours freed, already 0, a mod's left
    // alone), only a look every 5 s in case the params reload; till then every 0.5 s.
    static bool settled = false;
    if (sig == 0 || now < next) {
        return;
    }
    next = now + (settled ? 5'000'000'000 : 500'000'000);
    if (sig < 0) {
        sig = std::memcmp(g_base + BellGoodsRowRva, BellGoodsRowSig.data(), BellGoodsRowSig.size()) == 0;
        if (sig == 0) {
            LOG_WARNING(Core, "VR seamless: the goods param lookup differs: the Beckoning Bell keeps its Insight cost");
            return;
        }
    }
    const auto lookup = reinterpret_cast<BellGoodsRowFn>(g_base + BellGoodsRowRva);
    int found = 0, freed = 0, free_already = 0;
    for (const s32 goods : {200, 201}) {
        BellGoodsRowOut out{};
        lookup(&out, goods);
        // (A param row is only 4-byte aligned: the bell's own row 200 sits at 4 mod 8, and the 8-byte
        // default took it for "not up yet" while the twin 201 was freed; 2026-12-14, Insight 4 -> 3.)
        if (!Hook::Plausible(out.row, 4)) {
            continue; // (the params are not up yet)
        }
        ++found;
        u8& cost = out.row[GoodsConsumeInsight];
        if (cost == 1) {
            cost = 0;
            ++freed;
        } else if (cost == 0) {
            ++free_already;
        } else {
            static bool warned = false;
            if (!warned) {
                warned = true;
                LOG_WARNING(Core, "VR seamless: goods {}'s Insight cost is {} (not the game's 1): left as it is",
                            goods, cost);
            }
        }
    }
    if (found > 0 && !settled) {
        settled = true;
        next = now + 5'000'000'000;
    }
    if (freed > 0 && !done_logged) {
        done_logged = true;
        LOG_INFO(Core, "VR seamless: the Beckoning Bell costs no Insight ({} rows)", freed + free_already);
        Common::RenderDiagnostic::WriteCoop("the Beckoning Bell costs no Insight");
    }
}

// A lamp the guest may travel to: lit and not blocked, by the flags of our own lamp menu's table
// (core/vr/lamp_travel.h: lit 1AAB7810 + 20*k, proven by the VR lamp menu in the game; the 1AAB7800
// this first read was the flag beside it, mock 2026-12-11: Central Yharnam "not lit" from the Dream).
// -1: cannot tell (a flag's group is not in the table), 0: not lit or blocked, 1: lit.
int LampLit(u32 lamp) {
    const VR::Lamps::Lamp* const entry = VR::Lamps::ByReturnPoint(static_cast<int>(lamp));
    if (entry == nullptr) {
        return 0;
    }
    const u32 lit = static_cast<u32>(entry->Lit()), blocked = static_cast<u32>(entry->Blocked());
    if (FlagGroup(lit / 1000) == nullptr || FlagGroup(blocked / 1000) == nullptr) {
        return -1;
    }
    using Get = bool(PS4_SYSV_ABI*)(u64, u32);
    const auto get = reinterpret_cast<Get>(g_base + GetEventFlagRva);
    return get(0, lit) && !get(0, blocked) ? 1 : 0;
}

// Together: a session of the game's own, every player of ours, and his hunter in our world.
bool Together(bool death_pair) {
    const s32 state = SessionState();
    int players = 0;
    ForEachPlayer([&](u8*) { ++players; });
    return (state == 3 || state == 6) && players >= 2 &&
           (g_active.load(std::memory_order_relaxed) || death_pair);
}

void LampTravel(u32 lamp) {
    using Warp = void(PS4_SYSV_ABI*)(u32);
    reinterpret_cast<Warp>(g_base + 0x13CDF30)(lamp);
}

namespace BossCombat {
void Stop();
}

// A session over (or dropped for the host's Dream trip): what the next summon starts afresh. (The
// Dream path once kept the old follow base: after the rejoin the guest never followed the host
// into his other map, soak xlamp5.)
void ForgetSession() {
    BossCombat::Stop();
    GuestReturn::Arm();
    g_transition = {};
    g_to_nightmare = false;
    LoadingTips::pages.EndSession();
    ResetVials();
    g_party = {};
    VR::CoopDown::SetTravel(false, false);
    g_last_regroup = 0;
    g_regroup_room.store(0);
    g_regroup_time.store(0);
    g_regroup_notice.store(nullptr);
    g_session = g_latched = g_death_pair = false;
    g_kept_flag.store(false, std::memory_order_relaxed);
    g_expected_end = false;
    g_lamp_sent_at = 0;
    g_lamp_sent = {};
    g_follow = {};
    g_loads = 0;
    g_load_from = nullptr;
    g_keep_crossing = false;
    g_keep_load = false; // (a later real end goes through: CSMultiPlayMan::Stop and the rest)
    g_keep_until = 0;
    g_host_ep.store(0, std::memory_order_relaxed);
    g_room_id.store(0, std::memory_order_relaxed);
    {
        std::lock_guard lock(g_seen_mutex); // (the receive thread writes the host's word under it)
        g_disconnect = {};
        g_lamp_received = {};
        g_lamp_at = 0;
        g_lamp_received_at = 0;
        g_host.Clear();
    }
    std::lock_guard lock(g_world_mutex);
    g_sky = {};
    g_sky_pending.store(false);
    g_world_ready.clear();
    g_world_assembling.clear();
}

bool LeftRejoinHunter() {
    static VR::Coop::RejoinHunter owner;
    if (!g_rejoin && !g_session && !g_guest_to_dream) {
        if (owner.known) {
            owner = {};
        }
        return false;
    }
    const auto* game = GameMan();
    const int slot = Plausible(game) ? Read<s32>(game + 0x1490) : -1;
    const bool to_title = ReturningToTitle();
    const auto login = Libraries::Np::Friends::LogoutCount();
    const bool signed_out = owner.known && owner.login != login;
    const bool same_hunter = owner.slot >= 0 && owner.slot == slot && !signed_out;
    if (!owner.Changed(slot, login, to_title)) {
        return false;
    }
    // The next DreamTick may be on another character, long after the title appears.
    LoadingTips::pages.Begin(0, false, false);
    ForgetSession();
    g_ring = 0;
    g_rejoin = g_rejoin_met = g_guest_to_dream = false;
    g_rejoin_origin = 0;
    g_exit_lamp = 0;
    g_ring_since = g_ring_next = 0;
    g_host_wait = {};
    g_no_latch = true;
    g_reinsert_pending = false;
    g_stash = {};
    if (same_hunter) {
        PutTypeBack();
    } else {
        // A different hunter owns the current character and restore record.
        g_saved_type = -1;
        g_type_swapped = false;
    }
    g_active.store(false, std::memory_order_relaxed);
    {
        std::lock_guard lock(g_seen_mutex);
        g_seen = {};
    }
    if (!signed_out) {
        Libraries::Np::Friends::ForgetRejoinParty();
    } else {
        Libraries::Np::Friends::SetSeamlessRejoin(false);
    }
    LOG_INFO(Core, "VR seamless: character left play, cancelled the previous party's recovery");
    return true;
}

Libraries::Np::Friends::RejoinLinks DirectRejoinLinks(s64 now) {
    std::array<u16, 8> ids{};
    const auto room = Libraries::Np::NpMatching2::CurrentRoomAuthority(&ids);
    std::lock_guard lock(g_seen_mutex);
    return VR::Coop::RejoinHellos(room, ids, g_seen, now);
}

void DreamTick(s64 now) {
    const s32 state = SessionState();
    if (g_ring != 0 && !Rejoining(now)) {
        SilenceBell(g_ring); // (the rejoin lapsed: no bell of ours rings on by itself)
        g_ring = 0;
        g_rejoin_met = false;
    }
    // (In a Chalice Dungeon the game's own matching stays: same dungeon only, our partner only.)
    Libraries::Np::Friends::SetSeamlessRejoin(g_ring != 0, g_ring != 0 && CurrentMap() >> 24 == ChaliceArea,
                                          g_rejoin_origin);
    // A guest whose host went to his Dream: the session ends as in the game, then our own Dream.
    if (g_host.TakeDream(g_party.roster.room) && state == 6 && Libraries::Np::Friends::Enabled()) {
        ForgetSession();   // (the game's own end goes through now)
        g_no_latch = true; // (not again until this session is over)
        g_rejoin = true;
        g_rejoin_origin = 0;
        g_rejoin_host = false;
        g_rejoin_until = 0;
        g_rejoin_since = now;
        g_guest_to_dream = true;
        LOG_INFO(Core, "VR seamless: the host went to his Hunter's Dream: we go to ours");
    }
    if (g_guest_to_dream && state != 3 && state != 6 && Settled(now)) {
        g_guest_to_dream = false;
        if (CurrentMap() >> 24 != 21) {
            LOG_INFO(Core, "VR seamless: home: on to our own Hunter's Dream");
            LoadingTips::pages.ExpectGuestDream();
            LampTravel(DreamLamp);
            return;
        }
    }
    std::string event;
    s64 value = 0;
    while (Libraries::Np::Friends::TakeSeamlessNote(event, value)) {
        if (event == "drop") {
            // A partner saw our last session end as a drop: ring too, in our role in it.
            const u64 room = static_cast<u64>(value);
            const bool retained = g_session && !g_unlatch_since && !g_expected_end &&
                                  g_disconnect.RecoverInPlace(room, now);
            const bool ended = !g_session && room && room == g_last_room &&
                               now - g_last_end_at < DropNoteWindowNs;
            if ((retained || ended) && !g_ring && CurrentMap() >> 24 != 21 && Libraries::Np::Friends::Enabled()) {
                const bool host = retained || g_last_host;
                const int players = Libraries::Np::Friends::DisconnectPartySize(room, host);
                if (players < 2)
                    continue;
                g_rejoin = true;
                g_confirm_guests_at = 0;
                g_host_wait = {};
                g_host_wait.retained_since = retained ? now : 0;
                g_rejoin_origin = room;
                g_rejoin_host = host;
                g_rejoin_until = 0;
                g_rejoin_since = now;
                g_rejoin_party = players;
                g_rejoin_met = retained;
                g_ring = host ? HostBell : GuestBell;
                g_ring_since = 0;
                LOG_INFO(Core, "VR seamless: our partner saw the link drop: we ring too");
                Common::RenderDiagnostic::WriteCoop("our partner saw the co-op link drop: our bell rings too");
            }
            continue;
        }
        if (event == "dream_exit" && Rejoining(now) && !g_rejoin_host && value > 0 && value < 100'000'000) {
            if (value / 100'000 == ChaliceArea) {
                LOG_INFO(Core, "VR seamless: the host went into a Chalice Dungeon: enter the same one from "
                               "your altar, and the bells ring there");
                continue;
            }
            g_exit_lamp = static_cast<u32>(value);
            g_exit_at = now;
        }
    }
    // The guest meets the host at the lamp he left his Dream by.
    if (g_exit_lamp != 0 && !g_guest_to_dream && state != 6 && Settled(now)) {
        const u32 lamp = g_exit_lamp;
        g_exit_lamp = 0;
        if (now - g_exit_at > 300 * Second) {
            return;
        }
        if (CurrentMap() >> 24 == ChaliceArea) {
            // (We went into a Chalice Dungeon while he was in his Dream: no lamp travel pulls us
            // out of it mid-run; leave it and ring, or ring where he is.)
            LOG_INFO(Core, "VR seamless: the host left his Dream by lamp {}, but we are in a Chalice "
                           "Dungeon: we stay", lamp);
            return;
        }
        const int lit = LampLit(lamp);
        if (lit == 0) {
            // Never a lamp he has not lit: his nearest lit one instead, the same map block first,
            // then the same area, so the bells and his follow load can still bring him over.
            const VR::Lamps::Lamp* const to = VR::Lamps::ByReturnPoint(static_cast<int>(lamp));
            const VR::Lamps::Lamp* pick = nullptr;
            for (int pass = 0; to != nullptr && pick == nullptr && pass < 2; ++pass) {
                for (const auto& l : VR::Lamps::Table) {
                    // (Not a lamp indoors where no bell is heard: the 1st Floor Sickroom in
                    // Iosefka's Clinic put no sign down, soak 2026-12-11; the Old Workshop.)
                    const bool indoors = (l.area == 24 && l.block == 1 && l.index == 0) ||
                                         (l.area == 21 && l.block == 1);
                    if (!indoors && l.area == to->area && (pass == 1 || l.block == to->block) &&
                        LampLit(static_cast<u32>(l.ReturnPoint())) == 1) {
                        pick = &l;
                        break;
                    }
                }
            }
            if (pick == nullptr) {
                LOG_INFO(Core, "VR seamless: the host left his Dream by lamp {}, not lit in our world "
                               "and no lit lamp of ours in that area: no travel", lamp);
                g_rejoin = false;
                return;
            }
            LOG_INFO(Core, "VR seamless: the host left his Dream by lamp {}, not lit in our world: to "
                           "our nearest lit lamp {} ({}) instead", lamp, pick->ReturnPoint(), pick->name);
            g_ring = GuestBell;
            g_ring_since = 0;
            g_rejoin_met = false;
            LampTravel(static_cast<u32>(pick->ReturnPoint()));
            return;
        }
        LOG_INFO(Core, "VR seamless: to lamp {} to meet the host{}", lamp,
                 lit < 0 ? " (its area is not loaded here: lit or not cannot be read)" : "");
        g_ring = GuestBell;
        g_ring_since = 0;
        g_rejoin_met = false;
        LampTravel(lamp);
        return;
    }
    // Ring every 10 s. A host recovering a party can extend the search after a second drop.
    // (Indoors, as in Oedon Chapel or Iosefka's Clinic, the game's bells do nothing: soak
    // 2026-12-11, no sign put down, no search made. Five minutes covers walking out.)
    if (g_ring != 0 && RingReady(now) && CurrentMap() >> 24 != 21) {
        const bool together = Together();
        const bool recovering_host = g_rejoin_origin && g_ring == HostBell;
        bool confirmed = false;
        if (recovering_host && now >= g_confirm_guests_at) {
            g_confirm_guests_at = now + Second / 2;
            const auto links = DirectRejoinLinks(now);
            const auto presence = Libraries::Np::Friends::DisconnectPresence(g_rejoin_origin, links,
                                                                             g_host_wait.retained_since);
            confirmed = g_host_wait.Observe(now, g_ring_since, links.room, presence.live,
                                            together && presence.complete);
        }
        if (together) {
            if (!g_rejoin_met) {
                // Wait for a fresh host update and settled collision data.
                // The usual bounded follow handles both same- and cross-map rejoins.
                if (g_ring == GuestBell)
                    g_follow.rejoining = true;
                LOG_INFO(Core, "VR seamless: together again");
                Common::RenderDiagnostic::WriteCoop(g_rejoin_origin ? "together again after the drop"
                                                                    : "together again after the Hunter's Dream");
                g_rejoin_met = true;
            }
            bool all_back = g_ring == GuestBell;
            if (!all_back && (!recovering_host || confirmed)) {
                int players = 0;
                ForEachPlayer([&](u8*) { ++players; });
                all_back = VR::Coop::RejoinComplete(true, players, g_rejoin_party);
            }
            if (all_back) {
                SilenceBell(g_ring); // (its search or sign is done with)
                g_ring = 0;
                g_rejoin = false;
                g_rejoin_until = 0;
                g_rejoin_met = false;
                return;
            }
        }
        // (25 s for the game's summon teardown: was 50; players moved on first.)
        if (g_rejoin_origin && now - g_rejoin_since < 25 * Second) {
            return;
        }
        if (g_ring_since == 0) {
            g_ring_since = now;
            g_ring_next = 0;
            // The guest's first drop notice may itself have been lost during
            // the outage. Repeat it once at the actual start of the search.
            if (g_ring == GuestBell && g_rejoin_origin && !g_session)
                Libraries::Np::Friends::SendSeamlessNote("drop", static_cast<s64>(g_rejoin_origin));
            LOG_INFO(Core, "VR seamless: our {} rings by itself", g_ring == HostBell ? "Beckoning Bell" : "Small Resonant Bell");
            Common::RenderDiagnostic::WriteCoop(fmt::format("our {} rings by itself every 10 s for up to 10 minutes",
                                                            g_ring == HostBell ? "Beckoning Bell" : "Small Resonant Bell"));
        }
        if (recovering_host ? g_host_wait.Expired(now, g_ring_since) : now - g_ring_since > 600 * Second) {
            SilenceBell(g_ring);
            LOG_INFO(Core, "VR seamless: rejoin window expired, our bell stops");
            Common::RenderDiagnostic::WriteCoop("the rejoin window expired, our bell stops");
            g_ring = 0;
            g_rejoin_met = false;
            if (together) {
                g_rejoin = false;
                g_rejoin_until = 0;
            } else {
                g_rejoin_until = now + 30 * 60 * Second;
            }
            return;
        }
        if (now >= g_ring_next) {
            g_ring_next = now + 10 * Second;
            if (!RingBell(g_ring)) {
                g_ring_next = now + Second; // (again soon: the hunter may not take effects yet)
                static s64 warn_next = 0;
                if (now >= warn_next) {
                    warn_next = now + 10 * Second;
                    LOG_WARNING(Core, "VR seamless: the bell effect {} did not take", g_ring);
                }
            }
        }
    }
}

// A join can land between the half-second roster poll and a travel or
// matching decision. Recheck only at those boundaries, never during a draw.
bool CanKeepSession(s64 now) {
    if (!g_latched) {
        return false;
    }
    std::array<u16, 8> ids{};
    const auto room = Libraries::Np::NpMatching2::CurrentRoomAuthority(&ids);
    // A destroyed room cannot authorize more travel or block native teardown.
    // An already-started keep-load has its own StopStage/CleanStage guards.
    if (g_party.roster.room && room.room != g_party.roster.room) {
        return false;
    }
    g_party.Observe(room, true, ids);
    std::lock_guard lock(g_seen_mutex);
    return g_party.Confirmed(now, g_seen, VR::Coop::SeamlessParty::LoadGraceNs);
}

// Called by the stubs (the game's main thread), System V.
void PS4_SYSV_ABI Decide(int tag, u64 arg) {
    const s64 now = NowNs();
    const s32 type = LocalType();
    const bool active = g_active.load(std::memory_order_relaxed);
    switch (tag) {
    case ClearFirst:
        if (!active) {
            g_kept_until = 0;
            if (LocalOn()) {
                LOG_INFO(Core, "VR seamless: boss killed (player type {}): alone, or a player here "
                               "does not keep sessions: the game's own ending", type);
            }
            return;
        }
        if (type == 1 && (CoopPickup::trial.Armed() || CoopPickup::trial.LauncherBacked()) &&
            VR::GetSettings().coop_shared_boss_progression)
            g_guest_clears.fetch_add(1);
        g_kept_until = now + KeptLatchNs;
        g_unlock_until = now + UnlockNs;
        g_unlock_guest = type == 1;
        g_unlock_next = 0;
        GuardHeadCount(type);
        if (type == 1) {
            g_kept_this_load = true;
        }
        LOG_INFO(Core, "VR seamless: boss killed (player type {}): the session is kept", type);
        return;
    case ClearLeave:
        if (now < g_kept_until) {
            g_skip[tag] = 1;
            LOG_INFO(Core, "VR seamless: the clear's leave step skipped (no CSMultiPlayMan::Stop)");
        }
        return;
    case ClearHome:
        if (now < g_kept_until && type == 1) {
            g_skip[tag] = 1;
            g_unlock_guest = true;
            g_unlock_until = now + UnlockNs;
            g_unlock_next = 0;
            LOG_INFO(Core, "VR seamless: the guest's trip home after the clear skipped: he stays");
        } else if (g_latched && type == 1) {
            g_vanilla_reload = true; // (his trip home: that load ends the session as in the game)
        }
        return;
    case EventText: {
        // The game's own notes that send the players apart (its multiplayer event texts, the
        // menu text file's ids), not shown when our co-op keeps them together (the user,
        // 2026-12-16: "we get the message returning to your world except we aren't ... hide that
        // message", then all three by name):
        //  - "You died. Returning to your world." to a guest who died (103100 a cooperator,
        //    103200..103500 the other kinds) and "Your beckoner has died. Returning to own
        //    world." (103101) to a guest whose host died: by the rule that keeps a death
        //    (OnDeathStep);
        //  - "<boss> was defeated, ending the hunt. Now, say farewell." (106100) and "The final
        //    battle has ended. It is time to bid farewell." (106199): by the rule that keeps the
        //    session after a boss (ClearFirst: every player here keeps sessions).
        // Every other note, and these in the plain game or with a player who does not keep
        // sessions, as ever: there they are true.
        const u32 id = static_cast<u32>(arg);
        const bool death = id == 103100 || id == 103101 || id == 103200 || id == 103300 ||
                           id == 103400 || id == 103500;
        const bool farewell = id == 106100 || id == 106199;
        const bool hide = (death && (Together() || (g_latched && CanKeepSession(now)))) ||
                          (farewell && (active || now < g_kept_until));
        if (hide) {
            g_skip[tag] = 1;
        }
        LOG_INFO(Core, "VR seamless: the game's note {}{}", id,
                 hide ? ": not shown (our co-op keeps the players together)" : "");
        // The notes file too (a release build has no log): each death and boss note the game
        // asks for in a session, a handful an hour, so a note that still showed can be named.
        if (hide || ((death || farewell || (id >= 103000 && id < 107000)) && (active || Together()))) {
            Common::RenderDiagnostic::WriteCoop(
                fmt::format("the game's message {} {}", id,
                            hide ? "not shown (we stay together)" : "shown as in the game"));
        }
        return;
    }
    case StepSolo:
    case StepGhost:
        OnDeathStep(tag == StepGhost, now);
        return;
    case ReloadSolo:
    case ReloadGhost:
        // Common event 9421 selects the prison before the host's death reload.
        // Let that exact native trip proceed, preserving the session as on a wipe.
        if (tag == ReloadSolo && g_death.kept && active && type == 0 && !g_death.boss &&
            !g_death.fall && SessionState() == 3 && (CurrentMap() >> 24) != 28) {
            u8* const gm = GameMan();
            const u8* const flags = FlagGroup(9);
            if (Plausible(gm) && Read<u32>(gm + 0x1528) == 2802959 &&
                Read<u32>(gm + 0x0C) == 0x1c000000 && flags && !(flags[52] & 1) &&
                !(flags[100] & 0x20)) {
                g_death = {};
                g_dead_since = now + 3600 * Second;
                VR::CoopDown::Clear();
                g_vanilla_reload = false;
                LOG_INFO(Core, "VR seamless: following the host's native prison trip");
                return;
            }
        }
        if (g_death.kept) {
            g_skip[tag] = 1;
            LOG_INFO(Core, "VR seamless: the death step's reload skipped");
        } else if (g_latched) {
            // (A death not kept, everyone down at once: the game's own reload ends the session
            // as ReloadNow's does, and a guest's trip home is not taken for a kept load.)
            g_vanilla_reload = true;
        }
        return;
    case HostDead:
    case HostDead1:
        // (Down ourselves, kept: everyone down, and the host's reload takes us along.)
        if ((active || (g_latched && g_death_pair)) && type == 1 &&
            (MainAlive() || g_death.kept || g_dead_since != 0)) {
            g_skip[tag] = 1;
            ArmDeathUnlock(now); // (the host's death marked our slots leaving)
            if (!g_host_dead_told) {
                g_host_dead_told = true;
                LOG_INFO(Core, "VR seamless: the host died: the guest stays ({} skipped)",
                         Sites[tag].name);
            }
        }
        return;
    case BossFailed:
        g_boss_failed_ns = now;
        return;
    case KickRemove:
    case KickTwin:
    case KickLeaving:
        // (Nobody else up too: the wipe keeps the session, DeathTick.)
        if (Together(g_latched && g_death_pair)) {
            g_skip[tag] = 1;
            if (!g_kick_told) {
                g_kick_told = true;
                LOG_INFO(Core, "VR seamless: our death does not remove the partners from the session");
            }
        }
        return;
    case ReturnHome: {
        // A guest timing out after lamp travel can send BOTH survivors through
        // the visitor's return routine. It arms forced placement (+0x1520)
        // before picking the map, then restores the visiting hunter's old type.
        const auto* g = GameMan();
        if (!Plausible(g) || ReturningToTitle())
            return;
        // The host is home already, whatever became of the session: with his last guest gone it is
        // not a kept one any more, and his world loaded again.
        if (type == 0 && VR::Coop::InvalidHostReturn(g[0x1592] != 0, Read<u32>(g + 0x14F0))) {
            g_skip[tag] = 1;
            ClearTripHome();
            LOG_INFO(Core, "VR seamless: ignored a guest return without a destination on the host");
            Common::RenderDiagnostic::WriteCoop("a guest's trip home stopped on the host");
            return;
        }
        if (!g_latched || g_expected_end || g_unlatch_since)
            return;
        const auto state = SessionState();
        if (type == 1 && state == 6 && !g[0x1592] && g_death_pair && !g_vanilla_reload &&
                   g_follow.have_base && !g_follow.loading_map && !Loading() && CanKeepSession(now) &&
                   g_party.roster.partner_count >= 2 && !g_party.roster.local_owner) {
            const auto map = CurrentMap();
            bool together = false;
            {
                std::lock_guard lock(g_seen_mutex);
                together = g_host.StillTogether(g_party.roster.room, map, g_follow.followed, now);
            }
            if (together) {
                g_skip[tag] = 1;
                ClearTripHome();
            }
        }
        return;
    }
    case StageEntry: {
        // Clear passive notices before a load can suspend the player updates.
        VR::CoopDown::SetTravel(false, false);
        if (Libraries::Np::Friends::Enabled() && LeftRejoinHunter()) {
            return;
        }
        // Every load: keep the session unless it is our own death reload, the Hunter's Dream (area
        // 21: each player's own) or the way into a Chalice Dungeon (area 29) from elsewhere.
        u8* const g = GameMan();
        const u32 to = Plausible(g) ? Read<u32>(g + 0x0C) : 0;
        const u32 area = to >> 24;
        const bool vanilla = g_vanilla_reload;
        g_vanilla_reload = false;
        // (A Chalice Dungeon's layer to the next keeps it too: the same dungeon of the same glyph.)
        const bool keep = CanKeepSession(now);
        g_keep_load = keep && !vanilla && VR::Coop::KeepTravel(to, CurrentMap());
        if (!g_keep_load || type != 1)
            GuestReturn::Arm();
        {
            std::lock_guard lock(g_seen_mutex);
            g_lamp_sent = {};
            g_lamp_sent_at = 0;
            if (g_keep_load && type == 0 && g_lamp_at && now >= g_lamp_at &&
                now - g_lamp_at <= 30 * Second &&
                g_lamp_pending.Matches(g_room_id.load(), to & 0xffff0000u, 0)) {
                g_lamp_sent = g_lamp_pending;
                g_lamp_sent.load = static_cast<u8>(g_loads + 1);
            }
            g_lamp_at = 0;
        }
        ResetVials(g_keep_load);
        // From our own Dream into a Chalice Dungeon while a rejoin is on: our bell rings there, and
        // the partner's when he enters the same one (option A, the user 2026-12-12).
        if (!g_session && area == ChaliceArea && CurrentMap() >> 24 == 21 && Rejoining(now) && g_ring == 0) {
            g_ring = g_rejoin_host ? HostBell : GuestBell;
            g_ring_since = 0;
            g_rejoin_met = false;
            LOG_INFO(Core, "VR seamless: into a Chalice Dungeon during a rejoin: our {} rings there",
                     g_rejoin_host ? "Beckoning Bell" : "Small Resonant Bell");
        }
        if (g_session && !g_keep_load) {
            g_expected_end = true;
        }
        if (g_keep_load) {
            g_reinsert_pending = true;
            g_load_from = MainPlayer();
            g_load_from_at = now;
        }
        // (The automatic parts, the guest's own Dream and the bells that bring the two back, are
        // co-op with friends only, the user 2026-12-12: with the game's own online the session
        // ends as in the game.)
        // Keep the existing area-wide rejoin rule. Only the page selector
        // distinguishes the Dream from the Workshop within that area.
        const bool host_trip = keep && area == 21 && SessionState() == 3 && type == 0 &&
                               Libraries::Np::Friends::Enabled();
        LoadingTips::pages.Begin(to, host_trip || g_guest_to_dream, g_keep_load && !g_unlatch_since,
                                 type == 1 && SessionState() == 6);
        if (host_trip) {
            // The host to his Dream: the guest goes to his own (two words, one may be lost).
            Transform at{};
            ReadTransform(MainPlayer(), at);
            g_rejoin_party = std::clamp(CoopPlayers(), 2, static_cast<int>(VR::Coop::MaxGuests) + 1); // (not an invader)
            const VR::Coop::Follow f{static_cast<u8>(g_follow_seq.fetch_add(1) + 1), g_loads, true,
                                     CurrentMap() != 0 ? CurrentMap() : to, at.pos[0], at.pos[1], at.pos[2], 0.0f,
                                     static_cast<u32>(g_room_id.load(std::memory_order_relaxed))};
            const auto wire = VR::Coop::EncodeFollow(f);
            Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
            Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
            g_rejoin = true;
            g_rejoin_origin = 0;
            g_rejoin_host = true;
            g_rejoin_until = 0;
            g_rejoin_since = now;
        }
        if (g_session) {
            LOG_INFO(Core, "VR seamless: a load to map {:#x}: {}", to,
                     g_keep_load ? "the session is kept"
                     : !keep     ? "the party no longer supports a kept load"
                     : vanilla   ? "our death reload, the session ends as usual"
                                 : "not a shared destination: the session ends");
        }
        return;
    }
    case CharCreate:
        // Before the new map's events first run: the host's state of every block (a guest), on a
        // load that keeps the session only.
        if (g_keep_load) {
            ApplyWorld("a load made our character");
        }
        return;
    case LampEntry: {
        // A host who left a kept session for his Dream leaves it by this lamp: his friends hear
        // of it (no game link between two worlds), and his bell rings once he is out.
        const u32 lamp = static_cast<u32>(arg);
        // (Not into a Chalice Dungeon: that is no lamp of a world the guest can travel to; its
        // bells ring from StageEntry, and the guest enters the same dungeon from his own altar.)
        if (Rejoining(now) && g_rejoin_host && CurrentMap() >> 24 == 21 && lamp / 100'000 != 21 &&
            lamp / 100'000 != ChaliceArea) {
            Libraries::Np::Friends::SendSeamlessNote("dream_exit", lamp);
            g_ring = HostBell;
            g_ring_since = 0;
            g_rejoin_met = false;
            LOG_INFO(Core, "VR seamless: out of the Dream by lamp {}: the guest is told, our bell "
                           "rings once there", lamp);
        }
        return;
    }
    case StopUpdate: {
        // A streamed boundary can change the host stage without a lamp load.
        // Decide for both calls in this update, even if the roster changes
        // between them. Never extend the general keep-load window.
        g_keep_crossing = !g_keep_load && active && g_session && !g_expected_end &&
                          !g_unlatch_since && type == 0 &&
                          VR::Coop::Walls::Crossing(g_room_id.load(), CurrentMap()) &&
                          SessionState() == 3 && !Loading() && MainAlive() && !BarUp() &&
                          CanKeepSession(now);
        if (g_keep_load || g_keep_crossing)
            g_skip[tag] = 1;
        return;
    }
    case CleanUpdate:
        if (g_keep_load || g_keep_crossing)
            g_skip[tag] = 1;
        g_keep_crossing = false;
        return;
    case StopStage:
    case StopHelper:
    case StopFlow:
    case StopTaskDtor:
    case CleanStage:
    case CleanHelper:
    case DropTasks:
        if (g_keep_load) {
            g_skip[tag] = 1;
            LOG_INFO(Core, "VR seamless: kept through the load ({} skipped)", Sites[tag].name);
        }
        return;
    case StopMatch:
    case CleanMatch:
        // A partner's body missing (he loads): the game ends the session; ours wait for him, but
        // not for one unheard of for 2 minutes (a crash: then the game's own end).
        if (CanKeepSession(now)) {
            g_skip[tag] = 1;
            static s64 told = 0;
            if (now - told > 30 * Second) {
                told = now;
                LOG_INFO(Core, "VR seamless: a partner's body is missing (loading): the session waits");
            }
        }
        return;
    default:
        return;
    }
}

// The locks a kept clear or a kept death leaves (BBSC TickBbscBossUnlock /
// TickBbscDeathLockClear): once a second inside the window, while alive and nothing loads.
void UnlockTick(s64 now) {
    if (g_count_fix != nullptr) {
        if (Read<s32>(g_count_fix + 0x08) == g_count_set) {
            Write<s32>(g_count_fix + 0x08, g_count_old);
        }
        g_count_fix = nullptr;
    }
    if (g_unlock_until != 0 && now > g_unlock_until) {
        g_unlock_until = 0;
    }
    if (g_death_unlock_until != 0 && now > g_death_unlock_until) {
        g_death_unlock_until = 0;
    }
    const bool clear = g_unlock_until != 0, death = g_death_unlock_until != 0;
    if ((!clear && !death) || now < g_unlock_next || Loading() || !MainAlive()) {
        return;
    }
    g_unlock_next = now + Second;
    // Every slot marked "leaving" (a clear marks every member's; a host's death too).
    u32 leaving = 0;
    u8* const data = Read<u8*>(g_base + GameDataRva);
    if (Plausible(data)) {
        u8* const records = Read<u8*>(data + 0x10);
        for (u32 slot = 0; Plausible(records) && slot < 4; ++slot) {
            if (Read<s32>(records + 0x10 + slot * 0x6A0) != -1 && data[0xA9 + slot * 2] != 0) {
                data[0xA9 + slot * 2] = 0;
                leaving |= 1u << slot;
            }
        }
    }
    u8* const menu = Read<u8*>(g_base + MenuManRva);
    bool menu_lock = false, brake = false, pending = false, load_wait = false;
    if (clear && g_unlock_guest) {
        // What the skipped BlockClear2_3 / the game's leave variant would have undone.
        if (Plausible(menu) && Read<s32>(menu + 0x2F0) != 0) {
            Write<s32>(menu + 0x2F0, 0);
            menu_lock = true;
        }
        SetFlag(4047, 0);
        SetFlag(4000, 0);
        SetFlag(4092, 0);
    }
    if (death) {
        // What the skipped reload would have reset (ladders and levers wait on these).
        if (Plausible(menu) && Read<s32>(menu + 0x2DC) != 0) {
            Write<s32>(menu + 0x2DC, 0);
            brake = true;
        }
        if (Plausible(data) && data[0x70] != 0) {
            data[0x70] = 0;
            pending = true;
        }
        if (!g_flag4047_done) {
            g_flag4047_done = true;
            SetFlag(4047, 0);
        }
    }
    if ((clear && g_unlock_guest) || death) {
        // The Lua load wait stops the player acting until a load (BBSC, a tester: "nothing works
        // when you kill a boss" as a guest; seen set here after a kept clear, 2026-12-11).
        if (u8* const lua_man = Read<u8*>(g_base + LuaEventManRva); Plausible(lua_man)) {
            u8* const lua = Read<u8*>(lua_man + 8);
            if (Plausible(lua) && lua[0x8D] != 0) {
                lua[0x8D] = 0;
                load_wait = true;
            }
        }
    }
    static s64 logged_clear = 0, logged_death = 0;
    if (leaving != 0 || menu_lock || brake || pending || load_wait ||
        (clear && logged_clear != g_unlock_until) || (death && logged_death != g_death_unlock_until)) {
        logged_clear = g_unlock_until;
        logged_death = g_death_unlock_until;
        LOG_INFO(Core, "VR seamless: locks after the {}: leaving marks cleared {:#x}, menu lock {}, "
                       "brake {}, death pending {}, Lua load wait {}",
                 clear ? "clear" : "death", leaving, menu_lock ? "cleared" : "clear",
                 brake ? "cleared" : "clear", pending ? "cleared" : "clear",
                 load_wait ? "lifted" : "off");
    }
}

// A guest after everyone fell: down until the host's reload has him standing at his lamp, then up
// and a load to him there (the map's enemies and boss back, as his are). His game gone, or no trip
// of his in 90 s: the game's own reload (home, the session over).
void WipeTick(s64 now, bool active) {
    VR::CoopDown::Set(VR::CoopDown::Kind::Wipe, 0);
    VR::Coop::Follow host{};
    s64 host_at = 0;
    bool known = false;
    {
        std::lock_guard lock(g_seen_mutex);
        host = g_host.last;
        host_at = g_host.at;
        known = g_host.Known(g_party.roster.room);
    }
    // (active: the party still holds him; while he loads his game has no body here: stress 12-14,
    // the host's reload taken for his leaving.)
    if (!active || now - g_death.wipe_at > VR::Coop::WipeWaitNs) {
        const bool step = g_death.step;
        g_death = {};
        g_dead_since = now + 3600 * Second;
        ReloadNow(step, !active ? "the host is gone after everyone fell" : "the host never reached his lamp");
        return;
    }
    // (His words come twice a second once he stands, the count of his kept loads one up.)
    if (!known || host.loads == g_death.wipe_loads || host.map == 0 || now - host_at > Second ||
        !g_death.timer.Ready(now)) {
        return;
    }
    const bool last_try = ++g_death.tries >= VR::Coop::GuestFollow::MaxTries;
    if (!FollowLoad(host, last_try, true)) {
        g_death.timer.Defer(now + Second);
        return;
    }
    // A started load still needs a fresh arrival, even on the same map.
    g_follow.BeginWipe(g_death.wipe_loads, host.loads);
    g_follow.RequestLoad(host.map, now, true);
    g_death = {};
    g_dead_since = 0;
    g_step_ns = 0;
    ClearEarlyAid();
}

void ApplyReviveVial(s64 now, const CoopVial::Heal& heal) {
    const s64 cut = g_death.timer.Cut(now);
    if (cut > 0)
        SeamlessVialApplied(heal, cut);
    else
        SeamlessVialRejected(heal, true);
    Common::RenderDiagnostic::WriteCoop(fmt::format(
        "received Blood Vial: {:.3f} s removed, {:.3f} s left", cut / 1e9,
        std::max<s64>(g_death.timer.until - now, 0) / 1e9));
}

// Recheck when processing an early pulse. A load, boss or team wipe in
// the gap before the death script must not turn it into a later revive.
bool CanReceiveChoirBell() {
    // g_death.boss includes the ten seconds BEFORE this death for reload
    // handling. Only a boss encounter overlapping this death blocks the bell.
    const bool boss_during_death = g_dead_since &&
        (g_bar_seen_ns >= g_dead_since || g_boss_failed_ns >= g_dead_since);
    return g_session && !g_unlatch_since && !g_expected_end && g_life.any_alive &&
           !g_death.wipe && !g_death.wipe_since && !boss_during_death && !g_death.told_wait &&
           !g_life.boss_up && g_active.load(std::memory_order_relaxed) &&
           !g_load_from.load(std::memory_order_relaxed);
}

// Our own death, game thread: the watchdog, the wait, getting up, or the reload after all.
void DeathTick(s64 now) {
    const bool boss_bar = BarUp();
    if (boss_bar) {
        g_bar_seen_ns = now;
    }
    if (g_stash.held && now - g_step_ns > 200'000'000) {
        RestoreSnapshot(); // the step's body has run
    }
    if (Loading()) {
        VR::CoopDown::Clear();
        g_alive_spot = {};
        g_death_spot = {};
        g_kept_this_load = false;
        ClearEarlyAid();
        g_death = {};
        g_dead_since = 0;
        g_host_dead_told = false;
        return;
    }
    const bool alive = MainAlive();
    const bool active = g_active.load(std::memory_order_relaxed) || (g_latched && g_death_pair);
    // A loading partner has no body here. During a confirmed wipe, WipeTick
    // owns the timeout, but a lost room still ends the wait immediately.
    static s64 unseen_since = 0;
    if (active || alive) {
        unseen_since = 0;
    } else if (unseen_since == 0) {
        unseen_since = now;
    }
    if (alive) {
        VR::CoopDown::Clear();
        if (g_early_vials || g_early_bells.Pending())
            ClearEarlyAid();
        if (Transform t{}; ReadTransform(MainPlayer(), t)) {
            g_alive_spot = {true, t.pos, t.rot};
        }
        g_dead_since = 0;
        g_kick_told = false;
        if (g_death.kept) {
            g_death = {};
        }
        return;
    }
    const bool confirming_wipe = !active && g_death.wipe_since && g_saw_all_down && LocalType() == 1;
    const bool together = active ||
        (g_latched && VR::Coop::WithinDeathGrace(now - unseen_since, g_death.wipe, confirming_wipe) &&
         CanKeepSession(now));
    if (g_dead_since == 0) {
        DeclineHeals(); // never convert a living heal into a revive
        g_dead_since = now;
        {
            const u8* const g = GameMan();
            const u8* const data = Read<const u8*>(g_base + GameDataRva);
            LOG_INFO(Core, "VR seamless: we are down: hp {}, {:.1f} s after our load, respawn mark {}, "
                           "death pending {}, step due {}",
                     ChrHp(MainPlayer()), g_load_end_ns != 0 ? (now - g_load_end_ns) / 1e9 : -1.0,
                     Plausible(g) ? g[0x1520] : 0, Plausible(data) ? data[0x70] : 0, !g_kept_this_load);
        }
        g_death_spot = g_alive_spot; // (his last place standing, before the death throws him)
        g_alive_spot = {};
        g_saw_all_down = false;
        std::lock_guard lock(g_seen_mutex);
        g_dead_loads = g_host.Known(g_party.roster.room) ? g_host.last.loads : 0;
    }
    if (active && !g_life.any_alive) {
        g_saw_all_down = true;
    }
    if (g_early_bells.Pending() && (boss_bar || !CanReceiveChoirBell()))
        g_early_bells.Clear();
    if (!g_death.kept) {
        // A death that gets no death step (g_kept_this_load).
        if (!g_kept_this_load || (g_step_ns && g_step_ns >= g_dead_since - 2 * Second) ||
            now - g_dead_since < RepeatDeathNs) {
            return;
        }
        // (No death step comes for it, so the game makes no reload of its own: with the partner
        // gone, or nobody else up, ours. Else he would lie dead until a quit to the title.)
        if (!together) {
            g_dead_since = now + 3600 * Second; // once
            ReloadNow(false, "a repeat death with the partner gone");
            return;
        }
        // (Nobody else up: kept below, and the wipe takes everyone to the host's lamp.)
        // (Got up where there is no floor and died again, and again: soak xlamp3, a revive at a
        // partner in a map our game had not loaded. A fourth repeat in a minute: the reload.)
        static std::array<s64, 3> recent{};
        const bool looping = std::all_of(recent.begin(), recent.end(),
                                         [&](s64 t) { return t != 0 && now - t < 60 * Second; });
        std::rotate(recent.begin(), recent.begin() + 1, recent.end());
        recent.back() = now;
        if (looping) {
            recent = {};
            g_dead_since = now + 3600 * Second; // once
            ReloadNow(false, "died again and again in a minute: no floor where we get up");
            return;
        }
        g_death = {};
        g_death.kept = true;
        g_death.boss = now - g_bar_seen_ns < 10 * Second || now - g_boss_failed_ns < 10 * Second;
        u8* const g = GameMan();
        g_death.unsupported = false;
        g_death.fall = Plausible(g) && g[0x1523] != 0;
        g_death.timer.Start(g_dead_since);
        LOG_INFO(Core, "VR seamless: a death without its step (a second one in this load, or after a boss): kept, up again "
                       "{}{}", g_death.fall ? "beside the partner" : "where he died", g_death.boss ? " after the boss" : "");
        return;
    }
    // A guest down while the host made a trip (his reload after everyone fell, perhaps before our
    // own death step; or a lamp of his): up and after him, a load (stress 12-14: else up where we
    // fell, his world reset and he far away).
    if (!g_death.wipe && together && LocalType() == 1) {
        bool tripped = false;
        {
            std::lock_guard lock(g_seen_mutex);
            tripped = g_host.Known(g_party.roster.room) && g_host.last.loads != g_dead_loads;
        }
        if (tripped) {
            g_death.wipe = true;
            g_death.wipe_all = g_saw_all_down;
            g_death.wipe_at = now;
            g_death.wipe_loads = g_dead_loads;
            g_death.timer.BeginWipe();
            g_death.tries = 0;
            g_death.fall = false;
            LOG_INFO(Core, "VR seamless: down, and the host made a trip meanwhile: up and after him");
        }
    }
    if (g_death.wipe) {
        g_early_bells.Clear();
        WipeTick(now, together);
        return;
    }
    if (!together || (active && !g_life.any_alive)) {
        if (together) {
            VR::CoopDown::Set(VR::CoopDown::Kind::Wipe, 0);
        }
        if (g_death.wipe_since == 0) {
            g_death.wipe_since = now;
        } else if (now - g_death.wipe_since > WipeAfterNs) {
            const bool step = g_death.step;
            if (!together) {
                g_death = {};
                g_dead_since = now + 3600 * Second; // the reload ends this death
                ReloadNow(step, "the partner is gone");
                return;
            }
            // Everyone down: the host's own death reload, the session kept; a guest waits for it.
            Common::RenderDiagnostic::WriteCoop("everyone is down: all back at the host's lamp, the enemies and the boss too");
            if (LocalType() == 0) {
                g_death = {};
                g_dead_since = now + 3600 * Second;
                ReloadNow(step, "everyone is down", true);
                return;
            }
            g_death.wipe = true;
            g_death.wipe_all = true;
            g_death.wipe_at = now;
            g_death.timer.BeginWipe();
            g_death.tries = 0;
            g_death.fall = false; // (no floor needed where we lie: the load follows at once)
            g_death.wipe_loads = g_dead_loads; // (a trip of his since we fell: his reload already)
            LOG_INFO(Core, "VR seamless: everyone is down: waiting for the host's trip to his lamp "
                           "(his load {} when we fell)", g_dead_loads);
        }
        return;
    }
    if (!active) {
        return; // (a partner loads: no word of his life meanwhile; the countdown waits as it is)
    }
    g_death.wipe_since = 0;
    // A boss fight: his own bar when he fell, or a living partner's bar now (he may lie outside).
    if (g_life.boss_up || (g_death.boss && BarUp())) {
        VR::CoopDown::Set(VR::CoopDown::Kind::Boss, 0);
        if (!g_death.told_wait) {
            g_death.told_wait = true;
            LOG_INFO(Core, "VR seamless: down until the boss falls (a partner's bar is up)");
        }
        if (g_early_vials)
            ApplyEarlyVials(now, true);
        g_death.timer.Defer(now + 2 * Second);
        return;
    }
    if (g_early_vials)
        ApplyEarlyVials(now);
    if (g_early_bells.Pending())
        ApplyChoirBell(now);
    // Publish zero even when early vials skipped the entire visible countdown.
    VR::CoopDown::Set(VR::CoopDown::Kind::Up, g_death.timer.until);
    if (!g_death.timer.Ready(now))
        return;
    // Up beside a living partner in this world only. His load: a while to come back. Gone from
    // this world (his own Dream, linked on by the friends relay): the reload, as the game makes.
    const auto partners = LivingPartners();
    if (!partners.count) {
        if (g_death.apart_since == 0) {
            g_death.apart_since = now;
            LOG_INFO(Core, "VR seamless: down, no partner in this world to get up beside: waiting");
        }
        if (now - g_death.apart_since < 20 * Second) {
            g_death.timer.Defer(now + Second);
            return;
        }
        const bool step = g_death.step;
        g_death = {};
        g_dead_since = now + 3600 * Second;
        ReloadNow(step, "no partner in this world for 20 s");
        return;
    }
    g_death.apart_since = 0;
    const bool placed = g_death.placed;
    if (!Revive(g_death.step ? "after the death step" : "after a repeat death", partners)) {
        if (!placed && g_death.placed) {
            g_death.timer.Defer(now + 120'000'000);
            return;
        }
        g_death.timer.Defer(now + Second);
        if (++g_death.tries >= CoopLanding::ReviveAttempts(g_death.fall)) {
            const bool step = g_death.step;
            g_death = {};
            g_dead_since = now + 3600 * Second;
            ReloadNow(step, "could not get up here");
        }
        return;
    }
    VR::CoopDown::Clear();
    g_death = {};
    g_dead_since = 0;
    // A vial can get us up just one second after the script. Its timestamp must
    // not suppress the watchdog if we immediately die again without a load.
    g_step_ns = 0;
}

// Step 3 on the game thread: the latch, a load's end, the re-creation after it, the self-heal, the
// host's whereabouts out, the guest's following.
void LoadsTick(s64 now, bool compatible) {
    const s32 state = SessionState();
    if (g_no_latch && state != 3 && state != 6) {
        g_no_latch = false; // (the session the host left for his Dream is over)
    }
    if (g_active.load(std::memory_order_relaxed) && (state == 3 || state == 6) && !g_no_latch) {
        if (!g_session) {
            LOG_INFO(Core, "VR seamless: the session is kept through loads from now on");
        }
        g_session = true;
        g_unlatch_since = 0;
    } else if (state == 3 || state == 6) {
        g_unlatch_since = 0;
    } else if (g_session) {
        if (g_unlatch_since == 0) {
            ResetVials(); // stop deliveries immediately, even during the disconnect grace period
            g_unlatch_since = now;
            std::lock_guard lock(g_seen_mutex);
            g_disconnect.End(g_seen, now);
        } else if (now - g_unlatch_since > 3 * Second) {
            const auto room = g_disconnect.party.room;
            const bool host = g_disconnect.party.local_owner;
            const bool dropped = g_disconnect.lost && !g_expected_end;
            const bool expected = g_expected_end;
            ForgetSession();
            PutTypeBack();
            g_last_room = expected ? 0 : room;
            g_last_host = host;
            g_last_end_at = now;
            // (A rejoin that is not ringing, a lapsed one or a Dream trip's, no longer blocks a new
            // drop's: it held "still rejoining" for up to 30 minutes.)
            const bool busy = Rejoining(now) && g_ring != 0;
            const bool dream = CurrentMap() >> 24 == 21;
            if (!dropped || busy || dream || !Libraries::Np::Friends::Enabled()) {
                Common::RenderDiagnostic::WriteCoop(fmt::format(
                    "the co-op session ended, no rejoin: {}",
                    !dropped ? (expected ? "an end of the game's own (boss, death, travel)"
                                               : "the partner was heard until the end")
                    : busy   ? "a rejoin is already ringing"
                    : dream  ? "in the Hunter's Dream"
                             : "co-op with friends is off"));
            }
            if (dropped && !busy && !dream && Libraries::Np::Friends::Enabled()) {
                const int players = std::max(Libraries::Np::Friends::DisconnectPartySize(room, host), 2);
                if (players >= 2) {
                    g_rejoin = true;
                    // Let the native summon teardown finish before offering another sign.
                    // Decide who to recover now; relay traffic during this delay is irrelevant.
                    g_confirm_guests_at = 0;
                    g_host_wait = {};
                    g_rejoin_origin = room;
                    g_rejoin_host = host;
                    g_rejoin_until = 0;
                    g_rejoin_since = now;
                    g_rejoin_party = players;
                    g_rejoin_met = false;
                    g_ring = host ? HostBell : GuestBell;
                    g_ring_since = 0;
                    LOG_INFO(Core, "VR seamless: direct link lost in room {:#x}, ringing for {} players",
                             room, players);
                    Common::RenderDiagnostic::WriteCoop(fmt::format(
                        "the co-op link dropped: our {} rings by itself to bring us back together",
                        host ? "Beckoning Bell" : "Small Resonant Bell"));
                    // (The partner may have seen no drop: tell him, and he rings too.)
                    Libraries::Np::Friends::SendSeamlessNote("drop", static_cast<s64>(room));
                }
            }
        }
    }
    g_latched = g_session && compatible;
    g_kept_flag.store(g_latched, std::memory_order_relaxed);
    const bool loading = Loading();
    // A load is over when the loading flag comes down, or (see g_load_from) a new hunter of ours
    // stands where a kept load left the old one, or, should the new one reuse the old one's place
    // in memory, 20 s after a kept load began with nothing loading.
    u8* const main = MainPlayer();
    const auto* load_from = g_load_from.load(std::memory_order_relaxed);
    const bool remade = load_from && !loading && main &&
                        (main != load_from || now - g_load_from_at > 20 * Second);
    if (loading != g_was_loading || remade) {
        ResetVials(g_session && !g_unlatch_since && !g_expected_end);
    }
    if ((g_was_loading && !loading) || remade) {
        g_load_end_ns = now;
        // A new hunter of ours: the death marks were the old one's. (A kept load often shows no
        // loading flag at all, so DeathTick's own reset never ran: stress wipe5 12-14, a second
        // wipe taken for a repeat death in the same load, and three reloads for two wipes.)
        g_kept_this_load = false;
        g_death = {};
        g_dead_since = 0;
        g_step_ns = 0;
        g_early_vials = 0;
        VR::CoopDown::Clear();
        if (g_keep_load) {
            ++g_loads;
            if (g_lamp_sent.room && g_lamp_sent.load == g_loads)
                g_lamp_sent_at = now;
            g_keep_until = now + 10 * Second;
            LOG_INFO(Core, "VR seamless: kept load {} of this session is over ({})", g_loads,
                     g_was_loading ? "loading done" : "a new hunter of ours");
        }
        g_load_from = nullptr;
    }
    g_was_loading = loading;
    if (g_keep_load && !loading && g_keep_until != 0 && now > g_keep_until) {
        g_keep_load = false;
        g_keep_until = 0;
    }
    const bool alive = !loading && MainAlive();
    g_alive_since = alive ? (g_alive_since != 0 ? g_alive_since : now) : 0;
    // After a kept load: our type (a guest), and the partners' hunters made again.
    if (g_reinsert_pending && alive && now - g_alive_since > 2'500'000'000) {
        g_reinsert_pending = false;
        PutTypeBack();
        const int n = RestartBodiless(false);
        LOG_INFO(Core, "VR seamless: after the load: {} partner(s) to be made again here", n);
    }
    // Every 10 s while kept: the partners' tasks and our type (the logs tell what each game has).
    static s64 next_shape = 0;
    if (g_latched && !loading && now >= next_shape) {
        next_shape = now + 10 * Second;
        std::string shape;
        ForEachTask([&](u8* task) {
            shape += fmt::format(" (mode {} state {}/{} body {})", Read<s32>(task + 0xE8),
                                 Read<s32>(task + 0x50), Read<s32>(task + 0x54),
                                 TaskHasBody(task) ? "yes" : "no");
        });
        int players = 0;
        ForEachPlayer([&](u8*) { ++players; });
        LOG_INFO(Core, "VR seamless: shape: session {} our type {} map {:#x} players {} tasks{}",
                 state, LocalType(), CurrentMap(), players, shape.empty() ? " none" : shape);
    }
    // The self-heal: a partner's task waiting for a body that does not come (his load).
    static s64 stuck_since = 0, next_heal = 0;
    if (g_latched && alive && now >= next_heal) {
        next_heal = now + Second;
        int stuck = 0;
        ForEachTask([&](u8* task) {
            const s32 mode = Read<s32>(task + 0xE8);
            stuck += (mode == 1 || mode == 2) && Read<s32>(task + 0x50) == 6 &&
                     Read<s32>(task + 0x54) == 6 && !TaskHasBody(task);
        });
        if (stuck == 0) {
            stuck_since = 0;
        } else if (stuck_since == 0) {
            stuck_since = now;
        } else if (now - stuck_since >= 4 * Second) {
            stuck_since = 0;
            const int n = RestartBodiless(true);
            LOG_INFO(Core, "VR seamless: a partner's body missing for 4 s: made again ({})", n);
        }
    }
}

void FollowTick(s64 now, int partners) {
    const s32 type = LocalType();
    // The host: where he is, twice a second.
    static s64 send_next = 0;
    if (g_latched && type == 0 && partners > 0 && !Loading() && now >= send_next) {
        send_next = now + 500'000'000;
        Transform at{};
        if (ReadTransform(MainPlayer(), at)) {
            const VR::Coop::Follow f{static_cast<u8>(g_follow_seq.fetch_add(1) + 1), g_loads, false, CurrentMap(),
                                     at.pos[0], at.pos[1], at.pos[2], 0.0f,
                                     static_cast<u32>(g_room_id.load(std::memory_order_relaxed))};
            if (g_lamp_sent_at && now - g_lamp_sent_at < 90 * Second &&
                g_lamp_sent.Matches(g_room_id.load(), f.map, f.loads)) {
                const auto lamp = g_lamp_sent.Encode();
                Libraries::Net::P2PSideSend(lamp.data(), static_cast<u32>(lamp.size()));
            }
            const auto wire = VR::Coop::EncodeFollow(f);
            Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
        }
    }
    if (!g_latched || type != 1) {
        return;
    }
    VR::Coop::Follow host{};
    s64 host_at = 0;
    {
        std::lock_guard lock(g_seen_mutex);
        if (!g_host.Known(g_party.roster.room)) {
            return;
        }
        host = g_host.last;
        host_at = g_host.at;
    }
    if (now - host_at > 3 * Second) {
        return; // (he loads, or is gone)
    }
    if (!g_follow.have_base) {
        // (Taken once the summon's load is over and we stand: during it our map reads 0.)
        if (Loading() || !MainAlive() || CurrentMap() == 0 || host.map == 0) {
            return;
        }
        g_follow.have_base = true;
        g_follow.followed = host.loads; // (the summon placed us already)
        LOG_INFO(Core, "VR seamless: follow: after the summon we are in {:#x}, the host in {:#x}",
                 CurrentMap(), host.map);
        if (host.map == CurrentMap()) {
            return;
        }
        // (A rejoin from our own nearest lit lamp: the summon loaded the host's world at our
        // sign's place, another map of it. Only a load brings his map's ground: soak xlamp3,
        // warped there we fell through, again and again. So a follow load now.)
        LOG_INFO(Core, "VR seamless: the summon put us in {:#x}, the host is in {:#x}: a follow load",
                 CurrentMap(), host.map);
        g_follow.followed = host.loads - 1;
    }
    const bool alive = !Loading() && MainAlive();
    if (g_follow.loading_map != 0) {
        const u32 destination = g_follow.loading_map;
        // The native load places every guest at the host. Separate them on
        // the first loaded tick, before their remote bodies push one another.
        // Never probe the old map, move someone already clear or repeat a warp.
        if (alive && g_load_end_ns == now && now > g_follow.requested_at &&
            host.loads == g_follow.trip && host.map == destination && CurrentMap() == destination) {
            Transform own{};
            CoopLanding::Position target{host.x, host.y, host.z, 1.f};
            auto allies = LivingPartners(); // (those whose bodies are here already)
            if (ReadTransform(MainPlayer(), own) && CoopLanding::Overlap(own.pos, target) &&
                LandingNear<true>(target, allies.BesideHost()) && WarpTo(target))
                LOG_INFO(Core, "VR seamless: separated from host on arrival");
        }
        const bool settled = alive && now - g_alive_since >= 2 * Second;
        const auto arrival =
            g_follow.CheckArrival(now, g_load_end_ns, settled, settled ? CurrentMap() : 0);
        if (arrival == VR::Coop::GuestFollow::Arrival::Retry) {
            LOG_WARNING(Core, "VR seamless: follow: did not arrive in {:#x}: trying again", destination);
        } else if (arrival == VR::Coop::GuestFollow::Arrival::Ready) {
            if (g_to_nightmare && (destination >> 24) == 34)
                g_transition.Queue(VR::CoopDown::Kind::Nightmare, now);
            g_to_nightmare = false;
            bool lamp = false;
            {
                std::lock_guard lock(g_seen_mutex);
                lamp = g_follow.AtHostLamp(g_lamp_received, g_lamp_received_at, g_room_id.load(),
                                            host, destination, NowNs(), g_load_end_ns);
            }
            if (lamp && !BarUp() && !ReturningToTitle() && SessionState() == 6)
                RefillGuestAtLamp(MainPlayer());
            LOG_INFO(Core, "VR seamless: followed the host into {:#x}", destination);
        }
        return;
    }
    if (!g_follow.Due(host.loads, now) || !alive || now - g_load_end_ns < 5 * Second ||
        now - g_alive_since < 2 * Second) {
        return;
    }
    using Action = VR::Coop::GuestFollow::Action;
    // Every host load is followed by a load of ours, his map or not (2026-12-16, the user: a Rest
    // for the host, "and to have the world reset/enemies etc"): his lamp's Rest or Travel brings
    // his enemies back, and only a load of ours brings ours back too (as the wipe's reload does).
    // Then the usual position check settles it (reload_always: once per host load). (Until then
    // a load in the same map only warped us beside him: our enemies stayed as they were.)
    switch (g_follow.Next(host.loads, now, host.map == CurrentMap(), true)) {
    case Action::Wait:
        return;
    case Action::Exhausted:
        LOG_WARNING(Core, "VR seamless: follow: three tries failed, staying");
        g_transition.Queue(VR::HasHeadset() ? VR::CoopDown::Kind::TravelFailed
                                           : VR::CoopDown::Kind::TravelFailedFlat, now);
        return;
    case Action::Load:
        if (VR::CoopDown::TravelFailure(g_transition.kind))
            g_transition = {};
        g_follow.RequestLoad(host.map, now, FollowLoad(host, g_follow.LastTry()));
        return;
    case Action::Position: {
        // A different map must load at the native destination before its floor
        // is available. Correct overlap or a distant sign once we can probe it.
        Transform own{};
        if (!ReadTransform(MainPlayer(), own)) {
            g_follow.PositionResult(false, now);
            return;
        }
        const float dx = own.pos[0] - host.x, dy = own.pos[1] - host.y, dz = own.pos[2] - host.z;
        const float distance_sq = dx * dx + dy * dy + dz * dz;
        auto allies = LivingPartners();
        const auto others = allies.BesideHost();
        auto target = allies.hunters[0].pos;
        const bool crowded = distance_sq < 3.f * 3.f && allies.host &&
            (CoopLanding::Overlap(own.pos, target) ||
             std::any_of(others.begin(), others.end(),
                         [&](const auto& other) { return CoopLanding::Overlap(own.pos, other); }));
        if (distance_sq > 30.f * 30.f || crowded) {
            if (allies.host && LandingNear<true>(target, others) && WarpTo(target)) {
                LOG_INFO(Core, "VR seamless: arrived on checked ground beside the host");
            } else if (crowded && g_follow.LastTry()) {
                // Bodies pushed together on stairs or a bridge: already together.
                LOG_INFO(Core, "VR seamless: no clear ground to step aside: staying beside the host");
            } else {
                const auto spot = allies.host ? allies.hunters[0].pos
                                              : CoopLanding::Position{host.x, host.y, host.z, 1.f};
                const auto fallback = CoopLanding::TravelFallback(
                    spot, !crowded && g_follow.rejoining, allies.host && g_follow.LastTry(), LandingFloor);
                if (fallback != CoopLanding::Fallback::Host || !WarpTo(spot)) {
                    g_follow.PositionResult(false, now, fallback == CoopLanding::Fallback::Load);
                    return;
                }
                LOG_INFO(Core, "VR seamless: no clear ground beside the host: warped onto his spot");
            }
        }
        g_follow.PositionResult(true, now);
        return;
    }
    }
}

// The downed partners whose bodies are kept in sight (DownedBodyTick), for the second place they
// are put back each frame (SeamlessKeepDownedBody: any thread that writes a pose).
std::array<std::atomic<u8*>, 4> g_downed{};

// His fade and his draw switch as a living hunter has them. What the game had made of them.
struct BodySeen {
    float fade{}, fade_to{};
    int drawn{-1};
};
BodySeen ShowBody(u8* chr, u8* mods) {
    constexpr u64 Opaque = 0x3F8000003F800000ull; // 1.0f, 1.0f
    BodySeen seen{Read<float>(chr + 0x208), Read<float>(chr + 0x20C), -1};
    if (Read<u64>(chr + 0x208) != Opaque) {
        Write<u64>(chr + 0x208, Opaque);
    }
    u8* const draw = Read<u8*>(mods + 0x58);
    if (u8* const state = Plausible(draw) ? Read<u8*>(draw + 0x28) : nullptr; Plausible(state)) {
        seen.drawn = state[0x0C];
        if (seen.drawn == 0) {
            state[0x0C] = 1;
        }
    }
    return seen;
}

// A partner who is down stays to be seen where he fell (the user, 2026-12-16: "make the body not
// disappear after dying (but be careful to not leave the body after they respawn) ... so
// injections work nicely": a Blood Vial for a downed partner is stabbed into his body, coop_down.h
// PartnerBody). The game fades a dead hunter's copy out and stops drawing it; while he is down and
// still with us, his copy here is kept opaque and drawn, every game update (the fade is the
// game's, frame by frame). Nothing is left behind: it is the same character that gets up
// (RemoteReviveTick, or his own game's revive), that follows him to another place, and that the
// game removes when he leaves or a load makes the world again. Only what RemoteReviveTick itself
// puts back when he stands up is written: the two fade values and the draw switch.
void DownedBodyTick(s64 now) {
    // Only a hunter known as a co-op partner of ours when he fell (his frames name his hunter:
    // CoopHunterRoutes), and he stays ours until he is up or gone. Never a summoned old hunter,
    // an invader or anyone else in a player's slot: their bodies are the game's to take away.
    static std::array<u8*, 4> ours{};
    if (!g_active.load(std::memory_order_relaxed) || Loading()) {
        ours = {};
        for (auto& d : g_downed) {
            d.store(nullptr, std::memory_order_relaxed);
        }
        return;
    }
    u8* const main = MainPlayer();
    std::array<u8*, 4> seen{};
    std::size_t seen_n = 0;
    ForEachPlayer([&](u8* chr) {
        u8* const control = Read<u8*>(chr + 0x58);
        u8* const mods = Read<u8*>(chr + 0x3B0);
        // From the moment his health is gone: the game marks him dead (control +0x114) only a
        // few seconds in, after it has already hidden him (the mock, 2026-12-16: on the ground
        // for 3 s, gone for 3 s, and only then ours).
        if (chr == main || !Plausible(control) || !Plausible(mods) || ChrHp(chr) != 0) {
            return; // (ours, up, or not to be read: nothing of ours)
        }
        if (std::find(ours.begin(), ours.end(), chr) == ours.end() &&
            !CoopHunterRoutes(now).Find(Read<u32>(chr + 0x08)).endpoint) {
            return; // (not a partner of ours)
        }
        if (seen_n < seen.size()) {
            seen[seen_n++] = chr;
        }
        const BodySeen was = ShowBody(chr, mods);
        // (Logs: what the game had made of him before that, at each change and twice a second; each
        // body for itself, several can lie at once.)
        struct Note {
            u8* chr{};
            u32 told{0xFFFFFFFFu};
            s64 fell{}, told_at{};
        };
        static std::array<Note, 4> notes{};
        const auto lay = [&](const u8* body) { return std::find(ours.begin(), ours.end(), body) != ours.end(); };
        auto note = std::find_if(notes.begin(), notes.end(), [&](const Note& n) { return n.chr == chr; });
        if (note == notes.end()) {
            note = std::find_if(notes.begin(), notes.end(), [&](const Note& n) { return n.chr == nullptr || !lay(n.chr); });
        }
        if (note == notes.end()) {
            return;
        }
        u8* const flags = Read<u8*>(control + 0x38);
        const bool faded = was.fade != 1.0f || was.fade_to != 1.0f;
        const u32 what = (faded ? 1u : 0u) | (was.drawn == 0 ? 2u : 0u) |
                         ((Read<u16>(control + 0x114) & 1) != 0 ? 4u : 0u) |
                         (static_cast<u32>(Plausible(flags) ? flags[0x48] : 0) << 8);
        if (note->chr != chr || !lay(chr)) {
            *note = {chr, 0xFFFFFFFFu, now, 0};
        }
        if (what != note->told || ((what & 3) != 0 && now - note->told_at > Second / 2)) {
            note->told = what;
            note->told_at = now;
            LOG_INFO(Core,
                     "VR seamless: a downed partner's body kept in sight, {:.2f} s down: the game had "
                     "its fade at {:.3f} / {:.3f}, drawn {}, marked dead {}, flags {:#04x}",
                     static_cast<double>(now - note->fell) * 1e-9, was.fade, was.fade_to, was.drawn,
                     (what & 4) != 0, Plausible(flags) ? flags[0x48] : 0);
        }
    });
    ours = seen; // (up again, or no longer in the world: not ours any more)
    for (std::size_t i = 0; i < g_downed.size(); ++i) {
        g_downed[i].store(ours[i], std::memory_order_relaxed);
    }
}

// While somebody is down: does the very hunter this body belongs to say that he is up? (With two or
// three partners another one's death must not keep his copy on the ground.) Unsure: no.
bool UpByHisWord(u8* chr, s64 now) {
    const u32 hunter = Read<u32>(chr + 0x08);
    const auto route = CoopHunterRoutes(now).Find(hunter);
    if (!hunter || !route.endpoint) {
        return false;
    }
    std::lock_guard lock(g_seen_mutex);
    return FlatAssist::ConfirmedUp(g_seen, route.endpoint, route.since, now);
}

// The partners' copies of a hunter who got up again: his game's HP is back (the game carries it)
// but this game's copy still lies dead. BBSC TickBbscRemoteRevive: the non-local revive steps.
void RemoteReviveTick(s64 now) {
    struct Pending {
        u8* chr;
        s64 since;
    };
    static std::array<Pending, 8> pending{};
    static s64 next = 0;
    if (now < next) {
        return;
    }
    next = now + 250'000'000;
    if (!g_active.load(std::memory_order_relaxed) || Loading()) {
        pending = {};
        return;
    }
    u8* const main = MainPlayer();
    ForEachPlayer([&](u8* chr) {
        u8* const control = Read<u8*>(chr + 0x58);
        u8* const mods = Read<u8*>(chr + 0x3B0);
        if (chr == main || !Plausible(control) || !Plausible(mods)) {
            return;
        }
        const bool dead_flag = (Read<u16>(control + 0x114) & 1) != 0;
        auto it = std::find_if(pending.begin(), pending.end(), [chr](const Pending& p) { return p.chr == chr; });
        if (!dead_flag || ChrHp(chr) <= 0) {
            if (it != pending.end()) {
                *it = {};
            }
            return;
        }
        if (it == pending.end()) {
            it = std::find_if(pending.begin(), pending.end(), [](const Pending& p) { return p.chr == nullptr; });
            if (it != pending.end()) {
                *it = {chr, now};
            }
            return;
        }
        if (now - it->since < Second || (g_life.any_dead && !UpByHisWord(chr, now))) {
            return; // (a partner who says he is down: his copy is right)
        }
        *it = {};
        using PhysicsReset = void(PS4_SYSV_ABI*)(u8*, u8);
        reinterpret_cast<PhysicsReset>(g_base + PhysicsResetRva)(chr, 1);
        u8* const behaviour = Read<u8*>(mods + 0x30);
        if (Plausible(behaviour) && behaviour[0x384] != 0) {
            using Anim = void(PS4_SYSV_ABI*)(u8*, const u8*);
            reinterpret_cast<Anim>(g_base + PlayAnimRva)(behaviour, g_base + IdleWildRva);
        }
        Write<u64>(chr + 0x208, 0x3F8000003F800000ull);
        if (u8* const flags = Read<u8*>(control + 0x38); Plausible(flags)) {
            flags[0x48] &= 0xFC;
        }
        u8* const draw = Read<u8*>(mods + 0x58);
        if (u8* const state = Plausible(draw) ? Read<u8*>(draw + 0x28) : nullptr; Plausible(state)) {
            state[0x0C] = 1;
        }
        Write<u16>(control + 0x114, static_cast<u16>(Read<u16>(control + 0x114) & 0xFFFE));
        ArmDeathUnlock(now);
        LOG_INFO(Core, "VR seamless: the partner got up: his copy here stands again (hp {})", ChrHp(chr));
    });
}

// Event layout and call ABI from the Windows port's seamless_rules.cpp.
// Only the parameterized common event
// is eligible. Never chase the raw EVD file or keep a pointer after dispatch.
u8 PS4_SYSV_ABI DispatchWall(u64 self, const u8* event, float dt) {
    namespace Walls = VR::Coop::Walls;
    const auto* instruction = Read<const u8*>(event + 0xb0);
    const auto* args = Read<const u8*>(event + 0xb8);
    if (Plausible(instruction, 4) && Plausible(args, 4)) {
        const u32 size = Read<u32>(instruction + 8);
        if ((size == 4 || size == 8) &&
            Walls::Suppress(Read<u32>(event + 0x28), Read<u32>(event + 0xa0),
                            Read<u32>(instruction), Read<u32>(instruction + 4), size,
                            Read<u32>(args), size == 8 ? args[4] : 0)) {
            // The update loop advances the instruction after the call.
            return 1;
        }
    }
    using Dispatch = u8(PS4_SYSV_ABI*)(u64, const u8*, float);
    return reinterpret_cast<Dispatch>(g_base + Walls::Dispatcher)(self, event, dt);
}

bool InstallWalls(u64 base, u64 size) {
    using namespace Xbyak::util;
    namespace Walls = VR::Coop::Walls;
    const auto call = Walls::FindCall({g_base, size});
    if (!call)
        return false;

    // Preserve the original call and return address. Only the two raising
    // instructions of event 7600 enter host C++ in an agreed Friends room.
    constexpr std::size_t capacity = 96;
    auto* stub = Hook::NearAlloc(base, size, capacity);
    s32 displacement{};
    if (!stub || !Hook::Rel32(base + call + 5, reinterpret_cast<u64>(stub), displacement))
        return false;
    Xbyak::CodeGenerator c(capacity, stub);
    Xbyak::Label native;
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    c.mov(r11, reinterpret_cast<u64>(&Walls::room));
    c.cmp(qword[r11], 0);
    c.je(native);
    c.test(rsi, rsi);
    c.jz(native);
    c.cmp(dword[rsi + 0x28], Walls::Event);
    c.jne(native);
    c.mov(r11d, dword[rsi + 0xa0]);
    c.sub(r11d, 6);
    c.cmp(r11d, 1);
    c.ja(native);
    c.mov(r11, reinterpret_cast<u64>(&DispatchWall));
    c.jmp(r11);
    c.L(native);
    c.mov(r11, base + Walls::Dispatcher);
    c.jmp(r11);
    c.ready();
    Hook::FlushCode(stub, c.getSize());
    auto* site = g_base + call;
    if (!Hook::MakeWritable(site, 5))
        return false;
    std::memcpy(site + 1, &displacement, sizeof(displacement));
    Hook::FlushCode(site, 5);
    Walls::installed.store(true);
    return true;
}

// The stub for one site: save everything, ask Decide(tag), put everything back. Entry: a skip
// returns to the caller, else the six replayed bytes run and the step goes on. Call: a skip
// returns 0 to the call site, else the call goes to its function.
bool EmitSite(u64 base, u64 size, int tag, s32& displacement) {
    using namespace Xbyak::util;
    auto& c = *g_code;
    const Site& s = Sites[static_cast<std::size_t>(tag)];
    c.align(16);
    const u8* entry = c.getCurr();
    c.lea(rsp, ptr[rsp - 128]);
    c.pushf();
    for (const auto& reg : {rax, rcx, rdx, rbx, rsi, rdi, r8, r9, r10, r11, rbp}) {
        c.push(reg);
    }
    c.mov(rbp, rsp);
    c.and_(rsp, -32);
    c.sub(rsp, 32 * 16);
    for (int i = 0; i < 16; ++i) {
        c.vmovdqu(ptr[rsp + 32 * i], Xbyak::Ymm(i));
    }
    c.mov(rsi, rdi); // (the step's first argument: the lamp of a lamp travel)
    c.mov(edi, tag);
    c.mov(rax, reinterpret_cast<u64>(&Decide));
    c.call(rax);
    for (int i = 0; i < 16; ++i) {
        c.vmovdqu(Xbyak::Ymm(i), ptr[rsp + 32 * i]);
    }
    c.mov(rsp, rbp);
    for (const auto& reg : {rbp, r11, r10, r9, r8, rdi, rsi, rbx, rdx, rcx, rax}) {
        c.pop(reg);
    }
    c.popf();
    c.lea(rsp, ptr[rsp + 128]);
    // r11 and the flags are free at a function's entry and at a call (System V).
    Xbyak::Label run;
    c.mov(r11, reinterpret_cast<u64>(&g_skip[static_cast<std::size_t>(tag)]));
    c.cmp(byte[r11], 0);
    c.je(run, Xbyak::CodeGenerator::T_NEAR);
    c.mov(byte[r11], 0);
    if (s.kind != Kind::Entry) {
        c.xor_(eax, eax); // (a skipped Stop: "not stopped", the caller stores nothing)
    }
    c.ret();
    c.L(run);
    if (s.kind == Kind::Entry) {
        for (std::size_t i = 0; i < Replayed; ++i) {
            c.db(s.sig[i]);
        }
    }
    c.db(0xFF); // jmp qword [rip+0]
    c.db(0x25);
    c.dd(0);
    c.dq(s.kind == Kind::Entry ? base + s.rva + Replayed : base + s.target);
    u8* const relay = Hook::NearAlloc(base, size, 14);
    if (relay == nullptr || !Hook::Rel32(base + s.rva + 5, reinterpret_cast<u64>(relay), displacement)) {
        return false;
    }
    relay[0] = 0xFF;
    relay[1] = 0x25;
    std::memset(relay + 2, 0, 4);
    const auto target = reinterpret_cast<u64>(entry);
    std::memcpy(relay + 6, &target, sizeof(target));
    Hook::FlushCode(relay, 14);
    return true;
}

#include "bloodborne_boss_ai.inl"

// VR_SEAMLESS_TEST_KILL=<s> (tests: the mock cannot fight a boss down): on the host, with a
// partner here, the boss whose bar has been up this long gets 0 HP once (seamless on or off).
// VR_SEAMLESS_TEST_DIE=<s>: this player gets 0 HP once, so long after a partner is first here;
// VR_SEAMLESS_TEST_DIE_BOSS=<s>: so long after his boss bar shows.
// VR_SEAMLESS_TEST_BELL=<s>:<9000 host, 9005 guest>: our bell rings by itself (as a rejoin's does)
// that long after we first stand free, and again every 10 s: the host's until the party is full, a
// guest's until he is in a world. For several copies on one PC, whose scripted hands are unsteady.
void TestBell(s64 now) {
    static const std::pair<s64, s32> bell = [] {
        double s = 0;
        int id = 0;
        const char* const v = std::getenv("VR_SEAMLESS_TEST_BELL");
        return v != nullptr && std::sscanf(v, "%lf:%d", &s, &id) == 2 && (id == HostBell || id == GuestBell)
                   ? std::pair<s64, s32>{static_cast<s64>(s * 1e9), id}
                   : std::pair<s64, s32>{0, 0};
    }();
    static s64 first = 0, next = 0;
    if (bell.second == 0 || !Settled(now)) {
        return;
    }
    if (first == 0) {
        first = now;
    }
    if (now - first < bell.first || now < next || (bell.second == GuestBell && SessionState() == 6) ||
        (bell.second == HostBell && Guests() >= static_cast<int>(VR::Coop::MaxGuests))) {
        return;
    }
    next = now + 10 * Second;
    LOG_INFO(Core, "VR seamless TEST: our bell {} (session {}, {} guests): {}", bell.second, SessionState(),
             Guests(), RingBell(bell.second) ? "rings" : "refused");
}

void TestTick(s64 now, int partners) {
    TestBell(now);
    static const auto env_s = [](const char* name) {
        const char* v = std::getenv(name);
        return v != nullptr ? static_cast<s64>(std::atof(v) * 1e9) : s64{0};
    };
    static const s64 kill_after = env_s("VR_SEAMLESS_TEST_KILL");
    // (VR_SEAMLESS_TEST_DIE may list several times, "60,400,900": one death each.)
    static const std::vector<s64> die_list = [] {
        std::vector<s64> t;
        if (const char* v = std::getenv("VR_SEAMLESS_TEST_DIE"); v != nullptr) {
            for (const char* p = v; *p != 0;) {
                char* end = nullptr;
                const double s = std::strtod(p, &end);
                if (end == p) {
                    break;
                }
                t.push_back(static_cast<s64>(s * 1e9));
                p = *end == ',' ? end + 1 : end;
            }
        }
        return t;
    }();
    static std::size_t next_die = 0;
    const s64 die_after = next_die < die_list.size() ? die_list[next_die] : 0;
    static const s64 die_boss_after = env_s("VR_SEAMLESS_TEST_DIE_BOSS");
    static s64 bar_since = 0, active_since = 0;
    static bool killed = false, died = false;
    static const bool lamp_set = std::getenv("VR_SEAMLESS_TEST_LAMP") != nullptr;
    // VR_SEAMLESS_TEST_SLAY=<s>: so long after a partner is first here, every other character within
    // 40 m to 0 HP (the enemies a wipe must bring back); VR_SEAMLESS_TEST_COUNT=1: the living and
    // dead characters within 40 m every 10 s (with SLAY too).
    static const s64 slay_after = env_s("VR_SEAMLESS_TEST_SLAY");
    static const bool count_on = slay_after > 0 || std::getenv("VR_SEAMLESS_TEST_COUNT") != nullptr;
    static const bool give_set = std::getenv("VR_COOP_TEST_GIVE") != nullptr;
    // VR_SEAMLESS_TEST_WARP=<s>:x,y,z[;<s>:x,y,z...]: an in-map warp of ours so long after a partner
    // is first here (a boss arena: the death rules in a boss fight, deterministic from the meeting).
    static const auto warps = [] {
        std::vector<std::pair<s64, std::array<float, 4>>> t;
        if (const char* v = std::getenv("VR_SEAMLESS_TEST_WARP"); v != nullptr) {
            const char* p = v;
            double sec = 0;
            float x = 0, y = 0, z = 0;
            int used = 0;
            while (std::sscanf(p, "%lf:%f,%f,%f%n", &sec, &x, &y, &z, &used) == 4) {
                t.push_back({static_cast<s64>(sec * 1e9), {x, y, z, 1.0f}});
                p += used;
                if (*p != ';') {
                    break;
                }
                ++p;
            }
        }
        return t;
    }();
    // VR_SEAMLESS_TEST_HURT_BOSS=<s>: the boss (his bar's) to half HP so long after his bar shows,
    // once (the host); VR_SEAMLESS_TEST_BOSS_HP=1: his HP every 10 s, also once his bar is gone (after
    // everyone fell: back to full when the game's reload restores him).
    static const s64 hurt_after = env_s("VR_SEAMLESS_TEST_HURT_BOSS");
    static const bool boss_hp_log = std::getenv("VR_SEAMLESS_TEST_BOSS_HP") != nullptr;
    // VR_SEAMLESS_TEST_PASSWORD=<s>:<password>[;<s>:<password>...]: so long after a partner is first
    // here, the Co-op page's password edit (Friends::SetPageValue), each once, in order.
    static const auto password_tests = [] {
        std::vector<std::pair<s64, std::string>> t;
        if (const char* v = std::getenv("VR_SEAMLESS_TEST_PASSWORD"); v != nullptr) {
            std::string all = v;
            std::size_t at = 0;
            while (at < all.size()) {
                const std::size_t end = std::min(all.find(';', at), all.size());
                const std::string item = all.substr(at, end - at);
                if (const std::size_t colon = item.find(':'); colon != std::string::npos) {
                    t.emplace_back(static_cast<s64>(std::atof(item.c_str()) * 1e9), item.substr(colon + 1));
                }
                at = end + 1;
            }
        }
        return t;
    }();
    if (kill_after <= 0 && die_after <= 0 && die_boss_after <= 0 && !lamp_set && !count_on && !give_set &&
        warps.empty() && hurt_after <= 0 && !boss_hp_log && password_tests.empty()) {
        return;
    }
    u8* const menu = Read<u8*>(g_base + MenuManRva);
    const u32 boss = Plausible(menu) ? Read<u32>(menu + 0x165C) : 0;
    const bool bar = boss != 0 && boss != 0xFFFFFFFF;
    const bool any_bar = bar || g_life.boss_up; // (the partner's counts for the die switch)
    if (!any_bar) {
        bar_since = 0;
    } else if (bar_since == 0) {
        bar_since = now;
        LOG_INFO(Core, "VR seamless TEST: boss bar up ({:#x}{})", boss, bar ? "" : ", the partner's");
    }
    // (VR_SEAMLESS_TEST_ALONE=1: the times count from our first frame in the world, not from a
    // partner's arrival: a lamp travel before any bell rings.)
    static const bool alone = std::getenv("VR_SEAMLESS_TEST_ALONE") != nullptr;
    if ((partners > 0 || alone) && active_since == 0) { // (seamless on or off: the control runs too)
        active_since = now;
    }
    // VR_SEAMLESS_TEST_LAMP=<s>:<lamp>[,<s>:<lamp>...]: so long after a partner is first here,
    // the game's lamp travel 0x13CDF30(lamp) (lamps: 2412951 Central Yharnam, 2402950 Cathedral
    // Ward, 2102950 the Hunter's Dream), each once, in order.
    static const auto lamp_tests = [] {
        std::vector<std::pair<s64, u32>> t;
        if (const char* v = std::getenv("VR_SEAMLESS_TEST_LAMP"); v != nullptr) {
            const char* p = v;
            double s = 0;
            unsigned lamp = 0;
            int used = 0;
            while (std::sscanf(p, "%lf:%u%n", &s, &lamp, &used) == 2) {
                t.emplace_back(static_cast<s64>(s * 1e9), lamp);
                p += used;
                if (*p != ',') {
                    break;
                }
                ++p;
            }
        }
        return t;
    }();
    static std::size_t next_lamp = 0;
    if (next_lamp < lamp_tests.size() && active_since != 0 &&
        now - active_since >= lamp_tests[next_lamp].first && !Loading() && MainAlive()) {
        const u32 lamp = lamp_tests[next_lamp++].second;
        LOG_INFO(Core, "VR seamless TEST: lamp travel to {}", lamp);
        using LampWarp = void(PS4_SYSV_ABI*)(u32);
        reinterpret_cast<LampWarp>(g_base + 0x13CDF30)(lamp);
    }
    static std::size_t next_password = 0;
    if (next_password < password_tests.size() && active_since != 0 &&
        now - active_since >= password_tests[next_password].first) {
        const auto& pw = password_tests[next_password++].second;
        const std::string notice = Libraries::Np::Friends::SetPageValue("friends_password", pw);
        LOG_INFO(Core, "VR seamless TEST: password edit: {}", notice);
    }
    static bool slain = false;
    static s64 count_next = 0;
    const bool slay_now = !slain && slay_after > 0 && active_since != 0 && now - active_since >= slay_after;
    if ((slay_now || (count_on && now >= count_next)) && !Loading() && MainAlive()) {
        count_next = now + 10 * Second;
        Transform own{};
        u8* const mgr = Read<u8*>(g_base + WorldChrRva);
        u8* const blocks = Plausible(mgr) ? Read<u8*>(mgr + 0x08) : nullptr;
        if (ReadTransform(MainPlayer(), own) && Plausible(blocks)) {
            std::array<u8*, 8> players{};
            std::size_t n_players = 0;
            ForEachPlayer([&](u8* chr) {
                if (n_players < players.size()) {
                    players[n_players++] = chr;
                }
            });
            int alive = 0, dead = 0, slew = 0;
            const s32 block_count = std::clamp(Read<s32>(blocks + 0x18), 0, 62);
            for (s32 block = 0; block < block_count + 2; ++block) {
                u8* const set = Read<u8*>(mgr + 0x850 + 8 * block);
                const s32 count = Plausible(set) ? Read<s32>(set) : 0;
                u8* const entries = Plausible(set) ? Read<u8*>(set + 0x08) : nullptr;
                for (s32 i = 0; Plausible(entries) && i < std::min(count, 0x4000); ++i) {
                    u8* const chr = Read<u8*>(entries + 0x38 * i);
                    Transform at{};
                    if (!Plausible(chr) || std::find(players.begin(), players.begin() + n_players, chr) !=
                                               players.begin() + n_players ||
                        !ReadTransform(chr, at)) {
                        continue;
                    }
                    const float dx = at.pos[0] - own.pos[0], dy = at.pos[1] - own.pos[1], dz = at.pos[2] - own.pos[2];
                    if (dx * dx + dy * dy + dz * dz > 40.0f * 40.0f) {
                        continue;
                    }
                    u8* const data = ChrData(chr);
                    const s32 hp = Plausible(data) ? Read<s32>(data + 0xF8) : 0;
                    if (hp > 0 && slay_now) {
                        Write<s32>(data + 0xF8, 0);
                        ++slew;
                        continue;
                    }
                    (hp > 0 ? alive : dead) += 1;
                }
            }
            if (slay_now) {
                slain = true;
                LOG_INFO(Core, "VR seamless TEST: slew {} characters within 40 m", slew);
            } else {
                LOG_INFO(Core, "VR seamless TEST: map {:#x} at ({:.0f}, {:.0f}, {:.0f}): {} characters alive, "
                               "{} dead within 40 m", CurrentMap(), own.pos[0], own.pos[1], own.pos[2], alive, dead);
            }
        }
    }
    // VR_COOP_TEST_GIVE=<s>[,<s>...]: a Blood Vial given to the partner then (the stab's own request
    // with the gift word, as the presenter sends it: VR, the player update hook).
    static const std::vector<s64> give_list = [] {
        std::vector<s64> t;
        if (const char* v = std::getenv("VR_COOP_TEST_GIVE"); v != nullptr) {
            for (const char* p = v; *p != 0;) {
                char* end = nullptr;
                const double sec = std::strtod(p, &end);
                if (end == p) {
                    break;
                }
                t.push_back(static_cast<s64>(sec * 1e9));
                p = *end == ',' ? end + 1 : end;
            }
        }
        return t;
    }();
    static std::size_t next_give = 0;
    if (next_give < give_list.size() && active_since != 0 && now - active_since >= give_list[next_give] &&
        !Loading() && MainAlive()) {
        // (As a vial in the hand does: his body asked for, the gift once it is read.)
        VR::CoopDown::WantPartner(now);
        VR::CoopDown::PartnerBody b{};
        if (!VR::CoopDown::LatestPartner(b, now)) {
            return;
        }
        ++next_give;
        const bool sent = VR::RequestInject(b.token);
        LOG_INFO(Core, "VR seamless TEST: a Blood Vial for the partner ({}; partner {})",
                 sent ? "requested" : "a request already pending",
                 b.down ? "down" : "up");
    }
    static std::size_t next_warp = 0;
    if (next_warp < warps.size() && active_since != 0 && now - active_since >= warps[next_warp].first &&
        !Loading() && MainAlive()) {
        const auto& w = warps[next_warp++].second;
        LOG_INFO(Core, "VR seamless TEST: warp to ({:.1f}, {:.1f}, {:.1f}): {}", w[0], w[1], w[2],
                 WarpTo(w) ? "done" : "refused");
    }
    const bool die_now = die_after > 0 && active_since != 0 && now - active_since >= die_after;
    const bool die_boss = !died && die_boss_after > 0 && bar_since != 0 && now - bar_since >= die_boss_after;
    if ((die_now || die_boss) && !Loading()) {
        if (u8* const data = ChrData(MainPlayer()); Plausible(data) && Read<s32>(data + 0xF8) > 0) {
            if (die_now) {
                ++next_die;
            } else {
                died = true;
            }
            LOG_INFO(Core, "VR seamless TEST: our hp {} -> 0", Read<s32>(data + 0xF8));
            Write<s32>(data + 0xF8, 0);
        }
    }
    const auto find_chr = [&](u32 handle) -> u8* {
        u8* const mgr = Read<u8*>(g_base + WorldChrRva);
        u8* const blocks = Plausible(mgr) ? Read<u8*>(mgr + 0x08) : nullptr;
        if (!Plausible(blocks) || handle == 0) {
            return nullptr;
        }
        const s32 block_count = std::clamp(Read<s32>(blocks + 0x18), 0, 62);
        for (s32 block = 0; block < block_count + 2; ++block) {
            u8* const set = Read<u8*>(mgr + 0x850 + 8 * block);
            const s32 count = Plausible(set) ? Read<s32>(set) : 0;
            u8* const entries = Plausible(set) ? Read<u8*>(set + 0x08) : nullptr;
            for (s32 i = 0; Plausible(entries) && i < std::min(count, 0x4000); ++i) {
                u8* const chr = Read<u8*>(entries + 0x38 * i);
                if (Plausible(chr) && Read<u32>(chr + 0x08) == handle) {
                    return chr;
                }
            }
        }
        return nullptr;
    };
    static u32 boss_known = 0;
    static bool hurt = false;
    static s64 boss_log_next = 0;
    if (bar) {
        boss_known = boss;
    }
    if (hurt_after > 0 && !hurt && LocalType() == 0 && bar && bar_since != 0 && now - bar_since >= hurt_after) {
        if (u8* const data = ChrData(find_chr(boss)); Plausible(data)) {
            hurt = true;
            const s32 max_hp = Read<s32>(data + 0xFC);
            LOG_INFO(Core, "VR seamless TEST: boss {:#x} hp {} -> {} of {}", boss, Read<s32>(data + 0xF8),
                     max_hp / 2, max_hp);
            Write<s32>(data + 0xF8, max_hp / 2);
        }
    }
    if (boss_hp_log && boss_known != 0 && now >= boss_log_next && !Loading()) {
        boss_log_next = now + 10 * Second;
        if (u8* const data = ChrData(find_chr(boss_known)); Plausible(data)) {
            LOG_INFO(Core, "VR seamless TEST: boss {:#x} hp {} of {} (his bar {})", boss_known,
                     Read<s32>(data + 0xF8), Read<s32>(data + 0xFC), bar ? "up" : "gone");
        } else {
            LOG_INFO(Core, "VR seamless TEST: boss {:#x} not loaded here", boss_known);
        }
    }
    if (kill_after <= 0 || killed || partners <= 0 || LocalType() != 0 || !bar || bar_since == 0 ||
        now - bar_since < kill_after) {
        return;
    }
    u8* const mgr = Read<u8*>(g_base + WorldChrRva);
    u8* const blocks = Plausible(mgr) ? Read<u8*>(mgr + 0x08) : nullptr;
    if (!Plausible(blocks)) {
        return;
    }
    const s32 block_count = std::clamp(Read<s32>(blocks + 0x18), 0, 62);
    for (s32 block = 0; block < block_count + 2; ++block) {
        u8* const set = Read<u8*>(mgr + 0x850 + 8 * block);
        const s32 count = Plausible(set) ? Read<s32>(set) : 0;
        u8* const entries = Plausible(set) ? Read<u8*>(set + 0x08) : nullptr;
        for (s32 i = 0; Plausible(entries) && i < std::min(count, 0x4000); ++i) {
            u8* const chr = Read<u8*>(entries + 0x38 * i);
            if (!Plausible(chr) || Read<u32>(chr + 0x08) != boss) {
                continue;
            }
            if (u8* const data = ChrData(chr); Plausible(data)) {
                const s32 hp = Read<s32>(data + 0xF8);
                Write<s32>(data + 0xF8, 0);
                killed = true;
                LOG_INFO(Core, "VR seamless TEST: boss {:#x} hp {} -> 0", boss, hp);
            }
            return;
        }
    }
}


// ---- A Blood Vial for a specific room member ----------------------------------------------
constexpr float GiveReachM = 4.0f;
bool g_flat_vials = false;
std::atomic<u32> g_vial_seq{0};
struct VialWord {
    CoopVial::Gift gift{};
    u64 endpoint{};
    s64 at{};
    int receipt_ms{-1}; // -1 gift, 0 heal receipt, positive timer cut
};
CoopVial::Receipts g_vial_receipts;
CoopVial::Queue<VialWord, 16> g_vial_in;
CoopVial::Inbox g_received; // game thread only; retain duplicate history over kept loads
std::array<CoopVial::Heal, 4> g_early{};
bool g_partner_published = false;
s64 g_vial_since = 0;

CoopVial::Peer VialPeer(u64 endpoint, s64 at) {
    std::array<u16, 8> ids{};
    const auto room = Libraries::Np::NpMatching2::CurrentRoomAuthority(&ids);
    if (!room.room || room.room != g_room_id.load(std::memory_order_relaxed)) {
        return {};
    }
    return CoopVial::Find(room, ids, endpoint, at);
}

void ClearPartner() {
    if (g_partner_published) {
        if (g_flat_vials) {
            (void)FlatAssist::channel.Offer(0, NowNs());
        }
        VR::CoopDown::SetPartner({});
        g_partner_published = false;
    }
}

// Only decline unconsumed gifts. Pop transfers ownership under the queue
// lock, so a heal already taken by the player hook cannot also be refunded.
void DeclineHeals() {
    CoopVial::Heal h;
    while (g_heals.Pop(h))
        if (h.from == VialPeer(h.from.endpoint, h.at))
            SeamlessVialRejected(h, false);
}

void ClearEarlyAid() {
    g_early_bells.Clear();
    while (g_early_vials) {
        const auto& h = g_early[--g_early_vials];
        if (h.from == VialPeer(h.from.endpoint, h.at))
            SeamlessVialRejected(h, true);
    }
}

void ResetVials(bool keep_receipts) {
    ClearPartner();
    if (g_flat_vials)
        FlatAssist::channel.Cancel();
    g_vial_since = NowNs();
    if (keep_receipts) {
        // VialInTick declines pre-load gifts through the usual duplicate filter.
        DeclineHeals();
        ClearEarlyAid();
    } else {
        g_vial_in.Clear();
        g_vial_receipts.Clear();
        g_heals.Clear();
        g_early_vials = 0;
        g_early_bells.Clear();
    }
}

void ApplyEarlyVials(s64 now, bool reject) {
    u8* const main = MainPlayer();
    const int count = g_early_vials;
    g_early_vials = 0;
    if (!Plausible(main))
        return;
    for (int i = 0; i < count; ++i) {
        const auto& h = g_early[i];
        // Already accepted while fresh. A slow death script must not expire a gift.
        if (!h.BelongsTo(VialPeer(h.from.endpoint, h.at), main, Read<u32>(main + 8)))
            continue;
        if (reject)
            SeamlessVialRejected(h, true);
        else
            ApplyReviveVial(now, h);
    }
}

void ApplyChoirBell(s64 now) {
    u8* const main = MainPlayer();
    if (ChrHp(main) != 0) {
        g_early_bells.Clear();
        return;
    }
    if (!g_early_bells.Take(main, Read<u32>(main + 8), VialPeer))
        return;
    if (const s64 cut = g_death.timer.CutForBell(now); cut > 0) {
        Common::RenderDiagnostic::WriteCoop(fmt::format(
            "Choir Bell: {:.3f} s removed, {:.3f} s left", cut / 1e9,
            (g_death.timer.until - now) / 1e9));
    }
}

bool PartnerDown(u8* chr) {
    u8* const control = Read<u8*>(chr + 0x58);
    return ChrHp(chr) <= 0 || (Plausible(control) && (Read<u16>(control + 0x114) & 1) != 0);
}

// The flat prompt needs both the actor and that exact partner's recent death report.
// A missing HP module or another player's death alone must never offer a vial.
bool ReportedDown(const CoopVial::Peer& peer) {
    std::lock_guard lock(g_seen_mutex);
    return FlatAssist::ConfirmedDown(g_seen, peer.endpoint, peer.since, NowNs());
}

// VR tracks a body for the physical stab. Flat players can assist only a nearby downed hunter.
void PartnerBodyTick(s64 now) {
    const bool flat = !VR::HasHeadset();
    const bool wanted = flat
        ? g_flat_vials && g_session && !g_unlatch_since && g_life.any_dead && !g_life.boss_up &&
              !BarUp() && MainAlive() && FlatGameplayMenuClosed()
        : now - VR::CoopDown::g_partner_wanted.load(std::memory_order_relaxed) <= Second;
    if (!wanted || Loading() || !Together()) {
        ClearPartner();
        return;
    }
    u8* const main = MainPlayer();
    Transform own{};
    if (!ReadTransform(main, own)) {
        ClearPartner();
        return;
    }
    u8* best = nullptr;
    const float reach = flat ? FlatAssist::ReachM : GiveReachM;
    float best_d2 = reach * reach;
    Transform at{};
    ForEachPlayer([&](u8* chr) {
        Transform t{};
        if (chr == main || (flat && (!Plausible(ChrData(chr)) || !PartnerDown(chr))) ||
            !ReadTransform(chr, t)) {
            return;
        }
        const float dx = t.pos[0] - own.pos[0], dy = t.pos[1] - own.pos[1], dz = t.pos[2] - own.pos[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 < best_d2) {
            best_d2 = d2;
            best = chr;
            at = t;
        }
    });
    if (best == nullptr) {
        ClearPartner();
        return;
    }
    VR::CoopDown::PartnerBody body{};
    // Use the same confirmed actor binding as remote throws. A crossing or
    // unbound actor must never retarget a vial based on position alone.
    body.hunter = Read<u32>(best + 0x08);
    const auto route = CoopHunterRoutes(now).Find(body.hunter);
    if (body.hunter && route.endpoint) {
        body.peer = VialPeer(route.endpoint, now);
        body.route_since = route.since;
    }
    if (!body.peer.room) {
        ClearPartner();
        return;
    }
    body.valid = true;
    body.ns = now;
    body.down = PartnerDown(best);
    u8* const data = ChrData(best);
    body.full = !body.down && Plausible(data) && Read<s32>(data + 0xF8) >= Read<s32>(data + 0xFC);
    body.boss = body.down && (BarUp() || g_life.boss_up);
    if (flat) {
        if (!body.down || body.boss || !ReportedDown(body.peer)) {
            ClearPartner();
            return;
        }
        const u64 token = VR::CoopDown::SetPartner(body);
        g_partner_published = true;
        if (FlatAssist::channel.Offer(token, NowNs())) {
            FlatAssist::channel.Finish(GiveFlatVial(g_base, main, token), NowNs());
        }
        return;
    }
    std::array<GrabCamera::CollisionCapsule, 15> caps{};
    const std::size_t n = VictimCapsules(best, Body::Vec3{at.pos[0], at.pos[1], at.pos[2]}, 1.0f, caps);
    for (std::size_t i = 0; i < n && i < caps.size(); ++i) {
        body.caps[i] = {caps[i].a.x, caps[i].a.y, caps[i].a.z, caps[i].b.x, caps[i].b.y, caps[i].b.z};
    }
    body.count = static_cast<int>(std::min(n, caps.size()));
    if (body.count == 0) {
        // (No collision body read: an upright torso, or a body lying where he stands.)
        const float top = body.down ? 0.2f : 1.4f;
        body.fallback = true;
        body.caps[0] = {at.pos[0], at.pos[1] + 0.2f, at.pos[2], at.pos[0], at.pos[1] + top, at.pos[2]};
        body.count = 1;
    }
    VR::CoopDown::SetPartner(body);
    g_partner_published = true;
}

// The vial's own heal on us, nothing of ours used (the flat screen: no player update hook; VR asks
// bloodborne_heal.cpp's update instead). UseGoods 1000 with the no-consume flag up for the call.
constexpr u64 UseGoodsRva = 0x18F9720;
constexpr std::array<u8, 24> UseGoodsSig = {
    0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
    0x53, 0x48, 0x83, 0xEC, 0x18, 0x41, 0x89, 0xD5, 0x41, 0x89, 0xF7, 0x48,
};
bool HealHereAsVial(u8* player) {
    u8* const mods = Plausible(player) ? Read<u8*>(player + 0x3B0) : nullptr;
    u8* const module = Plausible(mods) ? Read<u8*>(mods + 0x20) : nullptr;
    if (!Plausible(module) || Read<s32>(player + 0x490) != 0 ||
        Read<s32>(module + 0xF8) >= Read<s32>(module + 0xFC) ||
        std::memcmp(g_base + UseGoodsRva, UseGoodsSig.data(), UseGoodsSig.size()) != 0) {
        return false;
    }
    const u16 flags = Read<u16>(module + 0x200);
    Write<u16>(module + 0x200, static_cast<u16>(flags | 0x200));
    using UseGoods = u8(PS4_SYSV_ABI*)(u8*, s32, s32);
    const bool used = reinterpret_cast<UseGoods>(g_base + UseGoodsRva)(player, 1000, -1) != 0;
    Write<u16>(module + 0x200, flags);
    return used;
}

// Game thread: the words for us. Down: shorten the countdown. Up: the heal.
CoopVial::Debit VialOwner(u32 actor) {
    const auto game = GameMan();
    return {actor, Plausible(game) ? Read<s32>(game + 0x1490) : -1,
            Libraries::Np::Friends::LogoutCount()};
}

bool ReturnVial(u8* player) {
    static std::atomic<s64> check_after{};
    const auto now = NowNs();
    if (now < check_after.load(std::memory_order_relaxed))
        return false;
    if (!Plausible(player) || player != MainPlayer() || ChrHp(player) <= 0 ||
        Read<s32>(player + 0x490) != 0 || ReturningToTitle())
        return false;
    const bool full = VialBagFull(g_base);
    const auto sent = g_vial_receipts.TakeRefund(now, full);
    if (full)
        check_after.store(now + Second, std::memory_order_relaxed);
    if (!sent.rejected_at)
        return false;
    const bool returned = sent.CanReturn(VialPeer(sent.peer.endpoint, sent.rejected_at),
                                         VialOwner(Read<u32>(player + 8))) &&
                          RefundPartnerVial(g_base, player);
    Common::RenderDiagnostic::WriteCoop(returned ? "partner declined: Blood Vial returned"
                                                 : "partner declined: could not restore Blood Vial");
    return true;
}

void VialInTick(s64 now) {
    if (g_vial_receipts.RefundReady() && !IsPlayerHookInstalled() && g_session &&
        !g_unlatch_since && g_active.load(std::memory_order_relaxed) && !Loading() &&
        !g_load_from.load(std::memory_order_relaxed))
        ReturnVial(MainPlayer());
    VialWord w;
    for (int i = 0; i < 16 && g_vial_in.Pop(w); ++i) {
        if (!g_session || g_unlatch_since) {
            continue;
        }
        const auto from = VialPeer(w.endpoint, w.at);
        const bool unavailable = w.at < g_vial_since || now - w.at > CoopVial::LifetimeNs ||
                                 Loading() || g_load_from.load(std::memory_order_relaxed) ||
                                 !g_active.load(std::memory_order_relaxed);
        if (w.receipt_ms >= 0) {
            if (unavailable)
                continue;
            const auto sent = g_vial_receipts.Take(from, w.gift, w.at);
            if (sent.hunter) {
                CoopVialGlow(sent, now, sent.DelayedCut(w.at, w.receipt_ms));
                Common::RenderDiagnostic::WriteCoop(w.receipt_ms
                    ? fmt::format("partner confirmed Blood Vial: {} ms removed", w.receipt_ms)
                    : "partner confirmed Blood Vial: healed");
            }
            continue;
        }
        if (!g_received.Accept(from, w.gift, now)) {
            continue;
        }
        u8* const main = unavailable ? nullptr : MainPlayer();
        if (!Plausible(main)) {
            SeamlessVialRejected({from, w.at, nullptr, 0, w.gift.seq}, w.gift.down);
            continue;
        }
        const CoopVial::Heal heal{from, w.at, main, Read<u32>(main + 8), w.gift.seq};
        const s32 hp = ChrHp(main);
        if (hp < 0 || w.gift.down != (hp == 0)) {
            SeamlessVialRejected(heal, w.gift.down);
            continue; // A late countdown cut must never turn into a heal, or vice versa.
        }
        if (w.gift.down) {
            if (g_death.wipe) {
                SeamlessVialRejected(heal, true);
                LOG_INFO(Core, "VR seamless: a Blood Vial from our partner while everyone is down: nothing to cut");
                continue;
            }
            if (g_life.boss_up || ((!g_death.kept || g_death.boss) && BarUp())) {
                SeamlessVialRejected(heal, true);
                LOG_INFO(Core, "VR seamless: a Blood Vial from our partner in a boss fight: still down until the boss falls");
                Common::RenderDiagnostic::WriteCoop("our partner gave us a Blood Vial in a boss fight: still down until the boss falls");
                continue;
            }
            if (!g_death.kept) {
                // (Our death step has not come yet: kept for the countdown once it runs.)
                if (g_early_vials == static_cast<int>(g_early.size())) {
                    SeamlessVialRejected(heal, true);
                    continue;
                }
                g_early[g_early_vials++] = heal;
                LOG_INFO(Core, "VR seamless: a Blood Vial from our partner before our countdown: queued");
                Common::RenderDiagnostic::WriteCoop("Blood Vial received before the countdown");
                continue;
            }
            ApplyReviveVial(now, heal);
            if (!g_death.wipe_since)
                VR::CoopDown::Set(VR::CoopDown::Kind::Up, g_death.timer.until);
            continue;
        }
        if (IsPlayerHookInstalled()) {
            if (g_heals.Push(heal, false)) {
                Common::RenderDiagnostic::WriteCoop("our partner gave us a Blood Vial: heal queued");
            } else {
                SeamlessVialRejected(heal, false);
            }
        } else if (HealHereAsVial(main)) {
            SeamlessVialApplied(heal);
            Common::RenderDiagnostic::WriteCoop("our partner gave us a Blood Vial: healed");
        } else {
            SeamlessVialRejected(heal, false);
        }
    }
}

// The stock Network menu edits a separate copy. Only import an actual change on Apply,
// never a keyboard answer (the same keyboard is used for Chalice Glyphs).
namespace PasswordSync {
namespace Friends = Libraries::Np::Friends;
using OptionsFn = void(PS4_SYSV_ABI*)(u8*, u8*);
constexpr u64 LoadRva = 0x14EF730;
constexpr u64 ApplyRva = 0x14EF550;
constexpr size_t PasswordOffset = 0x20;
u8* image{};
std::mutex mutex;
CoopPassword::Menu menu;
std::atomic<bool> dirty{false};

std::string Save(const std::string& key, const std::string& value) {
    auto notice = Friends::SetPageValue(key, value);
    if (key == "friends_password" && !value.empty()) {
        // Keep the same profile ID across restarts without changing the launcher's name.
        const auto base = Friends::ProfileNameBase();
        if (!base.empty())
            SaveSetting("friends_profile_name", base);
    }
    SaveSetting(key, value);
    return notice;
}

void PS4_SYSV_ABI Load(u8* options, u8* edit) {
    if (Plausible(options)) {
        std::lock_guard lock(mutex);
        CoopPassword::Mirror(options + PasswordOffset, Friends::SavedPassword());
        menu.Begin(options + PasswordOffset);
    }
    reinterpret_cast<OptionsFn>(image + LoadRva)(options, edit);
}

void PS4_SYSV_ABI Apply(u8* options, u8* edit) {
    reinterpret_cast<OptionsFn>(image + ApplyRva)(options, edit);
    if (!Plausible(options))
        return;
    std::lock_guard lock(mutex);
    auto* field = options + PasswordOffset;
    if (auto value = menu.Changed(field); value && Friends::PageValue("friends_coop") == "1") {
        Save("friends_password", *value);
        FlushSettings();
    } else {
        CoopPassword::Mirror(field, Friends::SavedPassword());
    }
}

// Only the game thread touches game memory. Never retain a pointer across loads.
void SyncPending() {
    if (!dirty.load(std::memory_order_acquire))
        return;
    auto* data = Read<u8*>(image + GameDataRva);
    auto* options = Plausible(data) ? Read<u8*>(data + 0x48) : nullptr;
    if (Plausible(options)) {
        std::lock_guard lock(mutex);
        dirty.store(false, std::memory_order_release);
        CoopPassword::Mirror(options + PasswordOffset, Friends::SavedPassword());
    }
}

void Install(u8* module, u64 size) {
    const char* override = std::getenv("BBVR_FRIENDS_PASSWORD");
    if ((override && *override) || size < GameDataRva + sizeof(u8*))
        return;
    // Retail 1.09 bounded UTF-16 copy and explicit terminator at options+0x30.
    constexpr u8 copy[] = {0x49, 0x8d, 0x7e, 0x20, 0xba, 8, 0, 0, 0, 0xe8, 0xa8, 0, 0x6d,
                           1, 0x66, 0x41, 0xc7, 0x46, 0x30, 0, 0};
    if (std::memcmp(module + 0x14EF6F2, copy, sizeof(copy)) != 0)
        return;
    struct Site {
        u64 rva;
        u8 opcode;
        u64 original;
        OptionsFn replacement;
    };
    const Site sites[] = {{0x1BDA784, 0xe8, LoadRva, Load}, {0x1BB5054, 0xe9, ApplyRva, Apply}};
    for (const auto& site : sites) {
        const auto* at = module + site.rva;
        if (*at != site.opcode || Read<s32>(at + 1) != static_cast<s32>(site.original - site.rva - 5))
            return;
    }
    constexpr size_t stride = 16;
    auto* thunks = Hook::NearAlloc(reinterpret_cast<u64>(module), size, std::size(sites) * stride);
    if (!thunks)
        return;
    s32 offsets[std::size(sites)]{};
    for (size_t i = 0; i < std::size(sites); ++i) {
        auto* at = module + sites[i].rva;
        if (!Hook::Rel32(reinterpret_cast<u64>(at + 5), reinterpret_cast<u64>(thunks + i * stride),
                         offsets[i]) || !Hook::MakeWritable(at, 5))
            return;
    }
    std::lock_guard lock(mutex);
    image = module;
    for (size_t i = 0; i < std::size(sites); ++i) {
        Hook::WriteJump(thunks + i * stride, stride, reinterpret_cast<void*>(sites[i].replacement));
        auto* at = module + sites[i].rva;
        std::memcpy(at + 1, &offsets[i], sizeof(offsets[i])); // Preserve CALL vs tail JMP.
        Hook::FlushCode(at, 5);
    }
    dirty.store(true, std::memory_order_release);
}
} // namespace PasswordSync

} // namespace

std::string SetFriendsSetting(const std::string& key, const std::string& value) {
    std::lock_guard lock(PasswordSync::mutex);
    auto notice = PasswordSync::Save(key, value);
    if (PasswordSync::image && (key == "friends_password" || key == "friends_coop"))
        PasswordSync::dirty.store(true, std::memory_order_release);
    return notice;
}

void InstallSeamless(u64 base, u64 size) {
    static bool tried = false;
    if (tried || base == 0) {
        return;
    }
    tried = true;
    auto* module = reinterpret_cast<u8*>(base);
    PasswordSync::Install(module, size);
    if (LocalOn() && !VR::IsEnabled()) {
        InitMapCast(base, size); // flat co-op uses the query without installing VR evasion
    }
    // The first summon precedes the seamless opt-in exchange, including on flat clients.
    try {
        if (!VR::Coop::EarlyHello::Install(module, size)) {
            LOG_WARNING(Core, "Co-op: early version check unavailable, keeping native delivery");
        }
    } catch (const Xbyak::Error& e) {
        LOG_WARNING(Core, "Co-op: keeping native version delivery ({})", e.what());
    }
    if (!LocalOn()) {
        g_base = module; // Password sync also runs with seamless play disabled.
        LOG_INFO(Core, "VR seamless: off (coop_seamless=0): co-op ends as in the game");
        return;
    }
    for (const auto& s : Sites) {
        const std::size_t n = s.kind == Kind::Entry ? s.sig.size() : 5;
        bool ok = s.rva + n <= size && std::memcmp(module + s.rva, s.sig.data(), n) == 0;
        if (ok && s.kind != Kind::Entry) {
            s32 rel{};
            std::memcpy(&rel, module + s.rva + 1, 4);
            ok = s.rva + 5 + static_cast<s64>(rel) == static_cast<s64>(s.target);
        }
        if (!ok) {
            LOG_WARNING(Core, "VR seamless: unknown code at {:#x} ({}); co-op ends as in the game",
                        s.rva, s.name);
            return;
        }
    }
    g_base = module;
    std::array<s32, TagCount> displacement{};
    try {
        g_code = std::make_unique<Xbyak::CodeGenerator>(16384);
        for (int tag = 0; tag < TagCount; ++tag) {
            if (!EmitSite(base, size, tag, displacement[static_cast<std::size_t>(tag)])) {
                LOG_WARNING(Core, "VR seamless: no near relay; co-op ends as in the game");
                g_code.reset();
                g_base = nullptr;
                return;
            }
        }
        g_code->ready();
        Hook::FlushCode(const_cast<u8*>(g_code->getCode()), g_code->getSize());
    } catch (const Xbyak::Error& e) {
        LOG_ERROR(Core, "VR seamless: install failed ({})", e.what());
        g_code.reset();
        g_base = nullptr;
        return;
    }
    // (Every site writable first: a part of the hooks in would keep some of a session's steps and
    // not others, while we tell the partners that we keep sessions.)
    for (int tag = 0; tag < TagCount; ++tag) {
        const Site& s = Sites[static_cast<std::size_t>(tag)];
        if (!Hook::MakeWritable(module + s.rva, s.kind == Kind::Entry ? Replayed : 5)) {
            LOG_WARNING(Core, "VR seamless: {:#x} not writable: co-op ends as in the game", s.rva);
            g_base = nullptr;
            return;
        }
    }
    for (int tag = 0; tag < TagCount; ++tag) {
        const Site& s = Sites[static_cast<std::size_t>(tag)];
        u8* const site = module + s.rva;
        const std::size_t n = s.kind == Kind::Entry ? Replayed : 5;
        site[0] = s.kind == Kind::Call ? 0xE8 : 0xE9;
        std::memcpy(site + 1, &displacement[static_cast<std::size_t>(tag)], 4);
        if (s.kind == Kind::Entry) {
            site[5] = 0x90;
        }
        Hook::FlushCode(site, n);
    }
    if (!VR::HasHeadset()) {
        g_flat_vials = VialGiftSupported(module, size);
        InstallFlatLoadingTips(module, size, g_flat_vials);
    }
    try {
        BossCombat::installed = BossCombat::Install(base, size);
    } catch (const Xbyak::Error&) {
        BossCombat::installed = false;
    }
    if (!BossCombat::installed) {
        Common::RenderDiagnostic::WriteCoop("boss AI hooks unavailable, keeping native targeting and pauses");
    }
    // Wall support is optional. Failure must not disable the other seamless hooks.
    const char* walls = std::getenv("VR_COOP_OPEN_WORLD");
    if (!walls || std::strcmp(walls, "0") != 0) {
        try {
            if (!InstallWalls(base, size)) {
                Common::RenderDiagnostic::WriteCoop("area wall hook unavailable, keeping native walls");
            }
        } catch (const Xbyak::Error& e) {
            LOG_WARNING(Core, "VR seamless: retaining native walls ({})", e.what());
            Common::RenderDiagnostic::WriteCoop("area wall hook unavailable, keeping native walls");
        }
    }
    LOG_INFO(Core, "VR seamless: {} hooks in (boss clear, deaths, loads): with every player on a "
                   "build of ours, a boss kill, a death or a lamp keeps co-op",
             static_cast<int>(TagCount));
}

// On demand only. Use the loaded actors, including those without an AI
// controller. Exclude the party and interaction markers. Refuse malformed lists.
static bool RegroupAreaClear(Body::Vec3 here, Body::Vec3 there, std::span<u8* const> party) {
    u8* const world = Read<u8*>(g_base + WorldChrRva);
    u8* const blocks = Plausible(world) ? Read<u8*>(world + 8) : nullptr;
    const s32 count = Plausible(blocks) ? Read<s32>(blocks + 0x18) : -1;
    if (count <= 0 || count > 62)
        return false;
    s32 remaining = 16384;
    for (s32 block = 0; block < count + 2; ++block) {
        u8* const set = Read<u8*>(world + 0x850 + 8 * block);
        if (!set)
            continue;
        if (!Plausible(set))
            return false;
        const s32 slots = Read<s32>(set);
        u8* const entries = Read<u8*>(set + 8);
        if (slots < 0 || slots > remaining || (slots && !Plausible(entries)))
            return false;
        remaining -= slots;
        for (s32 i = 0; i < slots; ++i) {
            u8* const chr = Read<u8*>(entries + 0x38 * i);
            if (!Plausible(chr) || std::find(party.begin(), party.end(), chr) != party.end() ||
                ChrHp(chr) <= 0)
                continue;
            Transform t{};
            if (ReadTransform(chr, t)) {
                const Body::Vec3 pos{t.pos[0], t.pos[1], t.pos[2]};
                if ((Body::LengthSq(pos - here) <= 100.f || Body::LengthSq(pos - there) <= 100.f) &&
                    !CoopLanding::InteractionMarker(Read<s32>(chr + 0x74), Read<s32>(chr + 0x70)))
                    return false;
            }
        }
    }
    return true;
}

static const char* Regroup(s64 now, u64 room) {
    if (room != g_room_id.load() || now - g_regroup_time.load() > Second ||
        !g_latched || !g_active.load() || SessionState() != 6 || LocalType() != 1 ||
        Loading() || ReturningToTitle() || g_follow.loading_map || !g_follow.have_base ||
        !MainAlive() || g_death.kept || g_life.any_dead || !g_life.any_alive ||
        now - g_alive_since < 2 * Second || now - g_load_end_ns < 5 * Second)
        return "Wait until everyone is alive and settled.";
    if (BarUp() || g_life.boss_up)
        return "Cannot regroup during a boss fight.";
    VR::Coop::Follow host{};
    {
        std::lock_guard lock(g_seen_mutex);
        if (!g_host.Known(room) || now - g_host.at > Second)
            return "Waiting for your host.";
        host = g_host.last;
    }
    // HP stays positive in free fall. Check support before re-arming a
    // failed trip as well as before a manual warp.
    u8* const main = MainPlayer();
    Transform at{};
    if (!ReadTransform(main, at))
        return "Cannot find your hunter.";
    const Body::Vec3 here{at.pos[0], at.pos[1], at.pos[2]};
    float ground{};
    if (!LandingFloor(here.x, here.y, here.z, ground) || !(std::abs(ground - here.y) <= 0.25f))
        return "Stand on solid ground before regrouping.";
    if (SharedArea(host.map) && g_follow.Retry(host.loads)) {
        if (VR::CoopDown::TravelFailure(g_transition.kind))
            g_transition = {};
        return "Retrying travel to your host...";
    }
    if (!SharedArea(host.map) || host.map != CurrentMap() || host.loads != g_follow.followed)
        return "Wait for the host's area to load.";
    if (g_last_regroup && now - g_last_regroup < 15 * Second)
        return "Wait a moment before regrouping again.";
    // The other guests can still be alive after the host disappears or falls.
    // Use the host's live body for placement, never just their last packet.
    std::array<u8*, VR::Coop::MaxGuests + 1> party{main}; // us, the host, the other guests
    unsigned members = 2;
    ForEachPlayer([&](u8* chr) {
        if (chr == main)
            return;
        const s32 type = Read<s32>(chr + 0x78);
        if (type == 0)
            party[1] = chr;
        else if (type == 1 && members < party.size())
            party[members++] = chr;
    });
    Transform target{};
    if (!party[1] || std::any_of(party.begin() + 1, party.begin() + members, PartnerDown) ||
        !ReadTransform(party[1], target))
        return "Wait until everyone is alive and settled.";
    const Body::Vec3 there{target.pos[0], target.pos[1], target.pos[2]};
    const float distance_sq = Body::LengthSq(here - there);
    if (distance_sq < 0.0001f || (distance_sq < 4.f && MapSpherePathClear(
            here + Body::Vec3{0, 1, 0}, there + Body::Vec3{0, 1, 0}, 0.2f)))
        return "You are already together.";
    if (!RegroupAreaClear(here, there, party))
        return "Find a quiet spot away from other characters.";
    std::array<CoopLanding::Position, VR::Coop::MaxGuests> spots{};
    unsigned others = 0;
    for (unsigned i = 2; i < members; ++i) {
        Transform other{};
        if (!ReadTransform(party[i], other))
            return "Wait until everyone is settled.";
        spots[others++] = other.pos;
    }
    if (!LandingNear(target.pos, std::span<const CoopLanding::Position>(spots).first(others)) || !WarpTo(target.pos))
        return "Ask your host to stand on clear ground.";
    g_last_regroup = now;
    return "Regrouped with your host.";
}

static void RecoverGuest(s64 now, int peers) {
    auto& pending = GuestReturn::pending;
    if (peers || g_session || g_ring || ReturningToTitle()) {
        pending = {};
        return;
    }
    if (Loading() || !MainAlive()) {
        if (pending.since)
            pending = {};
        return;
    }
    auto* g = GameMan();
    const GuestReturn::Visit current{Read<u32>(g + 0x1490), CurrentMap(), Read<u32>(g + 0x1528)};
    const auto state = SessionState();
    const bool solo = g[0x1592] && state >= 0 && state != 3 && state != 6 && !BarUp() &&
                      SoloHunter(MainPlayer());
    if (const u32 lamp = pending.Check(now, current, solo, LampLit)) {
        LOG_INFO(Core, "VR seamless: interrupted guest trip, returning to personal lamp {}", lamp);
        LampTravel(lamp);
    }
}

void SeamlessNotePeers(s64 now, const Libraries::Net::P2PSidePeerInfo* peers, int n) {
    if (g_base == nullptr) {
        return;
    }
    PasswordSync::SyncPending();
    g_keep_crossing = false; // a skipped Stop cannot authorize a cleanup in a later tick
    TestTick(now, n);
    FreeBeckonInsight(now);
    if (Libraries::Np::Friends::Enabled()) { // (with Seamless co-op off too)
        OpenParty(Guests() < static_cast<int>(VR::Coop::MaxGuests));
    }
    if (!LocalOn()) {
        return;
    }
    if (GuestReturn::pending.any)
        RecoverGuest(now, n);
    if (Libraries::Np::Friends::Enabled()) {
        LiftBellRule(true); // (once: Seamless co-op and co-op with friends are read at start)
        if (const u32 map = CurrentMap(); map != 0 && !Loading()) {
            LiftBeckonFlag(g_bell_rule == 1 && map >> 24 != 21); // (the Dream: the game's rule)
            LiftResonantFlag(g_bell_rule == 1 && map >> 24 != 21);
        }
        if (LeftRejoinHunter()) {
            BossCombat::Stop();
            FreeCamera::spectator.Update(false, now);
            return;
        }
        // (Allow connections is hidden and off for now: the user, 2026-12-13, "let's hide that and
        // deactivate it for now". AllowJoinsTick stays for a later build.)
        if (AllowJoinsShown) {
            AllowJoinsTick(now);
        }
    }
    // Back after a long time with no hunter of ours (the title: our ticks stop there; a kept load
    // comes back with its session on): the session we were in is over, nothing of it is kept, and
    // its end is no dropped connection (re-review 12-12: a quit to the title rang a bell by itself
    // on the next character).
    static s64 last_tick = 0;
    if (last_tick != 0 && now - last_tick > 20 * Second && g_session) {
        if (const s32 state = SessionState(); state != 3 && state != 6) {
            ForgetSession();
            PutTypeBack();
            LOG_INFO(Core, "VR seamless: back after {} s with no hunter of ours (a long load or the title): the "
                           "old session is over, not taken for a dropped connection",
                     (now - last_tick) / Second);
        }
    }
    last_tick = now;
    static s64 room_next = 0;
    if (now >= room_next) {
        room_next = now + 500'000'000;
        std::array<u16, 8> ids{};
        const auto room = Libraries::Np::NpMatching2::CurrentRoomAuthority(&ids);
        g_party.Observe(room, g_session, ids);
        VR::Coop::MissingGuest missing{};
        if (g_session && !g_unlatch_since && !g_expected_end) {
            std::lock_guard lock(g_seen_mutex);
            g_disconnect.Observe(room, g_seen, now);
            if (n && room.local_owner)
                missing = g_disconnect.Warn(ids, g_seen, now);
        }
        if (missing.room) {
            const auto wire = missing.Encode();
            Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
        }
        g_host_ep.store(room.room != 0 && !room.local_owner && room.addr != 0
                            ? (static_cast<u64>(room.addr) << 16) | room.port
                            : 0,
                        std::memory_order_relaxed);
        g_room_id.store(room.room, std::memory_order_relaxed);
        // At most two lines per stable room, never from the event dispatcher.
        static u64 noted_agreement{}, noted_open{};
        const u64 agreed = VR::Coop::Walls::room.load();
        if (room.room && room.room == agreed) {
            if (noted_agreement != agreed) {
                noted_agreement = agreed;
                Common::RenderDiagnostic::WriteCoop("area walls: room agreed");
            }
            if (noted_open != agreed && VR::Coop::Walls::opened.load() == agreed) {
                noted_open = agreed;
                Common::RenderDiagnostic::WriteCoop("area walls: suppressed a boundary object");
            }
        }
    }
    std::array<VR::Coop::SeamlessMember, 8> members{};
    const std::size_t count = static_cast<std::size_t>(std::clamp(n, 0, 8));
    for (std::size_t i = 0; i < count; ++i) {
        members[i] = {peers[i].addr_nbo, peers[i].port_nbo, peers[i].first_ns};
    }
    VR::Coop::SeamlessParty::Decision agreement{};
    // A silent transport can still have a reserved seat. Only an empty
    // roster AND no live links make the receive-thread table irrelevant.
    if (count || g_party.roster.partner_count) {
        std::lock_guard lock(g_seen_mutex);
        agreement = g_party.Check(now, std::span(members).first(count), g_seen);
        g_life = VR::Coop::PartnersLife(now, std::span(members).first(count), g_seen);
    } else {
        g_life = {};
    }
    g_death_pair = agreement.death_pair;
    const bool all = agreement.active;
    // Only the game thread publishes this state (including title teardown).
    if (g_active.load(std::memory_order_relaxed) != all) {
        g_active.store(all, std::memory_order_relaxed);
        LOG_INFO(Core, "VR seamless: {}", all ? "every player here keeps the session (boss kills, deaths)"
                                              : "seamless off for now (alone, or a player who does not keep sessions)");
    }
    // Ours to the others: twice a second, and at once when we go down or get up.
    static s64 send_next = 0;
    static bool last_dead = false;
    const bool dead = n > 0 && !MainAlive();
    if (n > 0 && (now >= send_next || dead != last_dead)) {
        const VR::Coop::SeamlessState state{true, dead, BarUp()};
        send_next = now + 500'000'000;
        last_dead = state.dead;
        const auto wire = VR::Coop::EncodeSeamless(state);
        Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
    }
    RolesTick();
    LoadsTick(now, agreement.keep);
    if (g_latched) SkyTick(now);
    FollowTick(now, n);
    if (const u64 room = g_regroup_room.load(std::memory_order_acquire)) {
        // Keep the slot busy until the game has used its original timestamp.
        g_regroup_notice.store(Regroup(now, room));
        g_regroup_room.store(0, std::memory_order_release);
    }
    WorldSendTick(now, n);
    DreamTick(now);
    // Publish after DreamTick has started or stopped the bell, including on timeout.
    const bool rejoining = g_ring != 0 && !Loading() && MainAlive() &&
                           (CurrentMap() >> 24) != 21 && !Together();
    const bool following = g_latched && g_follow.loading_map && all &&
                           !Loading() && !ReturningToTitle() && MainAlive();
    auto notice = VR::CoopDown::Kind::None;
    if (g_transition.kind != VR::CoopDown::Kind::None) {
        notice = g_transition.Tick(now, g_latched && all && !following && !rejoining &&
            !g_follow.loading_map && !g_death.kept && SessionState() == 6 && LocalType() == 1 &&
            !Loading() && !ReturningToTitle() && MainAlive() && !BarUp() &&
            g_alive_since && now - g_alive_since >= 2 * Second);
    }
    VR::CoopDown::SetTravel(following, rejoining, notice);
    DeathTick(now);
    FreeCamera::spectator.Update(g_death.kept && !g_death.wipe && !g_death.wipe_since &&
                                 g_active.load(std::memory_order_relaxed) && g_life.any_alive &&
                                 VR::CoopDown::Current() == VR::CoopDown::Kind::Boss && VR::HasHeadset(), now);
    VialInTick(now);
    if (VR::HasHeadset()) {
        PartnerBodyTick(now);
    }
    DownedBodyTick(now);
    RemoteReviveTick(now);
    if (n || BossCombat::activeRoom)
        BossCombat::Tick(now, n);
    UnlockTick(now);
}

void SeamlessFlatAssistTick(s64 now) {
    if (g_flat_vials && (g_partner_published || (g_session && g_life.any_dead))) {
        PartnerBodyTick(now);
    }
}

void NoteCoopLampWarp(u32 destination) {
    std::lock_guard lock(g_seen_mutex);
    g_lamp_pending = {g_room_id.load(), destination, 0};
    g_lamp_at = NowNs();
}

const char* RequestRegroup() {
    const u64 room = g_room_id.load();
    const s64 now = NowNs();
    const bool pending = g_regroup_room.load(std::memory_order_acquire) != 0;
    if (!VR::Coop::GuestFollow::CanRequestRegroup(now, g_regroup_time.load(), pending))
        return nullptr;
    g_regroup_time.store(now);
    if (!room || !g_active.load() || !g_host_ep.load())
        return "Only guests in seamless co-op can regroup.";
    g_regroup_notice.store(nullptr);
    g_regroup_room.store(room, std::memory_order_release);
    return "Checking the way to your host...";
}

const char* TakeRegroupNotice() {
    if (!g_regroup_notice.load(std::memory_order_acquire))
        return nullptr;
    return g_regroup_notice.exchange(nullptr);
}

bool SeamlessEnabled() {
    return LocalOn();
}

bool SeamlessKept() {
    return g_kept_flag.load(std::memory_order_relaxed);
}

VR::Coop::ModeVisit ReadModeVisit(s64 now) {
    VR::Coop::ModeVisit visit{};
    visit.login = Libraries::Np::Friends::LogoutCount();
    if (!g_base)
        return visit;
    visit.title = ReturningToTitle();
    visit.recovering = g_session || g_guest_to_dream || Rejoining(now);
    if (const auto* game = GameMan(); Plausible(game) && !game[0x08]) {
        visit.slot = Read<s32>(game + 0x1490);
        const auto state = SessionState();
        visit.home = game[0x1592] && state >= 0 && state != 3 && state != 6;
    }
    return visit;
}

bool GameOnlineMode() {
    u8* const man = g_base != nullptr ? GameMan() : nullptr;
    return !Plausible(man) || Read<u8>(man + 0x1590) != 0;
}

std::optional<KeyFight> GuestKeyFight(u64 room, u32 watching) {
    namespace C = CoopPickup::Cleric;
    if (!g_base || !room || room != g_room_id.load() || !g_active.load() || !SeamlessKept() ||
        Loading() || !MainAlive() ||
        SessionState() != 6 || LocalType() != 1 || GameMan()[0x1592] != 0)
        return {};
    auto* const man = Read<u8*>(g_base + EventFlagManRva);
    if (!Plausible(man) || Read<u32>(man + 0x80) != 1)
        return {};
    const bool bar = BarUp();
    if (!bar && !watching)
        return {};
    const auto on = [](const u8* group, u32 flag) {
        return (group[(flag % 1000) / 8] & (0x80u >> (flag % 8))) != 0;
    };
    const auto map = CurrentMap();
    for (const auto& key : C::Keys) {
        if (key.Map() != map || (watching && key.event != watching))
            continue;
        const auto* death = FlagGroup(key.event / 1000);
        const auto* fight = FlagGroup(key.started / 1000);
        if (!death || !fight)
            continue;
        const bool dead = on(death, key.event);
        Transform pos{};
        const bool fighting = bar && !dead && on(fight, key.started) &&
            (on(fight, key.entered) || (key.event == C::Dead &&
             ReadTransform(MainPlayer(), pos) && C::OnBridge(pos.pos[0], pos.pos[1], pos.pos[2])));
        if (watching || fighting)
            return KeyFight{g_guest_clears.load(), fighting, dead, key.event};
    }
    return {};
}

// Called during map construction, before Loading() becomes false. The
// caller also checks the active manager, mapped ranges and non-overlap.
u8* GuestTreasureBlock(u32 flag) {
    return g_base && Plausible(GameMan()) && GameMan()[0x1592] == 0 &&
           CoopPickup::PoolOffset(flag) < CoopPickup::PoolBytes ? FlagGroup(flag / 1000) : nullptr;
}

const u8* SharedPickupBlock(u32 flag) {
    return g_base && !Loading() && CoopPickup::Find(flag) ? FlagGroup(flag / 1000) : nullptr;
}

std::optional<bool> EquipmentPickupFlag(u32 map, u32 flag) {
    if (!g_base || Loading() || !GameMan()[0x1592] || map != CurrentMap() ||
        !CoopPickup::Loot::EquipmentFlag(map, flag))
        return {};
    const auto* group = FlagGroup(flag / 1000);
    if (!group)
        return {};
    return (group[(flag % 1000) / 8] & (0x80u >> (flag % 8))) != 0;
}

std::optional<bool> SharedPickupFlag(u32 flag) {
    const auto* group = SharedPickupBlock(flag);
    if (!group)
        return {};
    const u32 bit = flag % 1000;
    return (group[bit / 8] & (0x80u >> (bit % 8))) != 0;
}

bool ReturningToTitle() {
    if (!g_base)
        return false;
    const auto* event = Read<u8*>(g_base + EventManRva);
    const auto* request = Plausible(event) ? Read<u8*>(event + 0x10) : nullptr;
    // The game's return-to-title routine at 0x138BAF0 writes request 2. Death uses 4.
    return Plausible(request) && Read<s32>(request + 8) == 2;
}

PickupWorld SharedPickupWorld(u64 room, bool personal_treasure) {
    if (!g_base || Loading() || !MainAlive() || (!personal_treasure && BarUp()))
        return PickupWorld::Unknown;
    const bool home = Read<u8>(GameMan() + 0x1592) != 0;
    const auto state = SessionState();
    if (!room && home && state >= 0 && state != 3 && state != 6 && SoloHunter(MainPlayer()))
        return PickupWorld::Home;
    if (room && room == g_room_id.load() && g_active.load() && SeamlessKept()) {
        if (state == 3 && home && LocalType() == 0)
            return PickupWorld::Host;
        if (state == 6 && !home && LocalType() == 1)
            return PickupWorld::Guest;
    }
    return PickupWorld::Unknown;
}

bool SeamlessGiveTarget(u64 token, VR::CoopDown::PartnerBody& out) {
    const s64 now = NowNs();
    if (!token || !VR::CoopDown::LatestPartner(out, now) || out.token != token ||
        !g_active.load(std::memory_order_relaxed) || Loading()) {
        return false;
    }
    const auto route = CoopHunterRoutes(now).Find(out.hunter);
    return route.endpoint && route.since == out.route_since &&
           VialPeer(route.endpoint, now) == out.peer;
}

std::optional<CoopVial::Heal> SeamlessTakeHeal(u8* player) {
    const bool refund = g_vial_receipts.RefundReady() && !g_load_from.load(std::memory_order_relaxed);
    if ((!refund && !g_heals.Ready()) || !g_active.load(std::memory_order_relaxed) || Loading() ||
        Read<s32>(player + 0x490) != 0) { // an item is in use, leave it queued
        return std::nullopt;
    }
    if (refund && ReturnVial(player))
        return std::nullopt;
    CoopVial::Heal h;
    const s64 now = NowNs();
    for (int i = 0; i < 3 && g_heals.Pop(h); ++i) {
        const auto peer = VialPeer(h.from.endpoint, h.at);
        if (h.Current(peer, player, Read<u32>(player + 8), now))
            return h;
        if (h.from == peer)
            SeamlessVialRejected(h, false);
    }
    return std::nullopt;
}

static void SendVialReply(const CoopVial::Heal& heal, u16 ms, bool down) {
    const auto wire = CoopVial::EncodeReceipt(heal.from, heal.seq, ms, down);
    // Like the gift, send twice. The donor consumes at most one confirmation.
    Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
    Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
}

void SeamlessChoirBell(u32 caster, const CoopDown::ChoirBell& pulse) {
    if (!g_base || g_death.timer.bell_used || !CanReceiveChoirBell() || Loading() || BarUp())
        return;
    u8* const main = MainPlayer();
    Transform body{};
    if (!caster || ChrHp(main) != 0 || !ReadTransform(main, body) || !pulse.Reaches(body.pos))
        return;
    const u32 hunter = Read<u32>(main + 8);
    if (!hunter || caster == hunter || (caster >> 28) != 1)
        return;
    // The local game creates a copy of each partner's projectile. Check its
    // owner in this world as well as the current room, never the closest body.
    bool ally = false;
    ForEachPlayer([&](u8* chr) {
        if (Read<u32>(chr + 8) == caster) {
            const s32 type = Read<s32>(chr + 0x78);
            ally = (type == 0 || type == 1) && ChrHp(chr) > 0;
        }
    });
    if (!ally)
        return;
    const s64 now = NowNs();
    const auto route = CoopHunterRoutes(now).Find(caster);
    if (route.endpoint) {
        const auto peer = VialPeer(route.endpoint, now);
        if (peer.room)
            g_early_bells.Add({peer, now, main, hunter});
    }
}

void SeamlessVialApplied(const CoopVial::Heal& heal, s64 cut_ns) {
    SendVialReply(heal, static_cast<u16>((cut_ns + 999'999) / 1'000'000), cut_ns > 0);
}

void SeamlessVialRejected(const CoopVial::Heal& heal, bool down) {
    SendVialReply(heal, CoopVial::Rejected, down);
}

void SeamlessSendVial(const VR::CoopDown::PartnerBody& target, u32 paid_by) {
    const u32 seq = g_vial_seq.fetch_add(1) + 1;
    g_vial_receipts.Remember({target.peer, seq, target.hunter, target.route_since, NowNs(),
                              target.down, VialOwner(paid_by)});
    const auto wire = CoopVial::Encode(target.peer, seq, target.down);
    Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
    Libraries::Net::P2PSideSend(wire.data(), static_cast<u32>(wire.size()));
    Common::RenderDiagnostic::WriteCoop("sent our partner a Blood Vial");
}

bool SeamlessPacket(u32 addr, u16 port, const u8* data, std::size_t size) {
    if (size == sizeof(VR::Coop::BossAI::Wire) &&
        BossCombat::Observe::Packet((u64(addr) << 16) | port, data, size))
        return true;
    if (SharedPickupPacket(addr, port, data, size))
        return true;
    if (size == CoopVial::ReceiptWire{}.size()) {
        CoopVial::Gift reply{};
        u16 ms{};
        if (CoopVial::DecodeReceipt(data, size, reply, ms)) {
            if (reply.room == g_room_id.load(std::memory_order_relaxed)) {
                const u64 endpoint = (static_cast<u64>(addr) << 16) | port;
                if (ms == CoopVial::Rejected)
                    g_vial_receipts.Reject(endpoint, reply, NowNs());
                else
                    g_vial_in.Push({reply, endpoint, NowNs(), ms});
            }
            return true;
        }
    }
    // A vial gift only: 'B','V' is also the co-op body frame (coop_pose.h, 36 bytes), the partner's
    // hands and the hunter route the gifts themselves need. Claiming every 'B','V' here stopped both
    // (mock dream3 12-15: "arms are drawn from his own hands" never came after the merge).
    if (CoopVial::Gift gift; CoopVial::Decode(data, size, gift)) {
        if (gift.room == g_room_id.load(std::memory_order_relaxed)) {
            g_vial_in.Push({gift, (static_cast<u64>(addr) << 16) | port, NowNs()});
        }
        return true;
    }
    if (size < 2 || data[0] != 'B' || (data[1] != 'S' && data[1] != 'F' && data[1] != 'W')) {
        return false;
    }
    const s64 now = NowNs();
    // (World state and the host's whereabouts: from the room's host alone.)
    const u64 from = (static_cast<u64>(addr) << 16) | port;
    const bool from_host = from != 0 && from == g_host_ep.load(std::memory_order_relaxed);
    if (data[1] == 'W') {
        // ('B','W' 1 is a whip's chain too, at most 75 bytes: not a world chunk, it goes on.)
        VR::Coop::WorldChunk c{};
        if (!VR::Coop::DecodeWorld(data, size, c)) {
            return false;
        }
        // (Of the room we are in only, as his whereabouts: code review 12-12.)
        const u64 room = g_room_id.load(std::memory_order_relaxed);
        if (from_host && room != 0 && c.room == static_cast<u32>(room)) {
            WorldChunkIn(c, now, from, room);
        }
        return true;
    }
    if (data[1] == 'F') {
        VR::Coop::Follow f{};
        // (His words of the room we are in only: a late one of a room before, the same friend
        // hosting again, is not this session's.)
        const u64 room = g_room_id.load(std::memory_order_relaxed);
        if (from_host && room && size == VR::Coop::LampTrip::Wire{}.size() && data[2] == 3) {
            const auto lamp = VR::Coop::LampTrip::Decode(data, size, room);
            if (lamp.room) {
                std::lock_guard lock(g_seen_mutex);
                if (from != g_host_ep.load() || room != g_room_id.load())
                    return true;
                g_lamp_received = lamp;
                g_lamp_received_at = now;
            }
            return true;
        }
        if (from_host && VR::Coop::DecodeFollow(data, size, f) && room != 0 && f.room == static_cast<u32>(room)) {
            std::lock_guard lock(g_seen_mutex);
            if (from != g_host_ep.load() || room != g_room_id.load())
                return true;
            g_host.Observe(room, f, now);
        }
        return true;
    }
    if (from_host && size == VR::Coop::MissingGuest::Wire{}.size()) {
        const auto missing = VR::Coop::MissingGuest::Decode(data, size);
        if (missing.room) {
            std::lock_guard lock(g_seen_mutex);
            g_disconnect.NoteMissing(missing, addr, port, now);
        }
        return true;
    }
    VR::Coop::SeamlessState s{};
    if (!VR::Coop::DecodeSeamless(data, size, s)) {
        return true;
    }
    std::lock_guard lock(g_seen_mutex);
    auto slot = std::find_if(g_seen.begin(), g_seen.end(),
                             [&](const auto& e) { return e.addr == addr && e.port == port; });
    if (slot == g_seen.end()) {
        slot = std::min_element(g_seen.begin(), g_seen.end(),
                                [](const auto& a, const auto& b) { return a.at_ns < b.at_ns; });
    }
    slot->Receive(addr, port, now, s);
    return true;
}

} // namespace VR::Bloodborne

// The second place a downed partner is put back in sight: when his pose is written, late in the
// frame, after the game's own update has faded him again (the mock, 2026-12-16: with the tick
// alone his body flickered for two seconds while the game's fade ran). One load when nobody is
// down.
void VR::Bloodborne::SeamlessKeepDownedBody(u8* chr) {
    for (const auto& d : g_downed) {
        if (d.load(std::memory_order_relaxed) == chr) {
            if (u8* const mods = Read<u8*>(chr + 0x3B0); Plausible(mods)) {
                ShowBody(chr, mods);
            }
            return;
        }
    }
}

// core/vr/session_pause.h: with another player in the world the headset off does not pause.
bool VR::SharedWorld() {
    return VR::Bloodborne::PartnerHere();
}
