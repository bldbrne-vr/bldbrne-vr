// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <thread>

#include "common/logging/log.h"
#include "core/vr/bloodborne_coop.h"
#include "core/vr/hook_util.h"

namespace VR::Bloodborne {
namespace {

using Hook::Plausible;
using Hook::Read;

u8* g_coop_base = nullptr;
bool g_coop_log = false;

// 1.09 (CUSA03173). CSNetworkFlowStep::STEP_OfflineMode (0x1E57170) goes on to STEP_OnlineMode
// only while the online-state object says: [+8] != 0, and none of [+0x9F8] (signed out),
// [+0x9F6] (the LAN lost) and [+0xA50] is set. It then sets [flow + 0x1590] = 1.
constexpr u64 OnlineStateRva = 0x553B120; // a pointer
constexpr u64 NetFlowRva = 0x5556678;     // a pointer; +0x1590: online mode, +0x1591

s64 NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// VR_COOP_LOG=1: the game's own online state, logged when it changes (at most every 0.5 s).
void LogOnlineState() {
    static s64 next_ns = 0;
    static std::array<u8, 24> last{};
    static bool first = true;
    const s64 now = NowNs();
    if (now < next_ns) {
        return;
    }
    next_ns = now + 200'000'000;
    const u8* const state = Read<u8*>(g_coop_base + OnlineStateRva);
    const u8* const flow = Read<u8*>(g_coop_base + NetFlowRva);
    std::array<u8, 24> v{};
    if (Plausible(state)) {
        v[0] = 1;
        v[1] = state[8];
        v[2] = state[0x9F5];
        v[3] = state[0x9F6];
        v[4] = state[0x9F7];
        v[5] = state[0x9F8];
        v[6] = state[0x9F9];
        v[7] = state[0xA05];
        v[8] = state[0xA50];
        // SprjSessionManager-like update (0x1489CC0): [+8] = inner[+0x29] while [+0xCE8] and
        // [+0xA] are set; inner = [[+0x10] + 0x20].
        v[12] = state[9];
        v[13] = state[0xA];
        v[14] = state[0xCE8];
        v[15] = state[0xCE9];
        const u8* const sub = Read<u8*>(state + 0x10);
        const u8* const inner = Plausible(sub) ? Read<u8*>(sub + 0x20) : nullptr;
        if (Plausible(inner)) {
            v[16] = 1;
            v[17] = inner[0x29];
            v[18] = inner[0xD2];
            v[19] = inner[0xD3];
            v[20] = inner[0xD4];
            v[21] = inner[0xC]; // its step counter (0x1493360 sets [+0x29] and moves it on)
            v[22] = inner[0x28];
            v[23] = inner[0xD5];
        }
    }
    if (Plausible(flow)) {
        v[9] = 1;
        v[10] = flow[0x1590];
        v[11] = flow[0x1591];
    }
    if (!first && v == last) {
        return;
    }
    first = false;
    last = v;
    LOG_INFO(Core,
             "VR coop: the game's online state: object {} [+8]={} LAN on/off {}/{} sign in/out "
             "{}/{} [+9F9]={} [+A05]={:#x} [+A50]={} | flow {} online mode {} [+1591]={}",
             v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11]);
    LOG_INFO(Core,
             "VR coop: ... [+9]={} [+A]={} [+CE8]={} [+CE9]={} | inner {} [+29]={} [+D2]={} [+D3]={} "
             "[+D4]={} step [+C]={} [+28]={} [+D5]={}",
             v[12], v[13], v[14], v[15], v[16], v[17], v[18], v[19], v[20], v[21], v[22], v[23]);
    if (Plausible(state)) {
        // ss.info is read for sell region [+0x9E8] (<gameurl%u>) and the language table's entry.
        LOG_INFO(Core, "VR coop: ... region [+9E8]={} language index {}", Read<u32>(state + 0x9E8),
                 Read<u32>(g_coop_base + 0x55992F0));
    }
}

// ---- VR_COOP_TRACE=1: read-only looks at the game's ss.info parser (0x1EB65E0) ------------------
// Its body argument (rsi) is a string object: data at +8 (in place under 16 bytes), size at +0x18,
// capacity at +0x20. 0x1ECB390 looks one API's address up in it: (heap, body, region, api, out).
constexpr u64 ParseSsRva = 0x1EB65E0;
constexpr u64 ApiUrlRva = 0x1ECB390;
constexpr size_t Prologue = 20; // push rbp; mov rbp, rsp; 5 pushes; sub rsp, imm32
constexpr std::array<u8, 16> PrologueHead = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56,
                                             0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81, 0xEC};
std::unique_ptr<Xbyak::CodeGenerator> g_trace_code;
std::array<std::array<u8, Prologue>, 2> g_trace_saved{};

std::string BodyText(const u8* body, size_t from, size_t count) {
    const u64 size = Read<u64>(body + 0x18);
    const u64 cap = Read<u64>(body + 0x20);
    const u8* const data = cap >= 0x10 ? Read<u8*>(body + 8) : body + 8;
    std::string out;
    if (!Plausible(data, 1) || size > 0x1000000) {
        return "(unreadable)";
    }
    for (size_t i = from; i < size && i < from + count; ++i) {
        const u8 c = data[i];
        out += c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '.';
    }
    return out;
}

void PS4_SYSV_ABI OnParseSs(u8* heap, u8* body, const u32* region, const u32* lang) {
    LOG_INFO(Core, "VR coop: TRACE ss.info parse: {} bytes (capacity {}), region {} lang {}: '{}'",
             Read<u64>(body + 0x18), Read<u64>(body + 0x20), region != nullptr ? *region : 0,
             lang != nullptr ? *lang : 0, BodyText(body, 0, 120));
    // VR_COOP_TRACE_DUMP=<file>: the text as the parser got it (after the game's own decoding).
    if (const char* path = std::getenv("VR_COOP_TRACE_DUMP"); path != nullptr && *path != 0) {
        const u64 size = Read<u64>(body + 0x18);
        const u8* const data = Read<u64>(body + 0x20) >= 0x10 ? Read<u8*>(body + 8) : body + 8;
        if (Plausible(data, 1) && size < 0x1000000) {
            std::ofstream(path, std::ios::binary | std::ios::app)
                .write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        }
    }
}

void PS4_SYSV_ABI OnApiUrl(u8* heap, u8* body, u64 region, u64 api) {
    static int logged = 0;
    if (logged < 80) {
        ++logged;
        LOG_INFO(Core, "VR coop: TRACE ss.info api {} for region {} in {} bytes", api & 0xFFFFFFFF,
                 region & 0xFFFFFFFF, Read<u64>(body + 0x18));
    }
}

void InstallTrace(u8* module) {
    const std::array<std::pair<u64, void*>, 2> sites = {
        std::pair<u64, void*>{ParseSsRva, reinterpret_cast<void*>(&OnParseSs)},
        std::pair<u64, void*>{ApiUrlRva, reinterpret_cast<void*>(&OnApiUrl)}};
    try {
        g_trace_code = std::make_unique<Xbyak::CodeGenerator>(4096);
        for (size_t i = 0; i < sites.size(); ++i) {
            u8* const site = module + sites[i].first;
            if (std::memcmp(site, PrologueHead.data(), PrologueHead.size()) != 0 ||
                !Hook::MakeWritable(site, Prologue)) {
                LOG_WARNING(Core, "VR coop: TRACE not installed at {:#x}", sites[i].first);
                continue;
            }
            std::memcpy(g_trace_saved[i].data(), site, Prologue);
            void* const stub = Hook::EmitHostCallStubWith(
                *g_trace_code, sites[i].second, g_trace_saved[i].data(), Prologue,
                reinterpret_cast<u64>(site + Prologue), [](Xbyak::CodeGenerator&) {});
            Hook::WriteJump(site, Prologue, stub);
            LOG_INFO(Core, "VR coop: TRACE installed at {:#x}", sites[i].first);
        }
        g_trace_code->ready();
    } catch (const Xbyak::Error& error) {
        LOG_ERROR(Core, "VR coop: TRACE code emission failed ({})", error.what());
    }
}

} // namespace

void InstallCoop(u64 base, u64 size) {
    g_coop_base = reinterpret_cast<u8*>(base);
    const char* log = std::getenv("VR_COOP_LOG");
    g_coop_log = log != nullptr && std::strcmp(log, "0") != 0;
    if (g_coop_log) {
        LOG_INFO(Core, "VR coop: TRIAL build, VR_COOP_LOG on (base {:#x}, size {:#x})", base, size);
        // The title screen has no main player (no CoopTick): a watcher thread reads the same
        // long-lived objects there. Reads only; a log line may be a frame stale.
        std::thread([] {
            for (;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                LogOnlineState();
            }
        }).detach();
    }
    if (const char* trace = std::getenv("VR_COOP_TRACE"); trace != nullptr && std::strcmp(trace, "0") != 0) {
        InstallTrace(g_coop_base);
    }
}

void CoopTick(u8* chr) {
    if (g_coop_base == nullptr || chr == nullptr) {
        return;
    }
    // VR_COOP_LOG=1: every character within 8 m whose HP changed (its id, entity handle, HP), so
    // two players' logs can be laid side by side: does a hit on one side show on the other?
    if (g_coop_log) {
        static s64 next_ns = 0;
        static std::array<std::pair<u32, s32>, 64> seen{};
        const s64 now = NowNs();
        if (now >= next_ns) {
            next_ns = now + 250'000'000;
            const u8* const mgr = Read<u8*>(g_coop_base + 0x553E878);
            const u8* const my_ctrl = Read<u8*>(chr + 0x58);
            const u8* const info = Plausible(mgr) ? Read<u8*>(mgr + 0x08) : nullptr;
            if (Plausible(my_ctrl) && Plausible(info)) {
                const int blocks = std::clamp(Read<s32>(info + 0x18) + 2, 0, 64);
                for (int b = 0; b < blocks; ++b) {
                    const u8* const set = Read<u8*>(mgr + 0x850 + 8 * b);
                    if (!Plausible(set)) {
                        continue;
                    }
                    const int count = std::clamp(Read<s32>(set), 0, 4096);
                    const u8* const entries = Read<u8*>(set + 0x08);
                    for (int i = 0; Plausible(entries) && i < count; ++i) {
                        const u8* const other = Read<u8*>(entries + 0x38 * i);
                        if (!Plausible(other) || other == chr) {
                            continue;
                        }
                        const u8* const ctrl = Read<u8*>(other + 0x58);
                        const u8* const bag = Read<u8*>(other + 0x3B0);
                        const u8* const data = Plausible(bag) ? Read<u8*>(bag + 0x20) : nullptr;
                        if (!Plausible(ctrl) || !Plausible(data)) {
                            continue;
                        }
                        const float dx = Read<float>(ctrl + 0x9C) - Read<float>(my_ctrl + 0x9C);
                        const float dz = Read<float>(ctrl + 0xBC) - Read<float>(my_ctrl + 0xBC);
                        if (dx * dx + dz * dz > 64.0f) {
                            continue;
                        }
                        const u32 handle = Read<u32>(other + 0x08);
                        const s32 hp = Read<s32>(data + 0xF8);
                        auto& slot = seen[handle % seen.size()];
                        if (slot.first != handle || slot.second != hp) {
                            LOG_INFO(Core, "VR coop: HP c{:04d} handle {:#x} {} (was {}) {:.1f} m away",
                                     Read<s32>(other + 0x74), handle, hp,
                                     slot.first == handle ? slot.second : -1,
                                     std::sqrt(dx * dx + dz * dz));
                            slot = {handle, hp};
                        }
                    }
                }
            }
        }
    }
    // VR_COOP_FORCE_ONLINE=1 (an experiment): the flag CSNetworkFlowStep waits for, set by hand.
    static const bool force = [] {
        const char* v = std::getenv("VR_COOP_FORCE_ONLINE");
        return v != nullptr && std::strcmp(v, "0") != 0;
    }();
    if (force) {
        u8* const state = Read<u8*>(g_coop_base + OnlineStateRva);
        if (Plausible(state) && state[8] == 0) {
            state[8] = 1;
            LOG_INFO(Core, "VR coop: EXPERIMENT the online state's [+8] set to 1");
        }
    }
}

} // namespace VR::Bloodborne
