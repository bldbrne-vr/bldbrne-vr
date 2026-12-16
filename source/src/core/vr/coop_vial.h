// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <array>
#include <atomic>
#include <cstring>
#include <mutex>

#include "core/libraries/np/np_matching2/room_authority.h"

namespace VR::CoopVial {

constexpr s64 LifetimeNs = 5'000'000'000;

// A room member, including the local timestamps of both admissions. Reusing the
// same endpoint or member number after a rejoin must not inherit queued work.
struct Peer {
    u64 room{}, endpoint{};
    s64 joined{}, since{};
    u16 self{}, member{};
    s64 member_joined{since};
    bool operator==(const Peer&) const = default;

    // Packet history belongs to the member through a port change. A queued
    // heal or a contact still requires an exact match of the original route.
    bool SameMembership(const Peer& other) const {
        return room == other.room && self == other.self && member == other.member &&
               joined == other.joined && member_joined == other.member_joined;
    }
};

inline Peer Find(const Libraries::Np::NpMatching2::RoomRoster& room,
                 const std::array<u16, 8>& ids, u64 endpoint, s64 now) {
    const auto addr = static_cast<u32>(endpoint >> 16);
    const auto port = static_cast<u16>(endpoint);
    if (!room.room || !room.local_member || room.local_since > now ||
        !room.AcceptsHello(addr, port, now)) {
        return {};
    }
    for (size_t i = 0; i < room.partner_count; ++i) {
        const auto& p = room.partners[i];
        if (p.addr == addr && p.port == port && ids[i] && ids[i] != room.local_member) {
            return {room.room, endpoint, room.local_since, p.since_ns, room.local_member,
                    ids[i], p.joined_ns};
        }
    }
    return {};
}

// Distinct from the old positional 'BI' packet. Old readers must never interpret
// room / member bits as coordinates. The side channel broadcasts to all peers.
using Wire = std::array<u8, 20>;
struct Gift {
    u64 room{};
    u16 sender{}, recipient{};
    u32 seq{};
    bool down{};

    bool ForUs(const Peer& from) const {
        return room && room == from.room && sender == from.member && recipient == from.self;
    }
};
inline Wire Encode(const Peer& to, u32 seq, bool down) {
    Wire b{'B', 'V', 1, static_cast<u8>(down)};
    std::memcpy(b.data() + 4, &to.room, 8);
    std::memcpy(b.data() + 12, &to.self, 2);
    std::memcpy(b.data() + 14, &to.member, 2);
    std::memcpy(b.data() + 16, &seq, 4);
    return b;
}
inline bool Decode(const u8* b, size_t size, Gift& out) {
    if (!b || size != Wire{}.size() || b[0] != 'B' || b[1] != 'V' || b[2] != 1 || b[3] > 1) {
        return false;
    }
    std::memcpy(&out.room, b + 4, 8);
    std::memcpy(&out.sender, b + 12, 2);
    std::memcpy(&out.recipient, b + 14, 2);
    std::memcpy(&out.seq, b + 16, 4);
    out.down = b[3] != 0;
    return out.room && out.sender && out.recipient && out.sender != out.recipient;
}

// Unsigned serial arithmetic. Accept a late first copy within the last 64
// injections, never a second copy, including across the sequence wrap.
struct History {
    u32 newest{};
    u64 seen{};
    bool Accept(u32 seq) {
        const u32 advance = seq - newest;
        if (!seen || (advance && advance < 0x80000000u)) {
            seen = advance >= 64 ? 1 : (seen << advance) | 1;
            newest = seq;
            return true;
        }
        const u32 age = newest - seq;
        if (age >= 64 || (seen & (u64{1} << age))) {
            return false;
        }
        seen |= u64{1} << age;
        return true;
    }
};

struct Inbox {
    struct Source {
        Peer peer{};
        History history{};
        s64 last{};
    };
    std::array<Source, 8> sources{};
    bool Accept(const Peer& peer, const Gift& gift, s64 now) {
        if (!gift.ForUs(peer)) {
            return false;
        }
        auto* oldest = &sources.front();
        for (auto& s : sources) {
            if (s.peer.SameMembership(peer)) {
                s.last = now;
                return s.history.Accept(gift.seq);
            }
            if (s.last < oldest->last) {
                oldest = &s;
            }
        }
        *oldest = {peer, {}, now};
        return oldest->history.Accept(gift.seq);
    }
};

// Fixed storage for the network -> game and game -> player handoffs. The hint
// keeps both consumers lock-free when empty. Never run game code under the lock.
template <typename T, size_t N>
class Queue {
public:
    bool Push(const T& value) {
        std::lock_guard lock(mutex);
        // A long item animation may have kept the player busy. Expired
        // entries must not take the last place away from a fresh vial.
        while (count && value.at - entries[first].at > LifetimeNs) {
            DropFirst();
        }
        if (count == N) {
            return false;
        }
        entries[(first + count) % N] = value;
        ++count;
        ready.store(true, std::memory_order_release);
        return true;
    }
    bool Ready() const { return ready.load(std::memory_order_acquire); }
    bool Pop(T& out) {
        if (!Ready()) {
            return false;
        }
        std::lock_guard lock(mutex);
        if (!count) {
            return false;
        }
        out = entries[first];
        DropFirst();
        if (!count) {
            ready.store(false, std::memory_order_release);
        }
        return true;
    }
    void Clear() {
        std::lock_guard lock(mutex);
        count = first = 0;
        ready.store(false, std::memory_order_release);
    }

private:
    void DropFirst() {
        first = (first + 1) % N;
        --count;
    }

    std::mutex mutex;
    std::array<T, N> entries{};
    size_t count{}, first{};
    std::atomic<bool> ready{false};
};

struct Heal {
    Peer from{};
    s64 at{};
    const u8* player{};
    u32 handle{};
    bool Current(const Peer& peer, const u8* main, u32 id, s64 now) const {
        return now >= at && now - at <= LifetimeNs && main == player && handle == id &&
               peer.room && from == peer;
    }
};

} // namespace VR::CoopVial
