// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <chrono>
#include "common/types.h"

namespace VR::Bloodborne::Movie {

// 1.09 movie player and GX layout documented by bbhost, commit 41d725b5
// (src/decomp/gx/movie_draw.cpp). Their addresses include the 0x400000 image base.
inline constexpr u64 DrawRva = 0x2cfe7c0 - 0x400000;
inline constexpr u64 CloseRva = 0x2cfe2e0 - 0x400000;
inline constexpr u64 ManagerRva = 0x59406c8 - 0x400000;

void Install(VAddr base, u64 size);

enum class Operation { Draw, Close };

// Only the game thread submits new batches to GX. Once idle, GX stays idle until
// that thread gives it more work. The movie draw uses the same immediate context,
// and close (including skip) releases buffers that GX may still be resolving.
enum class State { Bypass, Unavailable, Busy, Idle };

template <class Read>
State Inspect(Read& read, VAddr manager_slot, VAddr caller, Operation op, VAddr context) {
    if (!caller || (op == Operation::Draw && !context))
        return State::Bypass;

    // A missing object is normal during teardown. A failed read can also mean
    // temporary contention on a mapping, so let the caller retry that case.
    bool unavailable = false;
    const auto pointer = [&](VAddr address, VAddr& result) {
        if (!read(address, result)) {
            unavailable = true;
            return false;
        }
        return result >= 0x10000 && result < 0x800000000000ULL && result % 8 == 0;
    };
    VAddr manager{}, wrapper{}, immediate{}, render{}, thread{}, owner{};
    // Close releases resources even if the wrapper's context has already been cleared.
    if (!pointer(manager_slot, manager) || !pointer(manager + 0x10, wrapper) ||
        (op == Operation::Draw && (!pointer(wrapper + 8, immediate) || immediate != context)) ||
        !pointer(manager + 0x348, render) || !pointer(render + 8, thread) ||
        !pointer(thread + 0x18, owner) || owner == caller)
        return unavailable ? State::Unavailable : State::Bypass;

    // +0x48 signals batch completion while the flip can still use GX. The
    // persistent idle event is at +0x68. Observe it without consuming it.
    u32 flags{};
    if (!read(render + 0x68 + 0x18, flags))
        return State::Unavailable;
    return (flags & 2) ? State::Idle : State::Busy;
}

// One gate per calling thread. Never hold a mapping pin across a sleep, call a
// guest vtable or wait on the GPU. Re-resolve the owner and context after each
// sleep. After a timeout, keep checking on each draw with a shorter budget.
// GX can finish between callbacks and already be busy again at the next one.
class Gate {
public:
    template <class Probe, class Quit, class Now, class Sleep>
    void Before(Operation op, Probe probe, Quit quitting, Now now, Sleep sleep_until) {
        using namespace std::chrono_literals;
        if (quitting())
            return;
        auto state = probe();
        if (op == Operation::Close)
            timed_out = false; // teardown always gets the full budget
        if (state == State::Bypass)
            return;

        if (state == State::Idle) {
            timed_out = false;
            return;
        }
        const auto start = now();
        bool saw_busy = false;
        while (state == State::Busy || state == State::Unavailable) {
            // Give a contended mapping a movie frame to become readable. Once
            // busy is confirmed, keep the original deadline even across misses.
            saw_busy |= state == State::Busy;
            const bool brief = op == Operation::Draw && (timed_out || !saw_busy);
            const auto deadline = start + (brief ? 33ms : 1s);
            const auto current = now();
            if (current >= deadline) {
                if (op == Operation::Draw && saw_busy)
                    timed_out = true;
                return;
            }
            sleep_until((std::min)(deadline, current + 500us));
            if (quitting())
                return;
            state = probe();
        }
        if (state == State::Idle)
            timed_out = false;
    }

private:
    bool timed_out{};
};
} // namespace VR::Bloodborne::Movie
