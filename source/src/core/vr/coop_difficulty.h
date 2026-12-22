// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace VR::Coop {

enum class Difficulty : std::uint8_t { Custom, Normal, Hard, Nightmare };

namespace Tempo {
// Turn rate is read by native actors at spawn. Idle goals use the live count.
struct Preset {
    unsigned turn2{100}, turn3{100};
    float wait2{1}, wait3{1}, rom2{1}, rom3{1};
    float score{1};
    unsigned focus_ms{}, rest_ms{};
    constexpr unsigned Turn(unsigned guests) const {
        return guests == 1 ? turn2 : guests == 2 ? turn3 : 100;
    }
    constexpr float Wait(int goal, float life, unsigned up, bool rom) const {
        if ((goal != 2000 && goal != 2016 && goal != 2017) || (up != 2 && up != 3) ||
            !(life <= 60.f))
            return life;
        const float floor = rom ? 1.25f : .55f;
        if (!(life > floor))
            return life;
        const float factor = rom ? (up == 2 ? rom2 : rom3) : (up == 2 ? wait2 : wait3);
        return std::max(floor, life * factor);
    }
};
inline constexpr Preset presets[] = {
    {}, // Classic, solo or no agreement
    {108, 114, .90f, .82f, .94f, .88f, .90f, 1200, 8000},
    {112, 122, .85f, .70f, .90f, .80f, .85f, 1500, 7000},
    {120, 130, .75f, .60f, .85f, .72f, .80f, 1800, 6000},
};
} // namespace Tempo

struct DifficultyPolicy {
    Difficulty preset{};
    unsigned guests{};
    // HP and stagger bonuses are additive per guest. Damage applies once. Classic (these
    // defaults) is the game's own co-op scaling, with no bonus of ours (the user, 2026-12-18:
    // "make classic be how the game usually is. Normal (default) our own").
    unsigned enemy_hp{}, boss_hp{}, enemy_stagger{}, boss_stagger{}, limb_hp{}, damage{};
    // The revive wait and a Blood Vial's cut (the user, 2026-12-18: 20 / 30 / 45 s, every vial
    // 10 s, "to make it much more impactful than just 5s"). Classic uses these defaults.
    unsigned turning{100}, revive_seconds{20}, vial_seconds{10};
};

namespace Tempo {
constexpr unsigned Index(DifficultyPolicy p) {
    const auto i = static_cast<unsigned>(p.preset);
    return p.guests >= 1 && p.guests <= 2 && i <= 3 ? i : 0;
}
} // namespace Tempo

constexpr Difficulty ParseDifficulty(int n) {
    return n >= 1 && n <= 3 ? static_cast<Difficulty>(n) : Difficulty::Custom;
}

constexpr DifficultyPolicy PolicyFor(Difficulty preset, unsigned guests) {
    if (guests < 1 || guests > 2)
        return {};
    switch (preset) {
    case Difficulty::Normal:
        return {preset, guests, 50, 75, 20, 65, 50, 0, Tempo::presets[1].Turn(guests), 20, 10};
    case Difficulty::Hard:
        return {preset, guests, 65, 100, 30, 95, 70, 15, Tempo::presets[2].Turn(guests), 30, 10};
    case Difficulty::Nightmare:
        return {preset, guests, 85, 125, 45, 125, 90, 25, Tempo::presets[3].Turn(guests), 45, 10};
    default:
        return {Difficulty::Custom, guests};
    }
}

// Publish the two inputs together. The damage hook and death handler can run
// on different threads and must never mix a party size with another preset.
inline std::atomic<unsigned> agreed_difficulty{};
inline void PublishDifficulty(DifficultyPolicy policy) {
    agreed_difficulty.store((policy.guests << 8) | static_cast<unsigned>(policy.preset),
                            std::memory_order_release);
}
inline DifficultyPolicy CurrentDifficulty() {
    const unsigned word = agreed_difficulty.load(std::memory_order_acquire);
    return PolicyFor(ParseDifficulty(word & 0xff), word >> 8);
}

} // namespace VR::Coop
