// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace VR::Coop {

// The guests one host can have: four hunters in all (the user, 2026-12-23: "Let's make multiplayer
// support up to 4 hunters in total. Host + 3"). The game's session holds five.
inline constexpr unsigned MaxGuests = 3;

enum class Difficulty : std::uint8_t { Custom, Normal, Hard, Nightmare };

namespace Tempo {
// Turn rate is read by native actors at spawn. Idle goals use the live count.
struct Preset {
    // Each by the party: two, three, four hunters.
    unsigned turn[MaxGuests]{100, 100, 100};
    float wait[MaxGuests]{1, 1, 1}, rom_wait[MaxGuests]{1, 1, 1};
    float score{1};
    unsigned focus_ms{}, rest_ms{};
    constexpr unsigned Turn(unsigned guests) const {
        return guests >= 1 && guests <= MaxGuests ? turn[guests - 1] : 100;
    }
    constexpr float Wait(int goal, float life, unsigned up, bool rom) const {
        if ((goal != 2000 && goal != 2016 && goal != 2017) || up < 2 || up > MaxGuests + 1 ||
            !(life <= 60.f))
            return life;
        const float floor = rom ? 1.25f : .55f;
        if (!(life > floor))
            return life;
        const float factor = (rom ? rom_wait : wait)[up - 2];
        return std::max(floor, life * factor);
    }
};
inline constexpr Preset presets[] = {
    {}, // Classic, solo or no agreement
    {{108, 114, 120}, {.90f, .82f, .75f}, {.94f, .88f, .83f}, .90f, 1200, 8000},
    {{112, 122, 130}, {.85f, .70f, .58f}, {.90f, .80f, .72f}, .85f, 1500, 7000},
    {{120, 130, 140}, {.75f, .60f, .50f}, {.85f, .72f, .62f}, .80f, 1800, 6000},
};
} // namespace Tempo

struct DifficultyPolicy {
    Difficulty preset{};
    unsigned guests{};
    // Percent on top of a hunter alone, for the whole party (PartyScale). These defaults are the game
    // as it is: alone, or without an agreement.
    unsigned enemy_hp{}, boss_hp{}, enemy_stagger{}, boss_stagger{}, limb_hp{}, enemy_damage{}, boss_damage{};
    // The revive wait and a Blood Vial's cut (the user, 2026-12-18: 20 / 30 / 45 s, every vial
    // 10 s, "to make it much more impactful than just 5s"). Classic uses these defaults.
    unsigned turning{100}, revive_seconds{20}, vial_seconds{10};
    constexpr bool RaisesDamage() const {
        return enemy_damage || boss_damage;
    }
};

namespace Tempo {
constexpr unsigned Index(DifficultyPolicy p) {
    const auto i = static_cast<unsigned>(p.preset);
    return p.guests >= 1 && p.guests <= MaxGuests && i <= 3 ? i : 0;
}
} // namespace Tempo

constexpr Difficulty ParseDifficulty(int n) {
    return n >= 1 && n <= 3 ? static_cast<Difficulty>(n) : Difficulty::Custom;
}

// Each for two, three, four hunters, percent on top of a hunter alone.
// Classic replaces native boss scaling (effects 7500 and 7501) after party agreement.
// Ordinary enemies keep their base health there and resist stagger a little more instead.
// Versus BH16, trios/full parties get about 3/5% more enemy HP and 4/6% more boss HP.
// Focus fire is the bigger change: stagger thresholds rise 12/18% for enemies, 14/20%
// for bosses and 20/28% for breakable parts. These ratios apply to totals, not bonuses.
// Damage grows with the party only for four, and little: a boss with more hunters around him already
// turns faster and waits less. Ordinary enemies do ten points more than bosses, and turn as much
// faster as they do (Tempo::Preset::turn, coop_turn.h).
// (Limbs never at +50 or +100: a part at the game's own x1.5 or x2.0 is taken for the game's.)
// Changing a number here needs a new DifficultyHello::Version (coop_pose.h), Classic's a new
// StaggerHello::Version.
struct PartyScale {
    unsigned enemy_hp[MaxGuests], boss_hp[MaxGuests], enemy_stagger[MaxGuests], boss_stagger[MaxGuests],
        limb_hp[MaxGuests], enemy_damage[MaxGuests], boss_damage[MaxGuests];
};
inline constexpr PartyScale party_scales[] = {
    {{}, {50, 127, 215}, {10, 24, 37}, {}, {90, 180, 290}, {}, {}}, // Classic
    {{75, 171, 280}, {75, 189, 345}, {65, 163, 272}, {65, 191, 394}, {105, 272, 450}, {10, 10, 15}, {0, 0, 5}},
    {{95, 218, 358}, {100, 248, 446}, {90, 236, 396}, {95, 271, 566}, {130, 332, 578}, {25, 25, 30}, {15, 15, 20}},
    {{125, 282, 451}, {125, 308, 546}, {125, 342, 584}, {125, 356, 740}, {160, 404, 706}, {35, 35, 40}, {25, 25, 30}},
};

constexpr DifficultyPolicy PolicyFor(Difficulty preset, unsigned guests) {
    if (guests < 1 || guests > MaxGuests)
        return {};
    const auto make = [&](unsigned revive_seconds) -> DifficultyPolicy {
        const auto i = static_cast<unsigned>(preset);
        const auto& s = party_scales[i];
        const unsigned g = guests - 1;
        return {preset, guests, s.enemy_hp[g], s.boss_hp[g], s.enemy_stagger[g], s.boss_stagger[g],
                s.limb_hp[g], s.enemy_damage[g], s.boss_damage[g], Tempo::presets[i].Turn(guests), revive_seconds, 10};
    };
    switch (preset) {
    case Difficulty::Normal:
        return make(20);
    case Difficulty::Hard:
        return make(30);
    case Difficulty::Nightmare:
        return make(45);
    default:
        preset = Difficulty::Custom;
        return make(20);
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
