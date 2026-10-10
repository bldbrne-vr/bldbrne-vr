#include "video_core/native_stereo/pacing_audit.h"
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <atomic>
#include <bit>
#include <condition_variable>
#include <list>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <semaphore>
#include <thread>
#include <vector>

#include "common/logging/log.h"
#include "common/slot_vector.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/orbis_error.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/sync/sema_wake_delivery.h"
#include "core/libraries/kernel/sync/semaphore.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"

namespace Libraries::Kernel {

constexpr s32 ORBIS_KERNEL_SEM_VALUE_MAX = 0x7FFFFFFF;

struct PthreadSem {
    explicit PthreadSem(s32 value_) : value{value_} {}

    std::atomic<s32> value;
    std::mutex wait_mutex;
    std::list<Pthread*> waiters;
};

class ScopedPthreadCritical {
public:
    explicit ScopedPthreadCritical(Pthread* thread_) : thread{thread_} {
        if (thread != nullptr) {
            thread->critical_count.fetch_add(1, std::memory_order_acq_rel);
        }
    }

    ~ScopedPthreadCritical() {
        if (thread == nullptr) {
            return;
        }
        const int previous = thread->critical_count.fetch_sub(1, std::memory_order_acq_rel);
        ASSERT(previous > 0);
        if (previous == 1) {
            PthreadCancelInterrupt();
        }
    }

private:
    Pthread* thread;
};

static bool PthreadSemTryAcquire(PthreadSem* sem) {
    s32 value = sem->value.load(std::memory_order_acquire);
    while (value > 0) {
        if (sem->value.compare_exchange_weak(value, value - 1, std::memory_order_acq_rel,
                                             std::memory_order_acquire)) {
            return true;
        }
    }
    return false;
}

static s32 PthreadSemWait(PthreadSem* sem, const OrbisKernelTimespec* abstime, u64 usec = 0) {
    const bool is_reltime = abstime == THR_RELTIME;
    auto reltime_deadline = std::chrono::steady_clock::time_point{};
    bool first_sleep = true;

    for (;;) {
        // libkernel checks and decrements the value before validating a timeout.
        if (PthreadSemTryAcquire(sem)) {
            return 0;
        }
        if (!is_reltime && abstime != nullptr &&
            (abstime->tv_nsec < 0 || abstime->tv_nsec >= 1'000'000'000)) {
            *__Error() = POSIX_EINVAL;
            return -1;
        }

        ASSERT_MSG(g_curthread != nullptr, "POSIX semaphore wait requires a guest pthread");
        PthreadTestCancel();
        Pthread* curthread = g_curthread;

        bool cancel_before_wait = false;
        {
            ScopedPthreadCritical critical{curthread};
            std::scoped_lock lock{sem->wait_mutex};
            if (PthreadSemTryAcquire(sem)) {
                return 0;
            }

            // This is the host equivalent of entering a cancellation-point umtx wait. Resetting
            // the predicate and publishing the waiter are serialized with sem_post.
            curthread->cancel_point = true;
            curthread->ClearWake();
            if (curthread->ShouldCancel()) {
                curthread->cancel_point = false;
                cancel_before_wait = true;
            } else {
                sem->waiters.push_back(curthread);
            }
        }
        if (cancel_before_wait) {
            PthreadTestCancel();
        }

        bool woke = false;
        if (is_reltime) {
            if (first_sleep) {
                const auto now = std::chrono::steady_clock::now();
                const auto max_relative = std::chrono::duration_cast<std::chrono::microseconds>(
                                              std::chrono::steady_clock::time_point::max() - now)
                                              .count();
                reltime_deadline = usec > static_cast<u64>(max_relative)
                                       ? std::chrono::steady_clock::time_point::max()
                                       : now + std::chrono::microseconds(usec);
                first_sleep = false;
                woke = curthread->Sleep(THR_RELTIME, usec);
            } else if (const auto current = std::chrono::steady_clock::now();
                       current < reltime_deadline) {
                const auto remaining =
                    std::chrono::ceil<std::chrono::microseconds>(reltime_deadline - current);
                woke = curthread->Sleep(THR_RELTIME, static_cast<u64>(remaining.count()));
            }
        } else {
            woke = curthread->Sleep(abstime, 0, ClockId::Realtime);
        }

        {
            ScopedPthreadCritical critical{curthread};
            std::scoped_lock lock{sem->wait_mutex};
            sem->waiters.remove(curthread);
            curthread->cancel_point = false;
        }

        // A post racing the timeout wins if its token is still available, as in libkernel's
        // value recheck after _umtx_op returns.
        if (PthreadSemTryAcquire(sem)) {
            return 0;
        }
        PthreadTestCancel();
        if (!woke) {
            *__Error() = POSIX_ETIMEDOUT;
            return -1;
        }
    }
}

using OrbisKernelSema = Common::SlotId;

// A sleeper in sceKernelWaitSema: a node on its own stack, linked into its semaphore's wait list
// under that semaphore's lock.
struct SemaWaiter {
    // The sleeper's wake. Creating and closing a Windows semaphore for every sleep was two
    // system calls under the semaphore's lock, about 12,000 times a second in Bloodborne, so a
    // guest thread sleeps on its own (Pthread::sema_wake), which is empty between waits.
    // A wait inside a wait (a signal handler's) and a caller with no thread record get a
    // private one, as every wait once did.
    // The flags below are the truth and the semaphore only says "look at them": a wait takes
    // every wake it is sent, and a wake onto a count that is somehow already there is
    // dropped by the semaphore (SemaWake), never a failed check.
    std::optional<SemaWake> own;
    Pthread* const lender;
    SemaWake& sem;
    SemaWaiter* prev{};
    SemaWaiter* next{};
    u32 priority{};
    s32 need_count;
    bool linked{};
    bool was_signaled{};
    bool was_deleted{};
    bool was_canceled{};
    // The waker's last touch of this node. A signal wakes its sleepers after it has let go of
    // the semaphore's lock (see sceKernelSignalSema), so a woken sleeper stays in its wait
    // until this is set: the node and its semaphore are never used after the wait has returned.
    SemaWakeDelivery delivery;

    explicit SemaWaiter(s32 need_count_)
        : lender{g_curthread != nullptr && !g_curthread->sema_wake_lent ? g_curthread : nullptr},
          sem{lender != nullptr ? lender->sema_wake : own.emplace(0)}, need_count{need_count_} {
        if (lender != nullptr) {
            lender->sema_wake_lent = true;
        }
    }

    ~SemaWaiter() {
        if (lender != nullptr) {
            lender->sema_wake_lent = false;
        }
    }

    SemaWaiter(const SemaWaiter&) = delete;
    SemaWaiter& operator=(const SemaWaiter&) = delete;

    [[nodiscard]] bool Woken() const {
        return was_signaled || was_deleted || was_canceled;
    }

    [[nodiscard]] s32 GetResult() const {
        if (was_signaled) {
            return ORBIS_OK;
        }
        if (was_deleted) {
            return ORBIS_KERNEL_ERROR_EACCES;
        }
        if (was_canceled) {
            return ORBIS_KERNEL_ERROR_ECANCELED;
        }
        return ORBIS_KERNEL_ERROR_ETIMEDOUT;
    }
};

// The lock of one semaphore. On Windows the bare slim lock: 8 bytes, so the lock, the token
// count and the wait list of a semaphore share one cache line (std::mutex there is 80 bytes).
#ifdef _WIN64
class SemaLock {
public:
    void lock() noexcept {
        AcquireSRWLockExclusive(&srw);
    }
    void unlock() noexcept {
        ReleaseSRWLockExclusive(&srw);
    }

private:
    SRWLOCK srw = SRWLOCK_INIT;
};
#else
using SemaLock = std::mutex;
#endif

// One guest semaphore, whole, on one cache line of its own: a busy semaphore is handed between
// the game's threads thousands of times a second, and every separate piece of memory a call
// touches has to travel between cores each time (measured: a token passed between two cores
// cost 2.5 times as much when the lock, the table entry and the state lived apart).
//
// Slots are never freed and never move, so a call that races a delete, or carries a stale or
// reused handle, still finds valid memory: it takes the slot's lock and sees what is there now.
// No reference counts, no table lock on the way in.
struct alignas(64) SemaSlot {
    SemaLock lock;
    SemaWaiter* head{};
    SemaWaiter* tail{};
    s32 token_count{};
    s32 max_count{};
    s32 init_count{};
    bool is_fifo{};
    bool alive{};

    void SpendTokens(s32 count) {
        // Preserve the former atomic counter's 32-bit arithmetic for all guest inputs.
        token_count = static_cast<s32>(static_cast<s64>(token_count) - count);
    }

    void Link(SemaWaiter* waiter) {
        SemaWaiter* after = tail; // FIFO: at the end
        if (!is_fifo) {
            // Before the first with a lower priority (a greater number) than ours.
            after = nullptr;
            for (SemaWaiter* it = head; it != nullptr && it->priority <= waiter->priority;
                 it = it->next) {
                after = it;
            }
        }
        waiter->prev = after;
        waiter->next = after != nullptr ? after->next : head;
        (after != nullptr ? after->next : head) = waiter;
        (waiter->next != nullptr ? waiter->next->prev : tail) = waiter;
        waiter->linked = true;
    }

    void Unlink(SemaWaiter* waiter) {
        (waiter->prev != nullptr ? waiter->prev->next : head) = waiter->next;
        (waiter->next != nullptr ? waiter->next->prev : tail) = waiter->prev;
        waiter->prev = waiter->next = nullptr;
        waiter->linked = false;
    }

    // Under the lock. Every sleeper is flagged, unlinked and woken.
    template <typename Flag>
    s32 WakeAll(Flag&& flag) {
        s32 count = 0;
        while (SemaWaiter* waiter = head) {
            Unlink(waiter);
            flag(*waiter);
            waiter->delivery.Deliver(waiter->sem);
            ++count;
        }
        return count;
    }
};
#ifdef _WIN64
static_assert(sizeof(SemaSlot) == 64, "a guest semaphore is one cache line");
#endif

// Handles are slot numbers. Slots live in blocks that are allocated once and kept for the life
// of the process; the table of blocks is read without a lock.
static constexpr u32 SemaBlockShift = 8;
static constexpr u32 SemaBlockSlots = 1u << SemaBlockShift;
static constexpr u32 SemaBlockCount = 4096; // 1,048,576 handles
static std::array<std::atomic<SemaSlot*>, SemaBlockCount> sema_blocks;
// Creation and deletion keep the guest's slot numbering and LIFO reuse. Only they take this
// lock, and never together with a slot's lock.
static std::mutex sema_ids_mutex;
static std::vector<u32> free_sema_ids;
static u32 next_sema_id = 0;

static SemaSlot* SlotFor(OrbisKernelSema sem) {
    const u32 block = sem.index >> SemaBlockShift;
    if (block >= SemaBlockCount) {
        return nullptr;
    }
    SemaSlot* const slots = sema_blocks[block].load(std::memory_order_acquire);
    return slots != nullptr ? slots + (sem.index & (SemaBlockSlots - 1)) : nullptr;
}

// The sleep itself: the slot's lock is dropped while the thread sleeps and held again on return.
static void SleepOnSlot(SemaSlot& slot, SemaWaiter& waiter, u32* timeout) {
    slot.lock.unlock();
    if (!timeout) {
        // Wait indefinitely until we are woken up. Every waker sets its flag under the lock
        // before it releases, so a return with no flag is not this wait's wake: sleep again.
        for (;;) {
            waiter.sem.acquire();
            slot.lock.lock();
            if (waiter.Woken()) {
                break;
            }
            slot.lock.unlock();
        }
        return;
    }
    // Wait until timeout runs out, recording how much remaining time there was.
    const auto budget = std::chrono::microseconds(*timeout);
    const auto start = std::chrono::steady_clock::now();
    auto left = budget;
    auto elapsed = left;
    bool taken;
    for (;;) {
        taken = waiter.sem.try_acquire_for(left);
        elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - start);
        slot.lock.lock();
        // A count with no flag is not this wait's wake: sleep out the rest.
        if (!taken || waiter.Woken() || elapsed >= budget) {
            break;
        }
        left = budget - elapsed;
        slot.lock.unlock();
    }
    // A wake that lands as the wait gives up leaves its count behind: settling the delivery takes it.
    *timeout = waiter.was_signaled && elapsed < budget
                   ? static_cast<u32>((budget - elapsed).count())
                   : 0;
}

s32 PS4_SYSV_ABI sceKernelCreateSema(OrbisKernelSema* sem, const char* pName, u32 attr,
                                     s32 initCount, s32 maxCount, const void* pOptParam) {
    if (!sem || !pName || attr > 2 || initCount < 0 || maxCount <= 0 || initCount > maxCount) {
        LOG_ERROR(Lib_Kernel, "Semaphore creation parameters are invalid!");
        return ORBIS_KERNEL_ERROR_EINVAL;
    }
    OrbisKernelSema id{};
    SemaSlot* slot{};
    {
        std::scoped_lock ids_lock{sema_ids_mutex};
        if (!free_sema_ids.empty()) {
            id = OrbisKernelSema{free_sema_ids.back()};
            free_sema_ids.pop_back();
        } else {
            const u32 block = next_sema_id >> SemaBlockShift;
            if (block >= SemaBlockCount) {
                return ORBIS_KERNEL_ERROR_ENOMEM;
            }
            if (sema_blocks[block].load(std::memory_order_relaxed) == nullptr) {
                auto* slots = new (std::nothrow) SemaSlot[SemaBlockSlots]{};
                if (slots == nullptr) {
                    return ORBIS_KERNEL_ERROR_ENOMEM;
                }
                sema_blocks[block].store(slots, std::memory_order_release);
            }
            id = OrbisKernelSema{next_sema_id++};
            // Every issued handle can come back to the free list without allocating.
            if (id.index >= free_sema_ids.capacity()) {
                free_sema_ids.reserve(std::bit_ceil(static_cast<size_t>(id.index) + 1));
            }
        }
        slot = SlotFor(id);
    }
    // The handle is nobody's yet: the slot is not alive, so a stray call finds nothing.
    slot->lock.lock();
    slot->token_count = initCount;
    slot->max_count = maxCount;
    slot->init_count = initCount;
    slot->is_fifo = attr == 1;
    slot->alive = true;
    slot->lock.unlock();
    *sem = id;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelWaitSema(OrbisKernelSema sem, s32 needCount, u32* pTimeout) {
    ScratchPacing::Wait scratch_wait(3);
    SemaSlot* const slot = SlotFor(sem);
    if (slot == nullptr) {
        return ORBIS_KERNEL_ERROR_ESRCH;
    }
    slot->lock.lock();
    if (!slot->alive) {
        slot->lock.unlock();
        return ORBIS_KERNEL_ERROR_ESRCH;
    }
    if (slot->token_count >= needCount) {
        slot->SpendTokens(needCount);
        slot->lock.unlock();
        return ORBIS_OK;
    }
    if (pTimeout && *pTimeout == 0) {
        slot->lock.unlock();
        return ORBIS_KERNEL_ERROR_ETIMEDOUT;
    }
    SemaWaiter waiter{needCount};
    if (!slot->is_fifo) {
        // Retrieve calling thread priority for sorting into waiting threads list.
        waiter.priority = g_curthread->attr.prio;
    }
    slot->Link(&waiter);
    SleepOnSlot(*slot, waiter, pTimeout);
    // Woken: the waker unlinked it. Timed out: still on this semaphore's list (a delete or a
    // cancel in between would have woken it), so take it off.
    if (waiter.linked) {
        slot->Unlink(&waiter);
    }
    const s32 result = waiter.GetResult();
    slot->lock.unlock();
    if (waiter.Woken()) {
        waiter.delivery.Settle(waiter.sem, waiter.lender != nullptr);
    }
    return result;
}

s32 PS4_SYSV_ABI sceKernelSignalSema(OrbisKernelSema sem, s32 signalCount) {
    SemaSlot* const slot = SlotFor(sem);
    if (slot == nullptr) {
        return ORBIS_KERNEL_ERROR_ESRCH;
    }
    slot->lock.lock();
    if (!slot->alive) {
        slot->lock.unlock();
        return ORBIS_KERNEL_ERROR_ESRCH;
    }
    const s64 next_count = static_cast<s64>(slot->token_count) + signalCount;
    if (next_count > slot->max_count) {
        slot->lock.unlock();
        return ORBIS_KERNEL_ERROR_EINVAL;
    }
    slot->token_count = static_cast<s32>(next_count);
    // Wake up threads in order of priority. They are chosen, paid and flagged under the lock
    // and woken after it is released: a sleeper woken while its waker still held the lock ran
    // straight into that lock and went back to sleep on it (measured in the game: 2.4 us of a
    // sleeper's own time per wait and 2.8 us per signal, 630 us of CPU a frame in the Woods).
    constexpr int Batch = 16;
    SemaWaiter* woken[Batch];
    int count = 0;
    for (SemaWaiter* waiter = slot->head; waiter != nullptr;) {
        SemaWaiter* const following = waiter->next;
        if (waiter->need_count <= slot->token_count) {
            slot->Unlink(waiter);
            slot->SpendTokens(waiter->need_count);
            waiter->was_signaled = true;
            if (count < Batch) {
                woken[count++] = waiter;
            } else {
                waiter->delivery.Deliver(waiter->sem);
            }
        }
        waiter = following;
    }
    slot->lock.unlock();
    for (int i = 0; i < count; ++i) {
        woken[i]->delivery.Deliver(woken[i]->sem);
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelPollSema(OrbisKernelSema sem, s32 needCount) {
    SemaSlot* const slot = SlotFor(sem);
    if (slot == nullptr) {
        return ORBIS_KERNEL_ERROR_ESRCH;
    }
    slot->lock.lock();
    s32 result = ORBIS_KERNEL_ERROR_ESRCH;
    if (slot->alive) {
        if (slot->token_count >= needCount) {
            slot->SpendTokens(needCount);
            result = ORBIS_OK;
        } else {
            result = ORBIS_KERNEL_ERROR_EBUSY;
        }
    }
    slot->lock.unlock();
    return result;
}

s32 PS4_SYSV_ABI sceKernelCancelSema(OrbisKernelSema sem, s32 setCount, s32* pNumWaitThreads) {
    SemaSlot* const slot = SlotFor(sem);
    if (slot == nullptr) {
        return ORBIS_KERNEL_ERROR_ESRCH;
    }
    slot->lock.lock();
    if (!slot->alive) {
        slot->lock.unlock();
        return ORBIS_KERNEL_ERROR_ESRCH;
    }
    const s32 waiters = slot->WakeAll([](SemaWaiter& waiter) { waiter.was_canceled = true; });
    if (pNumWaitThreads) {
        *pNumWaitThreads = waiters;
    }
    slot->token_count = setCount < 0 ? slot->init_count : setCount;
    slot->lock.unlock();
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelDeleteSema(OrbisKernelSema sem) {
    SemaSlot* const slot = SlotFor(sem);
    if (slot == nullptr) {
        return ORBIS_KERNEL_ERROR_ESRCH;
    }
    slot->lock.lock();
    if (!slot->alive) {
        slot->lock.unlock();
        return ORBIS_KERNEL_ERROR_ESRCH;
    }
    slot->alive = false;
    slot->WakeAll([](SemaWaiter& waiter) { waiter.was_deleted = true; });
    slot->lock.unlock();
    // Only now can the handle be given out again; the slot itself stays where it is.
    std::scoped_lock ids_lock{sema_ids_mutex};
    free_sema_ids.push_back(sem.index);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_sem_init(PthreadSem** sem, s32 /*pshared*/, u32 value) {
    if (value > ORBIS_KERNEL_SEM_VALUE_MAX) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    if (sem != nullptr) {
        *sem = new PthreadSem(static_cast<s32>(value));
    }
    return 0;
}

s32 PS4_SYSV_ABI posix_sem_destroy(PthreadSem** sem) {
    if (sem == nullptr || *sem == nullptr) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    delete *sem;
    *sem = nullptr;
    return 0;
}

s32 PS4_SYSV_ABI posix_sem_wait(PthreadSem** sem) {
    if (sem == nullptr || *sem == nullptr) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    return PthreadSemWait(*sem, nullptr);
}

s32 PS4_SYSV_ABI posix_sem_trywait(PthreadSem** sem) {
    if (sem == nullptr || *sem == nullptr) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    if (!PthreadSemTryAcquire(*sem)) {
        *__Error() = POSIX_EAGAIN;
        return -1;
    }
    return 0;
}

s32 PS4_SYSV_ABI posix_sem_timedwait(PthreadSem** sem, const OrbisKernelTimespec* t) {
    if (sem == nullptr || *sem == nullptr) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    return PthreadSemWait(*sem, t);
}

s32 PS4_SYSV_ABI posix_sem_reltimedwait_np(PthreadSem** sem, u32 usec) {
    if (sem == nullptr || *sem == nullptr) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    return PthreadSemWait(*sem, THR_RELTIME, usec);
}

s32 PS4_SYSV_ABI posix_sem_post(PthreadSem** sem) {
    if (sem == nullptr || *sem == nullptr) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    ScopedPthreadCritical critical{g_curthread};
    // Atomically check for overflow and increment in one step.
    s32 current = (*sem)->value.load();
    do {
        if (current == ORBIS_KERNEL_SEM_VALUE_MAX) {
            *__Error() = POSIX_EOVERFLOW;
            return -1;
        }
    } while (!(*sem)->value.compare_exchange_weak(current, current + 1));

    {
        std::scoped_lock lock{(*sem)->wait_mutex};
        // libkernel wakes every waiter after incrementing the value. Only waiters that win the
        // value CAS return; the rest publish themselves again and continue waiting.
        for (Pthread* waiter : (*sem)->waiters) {
            waiter->wake_sema.release();
        }
        (*sem)->waiters.clear();
    }
    return 0;
}

s32 PS4_SYSV_ABI posix_sem_getvalue(PthreadSem** sem, s32* sval) {
    if (sem == nullptr || *sem == nullptr) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    if (sval) {
        *sval = (*sem)->value;
    }
    return 0;
}

s32 PS4_SYSV_ABI posix_sem_setname(PthreadSem** sem, const char* name) {
    if (!name) {
        *__Error() = POSIX_EINVAL;
        return -1;
    }
    return 0;
}

s32 PS4_SYSV_ABI scePthreadSemInit(PthreadSem** sem, s32 flag, u32 value, const char* name) {
    if (flag != 0) {
        return ORBIS_KERNEL_ERROR_EINVAL;
    }

    s32 ret = posix_sem_init(sem, 0, value);
    if (ret != 0) {
        return ErrnoToSceKernelError(*__Error());
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI scePthreadSemDestroy(PthreadSem** sem) {
    s32 ret = posix_sem_destroy(sem);
    if (ret != 0) {
        return ErrnoToSceKernelError(*__Error());
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI scePthreadSemWait(PthreadSem** sem) {
    s32 ret = posix_sem_wait(sem);
    if (ret != 0) {
        return ErrnoToSceKernelError(*__Error());
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI scePthreadSemTrywait(PthreadSem** sem) {
    s32 ret = posix_sem_trywait(sem);
    if (ret != 0) {
        return ErrnoToSceKernelError(*__Error());
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI scePthreadSemTimedwait(PthreadSem** sem, u32 usec) {
    s32 ret = posix_sem_reltimedwait_np(sem, usec);
    if (ret != 0) {
        return ErrnoToSceKernelError(*__Error());
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI scePthreadSemPost(PthreadSem** sem) {
    s32 ret = posix_sem_post(sem);
    if (ret != 0) {
        return ErrnoToSceKernelError(*__Error());
    }

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI scePthreadSemGetvalue(PthreadSem** sem, s32* sval) {
    s32 ret = posix_sem_getvalue(sem, sval);
    if (ret != 0) {
        return ErrnoToSceKernelError(*__Error());
    }

    return ORBIS_OK;
}

void RegisterSemaphore(Core::Loader::SymbolsResolver* sym) {
    // Orbis
    LIB_FUNCTION("188x57JYp0g", "libkernel", 1, "libkernel", sceKernelCreateSema);
    LIB_FUNCTION("Zxa0VhQVTsk", "libkernel", 1, "libkernel", sceKernelWaitSema);
    LIB_FUNCTION("4czppHBiriw", "libkernel", 1, "libkernel", sceKernelSignalSema);
    LIB_FUNCTION("12wOHk8ywb0", "libkernel", 1, "libkernel", sceKernelPollSema);
    LIB_FUNCTION("4DM06U2BNEY", "libkernel", 1, "libkernel", sceKernelCancelSema);
    LIB_FUNCTION("R1Jvn8bSCW8", "libkernel", 1, "libkernel", sceKernelDeleteSema);

    // Posix
    LIB_FUNCTION("pDuPEf3m4fI", "libScePosix", 1, "libkernel", posix_sem_init);
    LIB_FUNCTION("cDW233RAwWo", "libScePosix", 1, "libkernel", posix_sem_destroy);
    LIB_FUNCTION("YCV5dGGBcCo", "libScePosix", 1, "libkernel", posix_sem_wait);
    LIB_FUNCTION("WBWzsRifCEA", "libScePosix", 1, "libkernel", posix_sem_trywait);
    LIB_FUNCTION("w5IHyvahg-o", "libScePosix", 1, "libkernel", posix_sem_timedwait);
    LIB_FUNCTION("4SbrhCozqQU", "libScePosix", 1, "libkernel", posix_sem_reltimedwait_np);
    LIB_FUNCTION("IKP8typ0QUk", "libScePosix", 1, "libkernel", posix_sem_post);
    LIB_FUNCTION("Bq+LRV-N6Hk", "libScePosix", 1, "libkernel", posix_sem_getvalue);

    LIB_FUNCTION("pDuPEf3m4fI", "libkernel", 1, "libkernel", posix_sem_init);
    LIB_FUNCTION("cDW233RAwWo", "libkernel", 1, "libkernel", posix_sem_destroy);
    LIB_FUNCTION("YCV5dGGBcCo", "libkernel", 1, "libkernel", posix_sem_wait);
    LIB_FUNCTION("WBWzsRifCEA", "libkernel", 1, "libkernel", posix_sem_trywait);
    LIB_FUNCTION("w5IHyvahg-o", "libkernel", 1, "libkernel", posix_sem_timedwait);
    LIB_FUNCTION("4SbrhCozqQU", "libkernel", 1, "libkernel", posix_sem_reltimedwait_np);
    LIB_FUNCTION("IKP8typ0QUk", "libkernel", 1, "libkernel", posix_sem_post);
    LIB_FUNCTION("Bq+LRV-N6Hk", "libkernel", 1, "libkernel", posix_sem_getvalue);
    LIB_FUNCTION("-wUggz2S5yk", "libkernel", 1, "libkernel", posix_sem_setname);

    LIB_FUNCTION("GEnUkDZoUwY", "libkernel", 1, "libkernel", scePthreadSemInit);
    LIB_FUNCTION("Vwc+L05e6oE", "libkernel", 1, "libkernel", scePthreadSemDestroy);
    LIB_FUNCTION("C36iRE0F5sE", "libkernel", 1, "libkernel", scePthreadSemWait);
    LIB_FUNCTION("H2a+IN9TP0E", "libkernel", 1, "libkernel", scePthreadSemTrywait);
    LIB_FUNCTION("fjN6NQHhK8k", "libkernel", 1, "libkernel", scePthreadSemTimedwait);
    LIB_FUNCTION("aishVAiFaYM", "libkernel", 1, "libkernel", scePthreadSemPost);
    LIB_FUNCTION("DjpBvGlaWbQ", "libkernel", 1, "libkernel", scePthreadSemGetvalue);
}

} // namespace Libraries::Kernel
