// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "core/vr/anim_classes.h"

// The Beasthunter Saif's haste (the user, 2026-12-21: "After killing an enemy with it, for 10s I
// want it to give a 6% movement speed bonus to walking/running"; then "make the speed bonus be for
// 8s and be 7%", then "change its duration for 6.5s"). A kill with the Saif (either
// form, any of its attacks) starts DurationNs of it, a later kill starts it again from then. While
// it runs the hunter's own step of the frame (his walk, run and sprint clips: AnimClass
// Locomotion) goes Scale times as far; his dodges, attacks, jumps, falls, ladders and hit
// reactions are left as the game moves them. Applied where the game moves him (the push detour's
// stub, core/vr/bloodborne_push.cpp), so walls and slopes stop him as ever. Pure.
namespace VR::SaifHaste {

inline constexpr std::int32_t Variation = 2300; // the Beasthunter Saif
inline constexpr std::int64_t DurationNs = 6'500'000'000;
inline constexpr float Scale = 1.07f;

// A hit that kills: `damage` at least the target's `hp` (a living one).
constexpr bool Kills(std::int32_t variation, std::int32_t hp, float damage) {
    return variation == Variation && hp > 0 && damage >= static_cast<float>(hp);
}

// The haste's end after a kill at `now` (a later kill moves it on, never back).
constexpr std::int64_t Until(std::int64_t current_until, std::int64_t now) {
    return std::max(current_until, now + DurationNs);
}

constexpr bool Active(std::int64_t until, std::int64_t now) {
    return until > 0 && now < until && until - now <= DurationNs;
}

// How far the hunter's step of the frame goes in the clip `anim` (1: as the game moves him).
inline float StepScale(std::int64_t until, std::int64_t now, std::int32_t anim) {
    return Active(until, now) && Body::ClassifyAnim(anim) == Body::AnimClass::Locomotion ? Scale
                                                                                         : 1.0f;
}

} // namespace VR::SaifHaste
