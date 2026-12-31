// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

// vr.ini stereo_adopt_finished: the DIBR pairs waiting to go up (OpenXRPresenter RecordStereoCopy,
// PublishStereo, AdoptStereo). Header-only (tests/test_stereo_queue.cpp).
//
// A game frame's eyes are copied into a DIBR swapchain pair in its own draw stream and published;
// the frame thread puts a published pair up once the GPU has finished it. With one waiting pair
// (0, before 2026-10-07) each new frame replaces the waiting one, so while the GPU is more than a
// game frame behind (after a stutter) every pair is replaced before it is finished and the world
// stands still until the GPU has caught up, then lurches forward (0.3-0.4 s at 3200 in the mock).
// With more pairs the newest pair the GPU has finished goes up while newer ones are still being
// drawn: the picture keeps moving at the GPU's own pace during a backlog.

#include <algorithm>
#include <optional>
#include <span>

#include "common/types.h"

namespace Vulkan::VrStereoQueue {

// At most this many published pairs wait (stereo_adopt_finished 2); one more pair is on display.
constexpr u32 MaxWaiting = 3;
constexpr u32 MaxPairs = MaxWaiting + 1;

// stereo_adopt_finished (0 = one waiting pair, as before; 1 = two; 2 = three) -> waiting pairs.
constexpr u32 Waiting(s32 setting) {
    return static_cast<u32>(std::clamp<s32>(setting, 0, static_cast<s32>(MaxWaiting) - 1)) + 1;
}
// The swapchain pairs: the waiting ones and the one on display.
constexpr u32 Pairs(u32 waiting) {
    return waiting + 1;
}
// The late warp's capture slots (VrStereoWarp): the shown pair's, the waiting pairs' and the one
// the next frame is captured into (3 with one waiting pair, as before).
constexpr u32 LateSlots(u32 waiting) {
    return waiting + 2;
}

// UI images must survive independently of eye-pair reuse: an adopted frame can retain an
// older UI (AER, a refused copy). Reserve one chain per waiting frame plus the shown UI.
// RecordStereoCopy evicts a frame before acquiring its replacement. A concurrent present-
// thread copy may exhaust the pool temporarily; keep the shown UI rather than wait or grow.
// The pool is sized once for the session; selection uses only bounded stack storage.
constexpr u32 MaxUiChains = MaxPairs;
constexpr u32 UiChains(u32 waiting) {
    return std::clamp(waiting, 1u, MaxWaiting) + 1;
}

inline s32 ChooseUiChain(u32 count, s32 shown, std::span<const s32> queued,
                         std::span<const bool> acquired) {
    count = std::min(count, static_cast<u32>(acquired.size()));
    for (u32 i = 0; i < count; ++i) {
        const s32 chain = static_cast<s32>(i);
        if (!acquired[i] && chain != shown &&
            std::ranges::find(queued, chain) == queued.end()) {
            return chain;
        }
    }
    return -1; // never overwrite a live UI just to make progress
}

// A published pair waiting to go up. The queue is ordered oldest first (frames are published in
// draw order, so a frame whose GPU work is done means every older one's is too).
struct Entry {
    u32 pair{0};
    u64 seq{0};       // FrameTag::seq
    bool done{false}; // its GPU work has finished
};

// The newest waiting pair whose GPU work is done (-1: none). The ones before it are dropped when
// it goes up; newer ones keep waiting.
inline s32 ChooseAdopt(std::span<const Entry> queue) {
    for (s32 i = static_cast<s32>(queue.size()) - 1; i >= 0; --i) {
        if (queue[i].done) {
            return i;
        }
    }
    return -1;
}

// With a pair in reserve (Reserve below): the finished pair before the newest finished one, which
// stays for the next refresh; the only finished one when there is no other. A longer backlog is
// still dropped at once.
inline s32 ChooseAdopt(std::span<const Entry> queue, bool reserve) {
    const s32 newest = ChooseAdopt(queue);
    return reserve && newest > 0 && queue[newest - 1].done ? newest - 1 : newest;
}

// The oldest waiting pair was handed over a whole refresh ago and the GPU has still not finished it.
// One handed over a moment ago says nothing about the GPU: a game below the headset's rate (60 fps
// on 72 Hz, or a slow CPU) meets the refresh with its frame still being drawn again and again, and
// a lower resolution would not help it.
constexpr bool GpuBehind(s64 since_publish_ns, s64 refresh_ns) {
    return refresh_ns > 0 && since_publish_ns >= refresh_ns;
}

// A pair in reserve while the GPU keeps finishing pairs a little late (issue 64, 2026-12-30: the
// game and Air Link share a GPU that is nearly full). The game made a frame for every refresh, but
// whenever one finished after its refresh the old one was shown again, and by the next refresh two
// were done: the newest went up and the other was dropped, so nothing was in hand for the next late
// one (89 repeats and 89 drops in 5 s at a steady 72 fps in the mock). Kept, the second one covers
// it: each frame is shown once, a refresh later than before.
// Off until pairs come late often, and off again once the reserve has not been needed for a while.
class Reserve {
public:
    static constexpr u32 Window = 128;    // refreshes with a new pair due (1.4-1.8 s)
    static constexpr u32 LateToStart = 4; // late pairs in a window
    static constexpr u32 NeededToKeep = 2;
    static constexpr u32 IdleWindows = 8; // windows without that need before it ends

    // Called only when a new pair is due, before the picked entries are erased.
    // Return true for a GPU miss that should count towards dynamic resolution.
    bool NoteRefresh(std::span<const Entry> queue, s32 pick, u32 capacity, s64 oldest_age_ns,
                     s64 refresh_ns) {
        const bool unfinished = pick < 0 && !queue.empty();
        // At capacity the next publication replaces a waiting pair. The reserve may
        // never form, so count full-refresh GPU misses even during its warm-up.
        bool gpu_miss = unfinished && GpuBehind(oldest_age_ns, refresh_ns);
        if (gpu_miss && !on) {
            // One hitch can keep the same oldest pair waiting for the entire
            // warm-up. Count it once, even if the producer replaces newer pairs.
            gpu_miss = queue.size() == capacity && warmup_miss != queue.front().seq;
            if (gpu_miss) {
                warmup_miss = queue.front().seq;
            }
        }

        // A producer can evict the reserved frame before the next refresh. Avoid
        // extending the extra refresh of latency for a frame we never displayed.
        if (in_hand && (pick != 0 || queue.empty() || queue.front().seq != reserved_seq)) {
            in_hand = false;
        }
        const bool spare = pick >= 0 && static_cast<u32>(pick + 1) < queue.size() &&
                           queue[pick + 1].done;
        if (spare) {
            reserved_seq = queue[pick + 1].seq;
        }
        Note(unfinished, spare);
        return gpu_miss;
    }

    // A refresh with a new pair due. `late`: one was published and none had finished.
    // `spare`: a newer one had finished too, so the reserve was not needed.
    void Note(bool late, bool spare) {
        late_count += late;
        needed_count += late || (in_hand && !spare);
        in_hand = spare;
        if (!on && late_count >= LateToStart) {
            on = true;
            Restart();
            idle = 0;
            return;
        }
        if (++count < Window) {
            return;
        }
        if (on) {
            idle = needed_count < NeededToKeep ? idle + 1 : 0;
            on = idle < IdleWindows;
        }
        Restart();
    }
    bool On() const {
        return on;
    }

private:
    void Restart() {
        count = late_count = needed_count = 0;
        warmup_miss.reset();
    }
    std::optional<u64> warmup_miss;
    u64 reserved_seq{};
    bool on{false}, in_hand{false}; // in_hand: the last pair up left a finished one waiting
    u32 count{0}, late_count{0}, needed_count{0}, idle{0};
};

// The waiting pair a frame thread waits for a little before it submits (WaitForStereoGpu): none
// when one is already done, else the oldest (the first to finish). -1: none.
inline s32 ChooseWait(std::span<const Entry> queue) {
    if (queue.empty() || ChooseAdopt(queue) >= 0) {
        return -1;
    }
    return 0;
}

// Which waiting pair gives way when the queue is full and a new frame comes: one older than a
// finished pair is never shown (the finished one goes up first), so the oldest goes; else the
// newest (the new frame supersedes it, and the older ones finish first). With one waiting pair
// that is always it (as before).
inline s32 ChooseVictim(std::span<const Entry> queue) {
    if (queue.empty()) {
        return -1;
    }
    return ChooseAdopt(queue) > 0 ? 0 : static_cast<s32>(queue.size()) - 1;
}

struct RecordChoice {
    u32 pair{0};
    s32 drop{-1}; // the waiting entry (queue index) the new frame replaces; -1: none
};

// The pair a new frame is copied into: with the queue full, the victim's (ChooseVictim); else the
// lowest pair neither on display (`shown`, -1: none) nor waiting. With one waiting pair: the pair
// not on display (pair 0 with none shown), replacing the waiting one, as before.
inline RecordChoice ChooseRecordPair(s32 shown, u32 waiting, std::span<const Entry> queue) {
    waiting = std::clamp<u32>(waiting, 1, MaxWaiting);
    if (queue.size() >= waiting) {
        const s32 victim = ChooseVictim(queue);
        return {queue[victim].pair, victim};
    }
    const u32 pairs = Pairs(waiting);
    for (u32 p = 0; p < pairs; ++p) {
        if (static_cast<s32>(p) == shown) {
            continue;
        }
        bool used = false;
        for (const Entry& e : queue) {
            used |= e.pair == p;
        }
        if (!used) {
            return {p, -1};
        }
    }
    // Unreachable with a consistent queue (pairs = waiting + 1); the oldest gives way.
    return queue.empty() ? RecordChoice{} : RecordChoice{queue[0].pair, 0};
}

} // namespace Vulkan::VrStereoQueue
