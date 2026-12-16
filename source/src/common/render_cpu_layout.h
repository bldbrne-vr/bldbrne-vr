// SPDX-License-Identifier: GPL-2.0-or-later
// Windows experiment based on mkooner's shared-cache placement in bldbrne-vr/bldbrne-vr#49.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>

namespace Common::RenderCpu {
struct Cpu {
    std::uint32_t id;
    std::uint8_t core, cache, node, efficiency;
};

// One logical processor per physical core, even if SMT siblings are interleaved.
// Leave the other cores and every other thread to the OS. Ambiguous topologies
// or hybrid CPUs keep the normal performance-core preference.
using Plan = std::array<std::uint32_t, 3>;

// Its cores on more than one last-level cache (an AMD CPU of two or more chiplets): the only
// CPUs the placement is on for by default (BBVR_RENDER_L3 unset). One shared L3 (every Intel
// CPU, a one-chiplet Ryzen) gains no cache locality from it.
inline bool SplitCache(std::span<const Cpu> cpus) {
    for (const auto& cpu : cpus) {
        if (cpu.cache != cpus.front().cache) return true;
    }
    return false;
}

// Physical cores (SMT siblings share a core index).
inline std::size_t PhysicalCores(std::span<const Cpu> cpus) {
    std::size_t count = 0;
    for (std::size_t i = 0; i < cpus.size(); ++i) {
        bool first = true;
        for (std::size_t j = 0; j < i && first; ++j) first = cpus[j].core != cpus[i].core;
        count += first;
    }
    return count;
}

// On by itself: a split L3 and at least eight cores (the user, 2026-12-16), so that the three
// render workers never take half of a six-core CPU (a Ryzen 5 3600's whole second L3 group)
// from the game's own threads. Forced on (BBVR_RENDER_L3=1), Choose's six cores still apply.
inline bool AutoEligible(std::span<const Cpu> cpus) {
    return SplitCache(cpus) && PhysicalCores(cpus) >= 8;
}
inline std::optional<Plan> Choose(std::span<const Cpu> cpus) {
    if (cpus.empty() || cpus.size() > 64) return {};
    std::array<Cpu, 64> distinct{};
    std::size_t count = 0;
    for (std::size_t index = 0; index < cpus.size(); ++index) {
        const auto& cpu = cpus[index];
        for (const auto& prior : cpus.first(index)) {
            if (prior.id == cpu.id) return {};
        }
        if (cpu.efficiency != cpus.front().efficiency || cpu.cache == 0xff ||
            cpu.node == 0xff || cpu.core == 0xff) return {};
        std::size_t i = 0;
        for (; i < count; ++i) {
            const auto& prior = distinct[i];
            if (cpu.core != prior.core) continue;
            if (cpu.cache != prior.cache || cpu.node != prior.node) return {};
            break;
        }
        if (i == count) distinct[count++] = cpu;
    }
    if (count < 6) return {};
    // Prefer to leave core zero to the OS, but allow a three-core cache group.
    for (std::size_t start : {1u, 0u}) {
        for (std::size_t i = start; i + 2 < count; ++i) {
            Plan ids{};
            std::size_t picked = 0;
            for (std::size_t j = i; j < count; ++j) {
                if (distinct[i].cache == distinct[j].cache && distinct[i].node == distinct[j].node) {
                    ids[picked++] = distinct[j].id;
                    if (picked == ids.size()) return ids;
                }
            }
        }
    }
    return {};
}
} // namespace Common::RenderCpu
