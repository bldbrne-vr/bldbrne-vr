// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include "core/vr/coop_pose.h"

namespace VR::Coop {

// Each sender numbers each kind independently. Remember 64 accepted events per stream:
// deltas may arrive out of order, but a state sample cannot undo a newer one for that enemy.
class EnemyInbox {
    struct Stream {
        std::uint64_t seen{};
        std::uint8_t newest{};
        std::array<std::uint32_t, 64> targets{};
        bool Accepts(const EnemyEvent& e) const {
            if (!seen || Newer(e.seq, newest)) {
                return true;
            }
            const auto age = static_cast<std::uint8_t>(newest - e.seq);
            if (age >= 64 || ((seen >> age) & 1)) {
                return false;
            }
            if (e.kind == EnemyTether || e.kind == EnemyRate || e.kind == EnemyPlace) {
                for (unsigned i = 0; i < age; ++i) {
                    if (((seen >> i) & 1) && targets[(newest - i) & 63] == e.handle) {
                        return false;
                    }
                }
            }
            return true;
        }
        void Record(const EnemyEvent& e) {
            if (!seen || Newer(e.seq, newest)) {
                const auto advance = static_cast<std::uint8_t>(e.seq - newest);
                seen = advance >= 64 ? 0 : seen << advance;
                newest = e.seq;
            }
            seen |= std::uint64_t{1} << static_cast<std::uint8_t>(newest - e.seq);
            targets[e.seq & 63] = e.handle;
        }
    };
    struct Sender {
        std::uint64_t id{};
        std::int64_t since{};
        std::uint64_t last_packet{};
        std::array<Stream, EnemyKilled> streams{};
    };
    std::array<Sender, 8> senders{};
    std::uint64_t packets{};
    struct Queued { EnemyEvent event; std::uint64_t sender; };
    static bool Periodic(const EnemyEvent& e) {
        return e.kind == EnemyPlace || (e.kind == EnemyTether && e.held && !e.begin) ||
               (e.kind == EnemyRate && e.hold_s > 0);
    }

public:
    using Batch = std::array<EnemyEvent, 32>;
    bool Push(std::uint64_t who, std::int64_t since, const EnemyEvent& e) {
        if (e.kind < EnemyHealthDown || e.kind > EnemyKilled) {
            return false;
        }
        Sender* slot = &senders.front();
        for (auto& s : senders) {
            if (s.id == who && s.since) {
                slot = &s;
                break;
            }
            if (s.last_packet < slot->last_packet) {
                slot = &s;
            }
        }
        if (slot->id != who || since != slot->since) {
            if (slot->since) {
                const auto end = std::remove_if(pending.begin(), pending.begin() + count,
                    [slot](const Queued& q) { return q.sender == slot->id; });
                count = static_cast<std::size_t>(end - pending.begin());
            }
            *slot = {};
            slot->id = who;
        }
        slot->since = since;
        slot->last_packet = ++packets;
        auto& stream = slot->streams[e.kind - 1];
        if (!stream.Accepts(e)) {
            return false;
        }
        if (count == pending.size()) {
            if (Periodic(e)) {
                return false;
            }
            auto it = std::find_if(pending.begin(), pending.end(),
                                   [](const Queued& q) { return Periodic(q.event); });
            if (it == pending.end()) {
                return false; // A retransmission can still be admitted after the queue drains.
            }
            std::move(it + 1, pending.end(), it);
            --count;
        }
        pending[count++] = {e, who};
        stream.Record(e);
        return true;
    }
    std::size_t Drain(Batch& out) {
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = pending[i].event;
        }
        const auto n = count;
        count = 0;
        return n;
    }

private:
    std::array<Queued, std::tuple_size_v<Batch>> pending{};
    std::size_t count{};
};
} // namespace VR::Coop
