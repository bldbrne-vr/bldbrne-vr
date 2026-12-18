// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "common/alignment.h"
#include "video_core/buffer_cache/region_definitions.h"

namespace VideoCore {

// A suballocation only retires its own bytes in ProcessFresh. Boundary pages
// may still have a pending CPU upload beside live GPU-only data.
template <class Tracker>
inline void RetireWholeFreshPages(Tracker& tracker, VAddr address, u64 bytes) {
    const VAddr first = Common::AlignUp(address, TRACKER_BYTES_PER_PAGE);
    const VAddr end = Common::AlignDown(address + bytes, TRACKER_BYTES_PER_PAGE);
    if (first < end) {
        tracker.ForgetKept(first, end - first);
        tracker.UnmarkRegionAsGpuModified(first, end - first);
    }
}

// One contiguous write is typical. Only clear and use the byte mask on the
// first gap. Storage is bounded and no allocation is needed under kept_lock.
class KeptPageWrites {
public:
    void Reset(VAddr page, VAddr lo, VAddr hi) {
        fragmented = false;
        first = Offset(page, lo);
        last = Offset(page, hi);
        if (first >= last) {
            first = last = 0;
        }
    }

    void Add(VAddr page, VAddr lo, VAddr hi) {
        const auto start = Offset(page, lo);
        const auto end = Offset(page, hi);
        if (start >= end) {
            return;
        }
        if (last == 0) {
            first = start;
            last = end;
            return;
        }
        if (!fragmented && (end < first || start > last)) {
            mask.Clear();
            mask.SetRange(first, last);
            fragmented = true;
        }
        if (fragmented) {
            mask.SetRange(start, end);
        }
        first = std::min(first, start);
        last = std::max(last, end);
    }

    // Non-empty, page-relative [start, end), clipped by EmitKeptPageUpload.
    bool Touches(u64 start, u64 end) const {
        if (start >= last || end <= first) {
            return false;
        }
        return !fragmented || mask.AnyRange(start, end);
    }

private:
    static u16 Offset(VAddr page, VAddr address) {
        static_assert(TRACKER_BYTES_PER_PAGE <= UINT16_MAX);
        if (address <= page) {
            return 0;
        }
        return static_cast<u16>(std::min<u64>(address - page, TRACKER_BYTES_PER_PAGE));
    }

    u16 first{};
    u16 last{};
    bool fragmented{};
    Common::BitArray<TRACKER_BYTES_PER_PAGE> mask;
};

// Exact small comparisons. memcpy permits unaligned pointers; overlapping head/tail
// reads stay inside the span, including at the end of a page.
inline bool KeptBytesDiffer(const unsigned char* a, const unsigned char* b,
                            std::uint64_t size) {
    if (size == 1) return *a != *b;
    if (size > 32) return std::memcmp(a, b, size) != 0;
    if (size > 8 && size <= 32) {
        std::uint64_t ah, bh, at, bt;
        std::memcpy(&ah, a, 8); std::memcpy(&bh, b, 8);
        std::memcpy(&at, a + size - 8, 8); std::memcpy(&bt, b + size - 8, 8);
        if (ah != bh || at != bt) return true;
        if (size > 16) {
            std::memcpy(&ah, a + 8, 8); std::memcpy(&bh, b + 8, 8);
            std::memcpy(&at, a + size - 16, 8); std::memcpy(&bt, b + size - 16, 8);
            return ah != bh || at != bt;
        }
        return false;
    }
    if (size >= 4 && size <= 8) {
        std::uint32_t ah, bh, at, bt;
        std::memcpy(&ah, a, 4); std::memcpy(&bh, b, 4);
        std::memcpy(&at, a + size - 4, 4); std::memcpy(&bt, b + size - 4, 4);
        return ah != bh || at != bt;
    }
    if (size == 2 || size == 3) {
        std::uint16_t ah, bh;
        std::memcpy(&ah, a, 2); std::memcpy(&bh, b, 2);
        return ah != bh || a[size - 1] != b[size - 1];
    }
    return std::memcmp(a, b, size) != 0;
}
// Ranges must be ordered and disjoint (RangeSet::ForEachInRange). Callbacks must
// not mutate that set. Stream them: fragmentation must never disable preservation.
template <class Ranges, class Emit, class Lost>
std::uint64_t EmitKeptPageUpload(std::uint64_t page, std::uint64_t page_size,
                               const void* snapshot, const void* current,
                               const KeptPageWrites& writes,
                               std::uint64_t lo, std::uint64_t hi,
                               Ranges&& ranges, Emit&& emit, Lost&& lost) {
    const auto* saved = static_cast<const unsigned char*>(snapshot);
    const auto* guest = static_cast<const unsigned char*>(current);
    // Delay uploads until a preserved range: adjacent CPU-owned spans can share
    // one copy command. Never merge across bytes that must stay on the GPU.
    std::uint64_t pending = lo, preserved = 0;
    ranges(page, page_size, [&](std::uint64_t first, std::uint64_t last) {
        const auto start = std::clamp(first, lo, hi);
        const auto stop = std::clamp(last, lo, hi);
        if (start >= stop) return;
        const bool touched = writes.Touches(start - page, stop - page);
        const auto offset = start - page;
        const auto length = stop - start;
        // Tiny fragmented spans should not pay for an out-of-line memcmp call.
        // Both paths compare exactly the range, without reading outside it.
        const bool changed = !touched && KeptBytesDiffer(guest + offset, saved + offset, length);
        if (touched || changed) {
            lost(start, stop, touched);
        } else {
            if (pending < start) emit(pending, start - pending);
            pending = stop;
            preserved += length;
        }
    });
    if (pending < hi) emit(pending, hi - pending);
    return preserved;
}
} // namespace VideoCore
