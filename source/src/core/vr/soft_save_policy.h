// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <cstdint>
namespace VR::SoftSave {
// Pure save barrier: a fresh character AND system write must finish after this request.
// No open handle is allowed, including readers; copying during a load is not a soft save.
struct Barrier {
    std::uint64_t character{}, system{};
    bool Ready(std::uint64_t current_character, std::uint64_t current_system, bool handles_open,
               bool manager_busy, std::int64_t quiet_ms) const {
        return current_character > character && current_system > system && !handles_open &&
               !manager_busy && quiet_ms >= 1000;
    }
};
// No soft save while a boss fight is on (2026-12-06). In a boss fight the game's own save keeps
// the place from BEFORE the fight (leave the game in a boss fight and you come back outside the
// fog), and a soft save is a copy of that save. Loading one made in the Orphan of Kos' arena put
// the hunter at the old place's coordinates: back before the fight at best, through the floor of
// another map at worst (a fall, a death, the same soft save offered again). So none is made
// there. A fight is on from the game's boss bar (bloodborne_enemy_bars.h BossBarUpdates) until
// none has shown for QuietMs (a boss's own scene mid-fight hides its bar for half a minute), and
// ends at once when the hunter dies, a boss is slain, a lantern is used or the game loads.
struct BossGuard {
    static constexpr std::int64_t QuietMs = 60'000;
    std::int64_t seen_ms{-1};
    std::uint64_t updates{};
    // Consume even the last HUD update of a dying hunter. Only a new draw can
    // start a fight again, never the HUD's cached visibility after respawn.
    void Observe(std::uint64_t current, std::int64_t now_ms, bool ended) {
        if (ended) {
            End(current);
        } else if (updates != current) {
            updates = current;
            Bar(now_ms);
        }
    }
    void Bar(std::int64_t now_ms) {
        seen_ms = now_ms;
    }
    void End(std::uint64_t current) {
        updates = current;
        seen_ms = -1;
    }
    bool Fighting(std::int64_t now_ms) const {
        return seen_ms >= 0 && now_ms - seen_ms < QuietMs;
    }
};
inline constexpr const char* BossFightMessage = "No soft save during a boss fight.";
// A save asked for just before the bar came up is still being written when the fight starts:
// it is cancelled, and the snapshot before it stays.
inline constexpr const char* BossFightBeganMessage = "Soft save cancelled: a boss fight began.";
} // namespace VR::SoftSave
