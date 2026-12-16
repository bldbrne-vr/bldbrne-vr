// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <span>
#include <string_view>

#include "common/types.h"

namespace Libraries::Net::Router {

constexpr u32 Lifetime = 300;
struct Lease {
    u16 port{};
    u32 seconds{};
    bool no_reply{};
    std::string_view failure{}; // local diagnostic, never router-supplied text
    std::string_view Problem() const {
        if (no_reply)
            return "no router reply";
        return failure.empty() ? "no verified short lease" : failure;
    }
    // A transient loss can justify one quick retry, never a lease extension.
    bool RetryRenewal(bool retried, s64 now, s64 expires) const {
        return no_reply && !retried && expires > now + 5000;
    }
    explicit operator bool() const { return port >= 1024 && seconds >= 30 && seconds <= Lifetime; }
};

enum class Protocol { Upnp, Pcp, NatPmp };

// UPnP OnlyPermanentLeasesSupported. Never bypass a conflict, authorization
// failure, ambiguous timeout or an existing mapping (including a renewal).
inline bool CanTryGateway(int add_result, bool missing, u16 previous) {
    return add_result == 725 && missing && !previous;
}

enum class Entry { Missing, Owned, Other, Failed };
struct Mapping {
    Entry state{Entry::Failed};
    u32 seconds{};
};

// Query before writing, then verify the router actually granted a finite lease.
// Routers accepting only permanent rules are intentionally unsupported.
template <typename Query, typename Add>
Lease MapUpnp(u16 port, Query query, Add add) {
    if (port < 1024) {
        return {};
    }
    const auto before = query();
    if (before.state == Entry::Other)
        return {.failure = "port already in use"};
    if (before.state != Entry::Missing && before.state != Entry::Owned)
        return {.failure = "cannot verify port ownership"};
    if (!add(Lifetime)) {
        return {};
    }
    const auto after = query();
    return after.state == Entry::Owned ? Lease{port, after.seconds} : Lease{};
}

// PCP (RFC 6887 MAP) and NAT-PMP (RFC 6886), IPv4 UDP only. The gateway
// transport supplies datagrams from a connected socket. No overlay of wire structs.
using Nonce = std::array<u8, 12>;
using Ip = std::array<u8, 4>;
inline bool Private(Ip ip) {
    return ip[0] == 10 || (ip[0] == 172 && (ip[1] & 0xf0) == 16) ||
           (ip[0] == 192 && ip[1] == 168);
}

inline bool PublicCandidate(Ip ip) {
    return ip[0] && ip[0] < 224 && ip[0] != 127 && !Private(ip) &&
           !(ip[0] == 100 && (ip[1] & 192) == 64) && !(ip[0] == 169 && ip[1] == 254);
}

inline void Put16(u8* p, u16 v) {
    p[0] = static_cast<u8>(v >> 8);
    p[1] = static_cast<u8>(v);
}
inline u16 Read16(const u8* p) {
    return static_cast<u16>((p[0] << 8) | p[1]);
}
inline u32 Read32(const u8* p) {
    return (static_cast<u32>(Read16(p)) << 16) | Read16(p + 2);
}

struct Request {
    Ip lan;
    Ip pub;
    u16 port;
    Nonce nonce;
    u32 stun_addr{}; // successful STUN destination in network byte order
};

// Never send mapping requests through another adapter, to ourselves or to
// an on-link destination (e.g. a virtual tunnel with no router).
inline bool UsableGateway(Ip lan, Ip source, Ip gateway) {
    return source == lan && Private(lan) && Private(gateway) && gateway != lan;
}

// Exchange returns the received bytes, or an empty span on timeout.
template <typename Exchange>
Lease MapGateway(const Request& r, Exchange exchange, bool& pmp, u16 previous = 0) {
    if (r.port < 1024 || !Private(r.lan) || !PublicCandidate(r.pub)) {
        return {};
    }
    const u16 suggested = previous ? previous : r.port;
    if (!pmp) {
        std::array<u8, 60> req{2, 1};
        Put16(&req[6], Lifetime);
        req[18] = req[19] = 0xff;
        std::copy(r.lan.begin(), r.lan.end(), req.begin() + 20);
        std::copy(r.nonce.begin(), r.nonce.end(), req.begin() + 24);
        req[36] = 17;
        Put16(&req[40], r.port);
        Put16(&req[42], suggested);
        req[54] = req[55] = 0xff;
        std::copy(r.pub.begin(), r.pub.end(), req.begin() + 56);
        const auto reply = exchange(req);
        if (reply.empty())
            return {.no_reply = true};
        // Only downgrade on an explicit NAT-PMP unsupported-version response.
        if (reply.size() == 8 && reply[0] == 0 && reply[1] == 129 && Read16(&reply[2]) == 1) {
            pmp = true;
        } else {
            if (reply.size() >= 24 && reply[0] == 2 && reply[1] == 129 && reply[3] == 2)
                return {.failure = "router denied permission"};
            if (reply.size() != 60 || reply[0] != 2 || reply[1] != 129 || reply[3] != 0 ||
                std::memcmp(&reply[24], &req[24], 18) || std::memcmp(&reply[44], &req[44], 16)) {
                return {};
            }
            return {Read16(&reply[42]), Read32(&reply[4])};
        }
    }
    const auto ip = exchange(std::array<u8, 2>{});
    if (ip.empty())
        return {.no_reply = true};
    if (ip.size() != 12 || ip[0] || ip[1] != 128)
        return {};
    if (Read16(&ip[2]) == 2)
        return {.failure = "router denied permission"};
    if (Read16(&ip[2]))
        return {};
    if (std::memcmp(&ip[8], r.pub.data(), 4))
        return {.failure = "router and STUN report different public addresses"};
    std::array<u8, 12> req{0, 1};
    Put16(&req[4], r.port);
    Put16(&req[6], suggested);
    Put16(&req[10], Lifetime);
    const auto reply = exchange(req);
    if (reply.empty())
        return {.no_reply = true};
    if (reply.size() == 16 && !reply[0] && reply[1] == 129 && Read16(&reply[2]) == 2)
        return {.failure = "router denied permission"};
    if (reply.size() != 16 || reply[0] || reply[1] != 129 || Read16(&reply[2]) ||
        Read16(&reply[8]) != r.port) {
        return {};
    }
    return {Read16(&reply[10]), Read32(&reply[12])};
}

} // namespace Libraries::Net::Router
