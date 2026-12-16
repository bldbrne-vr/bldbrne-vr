// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <array>
#include <cstdint>

namespace Libraries::Np::NpMatching2 {

enum class Matching2HandshakeKind : std::uint8_t {
    Offer = 1,
    Accept = 2,
    Check = 3,
    CheckAck = 4,
    PortCheck = 5, // Only a peer still waiting for an ACK may answer.
    PortReceipt = 6, // The joining peer actually accepted the ACK on this route.
};

struct HandshakeTarget {
    std::uint32_t addr{};
    std::uint16_t port{};
    bool operator==(const HandshakeTarget&) const = default;
};

// A successful send is not evidence of delivery. Keep two recently observed
// endpoints separate from the small set of outstanding checks.
struct HandshakeChecks {
    struct Check {
        HandshakeTarget target{};
        std::uint64_t nonce{};
    };
    std::array<HandshakeTarget, 2> observed{};
    unsigned cursor{};
    std::array<Check, 4> sent{};
    unsigned next{};
    bool observed_turn{true};

    std::uint64_t Challenge(HandshakeTarget target) const {
        for (auto entry : sent)
            if (entry.target == target)
                return entry.nonce;
        return 0;
    }

    std::uint64_t Nonce(HandshakeTarget target, std::uint64_t base) const {
        if (const auto prior = Challenge(target))
            return prior;
        // Separate the challenges even if a NAT replies to both from one port.
        auto value = base + 0x9e3779b97f4a7c15ULL * next;
        return value ? value : ~base;
    }

    void Sent(HandshakeTarget target, std::uint64_t nonce) {
        if (!Challenge(target))
            sent[next++ % sent.size()] = {target, nonce};
    }

    void Observe(HandshakeTarget source) {
        if (observed[0] != source) {
            observed[1] = observed[0];
            observed[0] = source;
        }
    }

    // Use existing retry slots. Regular attempts keep their own rotation,
    // including alternate and advertised ports. An old packet cannot evict
    // the one live mapping after a single lost acknowledgement.
    HandshakeTarget RetryObserved(HandshakeTarget regular) {
        if (!observed_turn) {
            observed_turn = true;
            return {};
        }
        for (unsigned i = 0; i < observed.size(); ++i) {
            auto candidate = observed[cursor++ % observed.size()];
            if (candidate.port && candidate != regular) {
                observed_turn = false;
                return candidate;
            }
        }
        return {};
    }
};

// A room, seat, name and even UDP port can all be reused. Answer the
// sender, but only commit its endpoint after it echoes this attempt's
// check. A passive peer may receive Check before its own offer is answered.
template <typename Reply>
bool ConfirmFriendsHandshake(Matching2HandshakeKind kind, std::uint64_t incoming,
                             std::uint64_t nonce, HandshakeChecks& checks,
                             HandshakeTarget source, Reply reply) {
    using Kind = Matching2HandshakeKind;
    if (kind == Kind::CheckAck) {
        if (!incoming)
            return false;
        if (const auto expected = checks.Challenge(source))
            return incoming == expected;
        for (auto entry : checks.sent) {
            if (entry.nonce == incoming) {
                // NAT translated the response. Prove the new tuple first.
                checks.Observe(source);
                reply(Kind::Check, nonce);
                break;
            }
        }
        return false;
    }
    if (kind != Kind::Offer)
        checks.Observe(source);
    switch (kind) {
    case Kind::Offer:
        reply(Kind::Accept, 0);
        break;
    case Kind::Check:
        reply(Kind::CheckAck, incoming);
        if (checks.Challenge(source))
            break; // Avoid a check loop, but challenge a new NAT mapping immediately.
        [[fallthrough]];
    case Kind::Accept:
        reply(Kind::Check, nonce);
        break;
    case Kind::CheckAck:
    case Kind::PortCheck:
    case Kind::PortReceipt: // Handled before normal handshake processing.
        break;
    }
    return false;
}

} // namespace Libraries::Np::NpMatching2
