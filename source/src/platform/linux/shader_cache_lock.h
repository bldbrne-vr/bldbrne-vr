// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
// The Linux half of common/shader_cache_lock.h.
#pragma once
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <thread>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
namespace Common {
// As on Windows: the kernel lets go of it when its owner ends, however that happens, and a program
// the owner starts does not inherit it.
class ShaderCacheLock {
    int handle = -1;
    int error = 0;
public:
    ShaderCacheLock() = default;
    ShaderCacheLock(const ShaderCacheLock&) = delete;
    ShaderCacheLock& operator=(const ShaderCacheLock&) = delete;
    ~ShaderCacheLock() { Release(); }
    void Release() noexcept {
        if (handle >= 0) close(handle);
        handle = -1;
    }
    int LastError() const noexcept { return error; }
    bool Acquire(const std::filesystem::path& directory,
                 std::chrono::milliseconds wait = std::chrono::milliseconds{0}) {
        Release();
        error = 0;
        const auto deadline = std::chrono::steady_clock::now() + wait;
        const auto path = directory / ".bbvr-cache.lock";
        const int file = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (file < 0) {
            error = errno;
            return false;
        }
        while (flock(file, LOCK_EX | LOCK_NB) != 0) {
            error = errno;
            if (error == ENOLCK || error == EOPNOTSUPP) break; // this file system has no locks
            const auto now = std::chrono::steady_clock::now();
            // Only a live owner can recover shortly.
            if ((error != EWOULDBLOCK && error != EINTR) || now >= deadline) {
                close(file);
                return false;
            }
            std::this_thread::sleep_until((std::min)(deadline, now + std::chrono::milliseconds{50}));
        }
        error = 0;
        handle = file;
        return true;
    }
};
}
