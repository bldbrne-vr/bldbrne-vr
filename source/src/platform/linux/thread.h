// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <chrono>
#include <cstdlib>
#include <thread>
#include <SDL3/SDL_system.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

// Linux keeps a nice level per thread, and SCHED_OTHER, every thread's policy here, has nothing
// else to tell threads apart by.
namespace Linux {

// Levels under 0 need a right most users do not have: SDL then asks RealtimeKit for them. False:
// refused, and the thread runs as before. VR_THREAD_PRIORITY=0: no change at all (A/B tests).
inline bool SetThisThreadNice(int level) {
    static const bool on = [] {
        const char* const value = std::getenv("VR_THREAD_PRIORITY");
        return !(value && *value == '0');
    }();
    return !on || SDL_SetLinuxThreadPriority(gettid(), level);
}

// A helper thread's level (0 and up), which needs no right and no one to ask.
inline void SetThisHelperNice(int level) {
    setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), level);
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
