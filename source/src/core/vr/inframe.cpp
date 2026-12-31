// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>

#include "core/vr/inframe.h"
#include "core/vr/seqlock.h"

namespace VR::InFrame {

namespace {

// Up to 32 camera records x the producers (quick items, vitals): ~350 ms at 90 Hz. 16 (8 records,
// ~90 ms) could drop a frame's list before a frame that was late to draw took it: the chest's
// items gone for that frame (2026-10-18). Matched by record id (ids only grow), ~2 MB in all.
constexpr std::size_t RingSize = 64;
// Available(): this many lists in a row submitted and none drawn means the renderer cannot draw
// into this game's frame; it is tried again after RetryNs.
constexpr std::uint64_t RefusedStreak = 30;
constexpr std::int64_t RetryNs = 20'000'000'000;

struct Ring {
    std::mutex mutex;
    std::array<List, RingSize> lists{};
    std::size_t next{0};
    std::atomic<std::uint64_t> submitted{0};
    std::atomic<std::uint64_t> taken{0};
    std::atomic<std::uint64_t> missed{0};
    std::atomic<std::uint64_t> drawn_at{0}; // `submitted` when a list was last drawn
    std::atomic<bool> disabled{false};
    std::atomic<std::int64_t> refused_ns{0}; // when Available() first said no (0: it did not)
};

Ring& R() {
    static Ring ring;
    return ring;
}

SeqLock<ProbeResult> g_probe;

// Appends `from`'s items and labels to `out` (its label indices moved past out's own; an item
// whose label did not fit is left out).
template <std::size_t Capacity>
void Append(ItemList<Capacity>& out, const List& from, std::uint32_t limit) {
    const std::uint32_t base = out.label_count;
    std::uint32_t labels = 0;
    for (std::uint32_t i = 0; i < from.label_count && out.label_count < MaxLabels; ++i) {
        out.labels[out.label_count++] = from.labels[i];
        ++labels;
    }
    for (std::uint32_t i = 0; i < from.count && out.count < limit; ++i) {
        Item item = from.items[i];
        if (item.group != 0 && (i == 0 || from.items[i - 1].group != item.group)) {
            // A group (a severed piece's models) goes in whole or not at all.
            std::uint32_t n = 1;
            while (i + n < from.count && from.items[i + n].group == item.group) {
                ++n;
            }
            if (out.count + n > limit) {
                i += n - 1;
                continue;
            }
        }
        if (item.tex == Tex::Label) {
            if (item.tex_key >= labels) {
                continue;
            }
            item.tex_key += base;
        }
        if (item.fit_label >= 0) {
            if (static_cast<std::uint32_t>(item.fit_label) >= labels) {
                continue;
            }
            item.fit_label = static_cast<std::int8_t>(item.fit_label + static_cast<int>(base));
        }
        out.items[out.count++] = item;
    }
}

} // Anonymous namespace

template <std::size_t Capacity>
static void SubmitList(const ItemList<Capacity>& list) {
    auto& r = R();
    {
        std::scoped_lock lock{r.mutex};
        std::size_t slot = r.next;
        for (std::size_t i = 0; i < RingSize; ++i) {
            if (r.lists[i].record == list.record && r.lists[i].producer == list.producer) {
                slot = i; // the same camera update again (an AER eye's second build)
                break;
            }
        }
        if (slot == r.next) {
            r.next = (r.next + 1) % RingSize;
        }
        if constexpr (Capacity == MaxItems) {
            r.lists[slot] = list;
        } else {
            // Only count entries are live. Reuse the normal ring and overwrite
            // all metadata, even if a sever list previously occupied this slot.
            r.lists[slot].CopyFrom(list);
            r.lists[slot].world_view = list.world_view;
        }
    }
    r.submitted.fetch_add(1, std::memory_order_relaxed);
}

void Submit(const List& list) { SubmitList(list); }
void SubmitWatch(const WatchList& list) { SubmitList(list); }

namespace {
std::mutex g_hand_carry_mutex;
HandCarry g_hand_carry{};
} // Anonymous namespace

void SetHandCarry(const HandCarry& carry) {
    std::scoped_lock lock{g_hand_carry_mutex};
    g_hand_carry = carry;
}

bool GetHandCarry(std::uint64_t record, HandCarry& out) {
    if (record == 0) {
        return false;
    }
    std::scoped_lock lock{g_hand_carry_mutex};
    if (g_hand_carry.record != record) {
        return false;
    }
    out = g_hand_carry;
    return true;
}

std::uint32_t Carry(std::uint64_t record, const ReView& rv) {
    if (record == 0) {
        return 0;
    }
    auto& r = R();
    std::uint32_t moved = 0;
    std::scoped_lock lock{r.mutex};
    for (auto& list : r.lists) {
        if (list.record != record) {
            continue;
        }
        static List out; // (the ring's mutex is held: one at a time; ~30 KB off the stack)
        if (!RebaseList(list, &list, rv, record, out)) {
            continue;
        }
        for (std::uint32_t i = 0; i < out.count; ++i) {
            moved += out.items[i].hand ? 1u : 0u;
        }
        list = out;
    }
    return moved;
}

template <std::size_t Capacity>
static bool TakeList(std::uint64_t record, ItemList<Capacity>& out) {
    auto& r = R();
    if (record == 0) {
        return false;
    }
    std::scoped_lock lock{r.mutex};
    std::array<const List*, static_cast<std::size_t>(Producer::Count)> parts{};
    for (const auto& list : r.lists) {
        const auto p = static_cast<std::size_t>(list.producer);
        if (list.record == record && p < parts.size()) {
            parts[p] = &list;
        }
    }
    const List* quick = parts[static_cast<std::size_t>(Producer::Quick)];
    const List* vitals = parts[static_cast<std::size_t>(Producer::Vitals)];
    const List* sever = parts[static_cast<std::size_t>(Producer::Sever)];
    if (quick == nullptr && vitals == nullptr && sever == nullptr) {
        return false;
    }
    // The gauge first (under any card of the arc), then the quick items (whose list carries the
    // frame's world effects). Preserve their existing combined budget. The renderer's
    // additional capacity holds the sever list in full, even after the UI fills up.
    bool first = true;
    for (const List* part : {vitals, quick, sever}) {
        if (part == nullptr) {
            continue;
        }
        if (first) {
            out.CopyFrom(*part);
            out.producer = Producer::Quick;
            first = false;
            continue;
        }
        out.steady_ns = std::max(out.steady_ns, part->steady_ns);
        Append(out, *part, part == sever ? Capacity : MaxItems);
    }
    if (quick != nullptr) {
        out.exposure = quick->exposure;
        out.world_gray = quick->world_gray;
        out.world_bright = quick->world_bright;
        out.world_flash = quick->world_flash;
        out.world_storm = quick->world_storm;
    }
    r.taken.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool Take(std::uint64_t record, List& out) { return TakeList(record, out); }
bool Take(std::uint64_t record, RenderList& out) { return TakeList(record, out); }

namespace {
std::mutex g_bends_mutex;
std::array<Bends, 16> g_bends{};
std::size_t g_bends_next{0};
} // Anonymous namespace

void SubmitBends(const Bends& bends) {
    std::scoped_lock lock{g_bends_mutex};
    Bends& slot = g_bends[g_bends_next];
    g_bends_next = (g_bends_next + 1) % g_bends.size();
    slot.record = bends.record;
    slot.count = std::min(bends.count, Bends::Max);
    std::copy_n(bends.rows.begin(), slot.count, slot.rows.begin());
}

bool PeekBends(std::uint64_t record, Bends& out) {
    std::scoped_lock lock{g_bends_mutex};
    for (const Bends& b : g_bends) {
        if (b.record == record && b.count != 0) {
            out.record = b.record;
            out.count = b.count;
            std::copy_n(b.rows.begin(), b.count, out.rows.begin());
            return true;
        }
    }
    out.count = 0;
    return false;
}

bool PeekSever(std::uint64_t record, List& out) {
    auto& r = R();
    if (record == 0) {
        return false;
    }
    std::scoped_lock lock{r.mutex};
    for (const auto& list : r.lists) {
        if (list.record == record && list.producer == Producer::Sever) {
            out.record = list.record;
            out.count = list.count;
            out.world_view = list.world_view;
            std::copy_n(list.items.begin(), list.count, out.items.begin());
            return list.count != 0;
        }
    }
    return false;
}

void PublishProbe(const ProbeResult& result) {
    g_probe.Store(result);
}

bool LatestProbe(ProbeResult& out) {
    return g_probe.Load(out);
}

bool Has(std::uint64_t record) {
    auto& r = R();
    if (record == 0) {
        return false;
    }
    std::scoped_lock lock{r.mutex};
    for (const auto& list : r.lists) {
        if (list.record == record) {
            return true;
        }
    }
    return false;
}

float StormFor(std::uint64_t record) {
    auto& r = R();
    if (record == 0) {
        return 0.0f;
    }
    std::scoped_lock lock{r.mutex};
    for (const auto& list : r.lists) {
        if (list.record == record && list.producer == Producer::Quick) {
            return list.world_storm;
        }
    }
    return 0.0f;
}

std::uint64_t NewestRecord() {
    auto& r = R();
    std::scoped_lock lock{r.mutex};
    std::uint64_t newest = 0;
    for (const auto& list : r.lists) {
        newest = std::max(newest, list.record);
    }
    return newest;
}

Stats GetStats() {
    auto& r = R();
    return {r.submitted.load(std::memory_order_relaxed), r.taken.load(std::memory_order_relaxed),
            r.missed.load(std::memory_order_relaxed)};
}

void NoteMiss() {
    R().missed.fetch_add(1, std::memory_order_relaxed);
}

void NoteDrawn() {
    auto& r = R();
    r.drawn_at.store(r.submitted.load(std::memory_order_relaxed), std::memory_order_relaxed);
}

void NoteDisabled() {
    R().disabled.store(true, std::memory_order_relaxed);
}

void NoteNothingInView() {
    // The frame passed every check that can refuse our items: the streak starts again, as after
    // a drawn list (a frame takes both producers' lists, and one may have come twice).
    NoteDrawn();
}

bool CanShowItems() {
    const auto& r = R();
    return !r.disabled.load(std::memory_order_relaxed) &&
           r.submitted.load(std::memory_order_relaxed) - r.drawn_at.load(std::memory_order_relaxed) < RefusedStreak;
}

bool Available() {
    auto& r = R();
    if (r.disabled.load(std::memory_order_relaxed)) {
        return false;
    }
    const std::uint64_t submitted = r.submitted.load(std::memory_order_relaxed);
    if (submitted - r.drawn_at.load(std::memory_order_relaxed) < RefusedStreak) {
        r.refused_ns.store(0, std::memory_order_relaxed);
        return true;
    }
    const std::int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count();
    const std::int64_t since = r.refused_ns.load(std::memory_order_relaxed);
    if (since == 0) {
        r.refused_ns.store(now, std::memory_order_relaxed);
        return false;
    }
    if (now - since >= RetryNs) {
        r.drawn_at.store(submitted, std::memory_order_relaxed); // one more try
        r.refused_ns.store(0, std::memory_order_relaxed);
        return true;
    }
    return false;
}

} // namespace VR::InFrame
