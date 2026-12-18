// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <memory>
#include <string_view>
#include <mutex>
#include <vector>

#include "common/types.h"

namespace Libraries::Net::Direct {

// Keep the game's IPv4 ABI. The transport alone translates a verified route,
// for all vports (including Matching2, signaling, game and side channel).
// Addresses and ports are in network byte order.
using Address6 = std::array<u8, 16>;
struct Endpoint {
    u32 ip{};
    u16 port{};
    Address6 v6{};
    bool IsV6() const { return ip == 0; }
    bool operator==(const Endpoint&) const = default;
};

inline bool Global(const Address6& ip) {
    // Global unicast only. Exclude documentation and transition prefixes.
    return (ip[0] & 0xe0) == 0x20 &&
           !(ip[0] == 0x20 && ip[1] == 1 &&
             ((ip[2] == 0x0d && ip[3] == 0xb8) || (!ip[2] && !ip[3]))) &&
           !(ip[0] == 0x20 && ip[1] == 2);
}

// Only for peers without any usable IPv4 address. Never put the placeholder
// on a host socket. The port still comes from the encrypted announcement.
inline u32 VirtualAddress(std::string_view id) {
    u32 hash = 2166136261u;
    for (unsigned char c : id)
        hash = (hash ^ c) * 16777619u;
    const std::array<u8, 4> bytes{127, 254, static_cast<u8>(hash >> 8), static_cast<u8>(hash)};
    u32 ip;
    std::memcpy(&ip, bytes.data(), sizeof(ip));
    return ip;
}

inline bool Virtual(u32 ip) {
    const auto* bytes = reinterpret_cast<const u8*>(&ip);
    return bytes[0] == 127 && bytes[1] == 254;
}

struct Binding {
    Endpoint logical;
    Endpoint physical;
};
using Route = std::shared_ptr<const Binding>;

class Routes {
public:
    // The Friends peer owns the only persistent reference. Removing the
    // peer invalidates the translation without calling back into the socket.
    Route Install(Endpoint logical, Endpoint physical, const Route& previous = {}) {
        // A guest can finish the host's IPv6 selection while an alternate
        // IPv4 proof is in flight. Only replace its own exact binding.
        if (previous && (previous->logical != logical || previous->physical.IsV6() ||
                         !physical.IsV6()))
            return {};
        if (!logical.ip || !logical.port || !physical.port || logical == physical ||
            (physical.IsV6() && !Global(physical.v6)))
            return {};
        auto route = std::make_shared<const Binding>(Binding{logical, physical});
        std::lock_guard lock(mutex);
        std::erase_if(routes, [](const auto& r) { return r.expired(); });
        auto replace = routes.end();
        for (auto it = routes.begin(); it != routes.end(); ++it) {
            const auto r = it->lock();
            if (!r)
                continue;
            if (r == previous)
                replace = it;
            else if (r->logical == logical || r->physical == physical ||
                     r->logical == physical || r->physical == logical)
                return {};
        }
        if (previous) {
            if (replace == routes.end())
                return {};
            *replace = route;
        } else {
            routes.emplace_back(route);
        }
        active.store(true, std::memory_order_release);
        return route;
    }

    Endpoint Translate(Endpoint source, bool inbound) {
        if (!active.load(std::memory_order_acquire))
            return source;
        std::lock_guard lock(mutex);
        bool live = false;
        for (const auto& item : routes) {
            if (auto r = item.lock()) {
                live = true;
                if (source == (inbound ? r->physical : r->logical))
                    return inbound ? r->logical : r->physical;
            }
        }
        if (!live)
            active.store(false, std::memory_order_release);
        return source;
    }

private:
    std::atomic<bool> active{};
    std::mutex mutex;
    std::vector<std::weak_ptr<const Binding>> routes;
};

// Counters are process-wide. Summon reports contain only deltas and no
// packet contents, keys or unredacted IPs.
struct Counts {
    u64 probes{}, checks{}, signaling{}, send_errors{};
    u64 activation_in{}, offer_in{}, activation_sent{}, offer_sent{};
    u64 activation_errors{}, offer_errors{}, queue_drops{}, unverified_v6{};
    u64 no_owner{}, no_link{}, pinned_mismatch{};
};

// Signaling and control are consumed on independent queues. Keep the
// rejection counts separate from datagrams that reached the socket.
inline std::atomic<u64> no_owner{}, no_link{}, pinned_mismatch{};

using Handler = void (*)(Endpoint, const u8*, size_t);
bool Start(Handler handler, bool ipv6);
int Send(Endpoint target, const u8* data, size_t size);
Route Install(Endpoint logical, Endpoint physical, const Route& previous = {});
Counts Snapshot();

} // namespace Libraries::Net::Direct
