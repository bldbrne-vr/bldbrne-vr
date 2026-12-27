// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

// Where a mesh was bound last (BufferCache::BindVertexBuffers; VR_MESH_BINDS=0 turns it off).
// Two of three draws in a street are walls, floors and things that never change, and each asked
// again for every one of its vertex buffers: which cached buffer holds it, is that still there, did
// the game or the card write any of it. A mesh is taken from here when its buffers are byte for
// byte the ones of last time, no cached buffer was made or dropped since (BufferCache::
// CopyMemoEpoch), and no page of its memory changed its state (BufferCache::TrackingEpoch: a write
// of the game's faults first, one of the card's is noted). In doubt everything is asked, as before.
//
// Only meshes that lay in cached buffers with nothing to upload and nothing the card wrote are kept.
// The recording thread only.

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <span>

#include "common/logging/log.h"
#include "common/types.h"
#include "video_core/amdgpu/resource.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace VideoCore {

class MeshBinds {
public:
    static constexpr u32 MostBuffers = 8;
    static constexpr u32 MostRanges = 2;

    struct Range {
        VAddr address;
        u32 size;
        u32 buffer; // BufferId::index
        u64 track;
    };

    struct Entry {
        u32 count{}; // 0: empty
        u32 range_count{};
        u64 epoch{};
        std::array<Range, MostRanges> ranges;
        std::array<AmdGpu::Buffer, MostBuffers> guest;
        std::array<vk::Buffer, MostBuffers> buffers;
        std::array<vk::DeviceSize, MostBuffers> offsets;
        // While a mesh is bound the long way:
        bool changes{}; // it may not be kept
        bool verify{};  // VR_MESH_BINDS=v: the entry would have been taken

        [[nodiscard]] bool Is(std::span<const AmdGpu::Buffer> mesh) const {
            return count != 0 && count == mesh.size() &&
                   std::memcmp(guest.data(), mesh.data(), mesh.size_bytes()) == 0;
        }
        [[nodiscard]] std::span<const Range> Ranges() const {
            return {ranges.data(), range_count};
        }
        template <class Buffers, class Offsets>
        void Take(std::span<const AmdGpu::Buffer> mesh, const Buffers& to, const Offsets& at,
                  u64 before) {
            count = static_cast<u32>(mesh.size());
            epoch = before;
            std::ranges::copy(mesh, guest.begin());
            std::ranges::copy(to, buffers.begin());
            std::ranges::copy(at, offsets.begin());
        }
    };

    /// The only place this mesh is ever kept at.
    Entry& At(std::span<const AmdGpu::Buffer> mesh) {
        return (*entries)[Hash(mesh) % Entries];
    }

    void Checked(bool equal) {
        ++checked;
        if (!equal && ++mismatches <= 64) {
            LOG_ERROR(Render_Vulkan, "VR_MESH_BINDS=v: a mesh would have been bound elsewhere, #{}",
                      mismatches);
        }
    }

    void Report() {
        if constexpr (Common::Log::Enabled) {
            if (((hits + misses) & 0xFFFFF) == 0xFFFFF) {
                LOG_INFO(Render_Vulkan, "Mesh binds: {} taken, {} the long way; checked {}, wrong {}",
                         hits, misses, checked, mismatches);
            }
        }
    }

    u64 hits{}, misses{}, checked{}, mismatches{};

private:
    static u64 Hash(std::span<const AmdGpu::Buffer> mesh); // buffer_cache.cpp

    static constexpr size_t Entries = 4096;
    std::unique_ptr<std::array<Entry, Entries>> entries =
        std::make_unique<std::array<Entry, Entries>>();
};

} // namespace VideoCore
