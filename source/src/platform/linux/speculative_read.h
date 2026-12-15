// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
// The Linux half of video_core/native_stereo/speculative_read.h: the fault signal ends a guarded read.
#pragma once
#include <atomic>
#include <csetjmp>
#include <csignal>
#include <pthread.h>
#include <ucontext.h>
namespace ScratchDraw {
// This thread's innermost guard; null outside one.
inline thread_local sigjmp_buf* volatile speculative_read_guard{};
// The first thing the fault handler does (core/signals.cpp), as on Windows: a data read that
// faults inside a guard ends the guard. Writes and instruction fetches stay errors.
inline void RecoverSpeculativeRead(int sig, void* raw_context) {
    sigjmp_buf* const guard = speculative_read_guard;
    if (guard == nullptr || (sig != SIGSEGV && sig != SIGBUS) || raw_context == nullptr) {
        return;
    }
    // The page fault's error code: bit 1 a write, bit 4 an instruction fetch.
    if ((static_cast<ucontext_t*>(raw_context)->uc_mcontext.gregs[REG_ERR] & 0x12) != 0) {
        return;
    }
    // sigsetjmp saved no mask (a read that works costs no system call): the signal the kernel
    // blocked for this handler is let through again here.
    sigset_t blocked;
    sigemptyset(&blocked);
    sigaddset(&blocked, sig);
    pthread_sigmask(SIG_UNBLOCK, &blocked, nullptr);
    siglongjmp(*guard, 1);
}
// As on Windows: the callback only reads and copies. No owner is constructed inside it, since a
// fault skips their destructors.
[[gnu::noinline]] inline bool TrySpeculativeRead(void (*read)(void*), void* context) {
    sigjmp_buf here;
    sigjmp_buf* const outer = speculative_read_guard;
    if (sigsetjmp(here, 0) != 0) {
        speculative_read_guard = outer;
        return false;
    }
    speculative_read_guard = &here;
    std::atomic_signal_fence(std::memory_order_seq_cst);
    read(context);
    std::atomic_signal_fence(std::memory_order_seq_cst);
    speculative_read_guard = outer;
    return true;
}
}
