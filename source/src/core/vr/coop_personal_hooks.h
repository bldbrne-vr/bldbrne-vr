// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <xbyak/xbyak.h>
#include "core/vr/coop_personal.h"

namespace VR::CoopPickup::Personal {

struct Hooks {
    void* spawn;
    void* insert;
    void* handle;
    void* clear;
};

// Only a local roll may enter the game's own numbering block on a guest.
// Incoming sync entries already have IDs. Keep the host's two checks intact.
inline void* EmitNumbering(Xbyak::CodeGenerator& c, u8* module, u64 caller, size_t site,
                           size_t skip_site) {
    using namespace Xbyak::util;
    c.align(16);
    void* entry = const_cast<u8*>(c.getCurr());
    Xbyak::Label number, native, skip;
    c.cmp(dword[rax + 0x124], 6);
    c.jne(native);
    c.mov(rax, caller);
    c.cmp(qword[rbp + 8], rax);
    c.je(number);
    c.jmp(skip);
    c.L(native);
    c.cmp(dword[r15 + 0x98], -1);
    c.jne(skip);
    c.L(number);
    c.mov(rax, reinterpret_cast<u64>(module + site + HandleBytes.size()));
    c.jmp(rax); // native counter load overwrites eax
    c.L(skip);
    c.mov(rax, reinterpret_cast<u64>(module + skip_site));
    c.jmp(rax); // native return overwrites rax with rbx
    return entry;
}

inline Hooks EmitHooks(Xbyak::CodeGenerator& c, u8* module,
                       bool (PS4_SYSV_ABI* guest)(), bool (PS4_SYSV_ABI* show)(const u8*)) {
    using namespace Xbyak::util;
    const auto start = [&]() {
        c.align(16);
        return const_cast<u8*>(c.getCurr());
    };
    const auto jump = [&](size_t at) {
        c.db(0xff);
        c.db(0x25);
        c.dd(0);
        c.dq(reinterpret_cast<u64>(module + at));
    };
    Hooks hooks{};
    hooks.spawn = start();
    Xbyak::Label client, spawn, done;
    c.cmp(dword[rax + 0x124], 6);
    c.je(client);
    c.cmp(dword[rdx + 0x98], -1);
    c.je(spawn);
    c.jmp(done);
    c.L(client);
    // Aligned SysV frame. Preserve all arguments still live at 0x17dc3cf.
    // The two native continuations immediately overwrite rax.
    for (auto reg : {rsi, rcx, rdx, r8, r9, r10})
        c.push(reg);
    c.mov(rax, reinterpret_cast<u64>(guest));
    c.call(rax);
    for (auto reg : {r10, r9, r8, rdx, rcx, rsi})
        c.pop(reg);
    c.test(al, al);
    c.jz(done);
    c.L(spawn);
    jump(SpawnSite + SpawnBytes.size());
    c.L(done);
    jump(SpawnSkip);

    hooks.insert = start();
    Xbyak::Label cleanup;
    c.lea(rdi, ptr[rbp - 0x170]);
    c.mov(rax, reinterpret_cast<u64>(show));
    c.call(rax);
    c.test(al, al);
    c.jz(cleanup);
    c.db(InsertBytes.data(), InsertBytes.size() - 5);
    c.mov(rax, reinterpret_cast<u64>(module + Insert));
    c.call(rax);
    const auto inserted = reinterpret_cast<u64>(c.getCurr());
    c.L(cleanup);
    jump(InsertSite + InsertBytes.size()); // normal six-reference cleanup in both cases

    hooks.handle = EmitNumbering(c, module, inserted, HandleSite, HandleSkip);

    hooks.clear = start();
    Xbyak::Label sync, clear;
    // At function entry, [rsp] is the native call's return address. Only
    // the two snapshot handlers may preserve a prepared guest's local list.
    c.mov(rax, reinterpret_cast<u64>(module + FirstSync + 5));
    c.cmp(qword[rsp], rax);
    c.je(sync);
    c.mov(rax, reinterpret_cast<u64>(module + NextSync + 5));
    c.cmp(qword[rsp], rax);
    c.jne(clear);
    c.L(sync);
    c.push(rdi); // preserve ItemDropMan and align the stack for the callback
    c.mov(rax, reinterpret_cast<u64>(guest));
    c.call(rax);
    c.pop(rdi);
    c.test(al, al);
    c.jz(clear);
    c.ret();
    c.L(clear);
    c.db(ClearBytes.data(), ClearBytes.size());
    jump(ClearSite + ClearBytes.size());
    return hooks;
}
} // namespace VR::CoopPickup::Personal
