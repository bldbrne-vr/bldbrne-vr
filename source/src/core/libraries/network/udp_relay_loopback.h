// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include "udp_relay.h"

namespace Libraries::Net::UdpRelay {

// Test transport for an IPv4 loopback-only socket. All ports are in host order.
// Publish once per partner from the fixture's control pipe. Never recycle a
// ticket or an endpoint in the same process. No registration via UDP.
class LoopbackRoutes {
public:
    using Port = std::uint16_t;
    enum class Result { Direct, Consumed, Failed };

    bool Install(Port local, Port peer, Port server, const Id& id, Byte side,
                 const Key& auth, const Key& content, bool block_direct) {
        const auto n = count.load();
        if (n >= links.size() || !local || !peer || !server || peer == server ||
            local == peer || local == server) {
            return false;
        }
        auto link = std::make_unique<Link>(peer, server, id, side, auth, content, block_direct);
        if (!link->client.Valid()) {
            return false;
        }
        for (size_t i = 0; i < n; ++i) {
            const auto& other = *links[i];
            if (other.peer == peer || other.server != server ||
                other.client.ConflictsWith(link->client)) {
                return false;
            }
        }
        links[n] = std::move(link);
        count.store(n + 1, std::memory_order_release);
        return true;
    }

    // Called for framed traffic only. Raw probes and address checks stay direct.
    Result Send(Port peer, Bytes frame, auto&& send) {
        const auto n = count.load(std::memory_order_acquire);
        for (size_t i = 0; i < n; ++i) {
            auto& l = *links[i];
            if (l.peer != peer) {
                continue;
            }
            if (!l.started.load(std::memory_order_relaxed)) {
                l.started.store(true, std::memory_order_relaxed);
            }
            if (l.active.load(std::memory_order_acquire)) {
                const bool sent = l.client.Send(frame, [&](Bytes wire) {
                    return send(l.server, wire);
                });
                return sent ? Result::Consumed : Result::Failed;
            }
            if (auto nonce = CheckNonce(frame, 3)) {
                l.check.store(nonce, std::memory_order_relaxed);
            }
            return l.block_direct ? Result::Consumed : Result::Direct;
        }
        return Result::Direct;
    }

    // The socket's receive thread owns both Poll and Receive. A working
    // direct peer never needs relay registration or periodic relay traffic.
    void Poll(std::int64_t now_ms, auto&& send) {
        const auto n = count.load(std::memory_order_acquire);
        for (size_t i = 0; i < n; ++i) {
            auto& l = *links[i];
            if (l.direct || !l.started.load(std::memory_order_relaxed)) {
                continue;
            }
            if (l.first < 0) {
                l.first = now_ms;
            }
            if (now_ms - l.first < 1000 || l.abandoned) {
                continue;
            }
            if (!l.ever_up && now_ms - l.first >= 30000) {
                l.abandoned = true;
                continue;
            }
            l.client.Poll(now_ms, [&](Bytes b) { send(l.server, b); });
            if (l.active.load(std::memory_order_relaxed) && !l.client.Verified()) {
                // Only a fresh direct check can cancel recovery. A delayed
                // acknowledgement from before the switch proves nothing now.
                l.check.store(0, std::memory_order_relaxed);
                l.active.store(false, std::memory_order_release);
                l.lost = now_ms;
            }
            if (l.lost >= 0 && now_ms - l.lost >= 30000) {
                l.abandoned = true;
            }
        }
    }

    // True consumes the outer datagram, even for malformed/unknown relay
    // packets. Only the authenticated inner frame reaches the game callback.
    bool Receive(Port source, Bytes packet, auto&& reply, auto&& deliver) {
        const auto n = count.load(std::memory_order_acquire);
        for (size_t i = 0; i < n; ++i) {
            auto& l = *links[i];
            if (source == l.peer) {
                if (l.block_direct) {
                    return true;
                }
                // A one-way Offer or a STUN probe cannot prove the reverse
                // path. Only suppress fallback on an echo of our own Check.
                const auto ack = CheckNonce(packet, 4);
                if (ack && ack == l.check.load(std::memory_order_relaxed) &&
                    !l.active.load(std::memory_order_relaxed)) {
                    l.direct = true;
                }
                return false;
            }
            if (source == l.server && !l.direct && !l.abandoned && packet.size() >= 20 &&
                std::memcmp(packet.data() + 4, l.id.data(), l.id.size()) == 0) {
                l.client.Receive(packet, [&](Bytes wire) { reply(source, wire); },
                                 [&](Bytes frame) { deliver(l.peer, frame); });
                if (l.client.Verified() && !l.active.load(std::memory_order_relaxed)) {
                    l.ever_up = true;
                    l.lost = -1;
                    l.active.store(true, std::memory_order_release);
                }
                return true;
            }
        }
        return n && source == links[0]->server;
    }

private:
    static Seq CheckNonce(Bytes frame, Byte kind) {
        // 4-byte virtual port header and the game's packed SignalingHandshake.
        Seq nonce{};
        if (frame.size() == 4 + 0x3e && frame[9] == kind &&
            !std::memcmp(frame.data(), "\xff\xff\xff\xffSHAD\x07", 9)) {
            std::memcpy(&nonce, frame.last(sizeof(nonce)).data(), sizeof(nonce));
        }
        return nonce;
    }

    struct Link {
        Link(Port p, Port s, const Id& pair, Byte side, const Key& auth, const Key& content, bool block)
            : peer{p}, server{s}, id{pair}, block_direct{block}, client{pair, side, auth, content} {}
        Port peer, server;
        Id id;
        bool block_direct;
        Client client;
        std::atomic<Seq> check{};
        std::atomic<bool> started{}, active{};
        bool direct{}, ever_up{}, abandoned{};
        std::int64_t first{-1}, lost{-1};
    };

    std::array<std::unique_ptr<Link>, 2> links;
    std::atomic<size_t> count{};
};

bool InstallLoopback(std::uint16_t peer, std::uint16_t server, const Id& id,
                     Byte side, const Key& auth, const Key& content, bool block_direct);

} // namespace Libraries::Net::UdpRelay
