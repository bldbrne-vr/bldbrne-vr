// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

// The enemies' knockdown clips (Bloodborne v1.09 files, the chr anibnds' group-0 TAE), for the
// Amygdalan Arm hook's get-up: a hooked enemy limp on the ground hands its body to the clip
// where it lies and starts to get up, so it rises on its own legs instead of the limp pose
// blending up into a standing one (core/vr/bloodborne_ragdoll.cpp ArmPhase::Down). For each chr
// that can ragdoll (ragdoll_deaths.h) with one: a2100 (else a2110), where its TAE event 226
// with arg 50 (the "down" span, from 0) ends, and the clip's last event's end; a clip down to
// its end (no get-up in it: less than 0.6 s after the span) does not count. 36 of
// 78 chrs; the rest keep the plain blend. Generated offline; do not
// hand-edit.
namespace VR::Ragdoll {

struct GetUp {
    std::int32_t chr;
    std::int32_t clip;     // the TimeAct id (group 0)
    std::uint16_t up_ms;   // the "down" span ends: it starts to get up
    std::uint16_t end_ms;  // its last event ends
};

inline constexpr std::array<GetUp, 36> GetUps{{
    {1000, 2100, 1833, 3633}, {1040, 2100, 1833, 3067}, {1050, 2110, 2167, 3067},
    {1060, 2110, 2167, 3067}, {1090, 2100, 1833, 3067}, {2000, 2100, 1833, 3067},
    {2010, 2100, 1833, 3633}, {2020, 2100, 1833, 3067}, {2050, 2100, 1833, 3067},
    {2100, 2100, 1833, 3067}, {2110, 2100, 1833, 2767}, {2170, 2100, 1833, 3067},
    {2180, 2100, 1833, 6667}, {2260, 2100, 1833, 2833}, {2330, 2100, 1833, 2833},
    {2400, 2100, 1833, 3067}, {2500, 2100, 1833, 3067}, {2600, 2100, 1833, 3067},
    {2610, 2100, 1833, 3067}, {2640, 2100, 1833, 3633}, {2700, 2100, 1833, 3067},
    {2800, 2100, 1833, 3067}, {2810, 2100, 1833, 3067}, {3010, 2110, 2167, 3067},
    {3020, 2100, 1833, 3067}, {3030, 2100, 1833, 3067}, {3040, 2100, 1833, 4167},
    {3120, 2100, 1833, 3633}, {4000, 2100, 1833, 3633}, {4010, 2100, 1900, 2833},
    {4020, 2100, 1833, 3633}, {4040, 2100, 1833, 2767}, {4120, 2100, 1833, 3633},
    {4140, 2100, 1833, 3067}, {7010, 2100, 1833, 3633}, {7500, 2100, 1833, 3067},
}};

// The enemies with the game's smallest front flinch (a2600), for the Arm's slap, and its front
// stagger (a2610). From the same files. The great beasts have neither, so a slap never interrupts
// them; the bosses that do are left out.
inline constexpr std::int32_t FlinchClip = 2600, StaggerClip = 2610;
inline constexpr std::array<std::int16_t, 86> Flinches{{
    1000, 1010, 1020, 1030, 1040, 1050, 1080, 1090, 1100, 1110, 1120, 1130, 1140, 1150, 1160,
    1170, 1190, 1210, 1220, 1230, 1240, 1250, 1260, 1290, 1300, 1400, 2000, 2010, 2020, 2030,
    2040, 2050, 2090, 2100, 2110, 2120, 2130, 2150, 2160, 2170, 2180, 2250, 2260, 2300, 2310,
    2320, 2330, 2500, 2520, 2530, 2540, 2550, 2560, 2570, 2600, 2610, 2630, 2640, 2700, 2710,
    2740, 2800, 2810, 2910, 3000, 3010, 3020, 3030, 3040, 3050, 3060, 3100, 3110, 3120, 4000,
    4010, 4020, 4040, 4080, 4100, 4120, 4130, 4140, 7000, 7010, 7500,
}};
inline bool CanFlinch(std::int32_t chr) {
    return std::binary_search(Flinches.begin(), Flinches.end(), chr);
}
// ... out of the clip it plays now: standing, moving or attacking. Never a reaction it is already in
// (that would stand a fallen one up), a ladder or a scripted scene.
constexpr bool FlinchFrom(std::int32_t clip) {
    const std::int32_t base = clip % 1'000'000;
    return clip >= 0 && (base < 2000 || (base >= 3000 && base < 4000));
}

inline const GetUp* FindGetUp(std::int32_t chr) {
    const auto it = std::lower_bound(GetUps.begin(), GetUps.end(), chr,
                                     [](const GetUp& g, std::int32_t c) { return g.chr < c; });
    return it != GetUps.end() && it->chr == chr ? &*it : nullptr;
}

} // namespace VR::Ragdoll
