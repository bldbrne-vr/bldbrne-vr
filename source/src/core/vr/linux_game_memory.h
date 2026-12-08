// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#ifdef __linux__
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/uio.h>
#include <unistd.h>

namespace VR::LinuxGameMemory {
// Read only our own process. Linux returns a short count or EFAULT for an unmapped guest page.
inline bool Copy(std::uintptr_t at, void* out, std::size_t size) {
    struct iovec local{out, size}, remote{reinterpret_cast<void*>(at), size};
    const auto n = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    return n >= 0 && static_cast<std::size_t>(n) == size;
}
struct Mapping {
    std::uintptr_t begin{}, end{};
    bool read{}, write{};
};
inline Mapping At(std::uintptr_t address) {
#ifdef PROCMAP_QUERY
    struct Maps {
        int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
        ~Maps() { if (fd >= 0) close(fd); }
    };
    static const Maps maps;
    if (maps.fd >= 0) {
        struct procmap_query query{};
        query.size = sizeof(query);
        query.query_addr = address;
        if (ioctl(maps.fd, PROCMAP_QUERY, &query) == 0)
            return {query.vma_start, query.vma_end, bool(query.vma_flags & PROCMAP_QUERY_VMA_READABLE),
                    bool(query.vma_flags & PROCMAP_QUERY_VMA_WRITABLE)};
        if (errno != ENOTTY && errno != EINVAL) return {};
    }
#endif
    // Older kernels expose the same boundaries as text. Never cache a range across game actions.
    FILE* file = std::fopen("/proc/self/maps", "r");
    if (!file) return {};
    char* line = nullptr;
    size_t capacity = 0;
    Mapping result{};
    while (getline(&line, &capacity, file) >= 0) {
        unsigned long lo{}, hi{};
        char permissions[5]{};
        if (std::sscanf(line, "%lx-%lx %4s", &lo, &hi, permissions) != 3) continue;
        if (lo > address) break;
        if (address < hi) {
            result = {lo, hi, permissions[0] == 'r', permissions[1] == 'w'};
            break;
        }
    }
    std::free(line);
    std::fclose(file);
    return result;
}
inline bool Writable(std::uintptr_t address, std::size_t size) {
    if (!size || !address || size > UINTPTR_MAX - address) return false;
    const auto end = address + size;
    while (address < end) {
        const auto region = At(address);
        if (!region.write || region.end <= address) return false;
        address = region.end;
    }
    return true;
}
} // namespace VR::LinuxGameMemory
#endif
