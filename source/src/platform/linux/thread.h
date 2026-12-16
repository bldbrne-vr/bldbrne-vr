// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <chrono>
#include <cstdlib>
#include <thread>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

// Linux keeps a nice level per thread, and SCHED_OTHER, every thread's policy here, has nothing
// else to tell threads apart by.
namespace Linux {

// Negative nice levels may require extra rights. Leave the current priority
// alone when refused, without round trips to a scheduling service.
inline void SetThisThreadNice(int level) {
    static const bool on = [] {
        const char* const value = std::getenv("VR_THREAD_PRIORITY");
        return !(value && *value == '0');
    }();
    if (on) setpriority(PRIO_PROCESS, 0, level);
}

// Sleeps until `spin` before the deadline, then waits it out awake.
inline void PreciseSleepUntil(std::chrono::steady_clock::time_point deadline,
                              std::chrono::nanoseconds spin) {
    // The kernel may end a sleep up to 50 us late to save wake-ups; not for these.
    static thread_local const int exact = prctl(PR_SET_TIMERSLACK, 1UL);
    (void)exact;
    if (deadline - std::chrono::steady_clock::now() > spin) {
        std::this_thread::sleep_until(deadline - spin);
    }
    while (std::chrono::steady_clock::now() < deadline) {
#if defined(__x86_64__)
        __builtin_ia32_pause();
#endif
    }
}
} // namespace Linux
