// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR
// (https://github.com/bldbrne-vr/bldbrne-vr). Licensed, at your option, under the GNU Affero
// General Public License v3.0 or later (LICENSES/AGPL-3.0-or-later.txt) or under the General
// Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep
// every copyright notice, credit Bldbrne-VR, and meet the conditions of the licence you choose.

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

#include <xxhash.h>

#include "common/types.h"

namespace Vulkan::VrNativeTurn {

struct HeldMesh {
    VAddr indices;
    u32 count;
    u32 index_size;
    u32 vertex_offset;
    VAddr positions; // GetSharp already applied the instruction offset to the address.
    u32 buffer_size; // Original descriptor size, including the instruction offset.
    u32 instruction_offset;
    u32 stride;
};

struct HeldBounds {
    float lo[3], hi[3];
};

// Draw producer only. Recycled guest addresses and matching buffer ends say nothing about
// the interior of a mesh. Hash both spans while pinned, retaining no guest memory or pointers.
class HeldBoundsCache {
public:
    template <typename Memory>
    bool Read(Memory& memory, const HeldMesh& mesh, HeldBounds& bounds) {
        constexpr u32 xyz_size = 3 * sizeof(float);
        if (mesh.indices < 0x10000 || !mesh.count || mesh.count > (4u << 20) ||
            (mesh.index_size != 2 && mesh.index_size != 4) || mesh.positions < 0x10000 ||
            mesh.stride < xyz_size || mesh.instruction_offset >= mesh.buffer_size) {
            return false;
        }

        const IndexRange* topology = nullptr;
        const auto read_indices = [&](std::span<const u8> data) {
            const u64 hash = XXH3_64bits(data.data(), data.size());
            auto& cached = ranges[hash % ranges.size()];
            topology = &cached;
            if (cached.hash == hash && cached.index_size == mesh.index_size &&
                cached.count == mesh.count)
                return true;

            const auto index_at = [&](u32 i) {
                u32 index{};
                std::memcpy(&index, data.data() + u64(i) * mesh.index_size, mesh.index_size);
                return index;
            };
            IndexRange range{hash, mesh.index_size, mesh.count, std::numeric_limits<u32>::max()};
            for (u32 i = 0; i < mesh.count; ++i) {
                const u32 index = index_at(i);
                range.first = std::min(range.first, index);
                range.last = std::max(range.last, index);
            }
            const u32 distance = range.last - range.first;
            if (distance >= (1u << 20))
                return false;
            // One bit per vertex, only on topology changes. Never retain guest pointers.
            // Recheck the relative index in case the guest rewrote a still-mapped span.
            range.used.resize(distance / 64 + 1);
            for (u32 i = 0; i < mesh.count; ++i) {
                const u32 relative = index_at(i) - range.first;
                if (relative > distance)
                    return false;
                range.used[relative / 64] |= u64{1} << (relative % 64);
            }
            if (!(range.used.front() & 1u) ||
                !(range.used.back() & (u64{1} << (distance % 64))))
                return false;
            cached = std::move(range);
            return true;
        };
        if (!memory.InspectReadableRange(mesh.indices, u64(mesh.count) * mesh.index_size,
                                         read_indices)) {
            return false;
        }

        const auto& range = *topology;
        // The base vertex and descriptor may change even when the index bytes match.
        if (range.last > std::numeric_limits<u32>::max() - mesh.vertex_offset) {
            return false;
        }
        const u64 available = mesh.buffer_size - mesh.instruction_offset;
        const u64 offset = (u64(range.first) + mesh.vertex_offset) * mesh.stride;
        const u64 span = u64(range.last - range.first) * mesh.stride + xyz_size;
        // Match the 16 MiB index limit. A sparse or corrupt mesh must not make an
        // optional weapon box hash gigabytes under the guest memory lock.
        if (span > (16u << 20) || offset > available || span > available - offset ||
            mesh.positions > std::numeric_limits<VAddr>::max() - offset) {
            return false;
        }
        const auto read_positions = [&](std::span<const u8> data) {
            const u64 hash = XXH3_64bits(data.data(), data.size());
            auto& cached = positions[(hash ^ range.hash) % positions.size()];
            if (cached.hash == hash && cached.stride == mesh.stride && cached.size == span &&
                cached.indices == range.hash && cached.index_size == mesh.index_size) {
                bounds = cached.bounds;
                return true;
            }
            HeldBounds next{};
            for (size_t word = 0; word < range.used.size(); ++word) {
                for (u64 bits = range.used[word]; bits; bits &= bits - 1) {
                    const u64 at = (word * 64 + std::countr_zero(bits)) * mesh.stride;
                    float xyz[3];
                    std::memcpy(xyz, data.data() + at, sizeof(xyz));
                    for (int c = 0; c < 3; ++c) {
                        if (!std::isfinite(xyz[c]) || std::abs(xyz[c]) >= 1e5f)
                            return false;
                        next.lo[c] = at ? std::min(next.lo[c], xyz[c]) : xyz[c];
                        next.hi[c] = at ? std::max(next.hi[c], xyz[c]) : xyz[c];
                    }
                }
            }
            cached = {hash, range.hash, mesh.stride, static_cast<u32>(span), mesh.index_size, next};
            bounds = next;
            return true;
        };
        return memory.InspectReadableRange(mesh.positions + offset, span, read_positions);
    }

private:
    // Several meshes can share topology. Cache position spans independently so
    // alternating meshes do not repeatedly evict each other's computed bounds.
    struct IndexRange {
        u64 hash;
        u32 index_size, count, first, last{};
        std::vector<u64> used{};
    };
    struct PositionBounds {
        u64 hash, indices;
        u32 stride, size, index_size;
        HeldBounds bounds;
    };
    std::array<IndexRange, 64> ranges{};
    std::array<PositionBounds, 64> positions{};
};

constexpr u32 MaxHeld = 4; // held models' boxes a frame

// A model the hunter holds (VrCapeSkip: a tilted piece of his at a hand's weapon point), as a box
// in the game world (game units): its mesh's bounds placed by its object transform. `axes`: the
// box's three half-extent vectors (columns, world axes), `center` its centre.
struct HeldBox {
    u64 record{0};
    u32 hand{0}; // 0 left, 1 right
    std::array<float, 3> center{};
    std::array<float, 9> axes{};
};

// With FAST_CPU_FLIP_ON_B, A can be inspecting the next mesh while B retires
// the previous turn session. Only A reads the mesh cache. Keep it alive across
// guest reads without holding the queue lock or retaining any GPU resources.
class HeldModels {
public:
    void Open() {
        std::scoped_lock lock{mutex};
        accepting = true;
    }

    void Close() {
        std::shared_ptr<HeldBoundsCache> old;
        std::vector<HeldBox> discarded;
        std::scoped_lock lock{mutex};
        accepting = false;
        old.swap(cache);
        discarded.swap(boxes);
    }

    std::shared_ptr<HeldBoundsCache> Acquire() {
        std::scoped_lock lock{mutex};
        if (!accepting)
            return {};
        if (!cache)
            cache = std::make_shared<HeldBoundsCache>();
        return cache;
    }

    void Add(const std::shared_ptr<HeldBoundsCache>& source, const HeldBox& box) {
        std::scoped_lock lock{mutex};
        // A late result from before a snap cannot enter the new session.
        if (!source || source != cache)
            return;
        for (auto it = boxes.rbegin(); it != boxes.rend() && it->record == box.record; ++it) {
            if (it->hand == box.hand && it->center == box.center && it->axes == box.axes)
                return;
        }
        if (boxes.size() >= 32)
            boxes.erase(boxes.begin(), boxes.begin() + 8);
        boxes.push_back(box);
    }

    u32 Take(u64 record, std::array<HeldBox, MaxHeld>& out) {
        std::scoped_lock lock{mutex};
        u32 count = 0;
        for (const auto& box : boxes) {
            if (box.record == record && count < MaxHeld)
                out[count++] = box;
        }
        std::erase_if(boxes, [record](const HeldBox& box) { return box.record <= record; });
        return count;
    }

private:
    std::mutex mutex;
    bool accepting{};
    std::shared_ptr<HeldBoundsCache> cache;
    std::vector<HeldBox> boxes;
};

} // namespace Vulkan::VrNativeTurn
