// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <atomic>
#include <optional>

#include "core/libraries/np/friends/friends_coop.h"
#include "core/libraries/np/np_matching2/room_authority.h"
#include "core/vr/coop_landing.h"
#include "core/vr/coop_pose.h"

namespace VR::Coop {

// Only a complete host block advances the phase. Snap numbers are shared by
// all blocks. A delayed block must not change night back to evening.
inline constexpr s64 WorldHistoryNs = 120'000'000'000;
struct HostSky {
    static constexpr s64 Fresh = 5'000'000'000;
    u32 room{};
    u16 snap{};
    u8 sky{};
    s64 at{};
    u8 baseline{};

    bool Observe(u32 source, u16 seq, u8 phase, s64 now) {
        const bool expired = room != source || now - at > Fresh;
        // A load can outlast freshness. Keep ordering until block history expires too.
        if (room == source && now - at <= WorldHistoryNs && !NewerSnap(seq, snap))
            return false;
        const bool changed = expired || phase != sky;
        // Joining an existing world is not a transition. Zero also comes from old clients.
        const bool same = source == room && now - at <= WorldHistoryNs;
        *this = {source, seq, phase, now, same && baseline ? baseline : phase};
        return changed && phase == 2; // only nightfall changes in a live map
    }

    // Only after applying a complete, fresh snapshot to the guest's live world.
    bool TakeRise() {
        if (!baseline || sky <= baseline)
            return false;
        baseline = sky;
        return true;
    }

    u8 ForRoom(u32 current, s64 now) const {
        return current && current == room && now - at <= Fresh ? sky : 0;
    }
};

// Host movement and Dream notifications share a sequence number. The receive
// thread updates these under g_seen_mutex. Only TakeDream runs without it.
struct HostTravel {
    Follow last{};
    s64 at{};
    u64 room{};
    std::atomic<u64> dream_room{};

    bool Known(u64 current) const { return current && room == current; }

    // A third hunter timed out, but our host is still here. Only a fresh
    // position from the same room and completed trip can cancel a return.
    bool StillTogether(u64 current, u32 map, u8 trip, s64 now) const {
        return Known(current) && map && map != UINT32_MAX && last.map == map && last.loads == trip &&
               at && now >= at && now - at < SeamlessSilenceNs &&
               dream_room.load(std::memory_order_relaxed) != current;
    }

    void Observe(u64 source, const Follow& f, s64 now) {
        const bool same = Known(source);
        if (f.dream) {
            if (same && Newer(f.seq, last.seq))
                dream_room.store(source, std::memory_order_relaxed);
        } else if (!same || Newer(f.seq, last.seq) || now - at > 5'000'000'000) {
            last = f;
            at = now;
            room = source;
        }
    }

    bool TakeDream(u64 current) {
        if (!dream_room.load(std::memory_order_relaxed))
            return false;
        return dream_room.exchange(0, std::memory_order_relaxed) == current && current != 0;
    }

    void Clear() {
        last = {};
        at = 0;
        room = 0;
        dream_room.store(0, std::memory_order_relaxed);
    }
};

// If the host starts loading during the guest's three-second wipe confirmation,
// allow time for his lamp update. Silence alone never establishes a wipe.
inline constexpr s64 WipeWaitNs = 90'000'000'000;
inline bool WithinDeathGrace(s64 unseen_ns, bool waiting_for_lamp, bool confirming_wipe) {
    // Once waiting for the lamp, WipeTick enforces the deadline from wipe_at.
    return waiting_for_lamp || unseen_ns < (confirming_wipe ? WipeWaitNs : 45'000'000'000);
}

// Supplement the unchanged BF2 stream. Old clients simply ignore this
// announcement. A packet alone can never start a reload or a transfer.
struct LampTrip {
    u64 room{};
    u32 map{};
    u8 load{};
    using Wire = std::array<u8, 17>;
    Wire Encode() const {
        Wire b{'B', 'F', 3, 'L', load};
        std::memcpy(b.data() + 5, &room, 8);
        std::memcpy(b.data() + 13, &map, 4);
        return b;
    }
    static LampTrip Decode(const u8* b, size_t size, u64 current) {
        if (!b || size != Wire{}.size() || std::memcmp(b, "BF\3L", 4))
            return {};
        LampTrip t{};
        t.load = b[4];
        std::memcpy(&t.room, b + 5, 8);
        std::memcpy(&t.map, b + 13, 4);
        return t.room == current && t.map && t.map != UINT32_MAX ? t : LampTrip{};
    }
    bool Matches(u64 current, u32 destination, u8 trip) const {
        return room && room == current && map && map != UINT32_MAX && map == destination &&
               load == trip;
    }
};

// The trip back to one's own world, for a hunter who is in it already.
constexpr bool InvalidHostReturn(bool home, u32 forced_map) {
    return home && forced_map == UINT32_MAX;
}

// Each player's role in a session comes with his hunter: 0 for the host of a world, others for its
// visitors. A shared load can make a guest's hunter again with role 0, on his PC and on ours.
// Nothing shows until he leaves: the game then takes him for the host, has no farewell for him
// ("?ActionEventInfo?") and sends everyone still here home, so the host's world loads again.
class GuestRoles {
public:
    static constexpr s32 Cooperator = 7;

    // A co-op guest by his hunter's type. A trip of his own can make even that the host's (0), but
    // in a world of ours nobody else is its host.
    static constexpr bool Guest(s32 type, bool our_world) {
        return type == 1 || (our_world && type == 0);
    }

    // The role to put back, 0 when nothing is lost.
    s32 Lost(std::size_t seat, s32 player, bool guest, s32 role) {
        if (seat >= seats.size())
            return 0;
        Seat& s = seats[seat];
        if (player != s.player)
            s = {player, 0};
        if (player == -1 || !guest)
            return 0;
        if (role != 0) {
            s.role = role;
            return 0;
        }
        return s.role ? s.role : Cooperator;
    }

private:
    struct Seat {
        s32 player{-1};
        s32 role{};
    };
    std::array<Seat, 5> seats{}; // the four others, then our own hunter
};

// StageTransition also runs during teardown, when there is no destination.
// A recently disconnected hunter may still have a reserved seat then.
constexpr bool KeepTravel(u32 destination, u32 current) {
    const u32 area = destination >> 24;
    return area != 0 && area != 0xff && area != 21 && (area != 29 || (current >> 24) == 29);
}

// A wipe or a host's Rest must reload the world even in the current map. Only
// settle the host's trip after that reload and the usual position check.
struct GuestFollow {
    static constexpr s64 Second = 1'000'000'000;
    // The page is the sole producer. Ignored taps must not extend either
    // the debounce window or the lifetime of an outstanding request.
    static constexpr bool CanRequestRegroup(s64 now, s64 last, bool pending) {
        return !pending && (!last || now - last >= Second);
    }

    s64 next_try{};
    s64 requested_at{};
    u32 loading_map{}; // nonzero only while a load is outstanding
    u8 followed{};     // last host load count for which we confirmed our position
    u8 trip{};         // host load count being attempted
    u8 tries{};
    bool have_base{};
    bool needs_reload{};
    bool exhausted{};
    bool rejoining{}; // the summon loaded our sign, possibly far from the host
    // The host load count our last arrived load was for (Next's reload_always: one load per host
    // load, then the usual position check, never a second load for the same one).
    u8 loaded{};
    bool loaded_valid{};

    void BeginWipe(u8 previous, u8 current) {
        *this = {};
        have_base = true;
        followed = previous;
        trip = current;
        needs_reload = true;
    }

    void RequestLoad(u32 map, s64 now, bool accepted) {
        ++tries;
        next_try = now + 3 * Second;
        if (accepted) {
            loading_map = map;
            requested_at = now;
        }
    }

    static constexpr u8 MaxTries = 3;
    // The attempt about to be made is the last one before Exhausted. A
    // landing that only fails for want of a clear spot then uses the host's own.
    bool LastTry() const { return tries + 1 >= MaxTries; }

    bool Due(u8 current, s64 now) const {
        return (current != followed || rejoining) && !loading_map && now >= next_try &&
               (!exhausted || current != trip);
    }

    // Regroup may re-arm only this failed trip. Preserve the arrival proof so
    // a retry of placement never repeats a Rest, refill or world reload.
    bool Retry(u8 current) {
        if (!have_base || !exhausted || loading_map || current != trip)
            return false;
        exhausted = false;
        tries = 0;
        next_try = 0;
        return true;
    }

    // Called only while standing, with a fresh host update and no load in flight.
    enum class Action { Wait, Load, Position, Exhausted };
    // reload_always: a host load in our map is loaded here too (his lamp's Rest or Travel reset
    // his world; only our own load resets ours), once per host load.
    Action Next(u8 current, s64 now, bool same_map, bool reload_always = false) {
        if (!Due(current, now)) {
            return Action::Wait;
        }
        if (current != trip) {
            // The host may travel again while our wipe reload is pending. A
            // new destination gets fresh attempts, but still needs a fresh world.
            trip = current;
            tries = 0;
            exhausted = false;
        }
        if (tries >= MaxTries) {
            exhausted = true;
            return Action::Exhausted;
        }
        // Before the loading flag rises, the old hunter is still standing in the
        // destination map. Require the same fresh load end as a wipe in that case.
        if (reload_always && same_map && current != followed && !(loaded_valid && loaded == current)) {
            needs_reload = true;
        }
        return needs_reload || !same_map ? Action::Load : Action::Position;
    }

    void PositionResult(bool placed, s64 now, bool unstreamed = false) {
        if (placed) {
            rejoining = false;
            followed = trip;
            tries = 0;
        } else {
            // A distant sign can be on the right map without the host's
            // collision. Stream it once, never repeat a confirmed arrival.
            if (unstreamed && rejoining && trip == followed && !(loaded_valid && loaded == trip))
                needs_reload = true;
            ++tries;
            next_try = now + 2 * Second;
        }
    }

    // Only after CheckArrival returned Ready. A fresh announcement is
    // required in addition to the regular follow and a real local reload.
    bool AtHostLamp(const LampTrip& lamp, s64 received, u64 room, const Follow& host,
                    u32 destination, s64 now, s64 load_end) const {
        return have_base && loaded_valid && !loading_map && requested_at > 0 &&
               !(rejoining && loaded == followed) &&
               load_end > requested_at && load_end <= now && received > 0 &&
               received <= now && now - received < 90 * Second &&
               received >= requested_at - 3 * Second && !host.dream &&
               host.map == destination && host.loads == loaded &&
               lamp.Matches(room, destination, loaded);
    }

    enum class Arrival { Waiting, Retry, Ready };
    Arrival CheckArrival(s64 now, s64 load_end, bool settled, u32 map) {
        // A slow load can still succeed. Never abandon it while the game is
        // loading or the new character has yet to stand.
        if (!settled || !loading_map) {
            return Arrival::Waiting;
        }
        if (map == loading_map && (!needs_reload || load_end > requested_at)) {
            loading_map = 0;
            needs_reload = false;
            tries = 0;
            loaded = trip;
            loaded_valid = true;
            return Arrival::Ready;
        }
        if (load_end > requested_at || now - requested_at > 90 * Second) {
            loading_map = 0;
            return Arrival::Retry;
        }
        return Arrival::Waiting;
    }
};

inline Libraries::Np::Friends::RejoinLinks RejoinHellos(
    const Libraries::Np::NpMatching2::RoomRoster& room, const std::array<u16, 8>& ids,
    std::span<const SeamlessSeen> seen, s64 now) {
    Libraries::Np::Friends::RejoinLinks links;
    if (!room.local_owner || room.partner_count > ids.size()) {
        return links;
    }
    links.room = room.room;
    for (size_t i = 0; i < room.partner_count; ++i) {
        if (!ids[i] || ids[i] > links.seen.size()) {
            continue;
        }
        const auto& p = room.partners[i];
        for (const auto& hello : seen) {
            if (hello.on && hello.addr == p.addr && hello.port == p.port &&
                hello.at_ns <= now && now - hello.at_ns < VR::Coop::SeamlessSilenceNs &&
                room.AcceptsHello(p.addr, p.port, hello.at_ns)) {
                links.seen[ids[i] - 1] = hello.at_ns;
                break;
            }
        }
    }
    return links;
}

// A native map load can temporarily report no character (-1). Only a different valid
// slot, an actual return-to-title request, or a sign-out ends this hunter's recovery.
struct RejoinHunter {
    int slot = -1;
    u32 login{};
    bool known{};

    bool Changed(int current, u32 logout_count, bool to_title) {
        const bool valid = current >= 0 && current < 10;
        const bool changed = to_title || (known && (login != logout_count ||
                                                    (valid && slot >= 0 && current != slot)));
        if (valid) {
            slot = current;
        }
        login = logout_count;
        known = true;
        return changed;
    }
};

// A missing room alone is normal during a load. Only a confirmed return home
// outside recovery, or a change of hunter, ends the host's override early.
struct ModeVisit {
    int slot = -1;
    u32 login{};
    bool title{};
    bool home{};
    bool recovering{};
};

struct GuestMode {
    RejoinHunter hunter;
    ModeHello heard{};
    s64 received{};
    u32 addr{};
    u16 port{};

    using Roster = Libraries::Np::NpMatching2::RoomRoster;

    bool Begin(const Roster& room, ModeVisit visit, s64 now) {
        if (hunter.Changed(visit.slot, visit.login, visit.title) ||
            (!visit.recovering && (room.local_owner || (!room.room && visit.home)))) {
            heard = {};
            received = now; // reject cached packets even if the same endpoint is reused
            return false;
        }
        return room.room && !room.local_owner;
    }

    void Observe(const Roster& room, u32 from, u16 source_port, ModeHello mode, s64 stamp) {
        if (stamp > received && mode.room == room.room && from == room.addr &&
            source_port == room.port && stamp >= room.local_since &&
            room.AcceptsHello(from, source_port, stamp)) {
            heard = mode;
            received = stamp;
            addr = from;
            port = source_port;
        }
    }

    int Effective(const Roster& room, s64 now) const {
        const bool current = room.room && heard.room == room.room && addr == room.addr &&
                             port == room.port && received >= room.local_since;
        return HostMode(room.room && room.local_owner, current, heard, received, now);
    }
};

// Checked twice per second only while the host is recovering a disconnected party.
struct HostRejoinWait {
    static constexpr s64 WindowNs = 300'000'000'000;
    s64 deadline{}, stable_since{};
    u64 stable_room{};
    u32 live{};
    s64 retained_since{}; // Only a host still playing with another guest can reuse its room.

    bool Observe(s64 now, s64 started, u64 room, u32 present, bool complete) {
        if (started && (live & ~present)) {
            deadline = std::min(started + 2 * WindowNs, now + WindowNs);
        }
        live = present;
        if (!complete || room != stable_room) {
            stable_since = 0;
        }
        stable_room = room;
        if (complete && !stable_since) {
            stable_since = now;
        }
        // Let a last hello from a crashed process age out before silencing the bell.
        return complete && now - stable_since >= SeamlessSilenceNs;
    }
    bool Expired(s64 now, s64 started) const {
        return started && now > std::max(started + WindowNs, deadline);
    }
};

inline bool RejoinComplete(bool host, int present, int expected) {
    return !host || present >= expected;
}

// The transport forgets an endpoint after only three quiet seconds. During a load,
// keep checking every admitted player, even one no longer in that short-lived list.
// Never renew one player's loading grace with another player's traffic.
struct SeamlessParty {
    using Roster = Libraries::Np::NpMatching2::RoomRoster;
    static constexpr s64 LoadGraceNs = 120'000'000'000;
    Roster roster{};
    unsigned landing_order{};
    std::optional<GuestRoles> guest_roles;

    // The game can start and end a summon before seamless play latches or a
    // roster arrives. A kept load or an unreadable session (-1) is only a gap.
    GuestRoles* RolesFor(s32 state, bool kept) {
        if (state != 3 && state != 6) {
            if (!kept && state >= 0)
                guest_roles.reset();
            return nullptr;
        }
        if (!guest_roles)
            guest_roles.emplace();
        return &*guest_roles;
    }

    void Observe(const Roster& room, bool in_session, std::span<const u16> partner_ids = {}) {
        if (room.room || !in_session) {
            // A rejoin can replace our admission before the old session times out.
            // A quiet roster during travel, endpoint changes and other joins are
            // still the same admission. Keep roles learned before the first roster.
            if (roster.room && (room.room != roster.room || room.local_member != roster.local_member ||
                                room.local_since != roster.local_since)) {
                guest_roles.reset();
            }
            roster = room;
            landing_order = CoopLanding::OrderFor(room.local_member, partner_ids);
        }
    }

    bool Confirmed(s64 now, std::span<const SeamlessSeen> seen, s64 grace) const {
        if (!roster.partner_count || roster.partner_count > roster.partners.size() ||
            (roster.room && !roster.owner_member)) {
            return false;
        }
        for (size_t i = 0; i < roster.partner_count; ++i) {
            const auto& p = roster.partners[i];
            const SeamlessMember member{p.addr, p.port, p.since_ns};
            if (!roster.AcceptsHello(p.addr, p.port, now) ||
                !AllSeamless(now, {&member, 1}, seen, grace)) {
                return false;
            }
        }
        return true;
    }

    struct Decision {
        bool active; // fresh agreement for boss clears and deaths
        bool keep;   // may continue an already negotiated session through a load
        bool death_pair{}; // a live host/guest pair while a crashed hunter's seat is reserved
    };
    Decision Check(s64 now, std::span<const SeamlessMember> live,
                   std::span<const SeamlessSeen> seen) {
        // Before matching supplies a roster, remember the direct peers across
        // gaps too. A smaller transport list alone cannot prove anyone left.
        if (!roster.room && !live.empty() && live.size() >= roster.partner_count &&
            live.size() <= roster.partners.size()) {
            roster.partner_count = live.size();
            for (size_t i = 0; i < live.size(); ++i) {
                roster.partners[i] = {live[i].addr, live[i].port, live[i].first_ns};
            }
        }
        // A new transport endpoint can precede the next matching poll. A known
        // one can also restart its short transport timer on the first frame
        // after a load. Only the latter can use its existing room admission.
        for (const auto& m : live) {
            if (!roster.AcceptsHello(m.addr, m.port, now)) {
                return {};
            }
        }
        if (live.size() == roster.partner_count && AllSeamless(now, live, seen) &&
            Confirmed(now, seen, SeamlessSilenceNs)) {
            return {true, true};
        }
        const bool keep = Confirmed(now, seen, LoadGraceNs);
        // A crashed hunter keeps a seat for up to two minutes. The
        // remaining guest must not be sent home on the host's death while
        // the host is already suppressing that same death's world reload.
        // Require every admission to have opted in, and a fresh report
        // from the surviving link (specifically the host on a guest).
        if (keep && roster.room && roster.partner_count >= 2) {
            for (const auto& m : live) {
                if ((roster.local_owner || (m.addr == roster.addr && m.port == roster.port)) &&
                    AllSeamless(now, {&m, 1}, seen))
                    return {false, true, true};
            }
        }
        return {false, keep};
    }
};

// Only sent while an admitted guest has gone quiet. A one-way outage can
// leave the guest receiving every host heartbeat right up to teardown.
// Older peers ignore the distinct BS message and keep their normal heartbeat.
struct MissingGuest {
    u64 room{};
    u16 member{};
    using Wire = std::array<u8, 12>;
    Wire Encode() const {
        Wire out{'B', 'S', 3, static_cast<u8>(member)};
        for (unsigned i = 0; i < 8; ++i)
            out[4 + i] = static_cast<u8>(room >> (8 * i));
        return out;
    }
    static MissingGuest Decode(const u8* data, size_t size) {
        if (!data || size != Wire{}.size() || data[0] != 'B' || data[1] != 'S' ||
            data[2] != 3 || data[3] < 2 || data[3] > 32)
            return {};
        MissingGuest result{0, data[3]};
        for (unsigned i = 0; i < 8; ++i)
            result.room |= static_cast<u64>(data[4 + i]) << (8 * i);
        return result;
    }
};

// Judge the direct link at the first room/session teardown. The
// game may take several more seconds to finish removing the characters.
struct DisconnectWatch {
    using Roster = Libraries::Np::NpMatching2::RoomRoster;
    Roster party{};
    bool ended{}, lost{};
    s64 departed_loss_at{};
    s64 missing_at{};
    s64 warned_at{};
    size_t next_warning{};

    bool RecoverInPlace(u64 room, s64 now) const {
        return !ended && party.local_owner && room && party.room == room && warned_at &&
               now >= warned_at && now - warned_at < 45'000'000'000;
    }

    // A warning is evidence for teardown, never a request to end a live session.
    void NoteMissing(MissingGuest notice, u32 addr, u16 port, s64 now) {
        if (!ended && !party.local_owner && notice.room && notice.room == party.room &&
            notice.member == party.local_member && addr == party.addr && port == party.port &&
            party.AcceptsHello(addr, port, now))
            missing_at = now;
    }

    MissingGuest Warn(const std::array<u16, 8>& ids, std::span<const SeamlessSeen> seen,
                      s64 now) {
        if (!party.local_owner || ended || party.partner_count > ids.size())
            return {};
        for (size_t j = 0; j < party.partner_count; ++j) {
            const auto i = (next_warning + j) % party.partner_count;
            const auto& p = party.partners[i];
            if (ids[i] < 2 || ids[i] > 32 || !p.addr || !p.port)
                continue;
            for (const auto& s : seen) {
                if (s.on && s.addr == p.addr && s.port == p.port && s.at_ns >= p.since_ns &&
                    now - s.at_ns >= 2 * SeamlessSilenceNs && now - s.at_ns < 45'000'000'000) {
                    warned_at = now;
                    next_warning = i + 1; // Several guests may lose outbound traffic together.
                    return {party.room, ids[i]};
                }
            }
        }
        return {};
    }

    bool Silent(const Libraries::Np::NpMatching2::RoomPartner& peer,
                std::span<const SeamlessSeen> seen, s64 now) const {
        if (!peer.addr || !peer.port ||
            (!party.local_owner && (peer.addr != party.addr || peer.port != party.port))) {
            return false;
        }
        for (const auto& s : seen) {
            if (s.on && s.addr == peer.addr && s.port == peer.port && s.at_ns >= peer.since_ns) {
                return now - s.at_ns >= SeamlessSilenceNs ||
                       (s.gap_from_ns >= peer.since_ns && s.gap_from_ns != 0 &&
                        now - s.gap_end_ns <= SeamlessSilenceNs);
            }
        }
        return false; // No confirmed direct link to lose.
    }

    void End(std::span<const SeamlessSeen> seen, s64 now) {
        if (!party.room || ended) {
            return;
        }
        ended = true;
        lost = (departed_loss_at != 0 && now - departed_loss_at <= SeamlessSilenceNs) ||
               (missing_at != 0 && now >= missing_at && now - missing_at <= SeamlessSilenceNs);
        for (std::size_t i = 0; i < party.partner_count && !lost; ++i) {
            lost = Silent(party.partners[i], seen, now);
        }
    }

    void Observe(const Roster& next, std::span<const SeamlessSeen> seen, s64 now) {
        if (!next.room || !next.owner_member || !next.partner_count ||
            next.partner_count > next.partners.size()) {
            End(seen, now);
            return;
        }
        if (next.room != party.room || next.local_since != party.local_since ||
            next.local_member != party.local_member || next.owner_member != party.owner_member ||
            next.local_owner != party.local_owner || next.addr != party.addr || next.port != party.port) {
            *this = {};
        } else if (!ended && next.revision == party.revision) {
            return;
        } else if (!ended) {
            // Matching may remove a timed-out guest before reporting the room's end.
            for (std::size_t i = 0; i < party.partner_count; ++i) {
                const auto& peer = party.partners[i];
                if (!next.AcceptsHello(peer.addr, peer.port, now) && Silent(peer, seen, now)) {
                    departed_loss_at = now;
                }
            }
        }
        ended = lost = false;
        party = next;
    }
};

} // namespace VR::Coop
