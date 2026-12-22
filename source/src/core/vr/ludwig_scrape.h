// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include "core/vr/arm_ik.h"
#include "core/vr/seqlock.h"

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace VR::Melee {
// One pose writer, one presenter reader. Only a moving sword starts publication.
// Low two bits carry contact and slide; repeated stereo poses never refresh the stamp.
struct LudwigSurface {
    using Time = std::int64_t;
    std::atomic<Time> latest{};
    bool tracking{}; // pose thread only
    struct Blade {
        Time ns{};
        Body::Vec3 base{}, tip{};
        bool form_b{};
    };
    std::atomic<bool> show{}; // presenter requests poses only during the shimmer
    SeqLock<Blade> blade{};

    void Cancel() {
        if (tracking) latest.store(0, std::memory_order_relaxed);
        tracking = false;
    }
    void Measure(Time now, bool touching, bool sliding) {
        if (!tracking && !(touching && sliding)) return;
        tracking = touching;
        latest.store((now & ~Time{3}) | (touching ? 1 : 0) | (touching && sliding ? 2 : 0),
                     std::memory_order_relaxed);
    }
};
inline LudwigSurface ludwig_surface;

struct LudwigScrape {
    using Time = std::int64_t;
    static constexpr Time Drag = 380'000'000, Grace = 600'000'000, Cooldown = 7'000'000'000;

    Time last{}, start{}, released{}, cooldown_until{};
    bool primed{};
    bool form_b{};

    void Cancel() { last = start = released = 0; primed = false; }
    // Both forms scrape (the sword in one hand, the greatsword in two: the user, 2026-12-02), each
    // for its own heavy: a transform between the drag and the swing drops the drag (the cooldown
    // stays).
    void Form(bool b) {
        if (b != form_b) {
            Cancel();
            form_b = b;
        }
    }

    bool Sample(Time stamp, bool touching, bool sliding) {
        if (stamp <= last || stamp < cooldown_until) return false;
        // After lift the pose writer goes quiet. A brush while swinging must neither
        // cancel the earned heavy nor start a new grace period.
        if (stamp - last > 150'000'000 && !released) Cancel();
        last = stamp;
        if (primed) {
            if (!touching && !released) released = stamp;
            if (!released || stamp - released <= Grace) return false;
            primed = false;
            start = released = 0;
        }
        if (!sliding || !touching) { start = 0; return false; }
        if (!start) start = stamp;
        primed = stamp - start >= Drag;
        return primed;
    }
    bool Observe(Time sample, Time now, Time arrival) {
        const Time stamp = sample & ~Time{3};
        if (last && last <= arrival) Cancel();
        if (stamp <= arrival || !stamp) {
            Cancel();
            return false;
        }
        // The pose writer can publish after the presenter sampled its frame clock.
        // Leave the previous drag intact and observe this measurement next frame.
        if (stamp > now) return false;
        // A measured lift starts the full grace period even if no further poses are published.
        if (now - stamp > 150'000'000) {
            // A slow presenter may first see the lift late. The last two measured
            // poses must still be continuous, and the grace starts at the actual lift.
            if ((sample & 1) == 0 && primed && stamp > last && now - stamp <= Grace)
                Sample(stamp, false, false);
            if (!Ready(now)) Cancel();
            return false;
        }
        return Sample(stamp, (sample & 1) != 0, (sample & 2) != 0);
    }
    bool Ready(Time now) const {
        // A real swing may open before the pose thread observes lift. The swing gate
        // still decides whether the motion counts, and only a paid commit spends it.
        return primed && now >= last &&
               (released ? now - released <= Grace : now - last <= 150'000'000);
    }
    float Shine(Time now) const {
        if (!Ready(now)) return 0.0f;
        return released ? std::min(1.0f, float(Grace - (now - released)) / 180'000'000.f) : 1.0f;
    }
    void Spend(Time now) { Cancel(); cooldown_until = now + Cooldown; }
};
} // namespace VR::Melee
