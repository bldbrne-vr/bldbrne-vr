// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

// What the game's copy shader copied where (vk_shader_hle.cpp ExecuteCopyShaderHLE; VR_COPY_SAME=0
// turns it off). Every frame it copies the numbers of some 3,000 objects (240 bytes each) from the
// memory the game writes to the place the card reads them from, moved or not: 62 to 72% of them
// hold the same bytes as the frame before (Central Yharnam, Old Yharnam, the Woods, 2026-12-25).
//
// A copy is left out when its place surely holds its bytes already: the last thing written there
// was a copy of bytes with the same hash. "The last thing": every other write is reported
// (Written), a write of the game's own shows in the pages' tracking epoch, and Clear forgets all
// when buffers were made, dropped or replaced. In doubt a piece is copied, as before.
//
// The rule that keeps it exact and cheap: two valid pieces never overlap. A piece not valid yet
// first ends every valid one it meets; a valid one can then be renewed without a look around.
// No Vulkan in here: tests/test_known_copies.cpp runs it against plain memory.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <boost/container/small_vector.hpp>
#include <tsl/robin_map.h>

namespace VideoCore {

class KnownCopies {
public:
    /// Whether [dst, dst + size) holds bytes of this hash from the last copy. If not, the caller
    /// copies them now, and this takes note of it. `epoch`: the pages' tracking epoch, read before
    /// the copy.
    bool Holds(uint64_t dst, uint32_t size, uint64_t hash, uint64_t epoch) {
        const auto it = index.find(dst);
        if (it != index.end()) {
            Piece& piece = pieces[it->second];
            if (piece.valid && piece.size == size) {
                if (piece.hash == hash && piece.epoch == epoch) {
                    return true;
                }
                piece.hash = hash;
                piece.epoch = epoch;
                return false;
            }
            const uint32_t at = it->second;
            End(dst, size);
            if (piece.size != size) {
                Unlink(at);
                piece.size = size;
                Link(at);
            }
            piece.hash = hash;
            piece.epoch = epoch;
            piece.valid = true;
            return false;
        }
        if (pieces.size() >= MostPieces) {
            Clear();
        }
        End(dst, size);
        const auto at = static_cast<uint32_t>(pieces.size());
        pieces.push_back({dst, hash, epoch, size, true});
        index.emplace(dst, at);
        Link(at);
        low = std::min(low, dst);
        high = std::max(high, dst + size);
        return false;
    }

    /// The copy noted last at `dst` may have taken other bytes than those of its hash.
    void Doubt(uint64_t dst) {
        if (const auto it = index.find(dst); it != index.end()) {
            pieces[it->second].valid = false;
        }
    }

    /// Something else is written into [address, address + size).
    void Written(uint64_t address, uint64_t size) {
        if (size != 0 && address < high && address + size > low) {
            End(address, size);
        }
    }

    void Clear() {
        pieces.clear();
        index.clear();
        pages.clear();
        low = ~uint64_t{0};
        high = 0;
    }

    size_t Size() const {
        return pieces.size();
    }

private:
    static constexpr size_t MostPieces = 64 * 1024;
    static constexpr uint32_t PageShift = 12;

    struct Piece {
        uint64_t dst{}, hash{}, epoch{};
        uint32_t size{};
        bool valid{};
    };

    void EndIn(const boost::container::small_vector<uint32_t, 20>& list, uint64_t from, uint64_t to) {
        for (const uint32_t at : list) {
            Piece& piece = pieces[at];
            piece.valid = piece.valid && !(piece.dst < to && from < piece.dst + piece.size);
        }
    }

    // Every valid piece that meets [address, address + size) ends.
    void End(uint64_t address, uint64_t size) {
        if (size == 0) {
            return;
        }
        const uint64_t to = address + size;
        const uint64_t first = address >> PageShift, last = (to - 1) >> PageShift;
        if (last - first < pages.size()) {
            for (uint64_t page = first; page <= last; ++page) {
                if (const auto it = pages.find(page); it != pages.end()) {
                    EndIn(it->second, address, to);
                }
            }
        } else { // a large range: fewer pages hold pieces than it has
            for (const auto& [page, list] : pages) {
                if (page >= first && page <= last) {
                    EndIn(list, address, to);
                }
            }
        }
    }

    template <typename Each>
    void PagesOf(const Piece& piece, Each&& each) {
        for (uint64_t page = piece.dst >> PageShift;
             page <= (piece.dst + std::max(piece.size, 1u) - 1) >> PageShift; ++page) {
            each(page);
        }
    }
    void Link(uint32_t at) {
        PagesOf(pieces[at], [&](uint64_t page) { pages[page].push_back(at); });
        high = std::max(high, pieces[at].dst + pieces[at].size);
    }
    void Unlink(uint32_t at) {
        PagesOf(pieces[at], [&](uint64_t page) {
            auto& list = pages[page];
            list.erase(std::remove(list.begin(), list.end(), at), list.end());
        });
    }

    std::vector<Piece> pieces;
    // Aligned guest addresses. Feed the high product bits to the power-of-two
    // bucket mask. The map still compares all 64 bits of the address on a hit.
    struct AddressHash {
        std::size_t operator()(uint64_t address) const noexcept {
            return static_cast<std::size_t>((address * 0x9E3779B97F4A7C15ull) >> 32);
        }
    };
    tsl::robin_map<uint64_t, uint32_t, AddressHash> index;
    tsl::robin_map<uint64_t, boost::container::small_vector<uint32_t, 20>> pages;
    uint64_t low = ~uint64_t{0}, high = 0; // all of them lie in here
};

} // namespace VideoCore
