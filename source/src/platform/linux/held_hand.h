// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <array>
#include <cmath>
#include <cstdint>

namespace Linux {
// The speed of a hand whose runtime still shows it moving but no longer says how fast. Monado's
// PS VR2 controllers do so once the headset's cameras have not seen them for 150 ms: their position
// goes on from the motion sensors, marked as not tracked, and the velocity is zero and invalid. A
// fast swing is easily that long unseen, and swings are judged by the velocity: the weapon swung and
// no attack came; or the game took the arm back in the middle of one, as it does with a hand that is
// not tracked. So the speed is taken from the positions, and the hand stays the player's, for as long
// as they are any good. (A swing in five came through with the controller seen a quarter of the time.)
class HeldHand {
public:
    static constexpr double LongestS = 1.0; // the shown position is a guess by then (10 cm and more off)
    static constexpr float FastestMps = 12.0f; // past any hand: the position was moved, not the hand

    struct Sample {
        std::int64_t time{}; // ns, when the hand is there
        bool shown{};        // position and orientation valid
        bool tracked{};      // ... and the position tracked
        bool has_velocity{};
        std::array<float, 3> p{}, v{};
    };

    // Each frame, with every sample. True: `velocity` is the hand's, from its positions.
    bool Step(const Sample& s, std::array<float, 3>& velocity) {
        if (have && s.time <= last.time) { // asked again for the same frame, or for an earlier one
            velocity = held;
            return holding;
        }
        const double dt = static_cast<double>(s.time - last.time) * 1e-9;
        const bool follows = have && dt > 0.0 && dt < 0.1;
        if (s.tracked && s.has_velocity) {
            held = s.v;
            seen = s.time;
            seen_once = true;
            holding = false;
        } else if (!s.shown || !seen_once || !follows ||
                   static_cast<double>(s.time - seen) * 1e-9 > LongestS) {
            held = {};
            holding = false;
        } else {
            std::array<float, 3> now{};
            for (int i = 0; i < 3; ++i) {
                now[i] = static_cast<float>((s.p[i] - last.p[i]) / dt);
            }
            const float speed = std::hypot(now[0], now[1], now[2]);
            holding = std::isfinite(speed) && speed <= FastestMps;
            if (holding) {
                held = now;
            } else {
                held = {};
                seen_once = false; // (a recentre, a jump: until it is tracked again)
            }
        }
        last = s;
        have = true;
        velocity = held;
        return holding;
    }

private:
    Sample last{};
    std::array<float, 3> held{};
    std::int64_t seen{};
    bool have{}, seen_once{}, holding{};
};
} // namespace Linux
