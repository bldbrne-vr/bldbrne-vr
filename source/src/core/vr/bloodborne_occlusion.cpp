// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include "core/vr/bloodborne_occlusion.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <span>
#include <fmt/ranges.h>
#include "common/logging/log.h"
#include "core/memory.h"
#include "core/vr/hidden_scenery.h"
#include "core/vr/hidden_view.h"
#include "core/vr/hook_util.h"
#include "core/vr/near_code.h"
#include "core/vr/vr_session.h"

namespace VR::Bloodborne::Occlusion {
namespace {
// 1.09, without the 0x400000 image base. The GPU counter's result: rcx = the eight pairs of
// readings, rdx = their differences added up, r14 = where the answer goes; eax = 0 done, 10 = not
// ready yet, ask again.
constexpr u64 StoreRva = 0x216a46f; // mov [r14], rdx; jmp LeaveRva
constexpr u64 LeaveRva = 0x216a717; // pop rbx; pop r14; pop rbp; ret
constexpr u8 Store[]{0x49, 0x89, 0x16, 0xe9, 0xa0, 0x02, 0x00, 0x00};
constexpr u8 Leave[]{0x5b, 0x41, 0x5e, 0x5d, 0xc3};
// Its one caller that takes "not ready" and keeps the group's last answer meanwhile
// (test eax, eax after the call). Every other caller gets the counter as ever.
constexpr u64 SceneryReturnRva = 0xe2f1cb;
constexpr u8 SceneryReturn[]{0x85, 0xc0, 0x74, 0x14};
constexpr u64 NotReady = ~0ull;

// The game's blocks of scenery are a tree (0x2287920 goes through it once a frame): a hidden block
// hides everything in it. A block's fields: its blocks (first, end), the frame up to which it is
// shown whatever its state (the game's own: a block on the edge of its image, a camera cut), its
// question, its state and its box in the world.
constexpr u64 BlockInner = 0x28, BlockInnerEnd = 0x30, BlockShownTo = 0x4c, BlockQuestion = 0x80,
              BlockState = 0x88, BlockLow = 0x90, BlockHigh = 0xa0;
// Hidden (all in it is too); shown because one of its blocks is; asks for itself, in sight (two of
// these: the blocks in it may still be hidden, each by its own answer); in sight again, about to ask.
constexpr u32 Hidden = 1, Parted = 3, Asks = 4, AsksFirst = 5, AsksSoon = 7;
// It takes an answer (rcx = the pixels, rax = how few are none, r12 = the block): cmp rcx, rax;
// jbe hidden. A hidden block's, and one's in sight.
struct Verdict {
    u64 at, hidden;
};
constexpr Verdict Verdicts[]{{0x2287b57, 0x2287ed8}, {0x2287ca2, 0x2287e23}};
constexpr size_t VerdictCompare = 3, VerdictLength = 9;
// After it has gone through them: cmp byte ptr [r13 + 0x9a], 0; jne. r13 = their owner, [rbp -
// 0x90] = this frame's camera. The owner: whether any of this is on, the tree, a plain list of
// groups with answers of their own (first, end; none in the areas we have seen), and its frame.
constexpr u64 AfterRva = 0x2285528;
constexpr u8 After[]{0x41, 0x80, 0xbd, 0x9a, 0x00, 0x00, 0x00, 0x00, 0x75, 0x23};
constexpr size_t AfterReplayed = 8;
constexpr u64 OwnerOn = 0x9a, OwnerTree = 0x90, OwnerFirst = 0x128, OwnerEnd = 0x130,
              OwnerFrame = 0x178;
constexpr u64 GroupState = 0x40;
constexpr u32 GroupInSight = 4;
// The camera's place in the world: right, up, ahead, position (four floats each).
constexpr u64 CameraAxes = 0x50;
// Its projection (0x21aa6c0 makes it): the scales across and up, and the picture's shift across and up.
constexpr u64 CameraAcross = 0x90, CameraUp = 0xa4, CameraAcrossShift = 0xb0, CameraUpShift = 0xb4;

template <class T>
T Read(VAddr at) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(at), sizeof(value));
    return value;
}
template <class T>
void Write(VAddr at, T value) {
    std::memcpy(reinterpret_cast<void*>(at), &value, sizeof(value));
}

HiddenScenery::Blocks blocks;

// Log builds only.
struct Stats {
    u64 frames{}, visited{}, hidden{}, shown{}, groups{}, answers{}, late{}, late_pixels{},
        late_big{};
    std::array<u64, 8> age{};
};
Stats stats;

void PS4_SYSV_ABI TakesAnswer(VAddr block, u64 pixels) {
    const auto& b = blocks.Answered(block);
    if constexpr (Common::Log::Enabled) {
        // Was it left out in the very frame that found it in sight?
        const u32 now = blocks.Frame() + 1, age = now - b.answered;
        ++stats.answers;
        ++stats.age[b.answered ? std::clamp(age, 1u, 7u) : 0];
        const u32 back = b.left_out_at - b.answered;
        if (b.answered && pixels > 10 && back < 64 && (b.left_out >> back & 1)) {
            const u64 seen = pixels - std::min(pixels, HiddenScenery::CounterPairs *
                                                           HiddenScenery::CounterStep);
            ++stats.late;
            stats.late_pixels += seen;
            stats.late_big += seen > 400;
        }
    }
}

template <class Reader, class Writer>
struct Walk {
    const Reader& read;
    const Writer& write;
    HiddenScenery::VisibilityHold hold;
    u32 left{20000};

    void Go(VAddr block, u32 depth, bool show = false) {
        if (write(block, BlockHigh + sizeof(HiddenScenery::Vec)).empty())
            return;
        const auto state = Read<u32>(block + BlockState);
        const s32 shown_to = (show || state == Hidden) ? Read<s32>(block + BlockShownTo) : 0;
        if (!show && (state == Hidden || state == Asks || state == AsksFirst || state == AsksSoon)) {
            auto& b = blocks.Visit(block, Read<VAddr>(block + BlockQuestion) != 0);
            if (state == Hidden && hold.NeedsCheck(shown_to)) {
                const HiddenScenery::Box box{Read<HiddenScenery::Vec>(block + BlockLow),
                                             Read<HiddenScenery::Vec>(block + BlockHigh)};
                show = !blocks.StaysHidden(b, box);
            }
            if constexpr (Common::Log::Enabled) {
                const bool expired = state == Hidden && shown_to <= hold.frame;
                const bool out = expired && !show;
                stats.shown += expired && show;
                ++stats.visited;
                stats.hidden += out;
                const u32 gap = blocks.Frame() - b.left_out_at;
                b.left_out = (gap < 64 ? b.left_out << gap : 0) | u64(out);
                b.left_out_at = blocks.Frame();
            }
        }
        // Showing a hidden parent must also show every descendant in this frame, and in the next:
        // that one's walk may not get its pin.
        if (show && hold.NeedsCheck(shown_to))
            Write<s32>(block + BlockShownTo, hold.until);
        if (depth < 24 && (show || state == Parted || state == Asks || state == AsksFirst)) {
            HiddenScenery::VisitPointers(Read<VAddr>(block + BlockInner),
                                         Read<VAddr>(block + BlockInnerEnd), left, read,
                                         [&](VAddr child) { Go(child, depth + 1, show); });
        }
    }
};

void PS4_SYSV_ABI AfterBlocks(VAddr owner, VAddr camera) {
    using namespace HiddenScenery;
    // One nonblocking mapping pin for the entire walk. Never keep a guest
    // pointer to dereference on another frame, even across a live toggle.
    const bool walked = Core::Memory::Instance()->TryVisitCpuRanges([&](auto read, auto write) {
        // (The camera is the calling function's, on the game's stack: no mapped range, but alive.)
        if (!camera || read(owner, OwnerFrame + sizeof(u32)).empty() || !Read<u8>(owner + OwnerOn))
            return false;
        static u32 last_activation{};
        static VAddr last_owner{};
        const u32 current = activation.load(std::memory_order_relaxed);
        if (current != last_activation || owner != last_owner) {
            blocks.Invalidate();
            last_activation = current;
            last_owner = owner;
        }
        const auto axis = [&](u32 row) { return Read<Vec>(camera + CameraAxes + row * 16); };
        // With a headset the eyes' own angles, from the renderer. The flat screen shows what this
        // camera sees.
        const Reach seen = VR::HasHeadset()
                               ? reach.Load()
                               : ReachOf(Read<float>(camera + CameraAcross), Read<float>(camera + CameraUp),
                                         Read<float>(camera + CameraAcrossShift),
                                         Read<float>(camera + CameraUpShift));
        blocks.Finish({.at = axis(3), .right = axis(0), .up = axis(1), .ahead = axis(2),
                       .reach = seen});
        if (const auto tree = Read<VAddr>(owner + OwnerTree))
            Walk{read, write, VisibilityHold{Read<s32>(owner + OwnerFrame)}}.Go(tree, 0);
        // Plain groups have no tracked query frame. Keep them visible.
        u32 left = 20000;
        VisitPointers(Read<VAddr>(owner + OwnerFirst), Read<VAddr>(owner + OwnerEnd), left, read,
                      [&](VAddr group) {
                          if (!write(group, GroupState + sizeof(u32)).empty() &&
                              Read<u32>(group + GroupState) == 1)
                              Write(group + GroupState, GroupInSight);
                          if constexpr (Common::Log::Enabled)
                              ++stats.groups;
                      });
        return true;
    });
    if (!walked) {
        blocks.Invalidate();
        return;
    }
    if constexpr (Common::Log::Enabled) {
        if (++stats.frames == 300) {
            LOG_INFO(Core,
                     "Skip hidden scenery: a frame: {:.1f} blocks asked about, {:.1f} hidden, {:.1f} "
                     "hidden ones shown (the view moved), {} plain groups; {} answers, {} frames old "
                     "(first: not known); {} came too late, {} pixels of theirs, {} of over 400",
                     stats.visited / 300.0, stats.hidden / 300.0, stats.shown / 300.0,
                     stats.groups / 300, stats.answers, fmt::join(stats.age, " "), stats.late,
                     stats.late_pixels, stats.late_big);
            stats = {};
        }
    }
}

u64 PS4_SYSV_ABI Answer(u64 closing, u64 pixels, u64 opening, VAddr caller, VAddr scenery) {
    if (caller != scenery || closing - opening != HiddenScenery::CounterStep ||
        pixels != HiddenScenery::CounterPairs * HiddenScenery::CounterStep)
        return pixels;
    switch (HiddenScenery::answers.Ask(closing)) {
    case HiddenScenery::Answers::Reply::Hidden:
        return 0;
    case HiddenScenery::Answers::Reply::Wait:
        return NotReady;
    default:
        if constexpr (Common::Log::Enabled) // (tests: how many pixels, for TakesAnswer)
            pixels += HiddenScenery::pixel_counts[closing % HiddenScenery::pixel_counts.size()]
                          .load(std::memory_order_relaxed);
        return pixels;
    }
}
} // namespace

void Install(VAddr base, u64 size) {
    if (!base || size < LeaveRva + sizeof(Leave))
        return;
    const auto matches = [&](u64 rva, std::span<const u8> expected) {
        bool match = false;
        Core::Memory::Instance()->TryInspectBacking(
            base + rva, expected.size(), [&](std::span<const u8> bytes) {
                match = std::memcmp(bytes.data(), expected.data(), expected.size()) == 0;
            });
        return match;
    };
    if (!matches(StoreRva, Store) || !matches(LeaveRva, Leave) ||
        !matches(SceneryReturnRva, SceneryReturn) || !matches(AfterRva, After) ||
        !std::ranges::all_of(Verdicts, [&](const Verdict& v) {
            std::array<u8, VerdictLength> code{0x48, 0x39, 0xc1, 0x0f, 0x86};
            const u32 jump = u32(v.hidden - (v.at + VerdictLength));
            std::memcpy(code.data() + 5, &jump, sizeof(jump));
            return matches(v.at, code);
        })) {
        LOG_INFO(Core, "Skip hidden scenery: not this version of the game");
        return;
    }
    constexpr size_t capacity = 4096;
    u8* const code = Hook::NearAlloc(base, size, capacity);
    if (!code)
        return;
    // A site, the rel32 jump that goes there, and how many bytes the jump replaces.
    struct Patch {
        u64 at{};
        size_t length{};
        s32 delta{};
    };
    std::array<Patch, 2 + std::size(Verdicts)> patches{};
    try {
        using namespace Xbyak::util;
        Xbyak::CodeGenerator c(capacity, code);
        void* const leave = reinterpret_cast<void*>(base + LeaveRva);
        // After the host's answer (rsi).
        const auto result = reinterpret_cast<VAddr>(c.getCurr());
        Xbyak::Label done;
        c.mov(eax, 10);
        c.cmp(rsi, -1);
        c.je(done);
        c.mov(qword[r14], rsi);
        c.xor_(eax, eax);
        c.L(done);
        c.jmp(leave, Xbyak::CodeGenerator::T_NEAR);
        constexpr u8 nothing[]{0x90}; // replayed: the store is ours, above
        void* const ask = Hook::EmitHostCallStubWith(
            c, reinterpret_cast<void*>(&Answer), nothing, sizeof(nothing), result,
            [&](Xbyak::CodeGenerator& out) {
                out.mov(rdi, qword[rcx + 8]);
                out.mov(rsi, rdx);
                out.mov(rdx, qword[rcx]);
                out.mov(rcx, qword[rbp + 8]);
                out.mov(r8, base + SceneryReturnRva);
            },
            true);
        // The setting off: the game's own two instructions (rax is the result, still to be set).
        const auto entry = reinterpret_cast<VAddr>(c.getCurr());
        static_assert(sizeof(HiddenScenery::active) == 1);
        c.mov(rax, reinterpret_cast<u64>(&HiddenScenery::active));
        c.cmp(byte[rax], 0);
        c.jne(ask);
        c.mov(qword[r14], rdx);
        c.xor_(eax, eax);
        c.jmp(leave, Xbyak::CodeGenerator::T_NEAR);
        patches[0] = {StoreRva, sizeof(Store)};
        bool fits = Hook::Rel32(base + StoreRva + 5, entry, patches[0].delta);
        // The rest runs the game's own instructions first or last, and ours only while it is on.
        const auto when_on = [&](void* ours) {
            c.push(rax);
            c.mov(rax, reinterpret_cast<u64>(&HiddenScenery::active));
            c.cmp(byte[rax], 0);
            c.pop(rax);
            c.jne(ours);
        };
        for (size_t i = 0; i < std::size(Verdicts); ++i) {
            const auto& v = Verdicts[i];
            const auto verdict = reinterpret_cast<VAddr>(c.getCurr());
            c.jbe(reinterpret_cast<void*>(base + v.hidden));
            c.jmp(reinterpret_cast<void*>(base + v.at + VerdictLength),
                  Xbyak::CodeGenerator::T_NEAR);
            constexpr u8 compare[]{0x48, 0x39, 0xc1};
            static_assert(sizeof(compare) == VerdictCompare);
            void* const note = Hook::EmitHostCallStubWith(
                c, reinterpret_cast<void*>(&TakesAnswer), compare, sizeof(compare), verdict,
                [&](Xbyak::CodeGenerator& out) {
                    out.mov(rdi, r12);
                    out.mov(rsi, rcx);
                });
            const auto taken = reinterpret_cast<VAddr>(c.getCurr());
            when_on(note);
            c.cmp(rcx, rax);
            c.jmp(reinterpret_cast<void*>(verdict), Xbyak::CodeGenerator::T_NEAR);
            patches[2 + i] = {v.at, VerdictLength};
            fits &= Hook::Rel32(base + v.at + 5, taken, patches[2 + i].delta);
        }
        void* const check = Hook::EmitHostCallStubWith(
            c, reinterpret_cast<void*>(&AfterBlocks), After, AfterReplayed,
            base + AfterRva + AfterReplayed, [&](Xbyak::CodeGenerator& out) {
                out.mov(rdi, r13);
                out.mov(rsi, qword[rbp - 0x90]);
            });
        const auto after = reinterpret_cast<VAddr>(c.getCurr());
        when_on(check);
        for (size_t i = 0; i < AfterReplayed; ++i)
            c.db(After[i]);
        c.jmp(reinterpret_cast<void*>(base + AfterRva + AfterReplayed),
              Xbyak::CodeGenerator::T_NEAR);
        patches[1] = {AfterRva, AfterReplayed};
        fits &= Hook::Rel32(base + AfterRva + 5, after, patches[1].delta);
        if (!fits)
            return;
        c.ready();
        Hook::FlushCode(code, c.getSize());
    } catch (const Xbyak::Error&) {
        return;
    }
    for (const auto& patch : patches) {
        if (!Hook::MakeWritable(reinterpret_cast<u8*>(base + patch.at), patch.length))
            return;
    }
    for (const auto& patch : patches) {
        auto* const site = reinterpret_cast<u8*>(base + patch.at);
        std::memset(site, 0x90, patch.length);
        site[0] = 0xe9;
        std::memcpy(site + 1, &patch.delta, sizeof(patch.delta));
        Hook::FlushCode(site, patch.length);
    }
    HiddenScenery::hooked.store(true, std::memory_order_release);
    LOG_INFO(Core, "Skip hidden scenery: the game's check asks us (vr.ini skip_hidden)");
}

} // namespace VR::Bloodborne::Occlusion
