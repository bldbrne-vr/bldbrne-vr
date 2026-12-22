// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include <algorithm>
#include <optional>

namespace VR::Lamps {
// Free vials when out (vr.ini empty_vial_refill; the tester, 2026-11-23: "configurable. From 1 ->
// 10", then "make "8" be the max, not 10"): how many Blood Vials the game's own refill (a death,
// a lamp) adds when it leaves none carried and none stored. 3 since 2026-10-17, still the default
// (the user's pick).
inline constexpr int MinVialsWhenOut = 1;
inline constexpr int MaxVialsWhenOut = 8;
inline constexpr int DefaultVialsWhenOut = 3;
constexpr int ClampVialsWhenOut(int count) {
    return std::clamp(count, MinVialsWhenOut, MaxVialsWhenOut);
}

// Called only after native storage replenishment, never on vial consumption.
// A partial refill (even one vial) is left alone. Unknown counts are not empty.
// All `count` vials (clamped to 1..8) or none: they must all fit in the room.
constexpr int EmptyVialRefillGrant(std::optional<int> carried, std::optional<int> stored,
                                  int room, int count) {
    const int grant = ClampVialsWhenOut(count);
    return carried && stored && *carried == 0 && *stored == 0 && room >= grant && room <= 99
               ? grant
               : 0;
}
struct VialRestPlan {
    int take;
    int grant;
    int carried_after;
    int stored_after;
};

// Disabling the bonus grant must not disable ordinary storage replenishment or rest.
constexpr std::optional<VialRestPlan> PlanVialRest(std::optional<int> carried,
                                                  std::optional<int> stored, int room,
                                                  bool bonus_enabled, int count) {
    if (!carried || !stored || *carried < 0 || *carried > 999 || *stored < 0 || *stored > 999 ||
        room < 0 || room > 99)
        return {};
    const int take = std::min(room, *stored);
    const int grant = bonus_enabled ? EmptyVialRefillGrant(*carried + take, *stored - take,
                                                         room - take, count) : 0;
    return VialRestPlan{take, grant, *carried + take + grant, *stored - take};
}

// Both guest stacks use the same storage-only rule. Re-read each side
// after the native transfer. An ambiguous result must stop the whole refill.
template <class Transfer, class Verify>
bool GuestRest(std::optional<int> carried, std::optional<int> stored, int room,
               Transfer transfer, Verify verify) {
    const auto plan = PlanVialRest(carried, stored, room, false, 0);
    if (!plan || plan->carried_after > 99)
        return false;
    if (plan->take && !transfer(plan->take))
        return false;
    return verify(plan->carried_after, plan->stored_after);
}

// low_bullet_refill sets the minimum carried Quicksilver Bullets after storage replenishment.
// Zero disables the free top-up.
inline constexpr int MinBulletsWhenLow = 0;
inline constexpr int MaxBulletsWhenLow = 20;
inline constexpr int DefaultBulletsWhenLow = 5;
constexpr int ClampBulletsWhenLow(int count) {
    return std::clamp(count, MinBulletsWhenLow, MaxBulletsWhenLow);
}

// Called only after a refill from storage, never as bullets are spent. The difference to `count`
// (clamped to 0..20) when fewer are carried and none are stored, and only what fits in the room;
// `count` or more carried: none. Bullets still stored mean the refill did not take them: none
// (they are his own, the next refill's). Unknown counts are not low.
constexpr int LowBulletGrant(std::optional<int> carried, std::optional<int> stored, int room,
                             int count) {
    if (!carried || !stored || *carried < 0 || *carried > 999 || *stored != 0 || room <= 0 ||
        room > 99) {
        return 0;
    }
    return std::min(std::max(ClampBulletsWhenLow(count) - *carried, 0), room);
}

struct BulletRestPlan {
    int take;
    int grant;
    int carried_after;
    int stored_after;
};

// The VR lamp's Rest / Travel: the stored bullets first (as many as fit), then the free ones.
// Switching the free ones off never switches the storage's off.
constexpr std::optional<BulletRestPlan> PlanBulletRest(std::optional<int> carried,
                                                      std::optional<int> stored, int room,
                                                      bool bonus_enabled, int count) {
    if (!carried || !stored || *carried < 0 || *carried > 999 || *stored < 0 || *stored > 999 ||
        room < 0 || room > 99)
        return {};
    const int take = std::min(room, *stored);
    const int grant = bonus_enabled ? LowBulletGrant(*carried + take, *stored - take,
                                                    room - take, count) : 0;
    return BulletRestPlan{take, grant, *carried + take + grant, *stored - take};
}
} // namespace VR::Lamps
