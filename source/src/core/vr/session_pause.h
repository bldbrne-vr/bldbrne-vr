// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace VR {

// Another player is in this world (co-op; core/vr/bloodborne_solo.h PartnerHere, three atomic
// reads: any thread). Declared here so the presenter need not include the game headers.
bool SharedWorld();

class SessionPausePolicy {
public:
    // `shared`: another player is in this world (co-op). The game is never paused then: a paused
    // game sends nothing, and the partner's link to it times out (the user, 2026-12-16: "taking
    // off the headset disconnected me"). It runs on with the headset off, as it did before
    // the pause existed, and pauses again by itself once the partner is gone.
    bool Update(bool focused, bool available, bool shared = false) {
        if (!available) {
            was_focused = false;
            return false;
        }
        was_focused |= focused;
        return was_focused && !focused && !shared;
    }

private:
    bool was_focused{false};
};

class SessionPauseGate {
public:
    template <typename Clock>
    void Request(bool pause, Clock now) {
        std::lock_guard lock{mutex};
        requested.store(pause);
        if (pause && !Paused()) {
            ++sequence;
            pause_start.store(now());
            ++sequence;
        }
        if (!pause) {
            if (Paused()) {
                ++sequence;
                elapsed.fetch_add(now() - pause_start.load());
                pause_start.store(0);
                ++sequence;
            }
            changed.notify_all();
        }
    }

    bool Waiting() const {
        return waiting.load() != 0;
    }

    bool Requested() const {
        return requested.load();
    }

    bool Paused() const {
        return pause_start.load() != 0;
    }

    void Wait() {
        if (!Requested()) {
            return;
        }
        std::unique_lock lock{mutex};
        if (!Requested()) {
            return;
        }
        ++waiting;
        changed.wait(lock, [&] { return !Requested(); });
        --waiting;
    }

    template <typename Clock>
    std::uint64_t ReadClock(Clock now) const {
        for (;;) {
            const auto before = sequence.load();
            if (before & 1) {
                continue;
            }
            const auto start = pause_start.load();
            const auto offset = elapsed.load();
            const auto tick = start != 0 ? start : now();
            if (sequence.load() == before) {
                return tick - offset;
            }
        }
    }

private:
    std::mutex mutex;
    std::condition_variable changed;
    std::atomic_bool requested{false};
    std::atomic<unsigned> waiting{0};
    std::atomic<std::uint64_t> sequence{0};
    std::atomic<std::uint64_t> pause_start{0};
    std::atomic<std::uint64_t> elapsed{0};
};

inline SessionPauseGate& HeadsetPause() {
    static SessionPauseGate gate;
    return gate;
}

}
