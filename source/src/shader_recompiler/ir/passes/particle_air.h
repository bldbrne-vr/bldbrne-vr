// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>

#include "common/types.h"

// Lit smoke (2026-11-11: the visible next-gen items, "volumetric fog" part 1): the
// game's soft smoke, mist and dust sprites (its GXFfx soft programs) take no light from the
// lamps, fires and torches round them, so a pyre's smoke column is the same flat grey beside the
// fire as far from it. ParticleAirPass (particle_air_pass.cpp) finds, in such a program's
// fragment stage (RuntimeInfo::VrParticleAir), the vector from the fragment to the camera in
// world axes the program already interpolates for its distance fog (sqrt(a.x^2 + a.z^2) of one
// attribute, its chans 0 and 2), and adds VrParticleAir to its colour: per light of the frame's
// strongest (the lights in the air's own, Rasterizer::VrFogUpload: its lamp memory, merging and
// flashes), the game's own point-light falloff 1 / (d^2 + CoreM^2) - reach at the fragment, a
// mild forward phase, times the light's air colour; then times the smoke's own hue as an albedo.
// The alpha is untouched (the blend gives the density), so both eyes get the same light and
// nothing is noisy. Only alpha-blended draws (an additive fire or ember is its own light).
namespace Shader::Optimization::ParticleAir {

// Startup policy: with the lights in the air (vr.ini fog_light, the New graphics page's "Light
// in the air"; its lights are the ones this reads), with an upscaler or without;
// VR_PARTICLE_AIR=0|1 overrides it.
inline bool Enabled(bool vr, bool setting, const char* override_value) {
    return override_value ? override_value[0] != '0' : vr && setting;
}

// The soft particle programs of the shader archive (GXFfx*Soft*, PS_VFX_SoftTexture*). The pass
// leaves any whose fog vector it does not find as it is (with a log line). Sorted.
inline constexpr std::array<u32, 12> Programs{
    0x1587ddc9u, // GXFfxtessellateSoftMultiTexture
    0x20cee1b5u, // PS_VFX_SoftBumpTexture
    0x2e64f5c6u, // GXFfxtessSoftBumpTexture
    0x35b8197fu, // PS_VFX_SoftCheapBumpTexture
    0x3a69b784u, // GXFfxtessellateSoftMultiTexture2Sampler
    0x498c09f3u, // GXFfxtessellateSoftBumpTexture
    0x528b383cu, // PS_VFX_SoftTexture
    0x5e224cb6u, // GXFfxsoftTexture
    0x5ed27cb4u, // GXFfxtessSoftMultiTexture
    0x71c96598u, // GXFfxtessellateSoftTexture
    0xbf18ff46u, // PS_VFX_SoftCheapTexture
    0xfa0033dau, // GXFfxsoftMultiTexture2Sampler
};
static_assert(std::ranges::is_sorted(Programs));

inline constexpr bool IsParticleProgram(u64 hash) {
    return hash <= 0xffffffffull && std::ranges::binary_search(Programs, static_cast<u32>(hash));
}

// The tessellated GXFfx programs do not hand on the camera minus the fragment: their first term is
// the translation of the world-to-view matrix (-R C, dwords 19, 23 and 27 of the block), not the
// camera C (dwords 88..90). All ten in the shader cache do. Away from the world's origin that put
// every puff tens of metres off and none took any light (found 2026-12-28 in Old Yharnam, beside
// a pyre). ToCamera is what they lack, one vector a frame. The PS_VFX programs come from other
// vertex stages, which were not checked: they keep the vector they have.
inline constexpr bool FromViewTranslation(u64 hash) {
    return IsParticleProgram(hash) && hash != 0x20cee1b5u && hash != 0x35b8197fu &&
           hash != 0x528b383cu && hash != 0xbf18ff46u;
}

// C - (-R C), from the camera's view to world (rows of four, its place in the fourth column).
inline constexpr std::array<float, 3> ToCamera(const float* view) {
    std::array<float, 3> out{};
    for (u32 r = 0; r < 3; ++r) {
        out[r] = view[4 * r + 3] +
                 (view[r] * view[3] + view[4 + r] * view[7] + view[8 + r] * view[11]);
    }
    return out;
}

// The sky probe sees the view, not each puff. A window is not proof that the
// smoke is outside. Only filter existing colour, never add light through a roof.
// Ease over short gaps between branches, forget the old sky on a load or pause.
inline float SkyShare(float previous, float dt, bool same_map, bool sky) {
    if (!same_map || !(dt >= 0.f && dt < .25f)) return 0.f;
    return std::clamp(previous + dt * (sky ? 2.f : -4.f), 0.f, 1.f);
}

inline constexpr float MaxTint = .10f;
inline constexpr u32 DirectionWord = 2, TintWord = 3;

// Two spare header words. The moon's direction in the same view as the lamps
// (SNORM8), and the fraction of MaxTint to remove from each channel (UNORM8).
inline std::array<u32, 2> MoonFilter(const std::array<float, 3>& direction,
                                     const std::array<float, 3>& colour, float share) {
    if (!(share > 0.f) || !std::isfinite(share)) return {};
    for (float channel : colour) {
        if (!(channel >= 0.f) || !std::isfinite(channel)) return {};
    }
    const auto [low, top] = std::minmax({colour[0], colour[1], colour[2]});
    if (low == top) return {};
    // Keep the cast legible after the fog's desaturation, but never amplify
    // tiny differences between channels in neutral or very dark areas.
    const float gain = std::min(share, 1.f) * 255.f / std::max(top - low, .10f);
    u32 axis = 0, tint = 0;
    float norm = 0.f;
    for (u32 i = 0; i < 3; ++i) {
        const float d = direction[i];
        if (!(std::abs(d) <= 1.001f)) return {};
        norm += d * d;
        const auto component = static_cast<s32>(127.f * d + (d < 0.f ? -.5f : .5f));
        axis |= (static_cast<u32>(component) & 255u) << (8 * i);
        tint |= static_cast<u32>((top - colour[i]) * gain + .5f) << (8 * i);
    }
    if (norm < .99f || norm > 1.01f || !tint) return {};
    return {axis, tint};
}

// The buffer (Shader::BufferType::VrParticleLights, Rasterizer::VrParticleUpload): a header of
// HeaderDwords (the light count, the strength, DirectionWord, TintWord, then the flat camera's world-to-view
// rotation as three rows of four, ToCamera in their fourth column), then up to MaxLights lights of
// LightDwords each, as the lights in the air's (the flat camera's view position xyz, the reach,
// the air colour rgb times its share, its core): the frame's strongest, the first of that buffer.
inline constexpr u32 MaxLights = 8;
inline constexpr u32 HeaderDwords = 16;
inline constexpr u32 RowsDword = 4;
inline constexpr u32 LightDwords = 8;
inline constexpr u32 BufferDwords = HeaderDwords + MaxLights * LightDwords;

// How much of the light the smoke gives back (VR_PARTICLE_AIR_STRENGTH overrides it: a buffer
// value, no shader change).
// (0.4 since 2026-11-11: 0.6 with the small core and the high cap blew the smoke round a pyre out
// to a white blob in the pictures.)
// (0.7 since 2026-11-14, the user: "I don't see fires like really light up their smoke". The cap
// below still keeps a pyre's smoke from going white.)
// (1.0 since the morning of 2026-11-14, the user in the headset: lamps should light the fog more,
// "the smoke too".)
// (0.42 since 2026-12-29: the values above were judged while most smoke took no light at all,
// see FromViewTranslation. With it lit, 1.0 washed out the foot of a pyre and the user found half
// of that still a touch strong.)
inline constexpr float Strength = 0.42f;
// The light's core: no infinite brightness at a flame (0.5 m: smoke right at a fire takes at most
// four times its light at a metre, not forty).
inline constexpr float CoreM = 0.5f;
// A light's own core (its record's dword 7, squared metres; at least CoreM's): a light with no
// flame at its place (air_light.h Sources) lights the smoke over SoftCoreM, a soft tint of the
// mist round it and no bright ball at an empty spot (which the source check would take for a
// flame).
inline constexpr float SoftCoreM = 1.0f;
// A mild forward glow (Henyey-Greenstein g), half of it constant and capped at PhaseMax: a
// strong forward lobe made blobs of the moon's shafts.
inline constexpr float PhaseG = 0.3f;
inline constexpr float PhaseMax = 2.0f;
// The smoke's albedo: Albedo times its hue ((rgb + Lift) / (max(rgb) + Lift): grey mist stays
// grey, soot stays darker) times its brightness (luma times Gain) within Floor..1.
inline constexpr float Albedo = 0.6f;
inline constexpr float Lift = 0.02f;
inline constexpr float Gain = 8.0f;
inline constexpr float Floor = 0.25f;
// Smoke farther from the eye than MaxEyeM takes none (beyond the lamps' reach anyway).
inline constexpr float MaxEyeM = 40.0f;
// The light added at most (and a number): a soft glow, never white.
inline constexpr float MaxAir = 2.0f;

} // namespace Shader::Optimization::ParticleAir
