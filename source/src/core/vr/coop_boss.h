// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include "core/memory.h"
#include "core/vr/coop_boss_table.h"

namespace VR::Coop::Boss {

// Same 2 Hz co-op pass as enemy HP. A failed pin or an unloaded repository
// simply defers reconciliation. Do not dereference anything saved last tick.
inline void Tick(std::uint8_t* base, bool supported, DifficultyPolicy policy,
                 const PartRates& rates) {
    static Tuning tuning;
    if (!supported || !base || (!policy.limb_hp && !tuning.Active()))
        return;
    Core::Memory::Instance()->TryVisitCpuRanges([&](auto read, auto write) {
        return tuning.Tick(reinterpret_cast<std::uintptr_t>(base), policy, rates, read, write);
    });
}

} // namespace VR::Coop::Boss
