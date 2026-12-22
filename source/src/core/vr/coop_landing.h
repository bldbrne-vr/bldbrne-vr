// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <array>
#include <cmath>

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
bool Find(Position& pos, Floor floor, Clear clear, const Position* occupied = nullptr,
          bool reverse = false, bool travel = false) {
    const float x = pos[0], y = pos[1], z = pos[2];
    // Opposite search orders keep simultaneous arrivals apart even if a
    // wall blocks one or two directions before the guests see each other.
    constexpr int dirs[][2] = {{1, 0}, {0, 1}, {0, -1}, {-1, 0}};
    // A lamp can block the four direct approaches. For a map load only,
    // try the corners last, with the same path, headroom and footing checks.
    constexpr int corners[][2] = {{1, -1}, {1, 1}, {-1, 1}, {-1, -1}};
    // A narrow landing can support both feet closer to the anchor. Keep
    // the usual positions first and never enter the 80 cm overlap radius.
    for (unsigned i = 0; i < (travel ? 16u : 4u); ++i) {
        const auto& choices = i % 8 < 4 ? dirs : corners;
        const auto& d = choices[reverse ? 3 - i % 4 : i % 4];
        const float offset = i < 8 ? 1.15f : (i < 12 ? 0.85f : 0.60f);
        const float px = x + offset * d[0], pz = z + offset * d[1];
        float ground{};
        if (!floor(px, y, pz, ground) || !(std::abs(ground - y) <= 0.4f) ||
            (occupied && Overlap({px, ground, pz, 1.f}, *occupied)) || !clear(px, ground, pz)) {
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

// Retry the other living hunter only when the first has no safe space.
template <class Hunter, class Check>
bool BesidePartner(Hunter& result, const std::array<Hunter, 2>& partners, unsigned count, Check check) {
    for (unsigned i = 0; i < count && i < partners.size(); ++i) {
        auto candidate = partners[i];
        if (check(candidate.pos, count > 1 ? &partners[1 - i].pos : nullptr)) {
            result = candidate;
            return true;
        }
    }
    return false;
}

} // namespace VR::CoopLanding
