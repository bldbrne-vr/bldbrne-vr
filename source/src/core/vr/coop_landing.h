// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace VR::CoopLanding {

// Probes are a second apart. A partner on a ledge needs time to move
// to open ground. Keep the shorter fallback for ordinary revive failures.
constexpr int ReviveAttempts(bool fall) {
    return fall ? 15 : 5;
}

// SetDisableGravity sets bit 6. The native return at 0x138645E clears
// just this bit, preserving the warp marker and the other character flags.
constexpr unsigned char AfterRevive(unsigned char flags, bool fall) {
    return fall ? static_cast<unsigned char>(flags & ~0x40) : flags;
}

// A death volume can kill a hunter without setting the game's fall flag.
// A normal death needs support at the last live position. A wipe instead
// uses the host's next load, which supplies its own landing.
template <class Floor>
bool NeedsPartner(bool wipe, bool fall, bool valid, const std::array<float, 4>& pos, Floor floor) {
    if (wipe)
        return false; // a late death step may report a fall after the host left
    if (fall)
        return true;
    float ground{};
    return !valid || !floor(pos[0], pos[1], pos[2], ground) ||
           !(ground >= pos[1] - 0.45f && ground <= pos[1] + 0.08f);
}

// Lamp and window interaction points are loaded as characters. Match only
// the dummy model/parameter pairs, never all friendly or 1 HP actors.
constexpr bool InteractionMarker(int model, int npc) {
    return (model == 9010 && (npc == 901000 || npc == 901100)) ||
           (model == 9011 && npc == 901100);
}

using Position = std::array<float, 4>;

// While a disconnected player's seat is reserved, all four guest seats
// can appear occupied. We cannot tell which side is free from IDs alone.
inline constexpr unsigned ReservedSeatOrder = 4;

// Seats 2..4 get the first three orders. A returning guest can occupy seat 5.
// Give that guest a vacant guest order, leaving the common fallback side free.
// Use the room roster even before remote bodies are visible at the destination.
constexpr unsigned OrderFor(unsigned member, std::span<const std::uint16_t> partners) {
    if (member == 5) {
        for (unsigned seat = 2; seat <= 4; ++seat) {
            if (std::find(partners.begin(), partners.end(), seat) == partners.end())
                return seat - 2;
        }
        return ReservedSeatOrder;
    }
    return (member + 2u) % 4u;
}

// Only a native map load can supply missing ground. Never warp the live
// hunter onto an unverified position, even on the final attempt.
enum class Fallback { Wait, Load, Host };
template <class Floor>
Fallback TravelFallback(const Position& pos, bool distant, bool last_try, Floor floor) {
    if (!distant && !last_try)
        return Fallback::Wait;
    float ground{};
    if (!floor(pos[0], pos[1], pos[2], ground))
        return distant ? Fallback::Load : Fallback::Wait;
    return last_try && std::abs(ground - pos[1]) <= 0.25f ? Fallback::Host : Fallback::Wait;
}

constexpr bool Overlap(const Position& a, const Position& b) {
    const float dx = a[0] - b[0], dz = a[2] - b[2];
    return dx * dx + dz * dz < 0.8f * 0.8f && std::abs(a[1] - b[1]) < 1.8f;
}

// For a fall revive or Regroup. Probe from the partner outwards, keeping the
// landing on their side of walls and requiring support around both feet.
template <class Floor, class Clear>
bool Find(Position& pos, Floor floor, Clear clear, std::span<const Position> occupied = {},
          unsigned order = 0, bool travel = false) {
    const float x = pos[0], y = pos[1], z = pos[2];
    // Different search orders keep simultaneous arrivals apart before the
    // guests see each other: each of the four begins on a side of its own, and
    // the three guests share their second choice, the side none begins on. So
    // one blocked side never puts two of them on one spot. (Two blocked sides
    // can. The position check after the arrival moves one of them.)
    constexpr unsigned orders[4][4] = {{0, 2, 1, 3}, {3, 2, 1, 0}, {1, 2, 0, 3}, {2, 1, 3, 0}};
    constexpr int dirs[][2] = {{1, 0}, {0, 1}, {0, -1}, {-1, 0}};
    // Travel also allows diagonal positions, with the same clearances as the sides.
    constexpr int corners[][2] = {{1, -1}, {1, 1}, {-1, 1}, {-1, -1}};
    // If the missing guest still holds a seat, try the normal travel corners
    // before the sides. Keep both closer passes and manual regroup unchanged.
    const bool corners_first = travel && order == ReservedSeatOrder;
    const auto& directions = orders[order == ReservedSeatOrder ? 3 : order % 4];
    for (unsigned i = 0; i < (travel ? 16u : 4u); ++i) {
        const bool use_corner = (corners_first && i < 8) ? i < 4 : i % 8 >= 4;
        const auto& choices = use_corner ? corners : dirs;
        const auto& d = choices[directions[i % 4]];
        const float offset = i < 8 ? 1.15f : (i < 12 ? 0.85f : 0.60f);
        const float px = x + offset * d[0], pz = z + offset * d[1];
        float ground{};
        if (!floor(px, y, pz, ground) || !(std::abs(ground - y) <= 0.4f) ||
            std::any_of(occupied.begin(), occupied.end(),
                        [&](const Position& other) { return Overlap({px, ground, pz, 1.f}, other); }) ||
            !clear(px, ground, pz)) {
            continue;
        }
        bool supported = true;
        for (const auto& edge : dirs) {
            float height{};
            if (!floor(px + 0.35f * edge[0], ground, pz + 0.35f * edge[1], height) ||
                !(std::abs(height - ground) <= 0.21f)) {
                supported = false;
                break;
            }
        }
        if (supported) {
            pos = {px, ground + 0.04f, pz, pos[3]};
            return true;
        }
    }
    return false;
}

// Retry the other living hunters only when the first has no safe space.
template <class Hunter, std::size_t N, class Check>
bool BesidePartner(Hunter& result, const std::array<Hunter, N>& partners, unsigned count, Check check) {
    count = std::min<unsigned>(count, N);
    for (unsigned i = 0; i < count; ++i) {
        auto candidate = partners[i];
        std::array<Position, N> others{};
        unsigned n = 0;
        for (unsigned j = 0; j < count; ++j)
            if (j != i)
                others[n++] = partners[j].pos;
        if (check(candidate.pos, std::span<const Position>(others).first(n))) {
            result = candidate;
            return true;
        }
    }
    return false;
}

} // namespace VR::CoopLanding
