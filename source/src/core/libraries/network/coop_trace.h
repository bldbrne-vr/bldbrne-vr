// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>

#include "common/types.h"

namespace Libraries::Net::Trace {

// Only literal labels, packet families, retry numbers and OS errors belong
// here. Never enqueue packet bytes, endpoints, user names or protocol IDs.
enum class Action : u8 { Note, Sent, Received, Failed, Deferred };

struct Event {
    s64 time;
    const char* label;
    int value;
    Action action;
    u8 family;
};

struct Cursor {
    u64 next, missed;
    s64 start;
};

struct Batch {
    std::array<Event, 96> events;
    size_t count{};
    u64 omitted{}, missed{};
};

// The signalling and socket threads must never wait for diagnostics.
// Readers hold this lock only to copy a bounded slice, never to format it.
// Each bell has its own cursor so overlapping attempts cannot drain one another.
class Timeline {
    std::mutex mutex;
    std::array<Event, 1024> history{};
    u64 next{};
    std::atomic<u64> missed{};

    static s64 Now() {
        using namespace std::chrono;
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }

public:
    void Record(const char* label, int value = 0, Action action = Action::Note, u8 family = 0) {
        std::unique_lock lock(mutex, std::try_to_lock);
        if (!lock) {
            missed.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        history[next++ % history.size()] = {Now(), label, value, action, family};
    }

    Cursor Mark() {
        std::lock_guard lock(mutex);
        return {next, missed.load(std::memory_order_relaxed), Now()};
    }

    Batch Read(Cursor& cursor, Cursor end) {
        Batch batch{};
        if (end.next < cursor.next)
            return batch;
        std::lock_guard lock(mutex);
        const auto available = std::min<u64>(history.size(), next);
        const auto first = std::max(cursor.next, next - available);
        const auto count = end.next > first ? end.next - first : 0;
        batch.count = static_cast<size_t>(std::min<u64>(batch.events.size(), count));
        batch.omitted = end.next - cursor.next - batch.count;
        batch.missed = end.missed - cursor.missed;
        // Under overload retain both the first packets and the final decisions.
        for (size_t i = 0; i < batch.count; ++i) {
            const auto index = i < batch.count / 2 ? first + i : end.next - batch.count + i;
            batch.events[i] = history[index % history.size()];
        }
        cursor.next = end.next;
        cursor.missed = end.missed;
        return batch;
    }
};

inline Timeline timeline;

inline void Note(const char* label, int value = 0) {
    timeline.Record(label, value);
}

inline void Packet(const char* label, Action action, bool ipv6, int error = 0) {
    timeline.Record(label, error, action, ipv6 ? 6 : 4);
}

} // namespace Libraries::Net::Trace
