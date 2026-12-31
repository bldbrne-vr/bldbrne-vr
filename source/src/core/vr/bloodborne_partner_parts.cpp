// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include "core/vr/bloodborne_partner_parts.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <xbyak/xbyak.h>

#include "common/logging/log.h"
#include "core/vr/hook_util.h"

namespace VR::Bloodborne {

namespace {

constexpr u32 OffsetChrType = 0x78; // PlayerIns: s32, 1 = a cooperator
constexpr s32 CooperatorType = 1;
constexpr size_t SiteLen = 14; // the three loads replayed in the stub

// One of the three copies of the part-file choice. `sig`: from the `cmp byte [rax+6], 0` that
// reads the type's row through the `setne` of the choice and the replayed loads (the merge point
// at `rva`: the vfunc's path jumps there too).
struct Site {
    const char* name;
    u64 sig_rva;
    u64 rva;
    std::array<u8, 22> sig;
    size_t sig_len;
    int chr;   // the character's register (rbx or r15)
    int low;   // the choice's byte register (r14b, r12b or bl)
};
constexpr std::array<Site, 3> Sites{{
    // 0x18F3AF0 (vtable +0x58): r14b, the character in rbx.
    {"set-up", 0x18F3B85, 0x18F3B8D,
     {0x80, 0x78, 0x06, 0x00, 0x41, 0x0F, 0x95, 0xC6, 0x48, 0x8B, 0x83, 0xB0, 0x03, 0x00, 0x00,
      0x48, 0x8B, 0x40, 0x20, 0x8B, 0x70, 0x38},
     22, Xbyak::Operand::RBX, Xbyak::Operand::R14},
    // 0x18F4DB0 (vtable +0xC0): r12b, the character in rbx.
    {"equipment", 0x18F4E45, 0x18F4E4D,
     {0x80, 0x78, 0x06, 0x00, 0x41, 0x0F, 0x95, 0xC4, 0x48, 0x8B, 0x83, 0xB0, 0x03, 0x00, 0x00,
      0x48, 0x8B, 0x40, 0x20, 0x8B, 0x70, 0x38},
     22, Xbyak::Operand::RBX, Xbyak::Operand::R12},
    // 0x18F84F0 (vtable +0x118): bl, the character in r15.
    {"refresh", 0x18F8665, 0x18F866C,
     {0x80, 0x78, 0x06, 0x00, 0x0F, 0x95, 0xC3, 0x49, 0x8B, 0x87, 0xB0, 0x03, 0x00, 0x00, 0x48,
      0x8B, 0x40, 0x20, 0x8B, 0x70, 0x38},
     21, Xbyak::Operand::R15, Xbyak::Operand::RBX},
}};

std::unique_ptr<Xbyak::CodeGenerator> g_code;
bool g_installed = false;
// Choices the stubs turned from the low-detail files to the regular ones, per site (plain
// increments from the game's threads: counts for the log).
alignas(8) std::array<u64, Sites.size()> g_cleared{};
u64 g_logged = 0;
std::chrono::steady_clock::time_point g_last_log{};

u64 Load(u64& counter) {
    return std::atomic_ref<u64>(counter).load(std::memory_order_relaxed);
}

} // namespace

void InstallPartnerParts(VAddr base, u64 size) {
    if (g_code) {
        return;
    }
    if (const char* keep = std::getenv("VR_COOP_LOW_PARTS"); keep && keep[0] == '1') {
        LOG_INFO(Core, "VR co-op: partners keep the game's low-detail parts (VR_COOP_LOW_PARTS=1)");
        return;
    }
    auto* const module = reinterpret_cast<u8*>(base);
    for (const auto& s : Sites) {
        if (size <= s.sig_rva + s.sig_len ||
            std::memcmp(module + s.sig_rva, s.sig.data(), s.sig_len) != 0) {
            LOG_WARNING(Core,
                        "VR co-op: partners' regular parts not installed ({} site {:#x}: {}): "
                        "they keep the game's low-detail parts",
                        s.name, s.sig_rva,
                        size > s.sig_rva + s.sig_len ? Hook::HexBytes(module + s.sig_rva, s.sig_len)
                                                     : std::string("out of range"));
            return;
        }
    }
    std::array<void*, Sites.size()> entries{};
    try {
        using namespace Xbyak::util;
        g_code = std::make_unique<Xbyak::CodeGenerator>(1024);
        auto& c = *g_code;
        for (size_t i = 0; i < Sites.size(); ++i) {
            const auto& s = Sites[i];
            const Xbyak::Reg64 chr(s.chr);
            const Xbyak::Reg8 low(s.low);
            Xbyak::Label keep, back;
            c.align(16);
            entries[i] = const_cast<u8*>(c.getCurr());
            // A cooperator given the low-detail files: the regular ones instead. Flags and rax are
            // free here (the replayed loads set rax, the game's next instruction tests esi).
            c.cmp(dword[chr + OffsetChrType], CooperatorType);
            c.jne(keep);
            c.test(low, low);
            c.jz(keep);
            c.mov(low, 0);
            c.mov(rax, reinterpret_cast<u64>(&g_cleared[i]));
            c.inc(qword[rax]);
            c.L(keep);
            // The replayed loads (no rip-relative operand), then back after them.
            for (size_t b = s.sig_len - SiteLen; b < s.sig_len; ++b) {
                c.db(s.sig[b]);
            }
            c.jmp(ptr[rip + back]);
            c.align(8);
            c.L(back);
            c.dq(reinterpret_cast<u64>(module + s.rva + SiteLen));
        }
        c.ready();
    } catch (const Xbyak::Error& error) {
        LOG_ERROR(Core, "VR co-op: partners' regular parts: code emission failed ({}); not "
                        "installed",
                  error.what());
        g_code.reset();
        return;
    }
    for (const auto& s : Sites) {
        if (!Hook::MakeWritable(module + s.rva, SiteLen)) {
            LOG_ERROR(Core, "VR co-op: partners' regular parts: {:#x} not writable; not installed",
                      s.rva);
            return; // nothing written yet (all three are checked first)
        }
    }
    for (size_t i = 0; i < Sites.size(); ++i) {
        Hook::WriteJump(module + Sites[i].rva, SiteLen, entries[i]);
    }
    g_installed = true;
    LOG_INFO(Core,
             "VR co-op: partners load their regular parts, not the low-detail _l files (3 sites, "
             "sig ok: {:#x}, {:#x}, {:#x}); VR_COOP_LOW_PARTS=1 keeps the game's choice",
             Sites[0].rva, Sites[1].rva, Sites[2].rva);
}

void PartnerPartsUpdate() {
    if (!g_installed) {
        return;
    }
    // The set-ups and equipment changes are part loads; the refresh site asks every frame for
    // each partner (counted, not logged on its own).
    const u64 setups = Load(g_cleared[0]), equipment = Load(g_cleared[1]);
    const u64 loads = setups + equipment;
    if (loads == g_logged) {
        return;
    }
    const auto at = std::chrono::steady_clock::now();
    if (g_logged != 0 && at - g_last_log < std::chrono::seconds(30)) {
        return;
    }
    LOG_INFO(Core,
             "VR co-op: partners' parts loaded as the regular files, not the low-detail _l ones "
             "(set-ups {}, equipment changes {}, frame checks {})",
             setups, equipment, Load(g_cleared[2]));
    g_logged = loads;
    g_last_log = at;
}

} // namespace VR::Bloodborne
