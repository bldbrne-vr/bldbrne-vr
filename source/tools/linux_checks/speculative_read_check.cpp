// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
// Guarded reads (video_core/native_stereo/speculative_read.h): a bad read fails, all else is a fault.
#include <atomic>
#include <csignal>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include "check.h"
#include "video_core/native_stereo/speculative_read.h"
namespace {
void Handler(int sig, siginfo_t*, void* context) {
    ScratchDraw::RecoverSpeculativeRead(sig, context);
    _exit(42);
}
volatile int g_seven = 7;
volatile int* volatile g_null = nullptr;
int* g_readonly = nullptr;
struct Read {
    volatile int* from;
    int value;
};
bool Try(volatile int* from, int* value = nullptr) {
    Read r{from, 0};
    const bool ok = ScratchDraw::TrySpeculativeRead(
        [](void* p) {
            auto& read = *static_cast<Read*>(p);
            read.value = *read.from;
        },
        &r);
    if (value) *value = r.value;
    return ok;
}
template <class F>
int ChildExit(F body) {
    const pid_t pid = fork();
    if (pid == 0) {
        body();
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1000 + WTERMSIG(status);
}
} // namespace
int main() {
    stack_t alternate{};
    static char stack[65536];
    alternate.ss_sp = stack;
    alternate.ss_size = sizeof(stack);
    sigaltstack(&alternate, nullptr);
    struct sigaction action{};
    action.sa_sigaction = Handler;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK; // as core/signals.cpp
    sigaction(SIGSEGV, &action, nullptr);
    sigaction(SIGBUS, &action, nullptr);
    g_readonly = static_cast<int*>(mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));

    int value = 0;
    CHECK(Try(&g_seven, &value) && value == 7);
    CHECK(!Try(g_null));
    int wrong = 0;
    for (int i = 0; i < 100000; ++i) wrong += Try(g_null);
    CHECK(wrong == 0);
    CHECK(Try(&g_seven));
    bool inner = true;
    CHECK(ScratchDraw::TrySpeculativeRead(
        [](void* p) {
            *static_cast<bool*>(p) = Try(g_null);
            (void)*&g_seven;
        },
        &inner));
    CHECK(!inner);
    // After a nested guard the outer one still holds.
    CHECK(!ScratchDraw::TrySpeculativeRead(
        [](void*) {
            Try(&g_seven);
            (void)*g_null;
        },
        nullptr));
    CHECK(ChildExit([] {
              ScratchDraw::TrySpeculativeRead([](void*) { *const_cast<volatile int*>(g_readonly) = 1; },
                                              nullptr);
          }) == 42);
    CHECK(ChildExit([] { (void)*g_null; }) == 42);
    CHECK(ChildExit([] {
              ScratchDraw::TrySpeculativeRead(
                  [](void*) { reinterpret_cast<void (*)()>(g_readonly)(); }, nullptr);
          }) == 42);
    std::atomic<int> bad{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t)
        threads.emplace_back([&] {
            for (int i = 0; i < 20000; ++i)
                if (!Try(&g_seven) || Try(g_null)) ++bad;
        });
    for (auto& thread : threads) thread.join();
    CHECK(bad == 0);
    return Finish("speculative read");
}
