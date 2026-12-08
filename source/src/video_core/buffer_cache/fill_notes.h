// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace VideoCore {

// Fill notes: ranges of guest memory whose GPU-side contents are one repeated 32-bit word, kept
// as a note in place of a buffer.
//
// When an area loads, the game fills the memory of each new render target with one word (zeros)
// through a compute shader, before any image exists there. Recorded as a fill of a buffer, each
// fill made a buffer as large as the target (75 MiB for a 3000x3200 RGBA16F eye pair's layer)
// that nothing used again once the image was made: the buffer cache never frees a buffer the GPU
// wrote. Twelve of them held 700 MiB at that size (2026-12-07).
//
// A note stands for exactly the bytes that buffer would hold. The image made there is cleared to
// the word; anything that asks for the range as a buffer makes the buffer then and fills it
// (BufferCache::MaterializeFill), with CPU writes since the note landing over it as they would
// have over the recorded fill.
//
// This class only keeps the notes (header-only: tests/test_fill_notes.cpp).
class FillNotes {
public:
    static constexpr std::size_t Capacity = 32;

    struct Note {
        std::uint64_t lo{}, hi{};
        std::uint32_t word{};
        bool valid{};
    };

    enum class Added {
        Noted,    // a new note
        Replaced, // a note of exactly this range took the new word
        Overlap,  // other notes overlap it: nothing changed (the caller records those first)
        Full,     // no room: nothing changed
    };

    [[nodiscard]] std::uint32_t Count() const noexcept {
        return count;
    }

    [[nodiscard]] bool Intersects(std::uint64_t addr, std::uint64_t size) const noexcept {
        if (count == 0 || size == 0) {
            return false;
        }
        const std::uint64_t end = End(addr, size);
        // (All the notes' span first: a lookup elsewhere, the usual one, ends here.)
        if (end <= span_lo || span_hi <= addr) {
            return false;
        }
        for (const Note& note : notes) {
            if (note.valid && note.lo < end && addr < note.hi) {
                return true;
            }
        }
        return false;
    }

    // The word of the note that holds every byte of [addr, addr + size).
    [[nodiscard]] std::optional<std::uint32_t> Covering(std::uint64_t addr,
                                                        std::uint64_t size) const noexcept {
        if (count == 0 || size == 0) {
            return std::nullopt;
        }
        const std::uint64_t end = End(addr, size);
        for (const Note& note : notes) {
            if (note.valid && note.lo <= addr && end <= note.hi) {
                return note.word;
            }
        }
        return std::nullopt;
    }

    Added Add(std::uint64_t addr, std::uint64_t size, std::uint32_t word) noexcept {
        if (size == 0) {
            return Added::Full;
        }
        const std::uint64_t end = End(addr, size);
        Note* free_slot = nullptr;
        Note* same = nullptr;
        for (Note& note : notes) {
            if (!note.valid) {
                free_slot = free_slot ? free_slot : &note;
            } else if (note.lo == addr && note.hi == end) {
                same = &note;
            } else if (note.lo < end && addr < note.hi) {
                return Added::Overlap;
            }
        }
        if (same) {
            same->word = word;
            return Added::Replaced;
        }
        if (!free_slot) {
            return Added::Full;
        }
        *free_slot = Note{.lo = addr, .hi = end, .word = word, .valid = true};
        ++count;
        Span();
        return Added::Noted;
    }

    // Takes one note that overlaps [addr, addr + size) off the list.
    std::optional<Note> TakeOverlapping(std::uint64_t addr, std::uint64_t size) noexcept {
        if (count == 0 || size == 0) {
            return std::nullopt;
        }
        const std::uint64_t end = End(addr, size);
        for (Note& note : notes) {
            if (note.valid && note.lo < end && addr < note.hi) {
                const Note taken = note;
                note.valid = false;
                --count;
                Span();
                return taken;
            }
        }
        return std::nullopt;
    }

    // Drops the notes wholly inside [addr, addr + size) (memory handed out again: its GPU bytes
    // are dead). Returns how many.
    std::uint32_t DropInside(std::uint64_t addr, std::uint64_t size) noexcept {
        if (count == 0 || size == 0) {
            return 0;
        }
        const std::uint64_t end = End(addr, size);
        std::uint32_t dropped = 0;
        for (Note& note : notes) {
            if (note.valid && addr <= note.lo && note.hi <= end) {
                note.valid = false;
                --count;
                ++dropped;
            }
        }
        if (dropped != 0) {
            Span();
        }
        return dropped;
    }

    [[nodiscard]] std::uint64_t Bytes() const noexcept {
        std::uint64_t bytes = 0;
        for (const Note& note : notes) {
            if (note.valid) {
                bytes += note.hi - note.lo;
            }
        }
        return bytes;
    }

private:
    static constexpr std::uint64_t End(std::uint64_t addr, std::uint64_t size) noexcept {
        return size > ~std::uint64_t{0} - addr ? ~std::uint64_t{0} : addr + size;
    }

    // The span of all the notes (lo >= hi: none), kept as they come and go.
    void Span() noexcept {
        span_lo = ~std::uint64_t{0};
        span_hi = 0;
        for (const Note& note : notes) {
            if (note.valid) {
                span_lo = note.lo < span_lo ? note.lo : span_lo;
                span_hi = note.hi > span_hi ? note.hi : span_hi;
            }
        }
    }

    std::array<Note, Capacity> notes{};
    std::uint32_t count{};
    std::uint64_t span_lo{~std::uint64_t{0}}, span_hi{0};
};

} // namespace VideoCore
