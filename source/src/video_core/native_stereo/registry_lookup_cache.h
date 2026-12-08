// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include <array>
#include <cstdint>
namespace ScratchRegistry {
// Caller serializes access and changes generation on every registry mutation.
// Cache values, including misses, never survive a generation change.
template<class Value> class LookupCache {
    struct Entry { std::uint64_t key{}, generation{}; Value value{}; bool valid{}; };
    std::array<Entry, 256> entries{};
public:
    template<class Resolve> Value Get(std::uint64_t key, std::uint64_t generation,
                                      Resolve&& resolve) {
        const auto mixed = (key ^ (key >> 32)) * 0x9e3779b97f4a7c15ULL;
        auto& entry = entries[mixed >> 56];
        if (!entry.valid || entry.key != key || entry.generation != generation) {
            entry = {key, generation, resolve(), true};
        }
        return entry.value;
    }
};
}
