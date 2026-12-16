// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
// The shader cache's lock (common/shader_cache_lock.h) between processes.
#include <csignal>
#include <cstdlib>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include "check.h"
#include "common/shader_cache_lock.h"
using namespace std::chrono_literals;
int main() {
    char name[] = "/tmp/bbvr-lock-XXXXXX";
    const std::filesystem::path folder = mkdtemp(name);
    int ready[2];
    CHECK(pipe(ready) == 0);
    const pid_t holder = fork();
    if (holder == 0) {
        Common::ShaderCacheLock lock;
        const char ok = lock.Acquire(folder) ? 'y' : 'n';
        if (write(ready[1], &ok, 1) != 1) _exit(1);
        pause();
    }
    char held = 0;
    CHECK(read(ready[0], &held, 1) == 1 && held == 'y');
    Common::ShaderCacheLock lock;
    CHECK(!lock.Acquire(folder));
    CHECK(lock.LastError() != 0);
    kill(holder, SIGKILL);
    CHECK(lock.Acquire(folder, 3s));
    CHECK(lock.LastError() == 0);
    waitpid(holder, nullptr, 0);
    // A program this one starts must not keep the lock.
    const pid_t child = fork();
    if (child == 0) {
        execlp("sleep", "sleep", "5", nullptr);
        _exit(1);
    }
    usleep(200'000);
    lock.Release();
    Common::ShaderCacheLock again;
    CHECK(again.Acquire(folder));
    kill(child, SIGKILL);
    waitpid(child, nullptr, 0);
    const auto began = std::chrono::steady_clock::now();
    Common::ShaderCacheLock missing;
    CHECK(!missing.Acquire(folder / "missing", 3s));
    CHECK(std::chrono::steady_clock::now() - began < 1s);
    again.Release();
    std::filesystem::remove_all(folder);
    return Finish("cache lock");
}
