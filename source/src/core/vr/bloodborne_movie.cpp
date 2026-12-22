// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/vr/bloodborne_movie.h"

#include <atomic>
#include <cstring>
#include <span>
#include <thread>
#include "common/thread.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/memory.h"
#include "core/vr/exit_sequence.h"
#include "core/vr/hook_util.h"
#include "core/vr/near_code.h"

namespace VR::Bloodborne::Movie {
namespace {
// Only whole, position-independent instructions. Draw ends after aligning
// rsp, close after saving the player in rbx. Replay them before resuming.
constexpr u8 DrawEntry[]{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
                         0x41, 0x54, 0x53, 0x48, 0x81, 0xe4, 0xe0, 0xff, 0xff, 0xff};
constexpr u8 CloseEntry[]{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41,
                          0x56, 0x53, 0x50, 0x48, 0x89, 0xfb};

void PS4_SYSV_ABI BeforeMovie(VAddr manager_slot, Operation op, VAddr context) {
    const auto caller = reinterpret_cast<VAddr>(Libraries::Kernel::g_curthread);
    // Inspect only pinned backing bytes. A direct guest load can fault on a
    // GPU-tracked page and enter the renderer while it owns the context.
    const auto read = []<typename T>(VAddr address, T& value) {
        if (address < 0x10000 || address % alignof(T))
            return false;
        return Core::Memory::Instance()->TryInspectBacking(
            address, sizeof(T), [&](std::span<const u8> bytes) {
                const auto* word = reinterpret_cast<const T*>(bytes.data());
                value = __atomic_load_n(word, __ATOMIC_ACQUIRE);
            });
    };
    static thread_local Gate gate;
    const auto sleep = [](auto until) {
#ifdef _WIN32
        Common::PreciseSleepUntil(until, std::chrono::nanoseconds{0});
#else
        // Leave the game thread's timer slack alone on Linux.
        std::this_thread::sleep_until(until);
#endif
    };
    gate.Before(
        op, [&] { return Inspect(read, manager_slot, caller, op, context); },
        [] { return Exit::QuitRequestedNs().load(std::memory_order_relaxed) != 0; },
        [] { return std::chrono::steady_clock::now(); }, sleep);
}
} // namespace

void Install(VAddr base, u64 size) {
    if (!base || size < ManagerRva + sizeof(VAddr))
        return;
    auto* draw = reinterpret_cast<u8*>(base + DrawRva);
    auto* close = reinterpret_cast<u8*>(base + CloseRva);
    const auto matches = [](u8* site, std::span<const u8> expected) {
        bool match = false;
        Core::Memory::Instance()->TryInspectBacking(
            reinterpret_cast<VAddr>(site), expected.size(), [&](std::span<const u8> bytes) {
                match = std::memcmp(bytes.data(), expected.data(), expected.size()) == 0;
            });
        return match;
    };
    if (!matches(draw, DrawEntry) || !matches(close, CloseEntry))
        return;

    // Close has only 13 safe bytes. Build both short jumps before publishing
    // either one. Eboot loading is single-threaded, before the game starts.
    constexpr size_t capacity = 1024;
    u8* code = Hook::NearAlloc(base, size, capacity);
    if (!code)
        return;
    s32 draw_delta{}, close_delta{};
    try {
        Xbyak::CodeGenerator c(capacity, code);
        const auto prepare = [&](Operation op, u8* site, std::span<const u8> entry, s32& delta) {
            using namespace Xbyak::util;
            const auto from = reinterpret_cast<VAddr>(site);
            void* stub = Hook::EmitHostCallStubWith(
                c, reinterpret_cast<void*>(&BeforeMovie), entry.data(), entry.size(),
                from + entry.size(), [&](auto& out) {
                    if (op == Operation::Draw)
                        out.mov(rdx, rsi); // original second argument is the GX context
                    else
                        out.xor_(edx, edx);
                    out.mov(esi, static_cast<u32>(op));
                    out.mov(rdi, base + ManagerRva);
                });
            return Hook::Rel32(from + 5, reinterpret_cast<VAddr>(stub), delta);
        };
        if (!prepare(Operation::Draw, draw, DrawEntry, draw_delta) ||
            !prepare(Operation::Close, close, CloseEntry, close_delta))
            return;
        c.ready();
        Hook::FlushCode(code, c.getSize());
    } catch (const Xbyak::Error&) {
        return;
    }
    if (!Hook::MakeWritable(draw, sizeof(DrawEntry)) ||
        !Hook::MakeWritable(close, sizeof(CloseEntry)))
        return;
    const auto patch = [](u8* site, size_t length, s32 delta) {
        site[0] = 0xe9;
        std::memcpy(site + 1, &delta, sizeof(delta));
        std::memset(site + 5, 0x90, length - 5);
        Hook::FlushCode(site, length);
    };
    patch(draw, sizeof(DrawEntry), draw_delta);
    patch(close, sizeof(CloseEntry), close_delta);
}
} // namespace VR::Bloodborne::Movie
