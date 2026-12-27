// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <array>
#include <bit>
#include <cassert>
#include <cstdint>

namespace VideoCore {

// Preserve the original slot order. The callback may remove its current slot.
template <unsigned Count>
class ActiveSlots {
public:
    void Set(unsigned i, bool live) {
        assert(i < Count);
        const auto bit = std::uint64_t{1} << (i % 64);
        auto& word = words[i / 64];
        word = live ? word | bit : word & ~bit;
    }

    template <typename F>
    void Each(F&& visit) const {
        for (unsigned i = 0; i < words.size(); ++i) {
            for (auto bits = words[i]; bits; bits &= bits - 1) {
                visit(i * 64 + std::countr_zero(bits));
            }
        }
    }

private:
    std::array<std::uint64_t, (Count + 63) / 64> words{};
};

} // namespace VideoCore
