// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <utility>
#include <unistd.h>
#include <string>
#include <string_view>
#include <vector>
#include <sched.h>

// Opt-in layout for CPUs with at least three separate last-level cache groups.
// Keep the rendering workers together, with the game on a different cache.
namespace Linux {
struct CoreLayout {
    std::array<cpu_set_t, 3> render{}; // one core (its two hardware threads) each
    cpu_set_t main{};                  // the game's main threads
    cpu_set_t original{};
    cpu_set_t rest{};                  // every other thread
};

// `groups`: the cores by last cache, the best group first, each core a list of its hardware
// threads. False where a group to spare is missing: under three groups, or under three cores in
// the first one.
inline bool MakeCoreLayout(const std::vector<std::vector<std::vector<int>>>& groups,
                           CoreLayout& out) {
    if (groups.size() < 3 || groups[0].size() < 3) {
        return false;
    }
    out = {};
    for (std::size_t g = 0; g < groups.size(); ++g) {
        if (groups[g].empty()) return false;
        for (std::size_t c = 0; c < groups[g].size(); ++c) {
            if (groups[g][c].empty()) return false;
            for (const int cpu : groups[g][c]) {
                if (cpu < 0 || cpu >= CPU_SETSIZE || CPU_ISSET(cpu, &out.original)) return false;
                CPU_SET(cpu, &out.original);
                if (g == 0) {
                    // (Larger groups: the cores past the third are left to the third thread.)
                    CPU_SET(cpu, &out.render[std::min<std::size_t>(c, 2)]);
                } else {
                    CPU_SET(cpu, &out.rest);
                    if (g == 1) {
                        CPU_SET(cpu, &out.main);
                    }
                }
            }
        }
    }
    return true;
}

// The system's cores for MakeCoreLayout. Empty when they cannot be read, or when this process may
// not use all of them (taskset, a container): whoever set that has a layout of their own.
inline std::vector<std::vector<std::vector<int>>> ReadCoreGroups() {
    const auto read = [](int cpu, const char* name) {
        char path[128], text[256]{};
        std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/%s", cpu, name);
        if (std::FILE* const file = std::fopen(path, "re")) {
            if (std::fgets(text, sizeof(text), file) == nullptr) {
                text[0] = 0;
            }
            std::fclose(file);
        }
        return std::string{text};
    };
    cpu_set_t allowed;
    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0 ||
        CPU_COUNT(&allowed) != sysconf(_SC_NPROCESSORS_ONLN)) {
        return {};
    }
    struct Group {
        std::string cache;
        long best{};
        std::vector<std::pair<std::string, std::vector<int>>> cores;
    };
    std::vector<Group> groups;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        if (!CPU_ISSET(cpu, &allowed)) continue;
        const std::string core = read(cpu, "topology/thread_siblings_list");
        if (core.empty() || core.back() != '\n') {
            return {};
        }
        const std::string cache = read(cpu, "cache/index3/shared_cpu_list");
        if (cache.empty() || cache.back() != '\n' || read(cpu, "cache/index3/level") != "3\n") {
            return {};
        }
        auto group = std::ranges::find(groups, cache, &Group::cache);
        if (group == groups.end()) {
            group = groups.insert(groups.end(), Group{cache, 0, {}});
        }
        // What the firmware says the core can reach; the same for all where it says nothing.
        group->best = std::max(group->best, std::atol(read(cpu, "acpi_cppc/highest_perf").c_str()));
        auto& cores = group->cores;
        auto place = std::ranges::find(cores, core, &std::pair<std::string, std::vector<int>>::first);
        if (place == cores.end()) {
            place = cores.insert(cores.end(), {core, {}});
        }
        place->second.push_back(cpu);
    }
    std::ranges::stable_sort(groups, std::greater{}, &Group::best);
    std::vector<std::vector<std::vector<int>>> out;
    for (auto& group : groups) {
        auto& cores = out.emplace_back();
        for (auto& core : group.cores) {
            cores.push_back(std::move(core.second));
        }
    }
    return out;
}

inline const CoreLayout* Layout() {
    static const CoreLayout* const layout = []() -> const CoreLayout* {
        const char* const value = std::getenv("BBVR_RENDER_L3");
        const char* const any = std::getenv("VR_ANY_CORE");
        if (!value || std::string_view(value) != "1" || (any && *any == '1')) return nullptr;
        static CoreLayout made;
        return MakeCoreLayout(ReadCoreGroups(), made) ? &made : nullptr;
    }();
    return layout;
}

// Leave a custom thread affinity alone, including on graphics restart.
// New threads inherit their creator's mask, so recognize our own subsets.
inline bool HasLayoutMask(const CoreLayout& layout, bool allow_original) {
    cpu_set_t current{};
    if (sched_getaffinity(0, sizeof(current), &current) != 0) return false;
    if ((allow_original && CPU_EQUAL(&current, &layout.original)) ||
        CPU_EQUAL(&current, &layout.rest) || CPU_EQUAL(&current, &layout.main)) return true;
    for (const auto& set : layout.render) {
        if (CPU_EQUAL(&current, &set)) return true;
    }
    return false;
}

inline void PlaceThisThread(std::string_view name) {
    const auto* layout = Layout();
    if (!layout || !HasLayoutMask(*layout, true)) return;
    const cpu_set_t* set = &layout->rest;
    if (name == "fast:StageB") set = &layout->render[0];
    else if (name == "shadPS4:GpuCommandProcessor") set = &layout->render[1];
    else if (name == "fast:Recorder") set = &layout->render[2];
    else if (name == "Game:Main" || name == "GXRenderThread") set = &layout->main;
    sched_setaffinity(0, sizeof(*set), set);
}

inline void ReleaseThisThread() {
    const auto* layout = Layout();
    if (layout && HasLayoutMask(*layout, false)) {
        sched_setaffinity(0, sizeof(layout->original), &layout->original);
    }
}
} // namespace Linux
