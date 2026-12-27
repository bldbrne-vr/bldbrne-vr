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

// Confirm an applied heal, a positive countdown cut, or an explicit refusal.
// Different magic and size so old clients cannot mistake it for a gift or arm pose.
using ReceiptWire = std::array<u8, 22>;
// Out of range for a countdown cut. Older peers ignore this receipt.
inline constexpr u16 Rejected = 0xffff;
inline ReceiptWire EncodeReceipt(const Peer& to, u32 seq, u16 removed_ms,
                                 bool rejected_down = false) {
    ReceiptWire out{};
    const auto gift = Encode(to, seq, removed_ms == Rejected ? rejected_down : removed_ms != 0);
    std::memcpy(out.data(), gift.data(), gift.size());
    out[1] = 'G';
    std::memcpy(out.data() + gift.size(), &removed_ms, sizeof(removed_ms));
    return out;
}
inline bool DecodeReceipt(const u8* b, size_t size, Gift& gift, u16& removed_ms) {
    if (!b || size != ReceiptWire{}.size() || b[0] != 'B' || b[1] != 'G')
        return false;
    Wire wire{};
    std::memcpy(wire.data(), b, wire.size());
    wire[1] = 'V';
    std::memcpy(&removed_ms, b + wire.size(), sizeof(removed_ms));
    return Decode(wire.data(), wire.size(), gift) &&
           (removed_ms == Rejected || (removed_ms <= 10000 && gift.down == (removed_ms != 0)));
}

struct Pulse {
    static constexpr s64 Duration = 1'000'000'000;
    static constexpr s64 Step = 50'000'000;
    static constexpr int MaxLayers = 5;
    s64 until{};
    bool down{};

    void Start(s64 now, bool countdown_cut) {
        down = countdown_cut;
        until = now + Duration;
    }

    // Two sparks immediately, then stagger the remaining emitters. A prone
    // chest is close to the floor, so a confirmed revive cut gets one more.
    int Layers(s64 now) const {
        if (now >= until || now < until - Duration)
            return 0;
        const s64 left = until - now;
        const s64 age = Duration - left;
        return 1 + (left > Step) + (age >= Step && left > 2 * Step) +
               (age >= 2 * Step && left > 3 * Step) + (down && age >= 3 * Step && left > 4 * Step);
    }
};

// Local proof of one spent vial. No guest pointer survives the round trip.
// The peer cannot supply an item, quantity, character or inventory address.
struct Debit {
    u32 actor{};
    s32 slot{-1};
    u32 login{};
    bool Valid() const { return actor && actor != 0xffffffff && slot >= 0 && slot < 10; }
    bool Matches(const Debit& current) const {
        return Valid() && actor == current.actor && slot == current.slot && login == current.login;
    }
};
struct Sent {
    Peer peer{};
    u32 seq{}, hunter{};
    s64 route_since{}, at{};
    bool down{};
    Debit debit{};
    s64 rejected_at{};
    bool CanReturn(const Peer& current, const Debit& owner) const {
        return rejected_at && peer == current && debit.Matches(owner);
    }
    bool Matches(const Gift& reply, s64 now) const {
        return !rejected_at && reply.ForUs(peer) && seq == reply.seq && down == reply.down &&
               now >= at && now - at <= 16'000'000'000;
    }
    // Only a delayed, confirmed countdown cut merits a second, lighter pulse.
    bool DelayedCut(s64 received, int removed_ms) const {
        return down && removed_ms > 0 && removed_ms != Rejected &&
               received >= at && received - at >= 450'000'000;
    }
};
class Receipts {
public:
    void Remember(Sent sent) {
        std::lock_guard lock(mutex);
        pending[sent.seq % pending.size()] = sent;
    }
    Sent Take(const Peer& from, const Gift& reply, s64 now) {
        std::lock_guard lock(mutex);
        auto& sent = pending[reply.seq % pending.size()];
        if (sent.peer != from || !sent.Matches(reply, now))
            return {};
        const Sent result = sent;
        sent = {};
        return result;
    }
    // Record the arrival time even if the game thread is stopped for a load.
    // The sender can only mark a matching debit, never create one. The game
    // rechecks the live admission and paying hunter before touching inventory.
    void Reject(u64 endpoint, const Gift& reply, s64 now) {
        std::lock_guard lock(mutex);
        auto& sent = pending[reply.seq % pending.size()];
        if (endpoint && sent.peer.endpoint == endpoint && sent.Matches(reply, now) &&
            sent.debit.Valid()) {
            sent.rejected_at = now;
            rejected.store(true, std::memory_order_release);
        }
    }
    bool RefundReady() const { return rejected.load(std::memory_order_acquire); }
    // Full inventory is a definitive pre-insertion refusal. Leave the debit
    // in place, with its original expiry and ownership, until space opens.
    Sent TakeRefund(s64 now, bool full = false) {
        std::lock_guard lock(mutex);
        Sent result{};
        bool more = false;
        for (auto& sent : pending) {
            if (!sent.rejected_at)
                continue;
            if (now - sent.rejected_at > 120'000'000'000) {
                sent = {};
                continue;
            }
            if (full || now < sent.rejected_at || result.rejected_at) {
                more = true;
                continue;
            }
            result = sent;
            sent = {};
        }
        rejected.store(more, std::memory_order_release);
        return result;
    }
    void Clear() {
        std::lock_guard lock(mutex);
        pending = {};
        rejected.store(false, std::memory_order_release);
    }

private:
    std::mutex mutex;
    std::array<Sent, 8> pending{};
    std::atomic<bool> rejected{};
};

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
    bool Push(const T& value, bool drop_expired = true) {
        std::lock_guard lock(mutex);
        // A long item animation may have kept the player busy. Expired
        // entries must not take the last place away from a fresh vial.
        while (drop_expired && count && value.at - entries[first].at > LifetimeNs) {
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
    u32 seq{};
    bool BelongsTo(const Peer& peer, const u8* main, u32 id) const {
        return main == player && handle == id && peer.room && from == peer;
    }
    bool Current(const Peer& peer, const u8* main, u32 id, s64 now) const {
        return now >= at && now - at <= LifetimeNs && BelongsTo(peer, main, id);
    }
};

} // namespace VR::CoopVial
