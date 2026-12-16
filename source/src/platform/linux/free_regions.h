// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <sys/mman.h>

namespace Linux {
struct HostRegion {
    std::uintptr_t begin{}, end{};
};

// The parts of [begin, end) this process has nothing mapped in, as Windows' address space looks for
// them (MEM_FREE): whole 64 KB units, and only areas over 16 MB, so the guest's memory is not cut
// into crumbs. A graphics driver loaded earlier keeps code and reserved addresses down there.
// Empty when the maps cannot be read.
inline std::vector<HostRegion> FreeHostRegions(std::uintptr_t begin, std::uintptr_t end) {
    constexpr std::uintptr_t Unit = 0x10000, Smallest = 0x1000000;
    std::FILE* const maps = std::fopen("/proc/self/maps", "re");
    if (maps == nullptr) {
        return {};
    }
    std::vector<HostRegion> free;
    std::uintptr_t next = begin;
    const auto add = [&](std::uintptr_t until) {
        const std::uintptr_t from = (next + Unit - 1) & ~(Unit - 1), to = until & ~(Unit - 1);
        if (to > from && to - from > Smallest) {
            free.push_back({from, to});
        }
    };
    char* line = nullptr;
    std::size_t capacity = 0;
    while (next < end && getline(&line, &capacity, maps) >= 0) { // sorted by address
        unsigned long long low{}, high{};
        if (std::sscanf(line, "%llx-%llx", &low, &high) != 2 || high <= next) {
            continue;
        }
        if (low >= end) {
            break;
        }
        if (low > next) {
            add(low);
        }
        next = high;
    }
    if (next < end) {
        add(end);
    }
    std::free(line);
    std::fclose(maps);
    return free;
}

// Reserves what is free of [begin, end) for the guest's memory and returns it; empty when nothing
// is free or a reservation fails (errno). Never MAP_FIXED: over the whole range it destroyed the
// NVIDIA driver's code and the addresses DLSS had it reserve (PrepareDriverAddressSpace), a crash
// at the driver's next call.
inline std::vector<HostRegion> ReserveGuestMemory(std::uintptr_t begin, std::uintptr_t end) {
    const auto regions = FreeHostRegions(begin, end);
    for (const HostRegion& region : regions) {
        void* const at = reinterpret_cast<void*>(region.begin);
        const std::size_t size = region.end - region.begin;
        if (mmap(at, size, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0) != at) {
            return {};
        }
        madvise(at, size, MADV_HUGEPAGE);
    }
    return regions;
}
} // namespace Linux
