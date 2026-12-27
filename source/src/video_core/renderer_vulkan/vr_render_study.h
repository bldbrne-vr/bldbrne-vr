// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

// Private diagnostic build only. All hashes are raw guest program IDs.
#include <bit>
#include <map>
#include "common/types.h"

namespace Vulkan::RenderStudy {

constexpr const char* Filter(u64 ps) {
    switch (ps) {
    case 0x8c08444c: return "blur13";
    case 0x57f3b8c2: return "bloom-copy";
    case 0x4eb5a42f: return "glare-threshold";
    case 0x86e96401: return "yebis-copy";
    case 0x4b766f62: return "yebis-1";
    case 0x265a6d2d: return "yebis-2";
    case 0x3c2b7974: return "yebis-3";
    case 0x474f0123: return "yebis-4";
    case 0x483f5dc1: return "yebis-5";
    case 0xe80526cc: return "yebis-7";
    default: return nullptr;
    }
}

// Vulkan consumes one query per enabled view, but a layer-draw pair runs under viewMask=0.
constexpr u32 QueriesPerStamp(u32 view_mask, bool layer_draws) {
    return layer_draws || !view_mask ? 1u : u32(std::popcount(view_mask));
}

constexpr bool FitsPair(u32 used, u32 capacity, u32 views) {
    // The first timestamp resets the pool outside the pass. Leave one for EndFrame.
    return used != 0 && used < capacity && views > 0 && views <= (capacity - used - 1) / 2;
}

constexpr bool Particle(u64 ps) {
    return ps == 0x71c96598 || ps == 0x5e224cb6 || ps == 0xd729c469 || ps == 0x20739372;
}

struct Draw {
    u64 ps{}, pass{}, pipeline{}, material{}, buffers{}, dynamic{}, fixed_state{};
    u64 offsets{}, push{};
    u32 index_type{}, instances{}, count{};
    bool light{}, soft_particle{};
};

struct Counts {
    u64 draws{}, eligible{}, same_material{}, same_state{}, same_bindings{}, varying_tiles{};
    bool light{};
};

// Adjacent links (a run of N contributes N-1), never a proof of merge safety. In particular,
// identical descriptor locations do not establish that the contents are immutable.
struct Batches {
    std::map<u64, Counts> rows;
    Draw previous{};
    u32 frames{};

    void Break() {
        previous = {};
    }

    void Note(const Draw& d) {
        if (!d.light && !d.soft_particle && !Particle(d.ps)) {
            Break();
            return;
        }
        auto& row = rows[d.ps];
        row.light = d.light;
        ++row.draws;
        if (d.instances != 1 || !d.count ||
            (d.light ? d.index_type != 0 || d.count != 4 : d.count > 256)) {
            Break();
            return;
        }
        ++row.eligible;
        const auto& p = previous;
        if (p.ps == d.ps && p.pass == d.pass && p.pipeline == d.pipeline &&
            p.material == d.material && p.index_type == d.index_type) {
            ++row.same_material;
            if (p.buffers == d.buffers && p.dynamic == d.dynamic) {
                ++row.same_state;
                if (p.offsets == d.offsets && p.push == d.push) {
                    ++row.same_bindings;
                }
            } else if (d.light && p.buffers == d.buffers && p.fixed_state == d.fixed_state) {
                // Additional candidates if scissor and depth bounds can move into per-tile data.
                ++row.varying_tiles;
            }
        }
        previous = d;
    }

    template <class Report>
    void EndFrame(Report report) {
        Break();
        if (++frames == 240) {
            report(rows, frames);
            rows.clear();
            frames = 0;
        }
    }
};

inline Batches& BatchStudy() {
    static Batches batches; // Stage B only, like BatchCensus::Get().
    return batches;
}

} // namespace Vulkan::RenderStudy
