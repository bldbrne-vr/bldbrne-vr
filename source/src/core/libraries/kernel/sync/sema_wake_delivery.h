// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <atomic>
#include <thread>
#include "common/arch.h"
#include "core/libraries/kernel/sync/semaphore.h"

namespace Libraries::Kernel {

// The waiter owns the stack node. The store in Deliver is the sender's last access.
class SemaWakeDelivery {
public:
    void Deliver(SemaWake& sem) {
        sem.release();
        delivered.store(true, std::memory_order_release);
    }

    void Settle(SemaWake& sem, bool borrowed) {
        for (u32 spins = 0; !delivered.load(std::memory_order_acquire); ++spins) {
            if (spins >= 2048) {
                std::this_thread::yield();
            } else {
#if defined(ARCH_X86_64)
                __asm__ volatile("pause");
#elif defined(ARCH_ARM64)
                __asm__ volatile("yield");
#endif
            }
        }
        // A permit acquired before delivery could belong to an earlier wait. Once
        // delivery completes, this is the sole consumer and no further post can race it.
        if (borrowed) sem.DrainAfterDelivery();
    }

private:
    std::atomic<bool> delivered{false};
};

} // namespace Libraries::Kernel
