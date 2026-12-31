// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <map>
#include <utility>

#include "common/types.h"

namespace Libraries::Np::NpMatching2 {

// Local steady clock. A peer leaving our room does not end our own membership.
inline std::atomic<s64> last_local_exit_ns{};

// A value snapshot for readers outside the matching thread. Endpoints are in network byte order.
struct RoomAuthority {
    u64 room{};
    u32 addr{};
    u16 port{};
    u16 owner_member{};
    bool local_owner{};
    u64 revision{};
    std::size_t partner_count{};
};
struct RoomPartner {
    u32 addr{};
    u16 port{};
    s64 since_ns{};       // current endpoint
    s64 joined_ns{since_ns}; // current membership, stable through a port change
};

struct RoomRoster : RoomAuthority {
    std::array<RoomPartner, 8> partners{}; // The transport exposes at most eight peers.
    u16 local_member{};
    s64 local_since{};

    // A rejoin can reuse a live transport endpoint. An unrelated join or
    // ownership change must not restart this partner's effects.
    s64 SessionSince(u32 addr, u16 port, s64 peer_since) const {
        const auto* match = UniquePartner(addr, port);
        return match ? std::max({peer_since, local_since, match->joined_ns}) : peer_since;
    }

    bool AcceptsHello(u32 addr, u16 port, s64 received_ns) const {
        const auto* match = UniquePartner(addr, port);
        return match && received_ns >= match->since_ns;
    }

private:
    const RoomPartner* UniquePartner(u32 addr, u16 port) const {
        if (!addr || !port || partner_count > partners.size()) {
            return nullptr;
        }
        const RoomPartner* match = nullptr;
        for (size_t i = 0; i < partner_count; ++i) {
            const auto& p = partners[i];
            if (p.addr == addr && p.port == port) {
                if (match) {
                    return nullptr;
                }
                match = &p;
            }
        }
        return match;
    }
};

// Owned by the matchmaking authority mutex. Replies carry a revision so a delayed
// roster cannot restore authority after another transfer, leave, stop, or context reuse.
struct RoomAuthorityState {
    RoomAuthority current{};
    u64 revision{};
    u16 self{};
    std::map<u16, RoomPartner> members;

    // A member counts even before signaling supplies a usable endpoint.
    bool HasPartner() const {
        return current.room && (members.size() > 1 ||
                                (!members.empty() && members.begin()->first != self));
    }

    RoomRoster Snapshot(std::array<u16, 8>* member_ids = nullptr) const {
        RoomRoster result{current};
        const auto local = members.find(self);
        if (local != members.end()) {
            result.local_member = self;
            result.local_since = local->second.joined_ns;
        }
        result.partner_count = members.size() - (local != members.end());
        if (result.partner_count <= result.partners.size()) {
            size_t index = 0;
            for (const auto& [member, endpoint] : members) {
                if (member != self) {
                    if (member_ids) {
                        (*member_ids)[index] = member;
                    }
                    result.partners[index++] = endpoint;
                }
            }
        }
        return result;
    }

    void AddMember(u16 member, u32 addr, u16 port, s64 now) {
        if (members.try_emplace(member, RoomPartner{addr, port, now}).second) {
            ++current.revision;
        }
    }

    void ConfirmEndpoint(u16 member, u32 addr, u16 port, s64 now) {
        const auto it = members.find(member);
        if (it == members.end() || !addr || !port ||
            (it->second.addr == addr && it->second.port == port)) {
            return;
        }
        it->second.addr = addr;
        it->second.port = port;
        it->second.since_ns = now;
        ++current.revision;
        if (current.owner_member == member) {
            current.addr = addr;
            current.port = port;
        }
    }

    void Replace(RoomAuthorityState next) {
        next.revision = revision + 1;
        next.current.revision = current.revision + 1;
        *this = std::move(next);
    }

    u64 OwnerMayHaveChanged(u64 room, u16 departed) {
        if (!room || room != current.room) {
            return 0;
        }
        if (departed) {
            if (members.erase(departed)) {
                ++current.revision;
            }
            if (current.owner_member && departed != current.owner_member) {
                return 0;
            }
        }
        current = {room, 0, 0, 0, false, current.revision + 1};
        return ++revision;
    }

    void ConfirmOwner(u64 expected_revision, u16 owner) {
        const auto it = members.find(owner);
        if (expected_revision && expected_revision == revision && current.room &&
            !current.owner_member && owner && it != members.end()) {
            current = {current.room, it->second.addr, it->second.port, owner, owner == self,
                       current.revision};
        }
    }
};

// One immediate request and two delayed retries, on the existing signaling timer.
// Keep the IDs so a delayed success from any attempt still counts.
struct OwnerLookup {
    using Clock = std::chrono::steady_clock;
    u64 room{}, revision{};
    std::array<u64, 3> ids{};
    size_t attempts{};
    Clock::time_point next{};

    bool Due(Clock::time_point now) const {
        return revision && attempts < ids.size() && now >= next;
    }
    void Attempted(u64 id, Clock::time_point now) {
        ids[attempts++] = id;
        next = now + std::chrono::seconds(5);
    }
    bool Matches(u64 id) const {
        return id && std::find(ids.begin(), ids.end(), id) != ids.end();
    }
};

// Lock-free presence hint across all contexts, independent of pose traffic.
[[nodiscard]] bool AnyRoomHasPartner();
// Changes only when the cached membership or its endpoints may need refreshing.
[[nodiscard]] u64 RoomMembershipRevision();
RoomRoster CurrentRoomAuthority();
RoomRoster CurrentRoomAuthority(std::array<u16, 8>* member_ids);
bool OwnerLookupCurrent(u16 ctx, u64 room, u64 revision);
void InvalidateRoomAuthority(u16 ctx, u64 room);
u64 BeginOwnerRefresh(u16 ctx, u64 room, u16 departed);
void ConfirmRoomOwner(u16 ctx, u64 revision, u16 owner);
void AddAuthorityMember(u16 ctx, u64 room, u16 member, u32 addr, u16 port);
void UpdateOwnerEndpoint(u16 ctx, u64 room, u16 member, u32 addr, u16 port);
} // namespace Libraries::Np::NpMatching2
