// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <atomic>
#include <cstdint>

namespace VR::Melee {
// One pose writer, one presenter reader. Only a moving sword starts publication.
// Low two bits carry contact and slide; repeated stereo poses never refresh the stamp.
// The other way: the presenter stamps `ready` as a drag becomes one (its cue), and the pose
// thread, which may call the game, plays the cue's sound once where the steel touches (Hear).
struct LudwigSurface {
    using Time = std::int64_t;
    static constexpr Time HearWindow = 250'000'000;
    std::atomic<Time> latest{};
    std::atomic<Time> ready{}; // presenter writes, pose thread reads
    bool tracking{}; // pose thread only
    Time heard{};    // pose thread only: the `ready` already answered

    // A `ready` not answered yet, once, and only while it is fresh (never a late sound).
    bool Hear(Time now) {
        const Time at = ready.load(std::memory_order_relaxed);
        if (at == heard) return false;
        heard = at;
        return at != 0 && now - at < HearWindow && at - now < HearWindow;
    }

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
    static constexpr Time Drag = 440'000'000, Grace = 400'000'000, Cooldown = 7'000'000'000;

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
        if (stamp - last > 150'000'000) Cancel();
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
        return primed && released && now >= released && now - released <= Grace;
    }
    void Spend(Time now) { Cancel(); cooldown_until = now + Cooldown; }
};
} // namespace VR::Melee
