// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
// The fault-safe reads the game hooks use (core/vr/linux_game_memory.h).
#include <cstring>
#include <sys/mman.h>
#include "check.h"
#include "core/vr/linux_game_memory.h"
using namespace VR::LinuxGameMemory;
int main() {
    constexpr std::size_t Page = 4096;
    auto* base = static_cast<char*>(mmap(nullptr, 4 * Page, PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    std::strcpy(base, "hunter");
    const auto rw = reinterpret_cast<std::uintptr_t>(base), ro = rw + Page, gone = rw + 2 * Page;
    mprotect(base + Page, Page, PROT_READ);
    munmap(base + 2 * Page, Page);
    char out[64]{};
    CHECK(Copy(rw, out, 64) && std::strcmp(out, "hunter") == 0);
    CHECK(Copy(ro - 4, out, 8));
    CHECK(!Copy(gone, out, 8));
    CHECK(!Copy(gone - 4, out, 8));
    CHECK(!Copy(8, out, 8));
    CHECK(Writable(rw, Page));
    CHECK(!Writable(ro, 8));
    CHECK(!Writable(ro - 4, 8));
    CHECK(!Writable(gone, 8));
    CHECK(At(ro).read && !At(ro).write);
    CHECK(!At(gone).read);
    return Finish("game memory");
}
