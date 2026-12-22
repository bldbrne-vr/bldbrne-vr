// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <cstdint>
#include <cstring>

namespace VR::BossTarget {
constexpr std::uintptr_t MenuRva = 0x5562878;
// Retail damage HUD compares ChrIns+8 against three handles at menu+165c, stride 14 hex.
inline bool Verified(const std::uint8_t* module, std::uint64_t size) {
    constexpr std::uint8_t load[] = {0x8b,0x47,0x08,0xb9,0x5c,0x16,0,0,0x48,0x03,0x0d,0xa4,0x3d,0xb3,0x03};
    constexpr std::uint8_t loop[] = {0x83,0xfa,2,0x7f,0x0f,0xff,0xc2,0x39,1,0x48,0x8d,0x49,0x14,0x75,0xf1};
    return module && size >= MenuRva + sizeof(void*) &&
           !std::memcmp(module + 0x1a2eac5, load, sizeof(load)) &&
           !std::memcmp(module + 0x1a2eae0, loop, sizeof(loop));
}

// Boss actors with shared health, hidden phases or ordinary lookalikes.
// NpcParam rows distinguish the Forbidden Woods encounter from the roaming Shadows.
constexpr bool SpecialBossRow(int npc) {
    switch (npc) {
    case 210020: // Witch of Hemwick
    case 212700: case 212710: case 212720: // Shadows of Yharnam
    case 250080: case 257010: // Celestial Emissary, small and giant
    case 403000: case 403010: case 403020: case 403030: case 403050: // Living Failures
        return true;
    default:
        return false;
    }
}

// MSB + ReferDamageToEntity. Match the owner of the shared HP, never a nearby mob.
constexpr std::uint32_t Owner(std::uint32_t npc) {
    switch (npc) {
    case 271000:
        return 272000;
    case 451000:
        return 451001;
    case 454000:
        return 454100;
    case 507100:
        return 507000;
    case 250080:
        return 257010;
    case 403000:
    case 403010:
    case 403020:
    case 403030:
        return 403050;
    case 551000:
        return 551000;
    case 507000:
        return 507000;
    default:
        return 0;
    }
}
} // namespace VR::BossTarget
