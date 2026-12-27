// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace Launcher {

// Read only the small ranges the launcher verifies. Patch addresses are relative to 0x400000.
// Match Module::Load and Elf::LoadSegment, including SELF's per-segment file offsets.
class GameImage {
public:
    enum class Status { Ready, Unreadable, Incomplete, Unsupported };

    explicit GameImage(const std::filesystem::path& path) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec))
            return;
        file.open(path, std::ios::binary | std::ios::ate);
        const auto end = file.tellg();
        if (end < 0)
            return;
        size = static_cast<std::uint64_t>(end);
        status = Status::Unsupported;
        if (LoadLayout())
            status = Status::Ready;
    }

    Status State() const { return status; }

    bool Read(std::uint32_t address, std::uint8_t* bytes, std::size_t count) {
        if (status != Status::Ready || address < 0x400000 || count > UINT32_MAX)
            return false;
        const auto rva = address - 0x400000;
        // The entire signature must have one unambiguous file-backed mapping.
        const Range* match = nullptr;
        for (const auto& range : ranges) {
            if (range.start >= U64{rva} + count || range.start + range.memory <= rva)
                continue;
            if (match || rva < range.start || !Fits(rva - range.start, count, range.length)) {
                status = Status::Unsupported;
                return false;
            }
            match = &range;
        }
        if (!match) {
            status = Status::Unsupported;
            return false;
        }
        return ReadAt(match->offset + (rva - match->start), bytes, count);
    }

private:
    // The launcher builds on little-endian hosts. Read into aligned objects, never cast file bytes.
    static_assert(std::endian::native == std::endian::little);
    using U64 = std::uint64_t;
    struct SelfHeader {
        std::uint32_t magic;
        std::uint8_t version, mode, endian, attributes, category, program;
        std::uint16_t padding, header_size, meta_size;
        std::uint32_t file_size, reserved;
        std::uint16_t count, unknown;
        std::uint32_t tail;
    };
    struct Block { U64 flags, offset, length, memory; };
    struct ElfHeader {
        std::array<std::uint8_t, 16> ident;
        std::uint16_t type, machine;
        std::uint32_t version;
        U64 entry, programs, sections;
        std::uint32_t flags;
        std::uint16_t header_size, program_size, count, section_size, section_count, names;
    };
    struct Program {
        std::uint32_t type, flags;
        U64 offset, start, physical, length, memory, alignment;
    };
    static_assert(sizeof(SelfHeader) == 32 && sizeof(Block) == 32 &&
                  sizeof(ElfHeader) == 64 && sizeof(Program) == 56);
    struct Range { U64 start, offset, length, memory; };
    std::ifstream file;
    U64 size{};
    Status status{Status::Unreadable};
    std::vector<Range> ranges;

    static bool Fits(U64 offset, U64 length, U64 limit) {
        return offset <= limit && length <= limit - offset;
    }

    bool ReadAt(U64 offset, void* bytes, std::size_t length) {
        if (!Fits(offset, length, size)) {
            status = Status::Incomplete;
            return false;
        }
        file.seekg(static_cast<std::streamoff>(offset));
        if (!file.read(static_cast<char*>(bytes), static_cast<std::streamsize>(length))) {
            status = file.eof() && !file.bad() ? Status::Incomplete : Status::Unreadable;
            return false;
        }
        return true;
    }

    bool LoadLayout() {
        // Bound both the header reads and the work to match SELF blocks to program headers.
        constexpr std::size_t max_headers = 256;
        SelfHeader self{};
        if (!ReadAt(0, &self, sizeof(self)))
            return false;
        U64 base = 0;
        std::vector<Block> blocks;
        if (self.magic == 0x1d3d154f) {
            if (self.version != 0 || self.mode != 1 || self.endian != 1 ||
                self.attributes != 0x12 || self.category != 1 || self.program != 1 ||
                self.count == 0 || self.count > max_headers)
                return false;
            blocks.resize(self.count);
            if (!ReadAt(sizeof(self), blocks.data(), blocks.size() * sizeof(Block)))
                return false;
            base = sizeof(self) + blocks.size() * sizeof(Block);
        }
        ElfHeader elf{};
        if (!ReadAt(base, &elf, sizeof(elf)))
            return false;
        constexpr std::uint8_t ident[]{0x7f, 'E', 'L', 'F', 2, 1, 1, 9, 0};
        if (!std::equal(std::begin(ident), std::end(ident), elf.ident.begin()) ||
            (elf.type != 0xfe10 && elf.type != 0xfe00 && elf.type != 0xfe18) ||
            elf.machine != 62 || elf.version != 1 || elf.program_size != sizeof(Program) ||
            (elf.section_size != 0 && elf.section_size != 64) ||
            elf.count == 0 || elf.count > max_headers || elf.programs < sizeof(elf) ||
            elf.programs > size - base)
            return false;
        std::vector<Program> programs(elf.count);
        if (!ReadAt(base + elf.programs, programs.data(), programs.size() * sizeof(Program)))
            return false;
        for (const auto& block : blocks) {
            if ((block.flags & 0x800) && ((block.flags >> 20) & 0xfff) >= programs.size())
                return false;
        }
        for (const auto& p : programs) {
            if (p.type != 1 && p.type != 0x61000010) // PT_LOAD or PT_SCE_RELRO
                continue;
            if (!p.memory && !p.length)
                continue;
            if (p.length > p.memory || !Fits(p.start, p.memory, UINT64_MAX) ||
                !Fits(p.offset, p.length, UINT64_MAX))
                return false;
            if (!p.length) {
                ranges.push_back({p.start, 0, 0, p.memory});
                continue;
            }
            U64 offset = p.offset;
            if (!blocks.empty()) {
                // The runtime uses the first blocked segment covering the program's start.
                bool found = false;
                for (const auto& block : blocks) {
                    if (!(block.flags & 0x800))
                        continue;
                    const auto& owner = programs[(block.flags >> 20) & 0xfff];
                    if (p.offset < owner.offset || p.offset - owner.offset >= owner.length)
                        continue;
                    const U64 delta = p.offset - owner.offset;
                    if (!Fits(delta, p.length, block.length) || !Fits(block.offset, delta, size))
                        return false;
                    offset = block.offset + delta;
                    found = true;
                    break;
                }
                if (!found)
                    return false;
            }
            if (!Fits(offset, p.length, size)) {
                status = Status::Incomplete;
                return false;
            }
            ranges.push_back({p.start, offset, p.length, p.memory});
        }
        return !ranges.empty();
    }
};

} // namespace Launcher
