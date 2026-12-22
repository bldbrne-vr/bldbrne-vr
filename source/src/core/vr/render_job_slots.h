// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

namespace VR::Bloodborne::RenderSlots {

constexpr std::size_t Borrow = 0x1067f60;
constexpr std::size_t Length = 0x152;
using Routine = std::span<std::uint8_t, Length>;

// The in-place edits depend on the complete 1.09 control flow, including relative calls,
// preserved registers and stack canary. Fingerprint all of it before the first write.
constexpr bool Matches(std::span<const std::uint8_t, Length> code) {
    std::uint64_t hash = 0xcbf29ce484222325ull;
    for (const auto byte : code) {
        hash = (hash ^ byte) * 0x100000001b3ull;
    }
    return hash == 0x1fd57f33b96ff57bull;
}

// Only called at eboot load, after Matches. No changes to call addresses or stack layout.
// r15 is already saved and restored by the function. Its original value (failure = 1)
// is needed only at exit. Between acquisition and release it can hold the private slot.
constexpr void Patch(Routine code) {
    // Test rax before taking ownership. Retry at 1067fc0 without touching another
    // job's slot. If the holder disappeared during yield, take the error path at
    // 1068003, which restores the stack-canary pointer before returning our slot.
    constexpr std::uint8_t acquire[]{
        0x48, 0x85, 0xc0, 0x74, 0xee,             // test rax,rax / jz retry
        0x49, 0x89, 0xc7,                         // mov r15,rax
        0x49, 0x8b, 0x8e, 0x18, 0x01, 0x00, 0x00, // mov rcx,[r14+118h]
        0xe3, 0x25, 0x66, 0x90,                   // jrcxz error / nop
    };
    static_assert(sizeof(acquire) == 0x1067fe0 - 0x1067fcd);
    std::ranges::copy(acquire, code.data() + (0x1067fcd - Borrow));

    // Only the two failures after borrowing go to 1068086. Early exits still
    // return 1 directly, without ever calling Release.
    code[0x106800b - Borrow] = 0x77; // jmp rel32
    code[0x1068040 - Borrow] = 0x45; // jne rel8

    // End the job on the object belonging to this invocation.
    constexpr std::uint8_t finish[]{0x4c, 0x89, 0xf9, 0x0f, 0x1f, 0x40, 0x00}; // mov rcx,r15 / nop
    std::ranges::copy(finish, code.data() + (0x1068058 - Borrow));

    // Both paths pass the private slot in rsi to the game's original
    // Release(r12, rsi) at 106807c. It preserves the result in r15d.
    constexpr std::uint8_t success[]{0x4c, 0x89, 0xfe, 0x45, 0x31, 0xff, 0x90}; // rsi=r15, r15d=0
    std::ranges::copy(success, code.data() + (0x1068075 - Borrow));
    constexpr std::uint8_t tail[]{
        0xeb, 0x0c,                         // after Release: jump to stock epilogue
        0x4c, 0x89, 0xfe,                   // failure: mov rsi,r15
        0x41, 0xbf, 0x01, 0x00, 0x00, 0x00, // mov r15d,1
        0xeb, 0xeb, 0x90,                   // jump back to Release / unused padding
    };
    static_assert(sizeof(tail) == 0x1068092 - 0x1068084);
    std::ranges::copy(tail, code.data() + (0x1068084 - Borrow));
}

} // namespace VR::Bloodborne::RenderSlots
