// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

#include "core/vr/other_flames.h"

// The enemies' flamethrowers cast shadows (the user, 2026-12-30: "I do want their flame throwers to
// cast shadows. Just not insane 16 shadow casting lights ones"). The game lights them with a light
// in every flame, some fifteen a sprayer, each new to the lamps' shadow slots. Those go (their
// bullets fly the same flame without one, flame_spray.h QuietOf) and every spraying enemy has one
// light in his stream instead (other_flames.h).
namespace VR::EnemyFlames {

// The bullets that fly effect 626220 (or its shell 626221), all of Bullet.param's: the Cathedral
// Ward's servants with flamethrowers (c2620) and its giants with fire (c2700). Nothing else in the
// game uses the effect (every character's animations, map, event and object searched).
inline constexpr std::array<std::int32_t, 5> Bullets{262030, 262031, 270260, 270270, 270280};
constexpr bool IsFlame(std::int32_t bullet) {
    return std::ranges::find(Bullets, bullet) != Bullets.end();
}
// Their stream: 8 m/s, and 58 flames a second where the hunter's Flamesprayer has 45.
inline constexpr OtherFlames::Front Stream{8.0f, 0.0f, FlameLight::WholeM, 1.25f, 1.11f};

// The effect without a light is served (bloodborne_flame_spray.cpp).
inline std::atomic<bool> ours{false};

} // namespace VR::EnemyFlames
