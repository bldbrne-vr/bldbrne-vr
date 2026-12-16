// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <atomic>
#include <cstring>
#include <vector>
#include <mutex>
#include <array>
#include <initializer_list>

#include "core/vr/hook_util.h"
#include "core/vr/near_code.h"

namespace VR::Coop::EarlyHello {

// CUSA03173 1.09. The game drains its inbox (1492BCD) even before the matching
// connection task has a receiver. The socket has already acknowledged this
// one-shot version check. Keep its six bytes in that task's alignment gap
// between the failure byte (+D0) and receiver (+D8), never a packet pointer.
// Both dispatch and setup run on the game thread. No shared state across peers.
// Early messages kept / handed to their receiver (for tests and debugging).
inline std::atomic<u32> g_held{0}, g_delivered{0};

constexpr int Pending = 0xD2;
constexpr u32 Header = 0x00020000; // channel 0, message 0, two payload bytes
constexpr u32 Dispatch = 0x147B2E9, Skip = 0x147B307, Relay = 0x147B343;
constexpr u32 Reset = 0x1480F70, Ready = 0x1481A2C, Receive = 0x1486370;

// Generalised 2026-12-15: not only the version check. Under load the host's first intro message
// (NXRV 0584 01) also reached a guest whose task had no receiver yet: the game dropped it, never
// answered, and abandoned the connection 5 s later (a first summon that failed). Every message the
// game would drop for a missing receiver during setup is copied here (host memory, per task, in
// arrival order) and handed to the receiver when the task publishes it. A restarted attempt
// forgets its task's messages. Game thread only; the mutex is for safety, never contended.
namespace Box {
constexpr u32 MaxMessage = 2048;
constexpr std::size_t MaxMessages = 16;
struct Entry {
    u8* task{};
    std::vector<std::vector<u8>> messages;
};
inline std::mutex g_mutex;
inline std::array<Entry, 4> g_entries;
inline std::size_t g_next{};
inline void(PS4_SYSV_ABI* g_receive)(u8* receiver, const u8* data, u32 size){};

inline void PS4_SYSV_ABI Forget(u8* task) {
    std::scoped_lock lock{g_mutex};
    for (auto& e : g_entries)
        if (e.task == task)
            e = {};
}
inline void PS4_SYSV_ABI Keep(u8* task, const u8* data, u32 size) {
    std::scoped_lock lock{g_mutex};
    Entry* slot = nullptr;
    for (auto& e : g_entries)
        if (e.task == task)
            slot = &e;
    for (auto& e : g_entries)
        if (slot == nullptr && e.task == nullptr)
            slot = &e;
    if (slot == nullptr) {
        slot = &g_entries[g_next++ % g_entries.size()];
        *slot = {};
    }
    slot->task = task;
    if (slot->messages.size() < MaxMessages) {
        slot->messages.emplace_back(data, data + size);
        g_held.fetch_add(1, std::memory_order_relaxed);
    }
}
inline void PS4_SYSV_ABI Deliver(u8* task) {
    std::vector<std::vector<u8>> messages;
    {
        std::scoped_lock lock{g_mutex};
        for (auto& e : g_entries) {
            if (e.task == task) {
                messages.swap(e.messages);
                e = {};
            }
        }
    }
    u8* const receiver = *reinterpret_cast<u8**>(task + 0xD8);
    if (messages.empty() || receiver == nullptr || task[0x28] != 0 || g_receive == nullptr)
        return;
    for (const auto& m : messages) {
        g_receive(receiver, m.data(), static_cast<u32>(m.size())); // copies synchronously
        g_delivered.fetch_add(1, std::memory_order_relaxed);
    }
}
} // namespace Box

inline bool Install(u8* game, u64 size) {
    // Verify the peer match's null branch, its normal call, the alignment NOPs
    // after the function, task reset, receiver publication and enqueue target.
    const auto matches = [&](u32 at, std::initializer_list<u8> bytes) {
        return at + bytes.size() <= size &&
               std::memcmp(game + at, bytes.begin(), bytes.size()) == 0;
    };
    constexpr u8 advance[]{0x41, 0xFF, 0x47, 0x0C, 0x41, 0xC6, 0x47, 0x18, 0x01};
    if (!matches(0x147B114,
                 {0x89, 0x8D, 0x1C, 0xFF, 0xFF, 0xFF, 0x48, 0x89, 0x95, 0x10, 0xFF, 0xFF, 0xFF}) ||
        !matches(Dispatch, {0x49, 0x8B, 0xBF, 0xD8, 0,    0,    0,    0x48, 0x85, 0xFF,
                            0x74, 0x12, 0x48, 0x8B, 0xB5, 0x10, 0xFF, 0xFF, 0xFF, 0x8B,
                            0x95, 0x1C, 0xFF, 0xFF, 0xFF, 0xE8, 0x69, 0xB0, 0,    0}) ||
        !matches(Relay, {0x90, 0x66, 0x66, 0x66, 0x2E, 0x0F, 0x1F, 0x84, 0, 0, 0, 0, 0}) ||
        !matches(0x1480387,
                 {0xC6, 0x83, 0xD0, 0, 0, 0, 0, 0x48, 0xC7, 0x83, 0xD8, 0, 0, 0, 0, 0, 0, 0}) ||
        !matches(Reset, {0x41, 0xC6, 0x87, 0xD0, 0, 0, 0, 0, 0x41, 0xC6, 0x87, 0xE4, 0, 0, 0, 0}) ||
        !matches(0x14819EB, {0x49, 0x89, 0x97, 0xD8, 0, 0, 0, 0x48, 0x8B, 0x5A, 0x20}) ||
        !matches(Receive,
                 {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54}) ||
        std::memcmp(game + Ready, advance, sizeof(advance)) != 0) {
        return false;
    }

    using namespace Xbyak::util;
    constexpr size_t capacity = 1536;
    u8* const code = Hook::NearAlloc(reinterpret_cast<u64>(game), size, capacity);
    if (!code)
        return false;
    Xbyak::CodeGenerator c(capacity, code);
    Box::g_receive = reinterpret_cast<decltype(Box::g_receive)>(game + Receive);
    // A host call (the VR hooks' pattern): below the red zone, flags, every general register and
    // the vector registers saved, the stack aligned. `args` loads rdi/rsi/rdx from the game's
    // registers and frame before rbp changes.
    const auto host_call = [&](const void* fn, const auto& args) {
        c.lea(rsp, ptr[rsp - 128]);
        c.pushf();
        for (const auto& reg : {rax, rcx, rdx, rbx, rsi, rdi, r8, r9, r10, r11, rbp})
            c.push(reg);
        args();
        c.mov(rbp, rsp);
        c.and_(rsp, -32);
        c.sub(rsp, 32 * 16);
        for (int i = 0; i < 16; ++i)
            c.vmovdqu(ptr[rsp + 32 * i], Xbyak::Ymm(i));
        c.mov(rax, reinterpret_cast<u64>(fn));
        c.call(rax);
        for (int i = 0; i < 16; ++i)
            c.vmovdqu(Xbyak::Ymm(i), ptr[rsp + 32 * i]);
        c.mov(rsp, rbp);
        for (const auto& reg : {rbp, r11, r10, r9, r8, rdi, rsi, rbx, rdx, rcx, rax})
            c.pop(reg);
        c.popf();
        c.lea(rsp, ptr[rsp + 128]);
    };
    const auto reset = c.getCurr();
    c.mov(byte[r15 + 0xD0], 0); // replay the original reset without touching +D1
    c.mov(dword[r15 + Pending], 0); // (the old six-byte slot: unused, kept clear)
    host_call(reinterpret_cast<const void*>(&Box::Forget), [&] { c.mov(rdi, r15); });
    c.jmp(game + Reset + 8);

    const auto early = c.getCurr();
    Xbyak::Label drop;
    // Steps 2..9 establish the connection, 10 creates the receiver. Ignore
    // title/idle, cancellation and teardown, including recycled task memory.
    c.mov(eax, dword[r15 + 0x0C]);
    c.sub(eax, 2);
    c.cmp(eax, 8);
    c.ja(drop, Xbyak::CodeGenerator::T_NEAR);
    c.cmp(byte[r15 + 0x28], 0);
    c.jne(drop, Xbyak::CodeGenerator::T_NEAR);
    c.mov(rsi, ptr[rbp - 0xF0]);
    c.test(rsi, rsi);
    c.jz(drop, Xbyak::CodeGenerator::T_NEAR);
    c.mov(eax, dword[rbp - 0xE4]);
    c.test(eax, eax);
    c.jz(drop, Xbyak::CodeGenerator::T_NEAR);
    c.cmp(eax, Box::MaxMessage);
    c.ja(drop, Xbyak::CodeGenerator::T_NEAR);
    host_call(reinterpret_cast<const void*>(&Box::Keep), [&] {
        c.mov(rdi, r15);
        c.mov(rsi, ptr[rbp - 0xF0]);
        c.mov(edx, dword[rbp - 0xE4]);
    });
    c.L(drop);
    c.jmp(game + Skip); // (the original call's return: rax, rsi, rdi are reloaded there)

    const auto ready = c.getCurr();
    host_call(reinterpret_cast<const void*>(&Box::Deliver), [&] { c.mov(rdi, r15); });
    c.db(advance, sizeof(advance));
    c.jmp(game + Ready + sizeof(advance));
    c.ready();

    // Publish only after all sites are verified and writable. Only the existing
    // null branch moves. A live connection runs precisely its original code.
    struct Jump {
        u32 at;
        const u8* target;
        s32 rel{};
    };
    Jump jumps[]{{Reset, reset}, {Ready, ready}, {Relay, early}};
    for (auto& j : jumps) {
        if (!Hook::Rel32(reinterpret_cast<u64>(game + j.at + 5), reinterpret_cast<u64>(j.target),
                         j.rel) ||
            !Hook::MakeWritable(game + j.at, 5))
            return false;
    }
    constexpr u32 branch = Dispatch + 11;
    static_assert(Relay - (branch + 1) <= 127);
    if (!Hook::MakeWritable(game + branch, 1))
        return false;
    Hook::FlushCode(code, c.getSize());
    for (const auto& j : jumps) {
        game[j.at] = 0xE9;
        std::memcpy(game + j.at + 1, &j.rel, sizeof(j.rel));
        Hook::FlushCode(game + j.at, 5);
    }
    game[branch] = Relay - (branch + 1);
    Hook::FlushCode(game + branch, 1);
    return true;
}

} // namespace VR::Coop::EarlyHello
