// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <semaphore>

namespace Libraries::Kernel {

// One waiter rechecks the guest predicate after each notification. Several senders
// may post concurrently. Reserve a slot before posting and return it after consuming
// the permit, so even an interrupted sender cannot overfill the native semaphore.
template <std::ptrdiff_t Capacity, class Native = std::counting_semaphore<Capacity>>
class CoalescingWake {
public:
    explicit CoalescingWake(int initial) : permits{initial}, reserved{initial} {}

    void release() {
        int n = reserved.load(std::memory_order_relaxed);
        for (;;) {
            const bool full = n == Capacity;
            // Even a coalesced release publishes its sender's predicate update to the
            // waiter through the acquiring decrement.
            if (reserved.compare_exchange_weak(n, full ? n : n + 1, std::memory_order_release,
                                               std::memory_order_relaxed)) {
                if (!full) permits.release();
                return;
            }
        }
    }

    void acquire() {
        permits.acquire();
        reserved.fetch_sub(1, std::memory_order_acquire);
    }

    bool try_acquire() { return consume(permits.try_acquire()); }

    bool try_acquire_pending() {
        if constexpr (requires { permits.try_acquire_pending(); }) {
            return consume(permits.try_acquire_pending());
        } else {
            return try_acquire();
        }
    }

    // The only sender has finished and the only consumer is this thread. Use the
    // published count because try_acquire is allowed to fail spuriously.
    void DrainAfterDelivery() requires (Capacity == 1) {
        if (reserved.load(std::memory_order_relaxed) == 0) return;
        if constexpr (requires { permits.try_acquire_pending(); }) {
            // The native Windows zero-time wait is non-alertable and cannot fail spuriously.
            try_acquire_pending();
        } else {
            acquire();
        }
    }

    template <class Rep, class Period>
    bool try_acquire_for(const std::chrono::duration<Rep, Period>& timeout) {
        return consume(permits.try_acquire_for(timeout));
    }

private:
    bool consume(bool acquired) {
        if (acquired) reserved.fetch_sub(1, std::memory_order_acquire);
        return acquired;
    }
    Native permits;
    std::atomic<int> reserved;
};

} // namespace Libraries::Kernel
