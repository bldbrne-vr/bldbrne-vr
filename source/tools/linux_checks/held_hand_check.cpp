// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
// A hand's speed while the cameras do not see it (platform/linux/held_hand.h).
#include "check.h"
#include "platform/linux/held_hand.h"
int main() {
    using Linux::HeldHand;
    constexpr std::int64_t Frame = 11'111'111;
    std::array<float, 3> v{};
    HeldHand hand;
    std::int64_t t = 1'000'000'000;
    float x = 0.0f;
    const auto step = [&](float speed, bool tracked, bool shown = true) {
        t += Frame;
        x += speed * Frame * 1e-9f;
        return hand.Step({t, shown, tracked, tracked, {x, 0, 0}, {tracked ? speed : 0.0f, 0, 0}}, v);
    };
    CHECK(!step(3.0f, false)); // never seen yet: nothing to go on from
    for (int i = 0; i < 10; ++i) CHECK(!step(1.0f, true)); // seen: the runtime's own
    for (int i = 0; i < 30; ++i) CHECK(step(3.5f, false) && std::abs(v[0] - 3.5f) < 0.05f); // a swing unseen
    CHECK(hand.Step({t, true, false, false, {x, 0, 0}, {}}, v) && std::abs(v[0] - 3.5f) < 0.05f); // asked twice
    for (int i = 0; i < 70; ++i) step(0.5f, false);
    CHECK(!step(3.0f, false)); // unseen too long
    CHECK(!step(1.0f, true) && step(2.5f, false)); // seen again, lost again
    x += 2.0f;
    CHECK(!step(1.0f, false) && !step(1.0f, false)); // moved by a recentre: not a swing, until seen
    CHECK(!step(1.0f, true) && step(1.0f, false) && !step(1.0f, false, false)); // gone altogether
    return Finish("held hand");
}
