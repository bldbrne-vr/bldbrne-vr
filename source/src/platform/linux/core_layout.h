// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>
#include <sched.h>

// A core for each of the renderer's three threads, on processors whose cores share their last cache
// in groups (Ryzen: three or four cores each). These threads pass every draw to each other and are
// busy all the time. Moved to another group, as the scheduler does some hundred times a second,
// they begin with a cold cache; here they keep one group to themselves, the game's own two main
// threads keep to a second one, and everything else stays out of the first.
// (Ryzen 9 3900X, Yharnam, 3640 draws a frame, 2026-12-13: 88 -> 99 fps, p99 14.2 -> 12.1 ms.)
// VR_CORE_LAYOUT=0: off, for A/B tests.
namespace Linux {
struct CoreLayout {
    std::array<cpu_set_t, 3> render{}; // one core (its two hardware threads) each
    cpu_set_t main{};                  // the game's main threads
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
        for (std::size_t c = 0; c < groups[g].size(); ++c) {
            for (const int cpu : groups[g][c]) {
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
    if (sched_getaffinity(0, sizeof(allowed), &allowed) != 0) {
        return {};
    }
    struct Group {
        std::string cache;
        long best{};
        std::vector<std::pair<std::string, std::vector<int>>> cores;
    };
    std::vector<Group> groups;
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        const std::string core = read(cpu, "topology/thread_siblings_list");
        if (core.empty()) { // past the last one, or switched off
            continue;
        }
        const std::string cache = read(cpu, "cache/index3/shared_cpu_list");
        if (cache.empty() || !CPU_ISSET(cpu, &allowed)) {
            return {};
        }
        auto group = std::ranges::find(groups, cache, &Group::cache);
        if (group == groups.end()) {
            group = groups.insert(groups.end(), Group{cache});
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

// Puts the calling thread where its name belongs. Called as each thread takes its name, first by
// the main thread, so the ones it starts begin outside the reserved group.
inline void PlaceThisThread(std::string_view name) {
    static const CoreLayout* const layout = []() -> const CoreLayout* {
        const char* const value = std::getenv("VR_CORE_LAYOUT");
        static CoreLayout made;
        return !(value && *value == '0') && MakeCoreLayout(ReadCoreGroups(), made) ? &made : nullptr;
    }();
    if (layout == nullptr) {
        return;
    }
    name = name.substr(0, 15); // as the system shows it: longer names are cut
    const cpu_set_t& set = name == "fast:StageB"                           ? layout->render[0]
                           : name == "shadPS4:GpuComm"                     ? layout->render[1]
                           : name == "fast:Recorder"                       ? layout->render[2]
                           : name == "Game:Main" || name == "GXRenderThread" ? layout->main
                                                                           : layout->rest;
    sched_setaffinity(0, sizeof(set), &set);
}

// Every core again, for a program this thread is about to become.
inline void ReleaseThisThread() {
    cpu_set_t all;
    CPU_ZERO(&all);
    for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu) {
        CPU_SET(cpu, &all);
    }
    sched_setaffinity(0, sizeof(all), &all); // (the kernel leaves out those that do not exist)
}
} // namespace Linux
