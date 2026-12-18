// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <span>
#include <string_view>

#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include "core/libraries/network/direct_route.h"

namespace Libraries::Np::Friends::Check {

using Endpoint = Net::Direct::Endpoint;
using Key = std::array<u8, 32>;
using Nonce = std::array<u8, 16>;
using Packet = std::array<u8, 44>;

// Separate domain and STUN attribute from ordinary discovery. Bind direction,
// process identities and the exact active bell. A request never proves a route.
inline bool Encode(Packet& packet, const Key& key, std::string_view from, std::string_view to,
                   std::string_view bell, const Nonce& nonce, bool response) {
    if (from.size() != 16 || to.size() != 16 || from == to || bell.empty() || bell.size() > 64 ||
        nonce == Nonce{})
        return false;

    std::array<u8, 117> input{'B', 'B', 'C', '1', static_cast<u8>(response)};
    std::memcpy(input.data() + 5, from.data(), 16);
    std::memcpy(input.data() + 21, to.data(), 16);
    std::memcpy(input.data() + 37, nonce.data(), nonce.size());
    std::memcpy(input.data() + 53, bell.data(), bell.size());
    std::array<u8, EVP_MAX_MD_SIZE> mac{};
    unsigned int len{};
    if (!HMAC(EVP_sha256(), key.data(), 32, input.data(), 53 + bell.size(), mac.data(), &len) ||
        len < 12)
        return false;
    packet = {0, 1, 0, 24, 0x21, 0x12, 0xa4, 0x42};
    std::memcpy(packet.data() + 8, mac.data(), 12);
    packet[20] = 0xc0;
    packet[21] = 0xbc;
    packet[23] = 20;
    packet[24] = static_cast<u8>(response);
    std::memcpy(packet.data() + 28, nonce.data(), nonce.size());
    return true;
}

struct Message {
    Nonce nonce{};
    bool response{};
    bool Decode(std::span<const u8> bytes, const Key& key, std::string_view from,
                std::string_view to, std::string_view bell) {
        if (bytes.size() != Packet{}.size())
            return false;
        response = bytes[24] != 0;
        std::memcpy(nonce.data(), bytes.data() + 28, nonce.size());
        Packet expected;
        return Encode(expected, key, from, to, bell, nonce, response) &&
               CRYPTO_memcmp(expected.data(), bytes.data(), expected.size()) == 0;
    }
};

struct Pending {
    Endpoint endpoint{};
    Nonce nonce{};
    s64 until{};
    s64 next{};

    bool Start(Endpoint source, s64 now) {
        if (now < next)
            return false;
        next = now + 400;
        if (now >= until || source != endpoint) {
            Nonce fresh{};
            if (RAND_bytes(fresh.data(), static_cast<int>(fresh.size())) != 1 || fresh == Nonce{})
                return false;
            nonce = fresh;
            until = now + 3000;
            endpoint = source;
        }
        return true;
    }

    bool Consume(const Message& msg, Endpoint source, s64 now) {
        if (!msg.response || source != endpoint || now >= until || msg.nonce != nonce)
            return false;
        until = 0;
        return true;
    }
};

enum class IPv6Step { None, Prime, Challenge };

struct State {
    bool unanswered{};
    Pending v4, v6;
    s64 next_reply{};
    u64 alternate_seq{};
    Net::Direct::Route route;

    // Only the host chooses the family. An IPv6 reply to the guest's
    // reciprocal challenge doubles as confirmation of the host's choice.
    bool CanAnswer(bool host, Endpoint source) const {
        if (source.IsV6() && host)
            return route && route->physical == source;
        return !route || route->physical == source;
    }

    bool FollowingHost(bool host, Endpoint source) const {
        return !host && source.IsV6() && v6.until && v6.endpoint == source &&
               route && !route->physical.IsV6();
    }

    // A guest may already be hearing IPv4 while the host still hears
    // nothing. Only the unanswered host starts a check. The guest opens
    // its firewall and can retry a reciprocal check after packet loss.
    IPv6Step NextIPv6(bool host, bool contacted, unsigned attempt) const {
        if (attempt < 3 || (route && !FollowingHost(host, v6.endpoint)))
            return IPv6Step::None;
        if (host)
            return unanswered && !contacted ? IPv6Step::Challenge : IPv6Step::None;
        if (v6.until)
            return IPv6Step::Challenge;
        return attempt == 3 ? IPv6Step::Prime : IPv6Step::None;
    }
};

} // namespace Libraries::Np::Friends::Check
