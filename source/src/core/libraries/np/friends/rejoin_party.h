// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <map>
#include <set>
#include <string>
#include <string_view>

#include "common/types.h"

namespace Libraries::Np::Friends {

// Only a complete, newer host roster can revoke a seat. A repeat can
// renew it, but a recycled slot (even under the same name) cannot.
enum class GuestSeat { Ignore, Renew, Lost };
inline GuestSeat CheckGuestSeat(u64 joined_revision, u64 revision, u32 listed, u64 occupied,
                                std::string_view name, u64 joined_at,
                                std::string_view occupant, u64 occupant_since) {
    if (revision < joined_revision || listed != occupied) {
        return GuestSeat::Ignore;
    }
    if (name == occupant && joined_at == occupant_since) {
        return GuestSeat::Renew;
    }
    return revision > joined_revision ? GuestSeat::Lost : GuestSeat::Ignore;
}

// All calls are under the Friends state mutex. Keep disconnect targets stable as the
// replacement room fills, including if that room closes after the first guest returns.
struct HostParty {
    struct Visit {
        std::string name; // Friends online ID, stable across a process restart
        s64 at_ms{};
    };
    using Guests = std::map<std::string, Visit>; // keyed by process sender
    static constexpr s64 LifetimeMs = 2 * 3600 * 1000;
    Guests recent; // timestamp of last membership
    u64 room{};
    u64 lost_room{};
    std::set<std::string> lost_guests;

    void Remember(u64 id, const Guests& members, s64 now) {
        room = id;
        recent.clear();
        for (const auto& [sender, visit] : members) {
            if (!visit.at_ms || now - visit.at_ms < 60'000) {
                recent.emplace(sender, Visit{visit.name, now});
            }
        }
    }

    int Prepare(u64 id) {
        if (!id || id != room || recent.empty()) {
            return 0;
        }
        lost_room = id;
        lost_guests.clear();
        for (const auto& entry : recent) {
            lost_guests.insert(entry.second.name);
        }
        return 1 + static_cast<int>(lost_guests.size());
    }

    bool Accepts(const std::string& sender, const std::string& name, u64 origin, s64 now) const {
        if (origin) {
            return origin == lost_room && lost_guests.contains(name);
        }
        const auto it = recent.find(sender);
        return it != recent.end() && it->second.name == name && now - it->second.at_ms <= LifetimeMs;
    }
};

} // namespace Libraries::Np::Friends
