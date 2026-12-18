// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
// The guest's memory must go round what is already mapped (platform/linux/free_regions.h): here two
// areas like those of NVIDIA's driver with DLSS prepared.
#include <cstring>
#include <sys/mman.h>
#include "check.h"
#include "platform/linux/free_regions.h"
namespace {
void* MapAt(std::uintptr_t at, std::size_t size, int prot) {
    return mmap(reinterpret_cast<void*>(at), size, prot,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
}
} // namespace
int main() {
    constexpr std::uintptr_t Begin = 0x400000, End = 0x550000000000;
    auto free = Linux::FreeHostRegions(Begin, End);
    CHECK(free.size() == 1 && free[0].begin == Begin && free[0].end == End);
    auto* const code = static_cast<char*>(MapAt(0x40000000, 0xde000, PROT_READ | PROT_WRITE));
    CHECK(code == reinterpret_cast<char*>(0x40000000));
    if (g_failed) return Finish("free regions");
    std::strcpy(code, "driver");
    CHECK(MapAt(0x200000000, 0x100200000, PROT_NONE) != MAP_FAILED);
    CHECK(MapAt(0x300a00000, 0x1000, PROT_NONE) != MAP_FAILED); // leaves a crumb of 8 MB before it
    free = Linux::FreeHostRegions(Begin, End);
    CHECK(free.size() == 3);
    if (g_failed) return Finish("free regions");
    CHECK(free[0].begin == Begin && free[0].end == 0x40000000);
    CHECK(free[1].begin == 0x400e0000 && free[1].end == 0x200000000);
    CHECK(free[2].begin == 0x300a10000 && free[2].end == End);
    CHECK(Linux::ReserveGuestMemory(Begin, End, End).size() == 3);
    if (g_failed) return Finish("free regions");
    *reinterpret_cast<char*>(Begin) = 1; // usable
    CHECK(std::strcmp(code, "driver") == 0);
    CHECK(Linux::FreeHostRegions(Begin, End).empty());
    return Finish("free regions");
}
