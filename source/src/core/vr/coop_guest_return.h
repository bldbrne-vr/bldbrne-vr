// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <array>
#include <atomic>
#include <string_view>
#include "common/types.h"
#include "core/vr/lamp_travel.h"

namespace VR::GuestReturn {
// An interrupted follow can leave the guest's own campaign at the host's coordinates.
// Never infer this from position alone. Match the actual slot written during the visit.
struct Visit {
    u32 slot{}, map{}, lamp{};
    bool Valid() const {
        const auto* p = Lamps::ByReturnPoint(static_cast<int>(lamp));
        const auto area = map >> 24;
        return slot < 10 && area && area != 21 && area != 29 && !(map & 0xffff) && p &&
               map != (u32(p->area) << 24 | u32(p->block) << 16);
    }
    bool Matches(std::string_view path) const {
        return path.size() == 23 && path.starts_with("/savedata0/userdata000") &&
               slot < 10 && path.back() == '0' + slot;
    }
    bool operator==(const Visit&) const = default;
};
// A single publication from the game thread to the save thread. Only a recognized
// cross-map follow arms it. There is no work on an ordinary game file open.
inline std::atomic<u64> armed{};
inline void Arm(Visit visit = {}) {
    armed.store(visit.Valid() ? (u64(visit.slot) << 48 | u64(visit.map) << 16 | visit.lamp) : 0);
}
inline Visit Decode(u64 value) {
    return {u32(value >> 48), u32(value >> 16) & 0xffff0000u, u32(value)};
}

// Populated before game startup, then owned exclusively by the game thread.
struct Pending {
    std::array<Visit, 10> visits{};
    bool any{};
    s64 since{};
    void Add(Visit visit) {
        if (visit.Valid()) {
            visits[visit.slot] = visit;
            any = true;
        }
    }
    template <typename Lit>
    u32 Check(s64 now, Visit current, bool solo, Lit lit) {
        if (!any)
            return 0;
        if (!solo || !current.lamp || current.slot >= visits.size() || visits[current.slot] != current) {
            *this = {};
            return 0;
        }
        if (!since)
            since = now;
        if (now - since < 2'000'000'000)
            return 0;
        *this = {};
        return lit(current.lamp) == 1 ? current.lamp : 0;
    }
};
inline Pending pending;
} // namespace VR::GuestReturn
