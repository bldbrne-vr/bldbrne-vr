// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <string>
#include <string_view>
#include <utility>

#include "common/types.h"

namespace Libraries::Np::Friends {

// One discovery round. A missing interface or STUN reply is not proof of a move.
struct DiscoveryRoute {
    std::string lan;
    u16 lan_port{};
    std::string pub;
    u16 pub_port{};
    u16 alternate_port{};
    bool strict{};
    u32 stun_addr{}; // destination used to select the LAN interface, network order

    bool HasMappingEndpoints() const {
        return !lan.empty() && lan_port != 0 && !pub.empty();
    }

    struct Change {
        bool reset_paths;
        bool announce;
        bool wake_mapping;
    };

    // Fill gaps only while the known parts of the route still agree. Learning
    // the first LAN address after a WAN-only start must keep a live summon.
    Change Reconcile(const DiscoveryRoute& previous) {
        const bool moved = lan_port != previous.lan_port ||
                           (!lan.empty() && !previous.lan.empty() && lan != previous.lan);
        const bool new_public = !pub.empty() && pub != previous.pub;
        if (lan.empty() && !moved && (!new_public || previous.pub.empty()))
            lan = previous.lan;
        if (pub.empty() && !moved) {
            pub = previous.pub;
            pub_port = previous.pub_port;
            alternate_port = previous.alternate_port;
            strict = previous.strict;
            stun_addr = previous.stun_addr;
        }
        const bool reset = moved || new_public;
        const bool announce = reset || lan != previous.lan || pub_port != previous.pub_port ||
                              alternate_port != previous.alternate_port || strict != previous.strict;
        // A pending mapping can become actionable without invalidating the
        // summon, even when this round only recovered the LAN address.
        const bool ready = !previous.HasMappingEndpoints() && HasMappingEndpoints();
        return {reset, announce, reset || ready};
    }
};

// The NP online ID allows 16 ASCII characters. Keep the tag stable across
// process restarts without advertising the machine name or profile path.
inline std::string ProfileOnlineName(std::string_view base, u64 hash) {
    constexpr char digits[] = "0123456789abcdefghjkmnpqrstvwxyz";
    std::string name(base.substr(0, 10));
    name += '_';
    for (int i = 0; i < 5; ++i) {
        name += digits[hash & 31];
        hash >>= 5;
    }
    return name;
}

// Accessed under the Friends state mutex. Deriving keys and updating relay
// subscriptions happen outside the lock, on one worker for all pending edits.
struct PasswordEdits {
    u64 revision{};
    std::string pending;
    bool running{};

    // An empty edit cancels even a password already being derived.
    bool Submit(std::string value) {
        ++revision;
        pending = std::move(value);
        if (running || pending.empty()) {
            return false;
        }
        running = true;
        return true;
    }

    struct Edit {
        u64 revision;
        std::string password;
    };

    Edit Take() {
        running = !pending.empty();
        return {revision, std::exchange(pending, {})};
    }
};

// Cache one small native sign for a newcomer or a relay that connected late.
// Only a game poll extends its lifetime. A refresh never creates a new bell.
struct SignRefresh {
    static constexpr s64 IntervalMs = 30'000;
    static constexpr s64 LifetimeMs = 3 * IntervalMs;
    std::string body;
    s64 expires{};
    s64 next_send{};
    bool requested{};

    bool Poll(std::string_view raw, s64 now) {
        // The native sign is normally well under 1 KiB. Larger requests still
        // use the normal send path without retaining an unbounded HTTP body.
        if (raw.size() <= 16 * 1024) {
            body = raw;
        } else {
            body.clear();
        }
        expires = now + LifetimeMs;
        if (!requested && now < next_send) {
            return false;
        }
        requested = false;
        next_send = now + IntervalMs;
        return true;
    }

    bool Due(s64 now) const {
        return requested && !body.empty() && now < expires;
    }

    // An extra advertisement must not postpone the game's next position update.
    bool TakeRefresh(s64 now) {
        if (!Due(now)) {
            return false;
        }
        requested = false;
        return true;
    }
};

} // namespace Libraries::Np::Friends
