// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace VideoCore {

// Shared by the preparation worker and the recording fallback. Interleaved attributes
// usually describe overlapping spans in address order. Fold those as we read them.
template <class Ranges>
class VertexRangeBuilder {
public:
    explicit VertexRangeBuilder(Ranges& out) : ranges{out} {
        ranges.clear();
    }

    void Add(std::uint64_t base, std::uint32_t size) {
        if (!base || !size) {
            return;
        }
        if (!ranges.empty()) {
            auto& last = ranges.back();
            if (base < last.base_address) {
                ordered = false;
            } else if (base <= last.end_address) {
                last.end_address = std::max(last.end_address, base + size);
                return;
            }
        }
        ranges.push_back({base, base + size});
    }

    void Finish() {
        if (ordered) {
            return;
        }
        // An earlier span may bridge several runs. Already merged runs have the same
        // union as their original spans, so only the remaining ranges need sorting.
        using Range = typename Ranges::value_type;
        std::ranges::sort(ranges, {}, &Range::base_address);
        std::size_t count = 0;
        for (const auto range : ranges) {
            if (!count || ranges[count - 1].end_address < range.base_address) {
                ranges[count++] = range;
            } else {
                auto& end = ranges[count - 1].end_address;
                end = std::max(end, range.end_address);
            }
        }
        ranges.resize(count);
    }

private:
    Ranges& ranges;
    bool ordered = true;
};

} // namespace VideoCore
