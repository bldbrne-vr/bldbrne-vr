// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include "core/libraries/np/friends/friends_coop.h"
#include "core/libraries/np/np_matching2/room_authority.h"
#include "core/vr/coop_pose.h"

namespace VR::Coop {

// If the host starts loading during the guest's three-second wipe confirmation,
// allow time for his lamp update. Silence alone never establishes a wipe.
inline constexpr s64 WipeWaitNs = 90'000'000'000;
inline bool WithinDeathGrace(s64 unseen_ns, bool waiting_for_lamp, bool confirming_wipe) {
    // Once waiting for the lamp, WipeTick enforces the deadline from wipe_at.
    return waiting_for_lamp || unseen_ns < (confirming_wipe ? WipeWaitNs : 45'000'000'000);
}

// A wipe or a host's Rest must reload the world even in the current map. Only
// settle the host's trip after that reload and the usual position check.
struct GuestFollow {
    static constexpr s64 Second = 1'000'000'000;
    s64 next_try{};
    s64 requested_at{};
    u32 loading_map{}; // nonzero only while a load is outstanding
    u8 followed{};     // last host load count for which we confirmed our position
    u8 trip{};         // host load count being attempted
    u8 tries{};
    bool have_base{};
    bool needs_reload{};
    bool exhausted{};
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

    bool Due(u8 current, s64 now) const {
        return current != followed && !loading_map && now >= next_try &&
               (!exhausted || current != trip);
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
        if (tries >= 3) {
            exhausted = true;
            return Action::Exhausted;
        }
        // Before the loading flag rises, the old hunter is still standing in the
        // destination map. Require the same fresh load end as a wipe in that case.
        if (reload_always && same_map && !(loaded_valid && loaded == current)) {
            needs_reload = true;
        }
        return needs_reload || !same_map ? Action::Load : Action::Position;
    }

    void PositionResult(bool placed, s64 now) {
        if (placed) {
            followed = trip;
            tries = 0;
        } else {
            ++tries;
            next_try = now + 2 * Second;
        }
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

// Checked twice per second only while the host is recovering a disconnected party.
struct HostRejoinWait {
    static constexpr s64 WindowNs = 300'000'000'000;
    s64 deadline{}, stable_since{};
    u64 stable_room{};
    u32 live{};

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

    void Observe(const Roster& room, bool in_session) {
        if (room.room || !in_session) {
            roster = room;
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
        return {false, Confirmed(now, seen, LoadGraceNs)};
    }
};

// Game-thread state. Judge the direct link at the first room/session teardown. The
// game may take several more seconds to finish removing the characters.
struct DisconnectWatch {
    using Roster = Libraries::Np::NpMatching2::RoomRoster;
    Roster party{};
    bool ended{}, lost{};
    s64 departed_loss_at{};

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
        lost = departed_loss_at != 0 && now - departed_loss_at <= SeamlessSilenceNs;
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
        if (next.room != party.room) {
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
