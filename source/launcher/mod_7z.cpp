// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#include "mod_7z.h"
#include <cstddef>
#include <cstdlib>
#include <stdexcept>
#include <utility>
#include <7zFile.h>
#include <7z.h>
#include <7zCrc.h>

namespace Launcher::Mods {
namespace {
constexpr size_t MetadataBudget = 64u << 20;
constexpr size_t MaxBlock = 512u << 20;

// Bound the whole decoder, including allocations made before the SDK exposes
// the file count or unpacked sizes. Each archive owns its own budget.
struct Budget {
    struct alignas(std::max_align_t) Header { size_t bytes; };
    ISzAlloc api{Allocate, Free};
    mutable size_t used{};
    size_t limit = MetadataBudget;
    static void* Allocate(ISzAllocPtr api, size_t bytes) {
        const auto& self = *reinterpret_cast<const Budget*>(api);
        if (!bytes || self.limit - self.used < sizeof(Header) ||
            bytes > self.limit - self.used - sizeof(Header)) return nullptr;
        auto* h = static_cast<Header*>(std::malloc(sizeof(Header) + bytes));
        if (!h) return nullptr;
        h->bytes = sizeof(Header) + bytes;
        self.used += h->bytes;
        return h + 1;
    }
    static void Free(ISzAllocPtr api, void* p) {
        if (!p) return;
        auto* h = static_cast<Header*>(p) - 1;
        reinterpret_cast<const Budget*>(api)->used -= h->bytes;
        std::free(h);
    }
};
} // namespace

struct SevenZip::State {
    Budget budget;
    CFileInStream input{};
    CLookToRead2 stream{};
    CSzArEx db{};
    Byte buffer[64 * 1024];
    Byte* block{};
    size_t capacity{};
    UInt32 cached = UINT32_MAX;
    State() {
        File_Construct(&input.file);
        SzArEx_Init(&db);
    }
    ~State() {
        ISzAlloc_Free(&budget.api, block);
        SzArEx_Free(&db, &budget.api);
        File_Close(&input.file);
    }
};

SevenZip::SevenZip(const std::filesystem::path& path) : state(std::make_unique<State>()) {
    static const bool initialized = [] { CrcGenerateTable(); return true; }();
    (void)initialized;
    auto& s = *state;
#ifdef _WIN32
    const auto error = InFile_OpenW(&s.input.file, path.c_str());
#else
    const auto error = InFile_Open(&s.input.file, path.c_str());
#endif
    if (error) throw std::runtime_error("Cannot open the 7z file.");
    FileInStream_CreateVTable(&s.input);
    LookToRead2_CreateVTable(&s.stream, 0);
    s.stream.realStream = &s.input.vt;
    s.stream.buf = s.buffer;
    s.stream.bufSize = sizeof(s.buffer);
    LookToRead2_INIT(&s.stream);
    if (SzArEx_Open(&s.db, &s.stream.vt, &s.budget.api, &s.budget.api) != SZ_OK)
        throw std::runtime_error("Cannot read the 7z directory. Use a complete, unencrypted archive.");
}
SevenZip::~SevenZip() = default;
unsigned SevenZip::Count() const { return state->db.NumFiles; }

ArchiveMember SevenZip::Member(unsigned index) const {
    const auto& db = state->db;
    UInt16 chars[240];
    const auto len = SzArEx_GetFileNameUtf16(&db, index, nullptr);
    if (len <= 1 || len > 240) throw std::runtime_error("Invalid 7z entry name.");
    SzArEx_GetFileNameUtf16(&db, index, chars);
    std::string name;
    name.reserve(len - 1);
    for (size_t i = 0; i + 1 < len; ++i) {
        if (chars[i] >= 127 || !chars[i]) throw std::runtime_error("Unsupported 7z path.");
        name.push_back(static_cast<char>(chars[i]));
    }
    const auto size = SzArEx_GetFileSize(&db, index);
    const bool crc = SzBitWithVals_Check(&db.CRCs, index);
    const unsigned attrs = SzBitWithVals_Check(&db.Attribs, index) ? db.Attribs.Vals[index] : 0;
    return {std::move(name), size, crc ? db.CRCs.Vals[index] : 0, attrs,
            SzArEx_IsDir(&db, index), crc || size == 0};
}

bool SevenZip::Extract(unsigned index, FILE* output) {
    auto& s = *state;
    // A solid block can hold many files. Walk in archive order and reuse the
    // SDK cache across members, keeping just one decoded block at a time.
    const auto folder = s.db.FileToFolder[index];
    if (folder != UINT32_MAX && SzAr_GetFolderUnpackSize(&s.db.db, folder) > MaxBlock)
        throw std::runtime_error("7z block exceeds 512 MiB. Repack as a ZIP or use smaller solid blocks.");
    s.budget.limit = MaxBlock + MetadataBudget;
    size_t offset{}, size{};
    const auto result = SzArEx_Extract(&s.db, &s.stream.vt, index, &s.cached, &s.block,
                                       &s.capacity, &offset, &size, &s.budget.api, &s.budget.api);
    if (result == SZ_ERROR_UNSUPPORTED)
        throw std::runtime_error("Unsupported 7z compression or encryption. Repack as ZIP or unencrypted LZMA2.");
    if (result == SZ_ERROR_MEM)
        throw std::runtime_error("Insufficient 7z decoder memory. Repack as ZIP or use smaller solid blocks.");
    if (result != SZ_OK || size != SzArEx_GetFileSize(&s.db, index) ||
        offset > s.capacity || size > s.capacity - offset) return false;
    return !size || (s.block && std::fwrite(s.block + offset, 1, size, output) == size);
}
} // namespace Launcher::Mods
