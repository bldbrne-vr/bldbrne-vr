// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <span>
#include <string>
#include <string_view>

#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/sha.h>

#include "common/types.h"

namespace Libraries::Np::Friends::Probe {

// Delay after a completed lookup. One usable server is enough. Don't keep
// hammering both servers on networks where UDP is unavailable.
struct StunBackoff {
    int seconds = 3;

    std::chrono::seconds Next(bool answered) {
        const int delay = answered ? 120 : seconds;
        seconds = answered ? 3 : std::min(seconds * 2, 30);
        return std::chrono::seconds(delay);
    }
};

// STUN Binding request with a private optional attribute carrying a sequence number.
// Older games discard it as before. The transaction ID authenticates the two random
// process IDs (in direction order) and sequence under the encrypted room's key.
using Packet = std::array<u8, 32>;
constexpr Packet Layout{0, 1, 0, 12, 0x21, 0x12, 0xa4, 0x42,
                        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xc0, 0xbb, 0, 8};

inline bool Encode(Packet& out, const std::array<u8, 32>& key, std::string_view from,
                   std::string_view to, u64 seq) {
    if (from.size() != 16 || to.size() != 16 || from == to || !seq) {
        return false;
    }
    std::array<u8, 44> input{'B', 'B', 'P', '1'};
    std::memcpy(input.data() + 4, from.data(), 16);
    std::memcpy(input.data() + 20, to.data(), 16);
    out = Layout;
    for (int i = 0; i < 8; ++i) {
        input[43 - i] = out[31 - i] = static_cast<u8>(seq >> (8 * i));
    }
    std::array<u8, EVP_MAX_MD_SIZE> mac{};
    unsigned int len = 0;
    if (!HMAC(EVP_sha256(), key.data(), 32, input.data(), input.size(), mac.data(), &len) ||
        len < 12) {
        return false;
    }
    std::memcpy(out.data() + 8, mac.data(), 12);
    return true;
}

inline u64 Sequence(std::span<const u8> packet) {
    if (packet.size() != Layout.size() || std::memcmp(packet.data(), Layout.data(), 8) ||
        std::memcmp(packet.data() + 20, Layout.data() + 20, 4)) {
        return 0;
    }
    u64 seq = 0;
    for (u8 byte : packet.last(8)) {
        seq = (seq << 8) | byte;
    }
    return seq;
}

// Local log correlation only. Both games already know the bell, which
// contains a random process ID and a new counter for each ring.
inline u64 AttemptId(std::string_view bell) {
    std::array<u8, SHA256_DIGEST_LENGTH> digest{};
    SHA256(reinterpret_cast<const u8*>(bell.data()), bell.size(), digest.data());
    u64 id = 0;
    for (size_t i = 0; i < sizeof(id); ++i)
        id = (id << 8) | digest[i];
    return id;
}

// One encrypted invitation per direction per summon. The invitation carries
// no destination address. Its nonce binds a UDP return to a pending activation.
struct ReturnPath {
    std::string bell;
    std::string sign_key; // empty when we are the guest
    s64 until{};
    s64 challenge_until{};
    s32 connection{};
    u32 initial_lan{}; // network order, outgoing retry only while this bell is unanswered
    u64 challenge{};
    bool answered{};
    u64 return_nonce{}; // one more reply if the caller announces a new temporary port
    bool contacted{};
    enum class Mapping { Idle, Pending, Tried, Linked };
    Mapping mapping{};
    u64 probe_burst{};
    s64 probes_until{};

    // Duplicate requests share the current probe schedule. A new arm or a
    // cleared path may reuse the bell but cannot inherit its old timers.
    bool StartProbes(std::string_view id, s64 now, s64 duration, u64 serial) {
        if (id != bell || (!bell.empty() && now >= until) || (probe_burst && now < probes_until))
            return false;
        probe_burst = serial;
        probes_until = now + duration;
        return true;
    }

    // Idempotent per bell, including on refusal. Arm resets this only for a new bell.
    bool RequestMapping(s64 now) {
        if (contacted || mapping != Mapping::Idle || bell.empty() || now >= until)
            return false;
        mapping = Mapping::Pending;
        return true;
    }

    void Contact(bool mapped) {
        contacted = true;
        initial_lan = 0;
        mapping = mapped ? Mapping::Linked : Mapping::Tried;
        return_nonce = 0;
    }

    void Arm(const std::string& id, const std::string& key, s64 now, u32 lan = 0) {
        if (!id.empty() && id.size() <= 64 && bell != id) {
            *this = {id, key, now + 60'000};
            initial_lan = lan;
        }
    }

    bool Live(std::string_view id, s64 now) const {
        return !bell.empty() && bell == id && now < until;
    }

    bool Take(s32 pending, u64 nonce, s64 now) {
        if (!nonce || nonce != challenge || !pending || pending != connection ||
            now >= challenge_until || now >= until)
            return false;
        challenge = 0;
        return true;
    }
};

// Retain at most two different STUN ports for the same public address.
// The last server still sets the primary, just as in earlier builds.
struct PublicPorts {
    u16 primary{};
    u16 alternate{};

    void Add(u16 port, bool same_ip) {
        if (!same_ip)
            alternate = 0;
        else if (primary != port)
            alternate = primary;
        primary = port;
    }

    u16 Backup(u16 advertised) const {
        const auto other = primary == advertised ? alternate : primary;
        return other >= 1024 && other != advertised ? other : 0;
    }
};

enum class Path { Internet, Lan, SharedWan };

// OnStun takes the strongest result over candidate peers. A valid tag
// identifies the sender even when the sequence has already been seen.
enum class Result { Unknown, Ineligible, Authentication, Stale, Accepted };

struct Route {
    bool verified_shared{};
    u64 last_seq{};
    s64 expires_ms{};
    s64 lan_until{};
    u16 port{}; // host order
    u16 alternate{}; // at most one additional port advertised in the encrypted room

    void ForgetPaths() {
        verified_shared = false;
        expires_ms = lan_until = 0; // keep last_seq for replay protection
    }

    // Same public IP can also mean two isolated networks behind carrier NAT.
    // LAN wins whenever it answers. A shared WAN route needs a signed probe.
    bool SharedWan(s64 now) const {
        return verified_shared && now >= lan_until && Current(now) != 0;
    }

    u16 Current(s64 now) const {
        return now < expires_ms ? port : 0;
    }

    // Only ports advertised in the authenticated room or proven by a
    // fresh signed probe on the same public address are candidates.
    bool Allows(s64 now, std::string_view source, u16 source_port, std::string_view ours,
                std::string_view pub, u16 advertised, std::string_view lan, u16 local) const {
        if (source.empty() || !source_port)
            return false;
        if (pub.empty() || ours.empty() || pub == ours) {
            if (source == lan && source_port == local)
                return true;
            return verified_shared && pub == ours && !ours.empty() && source == pub &&
                   source_port == Current(now);
        }
        return source == pub && (source_port == advertised || source_port == alternate ||
                                 source_port == Current(now));
    }

    // A router may send from a different port than its explicit inbound
    // mapping. Try both within the existing retry budget.
    u16 Destination(s64 now, u16 advertised, unsigned attempt = 0) const {
        const u16 observed = Current(now);
        if (attempt % 4 == 2 && alternate && alternate != observed)
            return alternate;
        return observed && (attempt % 4 != 3 || !advertised) ? observed : advertised;
    }

    bool Accept(const Packet& packet, const std::array<u8, 32>& key, std::string_view from,
                std::string_view to, u16 source_port, s64 now, Path path = Path::Internet) {
        return Inspect(packet, key, from, to, source_port, now, path) == Result::Accepted;
    }

    Result Inspect(const Packet& packet, const std::array<u8, 32>& key, std::string_view from,
                   std::string_view to, u16 source_port, s64 now, Path path = Path::Internet) {
        const u64 seq = Sequence(packet);
        if (!source_port || !seq)
            return Result::Ineligible;
        Packet expected;
        if (!Encode(expected, key, from, to, seq) ||
            CRYPTO_memcmp(packet.data() + 8, expected.data() + 8, 12) != 0)
            return Result::Authentication;
        if (seq <= last_seq)
            return Result::Stale;
        last_seq = seq;
        if (path == Path::Lan) {
            lan_until = now + 30'000;
        } else {
            verified_shared = path == Path::SharedWan;
            port = source_port;
            expires_ms = now + 30'000; // three regular knock intervals
        }
        return Result::Accepted;
    }
};
} // namespace Libraries::Np::Friends::Probe
