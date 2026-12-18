// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <atomic>
#include <chrono>
#include <mutex>

#include "common/types.h"

namespace Libraries::Np::Friends {

// Preserve std::mutex semantics, including try_lock on the receive and
// signaling threads. condition_variable_any releases the lock while waiting.
// Counters measure ownership only, excluding time waiting for the mutex.
class FriendsMutex {
    using Clock = std::chrono::steady_clock;
    std::mutex mutex;
    Clock::time_point acquired;
    std::atomic<u64> slow{}, long_holds{}, slow_ms{};

public:
    std::atomic<u64> missed_probe{}, missed_check{}, missed_source{}, missed_return{}, missed_retry{};

    void lock() {
        mutex.lock();
        acquired = Clock::now();
    }
    bool try_lock() {
        if (!mutex.try_lock())
            return false;
        acquired = Clock::now();
        return true;
    }
    void unlock() {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - acquired);
        if (ms.count() >= 5) {
            ++slow;
            slow_ms += static_cast<u64>(ms.count());
            if (ms.count() >= 100)
                ++long_holds;
        }
        mutex.unlock();
    }

    struct Sample {
        u64 probe, check, source, back, retry, slow, long_holds, slow_ms;
    };
    Sample Snapshot() const {
        return {missed_probe.load(), missed_check.load(), missed_source.load(), missed_return.load(),
                missed_retry.load(), slow.load(), long_holds.load(), slow_ms.load()};
    }
};

} // namespace Libraries::Np::Friends
