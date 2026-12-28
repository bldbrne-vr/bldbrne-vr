// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

// Whether memory reached through a game structure can be read, asked before it is read: a stale
// or odd pointer that passes Hook::Plausible (in range, aligned) may still point at nothing, and
// reading it would end the game. For reads on a rare path (a cut's pose at its killing blow), never
// per frame: each page not yet seen costs one system query (about a microsecond); the last ones
// found are remembered. One object per read (what it remembers is only as fresh as that read); one
// thread. Never the whole region: Windows walks every page of it to say where it ends, 12 ms for a
// gigabyte of the game's memory (2026-12-27: 1 to 7 ms on the game's thread at every cut).
namespace VR {

class ReadableMemory {
public:
    // Whether all of [p, p + size) can be read now (size 0: yes).
    bool Has(const void* p, std::size_t size) {
        return Span(p, size) == size;
    }
    // How many bytes from `p` can be read now, up to `max`: to the first byte that cannot.
    std::size_t Span(const void* p, std::size_t max);

    struct Region {
        std::uintptr_t lo{0}, hi{0}; // [lo, hi); empty: none
    };
    // What is readable round `at` right now (committed, readable, not a guard page), or none: its
    // page, when that is in memory; else its region.
    // On hosts other than Windows and Linux: all of it (the reads stay as Hook::Plausible allows).
    static Region At(std::uintptr_t at);

private:
    static constexpr std::size_t Known = 16;
    static constexpr int MaxRegions = 40; // one read across more than these: not read (a pose of
                                          // the most bones is 26 pages)
    std::array<Region, Known> known_{};
    std::size_t next_{0};
};

} // namespace VR
