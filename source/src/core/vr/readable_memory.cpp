// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include "core/vr/readable_memory.h"

#include "core/vr/linux_game_memory.h"
#ifdef _WIN32
#include <windows.h>
// (after windows.h)
#include <psapi.h>
#endif

namespace VR {

ReadableMemory::Region ReadableMemory::At(std::uintptr_t at) {
    if (at == 0) {
        return {};
    }
#ifdef _WIN32
    constexpr DWORD Readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                               PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    constexpr std::uintptr_t PageBytes = 4096;
    // The page alone, when it is in memory (a living enemy's pose is): what is not (never touched,
    // paged out, no access, a guard) says so, and is asked for as a region.
    PSAPI_WORKING_SET_EX_INFORMATION page{};
    page.VirtualAddress = reinterpret_cast<PVOID>(at & ~(PageBytes - 1));
    if (K32QueryWorkingSetEx(GetCurrentProcess(), &page, sizeof(page)) != 0 &&
        page.VirtualAttributes.Valid != 0) {
        const DWORD protect = static_cast<DWORD>(page.VirtualAttributes.Win32Protection);
        if ((protect & Readable) != 0 && (protect & PAGE_GUARD) == 0) {
            const auto lo = reinterpret_cast<std::uintptr_t>(page.VirtualAddress);
            return {lo, lo + PageBytes};
        }
    }
    MEMORY_BASIC_INFORMATION m{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(at), &m, sizeof(m)) != sizeof(m) ||
        m.State != MEM_COMMIT) {
        return {};
    }
    if ((m.Protect & Readable) == 0 || (m.Protect & PAGE_GUARD) != 0) {
        return {};
    }
    const auto lo = reinterpret_cast<std::uintptr_t>(m.BaseAddress);
    return {lo, lo + m.RegionSize};
#elif defined(__linux__)
    const auto region = LinuxGameMemory::At(at);
    return region.read ? Region{region.begin, region.end} : Region{};
#else
    return {at, ~std::uintptr_t{0}};
#endif
}

std::size_t ReadableMemory::Span(const void* p, std::size_t max) {
    const auto start = reinterpret_cast<std::uintptr_t>(p);
    if (start == 0) {
        return 0;
    }
    constexpr std::uintptr_t Top = ~std::uintptr_t{0}; // (no max(): windows.h's macro)
    const std::uintptr_t end = max > Top - start ? Top : start + max;
    std::uintptr_t at = start;
    for (int i = 0; i < MaxRegions && at < end; ++i) {
        Region r{};
        for (const Region& k : known_) {
            if (k.lo <= at && at < k.hi) {
                r = k;
                break;
            }
        }
        if (r.hi == 0) {
            r = At(at);
            if (!(r.lo <= at && at < r.hi)) {
                break; // (this byte cannot be read)
            }
            known_[next_++ % Known] = r;
        }
        at = r.hi < end ? r.hi : end;
    }
    return static_cast<std::size_t>(at - start);
}

} // namespace VR
