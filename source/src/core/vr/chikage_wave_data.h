// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include "core/vr/chikage.h"
#include "core/vr/kos_lights_data.h"

namespace VR::Chikage {
// All three rows are private. Validate every input before installing any of them.
inline bool AddWaveRows(std::vector<std::uint8_t>& archive) {
    using namespace KosLights;
    struct Source { std::u16string_view name; s32 from, to; std::size_t size; };
    constexpr std::array<Source, 3> sources{{
        {u"BehaviorParam_PC.param", 103200400, WaveBehavior, 32},
        {u"Bullet.param", 940, WaveBullet, 160},
        {u"AtkParam_Pc.param", 3200400, WaveAttack, 164},
    }};
    std::array<Entry, 3> entries{};
    std::array<std::vector<u8>, 3> params{};
    if (archive.size() > UINT32_MAX) return false;
    u64 final_size = archive.size();
    for (std::size_t i = 0; i < sources.size(); ++i) {
        const auto& src = sources[i];
        const auto entry = FindBnd4Named(archive, src.name);
        if (!entry) return false;
        const auto param = EntryData(archive, *entry);
        std::string why;
        const auto rows = ParamRows(param, why);
        if (!rows || HasRow(*rows, src.to)) return false;
        const auto found = std::find_if(rows->begin(), rows->end(),
            [&](const Row& row) { return row.id == src.from; });
        if (found == rows->end()) return false;
        auto end = static_cast<u64>(param.size());
        for (const auto& row : *rows) {
            if (row.data > found->data) end = std::min(end, row.data);
            if (row.name > found->data) end = std::min(end, row.name);
        }
        if (end - found->data != src.size) return false;
        // AppendRow adds one 24-byte row header. Reject unrepresentable archive offsets
        // before allocating the replacement, including on a large modded archive.
        final_size = ((final_size + 15) & ~u64{15}) + param.size() + 24 + src.size;
        if (final_size > UINT32_MAX) return false;
        u32 strings{};
        if (!ReadAt(param, 0, strings) || strings > UINT32_MAX - 24) return false;
        auto bytes = param.subspan(found->data, src.size);
        std::vector<u8> row(bytes.begin(), bytes.end());
        if (i == 0) {
            PutAt<s32>(row, 0, 200);  // Chikage variation and private judge
            PutAt<s32>(row, 4, 890);
            row[9] = 1;
            PutAt<s32>(row, 12, WaveBullet);
            PutAt<s32>(row, 20, 0);  // the sword swing already paid stamina
        } else if (i == 1) {
            PutAt<s32>(row, 0, WaveAttack);
            PutAt<s32>(row, 4, FlingFfx);
            PutAt<s32>(row, 8, FlingFfx);
            PutAt<s32>(row, 12, -1);
            PutAt<float>(row, 16, 0.24f);
            PutAt<float>(row, 20, 3.0f);
            for (auto offset : {40, 52, 56}) PutAt<float>(row, offset, 12.5f);
            PutAt<float>(row, 68, 0.20f);
            PutAt<s32>(row, 104, -1); // no child projectile
            PutAt<u16>(row, 128, 1);
            PutAt<std::int16_t>(row, 130, 0); // no homing
        } else {
            // Player projectile attack. Ten percent motion value before defenses,
            // modest posture damage, no knockback, hit stop or object destruction.
            for (auto offset : {62, 64, 66, 68, 70, 78}) PutAt<u16>(row, offset, 10);
            PutAt<float>(row, 16, 0.f);
            PutAt<float>(row, 20, 0.f);
            PutAt<u16>(row, 98, 0);
            row[114] = 1;
        }
        auto added = AppendRow(param, src.to, row, why);
        if (!added) return false;
        entries[i] = *entry;
        params[i] = std::move(*added);
    }
    archive.reserve(final_size);
    for (std::size_t i = 0; i < params.size(); ++i) {
        archive.resize((archive.size() + 15) / 16 * 16);
        const auto header = entries[i].header;
        PutAt<u32>(archive, header + 24, static_cast<u32>(archive.size()));
        PutAt<s64>(archive, header + 8, static_cast<s64>(params[i].size()));
        PutAt<s64>(archive, header + 16, static_cast<s64>(params[i].size()));
        archive.insert(archive.end(), params[i].begin(), params[i].end());
    }
    return true;
}
} // namespace VR::Chikage
