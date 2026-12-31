// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

namespace VR::BeastClaw {
// Equipment can still report the original slot while BehaviorId uses the rune moveset.
constexpr int Family = 90;
constexpr int Variation = 900;
constexpr int Embrace = 3700;
constexpr int EmbraceLeftKey = Embrace * 10 + 1;
constexpr int EmbraceLeftJudge = 400; // a155 first transformed R1, left dummies 12100..12120

constexpr bool IsFamily(int family) {
    return family == Family || family == 370 || family == 390;
}
constexpr bool IsVariation(int variation) {
    return variation == Variation || variation == Embrace;
}

constexpr float HeavyReadyS(float seconds, int variation, bool transformed) {
    return transformed && IsVariation(variation) ? 0.24f : seconds;
}

constexpr float LightPause(float seconds, int variation, bool transformed) {
    if (!transformed || variation != Embrace) return seconds;
    return seconds > 0.05f ? seconds - 0.05f : 0.0f;
}
} // namespace VR::BeastClaw
