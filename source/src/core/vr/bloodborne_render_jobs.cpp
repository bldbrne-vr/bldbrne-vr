// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-FileCopyrightText: 2026 bbport contributors (deadinside28/bloodborne_pc)
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Adapted from bbport 0fc2921, gpu/games/bloodborne/hooks_jobs.cpp. The game's
// six-slot render-job pool leaks a slot on each failed job. Laurence's opening
// cinematic can exhaust it at high FPS, leaving all its workers waiting forever.
// A second job on the same runner can also overwrite a live slot, even on an
// unsuccessful borrow. Keep ownership local, as in bbhost's frame_pool.cpp.
// Never return a slot from a concurrent reset. The borrower returns it itself.

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <xbyak/xbyak.h>

#include "common/logging/log.h"
#include "core/memory.h"
#include "core/vr/bloodborne_render_jobs.h"
#include "core/vr/hook_util.h"
#include "core/vr/near_code.h"
#include "core/vr/render_job_slots.h"

namespace VR::Bloodborne {
namespace {
constexpr std::array<u64, 2> DropRvas{0x106798a, 0x1067a5c};
constexpr std::array<u8, 11> DropBytes{0x48, 0xc7, 0x83, 0x20, 0x01, 0x00,
                                       0x00, 0x00, 0x00, 0x00, 0x00};
constexpr u64 GiveBackRva = 0x1056990;
constexpr std::array<u8, 13> GiveBackBytes{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41,
                                           0x56, 0x53, 0x50, 0x49, 0x89, 0xff};
// The render resource cache (adapted from bbport 0fc2921, gpu/games/bloodborne/hooks_jobs.cpp
// ResourceCacheBacking). The cache the render jobs build their draws' tables in has its own
// 160 MiB range heap, apart from the graphics heaps. Laurence's opening cinematic fills it:
// allocations of 20-40 KiB fail, each failed job leaves its draws without their resource tables
// (null pointers in the user data), and the picture loses everything near (2026-11-18: 8192+
// failed jobs within seconds, the same at 30 and 60 fps and at any render size; the emulator read
// through the null tables and ended, the "crash on triggering the Laurence fight"). The game
// allocates its 160 MiB as always; right after, its result and the size the range heap is set up
// with are replaced by 512 MiB of direct memory of our own (bbport: 320 MiB still failed), so
// nothing is taken from what the game's areas load into. Without that much direct memory free the
// game's own cache stays. VR_RENDER_RESOURCE_CACHE_MB=160: the game's cache as it is.
constexpr u64 CacheRva = 0x216b21d;
// mov rcx, rbx; mov [rcx + 0x10], rax: right after the allocator's Allocate(size, 16) returns.
constexpr std::array<u8, 7> CacheBytes{0x48, 0x89, 0xd9, 0x48, 0x89, 0x41, 0x10};

u64 PS4_SYSV_ABI OnCacheBacking(u64 block, u8* record) {
    constexpr u32 native_bytes = 160u << 20;
    u32 asked{};
    std::memcpy(&asked, record + 0x54, sizeof(asked));
    if (asked != native_bytes || block == 0) {
        return block;
    }
    static const u32 bytes = [] {
        const char* env = std::getenv("VR_RENDER_RESOURCE_CACHE_MB");
        const long mb = env != nullptr ? std::strtol(env, nullptr, 10) : 512;
        return static_cast<u32>(std::clamp(mb, 160l, 512l)) << 20;
    }();
    if (bytes == native_bytes) {
        return block;
    }
    auto* const memory = Core::Memory::Instance();
    constexpr u64 alignment = 64ull << 10;
    const PAddr phys = memory->Allocate(0, memory->GetTotalDirectSize(), bytes, alignment, 0);
    if (phys == static_cast<PAddr>(-1)) {
        LOG_WARNING(Core, "Render resource cache: no direct memory for {} MiB: the game's 160 MiB",
                    bytes >> 20);
        return block;
    }
    void* address = nullptr;
    const s32 result = memory->MapMemory(
        &address, 0, bytes, Core::MemoryProt::CpuReadWrite | Core::MemoryProt::GpuReadWrite,
        Core::MemoryMapFlags::NoFlags, Core::VMAType::Direct, "render resource cache", false, phys,
        alignment);
    if (result != 0 || address == nullptr) {
        memory->Free(phys, bytes, false);
        LOG_WARNING(Core, "Render resource cache: {} MiB not mapped (error {:#x}): the game's 160 MiB",
                    bytes >> 20, static_cast<u32>(result));
        return block;
    }
    // (The creation record can be a stack object.)
    std::memcpy(record + 0x54, &bytes, sizeof(bytes));
    LOG_INFO(Core, "Render resource cache: {} MiB of our direct memory at {} (the game's 160 MiB "
                   "stays allocated)", bytes >> 20, fmt::ptr(address));
    return reinterpret_cast<u64>(address);
}

// The site follows a call's return: the volatile registers and the flags are dead, the stack is
// aligned and no red zone is in use. The stub hands the block (rax) and the creation record (r14)
// over, takes the block to use back in rax, runs the two instructions the jump replaced and
// returns behind them.
std::unique_ptr<Xbyak::CodeGenerator> cache_code;
void InstallResourceCache(VAddr base, u64 size) {
    using namespace Xbyak::util;
    if (cache_code || size < CacheRva + CacheBytes.size()) {
        return;
    }
    auto* const site = reinterpret_cast<u8*>(base + CacheRva);
    if (std::memcmp(site, CacheBytes.data(), CacheBytes.size()) != 0) {
        LOG_WARNING(Core, "Render resource cache: 1.09 signature differs; the game's 160 MiB");
        return;
    }
    cache_code = std::make_unique<Xbyak::CodeGenerator>(4096);
    auto& c = *cache_code;
    s32 displacement{};
    u8* relay{};
    try {
        void* const stub = const_cast<u8*>(c.getCurr());
        c.mov(rdi, rax);
        c.mov(rsi, r14);
        c.mov(rax, reinterpret_cast<u64>(&OnCacheBacking));
        c.call(rax);
        for (const u8 b : CacheBytes) {
            c.db(b);
        }
        c.db(0xff);
        c.db(0x25);
        c.dd(0);
        c.dq(base + CacheRva + CacheBytes.size());
        c.ready();
        relay = Hook::NearAlloc(base, size, 14);
        if (relay == nullptr ||
            !Hook::Rel32(base + CacheRva + 5, reinterpret_cast<u64>(relay), displacement)) {
            LOG_WARNING(Core, "Render resource cache: no relay near the code; the game's 160 MiB");
            return;
        }
        relay[0] = 0xff;
        relay[1] = 0x25;
        std::memset(relay + 2, 0, 4);
        const auto target = reinterpret_cast<u64>(stub);
        std::memcpy(relay + 6, &target, sizeof(target));
        Hook::FlushCode(relay, 14);
    } catch (const Xbyak::Error& e) {
        LOG_ERROR(Core, "Render resource cache: stub not emitted: {}", e.what());
        return;
    }
    if (!Hook::MakeWritable(site, CacheBytes.size())) {
        return;
    }
    site[0] = 0xe9;
    std::memcpy(site + 1, &displacement, sizeof(displacement));
    std::memset(site + 5, 0x90, CacheBytes.size() - 5);
    Hook::FlushCode(site, CacheBytes.size());
    LOG_INFO(Core, "Render resource cache: its backing is replaced when the game creates it");
}
} // namespace

void RenderJobsEbootLoaded(VAddr base, u64 size) {
    if (const char* cache = std::getenv("VR_RENDER_RESOURCE_CACHE_MB");
        cache == nullptr || std::strtol(cache, nullptr, 10) != 160) {
        InstallResourceCache(base, size);
    }
    const char* enabled = std::getenv("VR_RENDER_JOB_FIX");
    if ((enabled && enabled[0] == '0') || size < RenderSlots::Borrow + RenderSlots::Length) {
        return;
    }
    auto* image = reinterpret_cast<u8*>(base);
    RenderSlots::Routine borrow{image + RenderSlots::Borrow, RenderSlots::Length};
    // Resets remain stock. Reject other repairs that might also return a slot.
    if (!RenderSlots::Matches(borrow) ||
        std::memcmp(image + DropRvas[0], DropBytes.data(), DropBytes.size()) != 0 ||
        std::memcmp(image + DropRvas[1], DropBytes.data(), DropBytes.size()) != 0 ||
        std::memcmp(image + GiveBackRva, GiveBackBytes.data(), GiveBackBytes.size()) != 0) {
        LOG_WARNING(Core, "Render jobs: 1.09 signatures differ; slot repair not installed");
        return;
    }
    if (!Hook::MakeWritable(borrow.data(), borrow.size())) {
        LOG_WARNING(Core, "Render jobs: cannot write the borrow routine");
        return;
    }
    RenderSlots::Patch(borrow);
    Hook::FlushCode(borrow.data(), borrow.size());
    LOG_INFO(Core, "Render jobs: each borrower returns its own slot");
}
} // namespace VR::Bloodborne
