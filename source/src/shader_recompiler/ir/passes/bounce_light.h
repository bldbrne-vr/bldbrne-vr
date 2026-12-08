// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <cstdlib>

#include "common/types.h"

// Bounce light (2026-11-09: "brilliant raytraced lighting ... to make the environment
// look real", then "bounce light"): one bounce of the scene's own lit diffuse light. The game's
// light composite (GXLightComposite) adds its light buffers (the lit diffuse at its inputs 3 and
// 4, the specular at 5) and fogs them; its input 2 is the surface colour, input 1 the depth.
// BouncePass adds nearby lit diffuse samples to the composite, weighting each by its distance
// and angle to the receiver's normal and tinting the result with the receiver's surface colour.
namespace Shader::Optimization::BounceLight {

// Startup policy (vr.ini bounce_light, VR_BOUNCE_LIGHT=0|1 overrides it): with an upscaler or
// without (light_shadow.h Enabled).
inline bool Enabled(bool vr, bool setting, const char* override_value) {
    return override_value ? override_value[0] != '0' : vr && setting;
}

// The game's light composite program (the flag is set only for it; the pass checks its shape).
inline constexpr bool IsCompositeProgram(u64 hash) {
    return hash == 0x32e47788u;
}

// Its inputs (image handles, sampler 0): the depth, the surface colour, the lit diffuse light.
inline constexpr u32 DepthImage = 1;
inline constexpr u32 AlbedoImage = 2;
inline constexpr u32 DiffuseImages[2] = {3, 4};

// The world-space radius is clamped to this pixel range before placing the samples.
inline constexpr float RadiusM = 1.5f;
inline constexpr float MinPixels = 8.0f;
inline constexpr float MaxPixels = 128.0f;
inline constexpr u32 Samples = 8; // Original diagnostic spiral.
// One nearby donor on each side of two axes. Short reach limits light spilling across
// contact shadows. VR_BOUNCE_HORIZON=0 selects the original eight-point spiral.
inline constexpr u32 Directions = 2;
inline constexpr float LocalRadiusFraction = 0.38f;
// (1.5 since 2026-11-11, the user on the further bounces: "Make it stronger"; was 1.2.)
inline constexpr float Strength = 1.5f;
// A gathered texel's light at most (and not below 0, and a number: one bad texel of the game's
// buffers would otherwise spread over every pixel that gathers it), and the bounce's.
inline constexpr float MaxLight = 256.0f;
// ... and a gathered sample's light at most SampleMaxLuminance (luminance, its colour kept; the
// user, 2026-11-12 night: "When a new light appears, the screen glows. It lights up geometry ...
// all geometry the light would affect, flashes. it's as if the light is figuring itself out"):
// next to a lamp the lit surfaces reach 7 and more, so whether a pixel's eight jittered samples
// fell on them swung its bounce frame to frame, and a lamp coming into view (nothing in the
// upscaler's history) lit everything round it for some 200 ms before the average settled. A lamp's
// own glow is not light its surroundings bounce. VR_BOUNCE_SAMPLE_MAX=<luminance> (tests).
inline constexpr float SampleMaxLuminance = 2.0f;
// Limit added luminance to the receiver's own lit diffuse luminance, preserving contact shadows.
inline constexpr float GuardTimes = 1.0f;
// Diagnostic spiral defaults. VR_BOUNCE_MULTI and VR_BOUNCE_GUARD override the defaults
// at shader generation. The local gather emits no enclosure accumulation by default.
inline constexpr float SpiralMulti = 4.0f;
inline constexpr float SpiralGuardTimes = 4.0f;
inline constexpr float MaxGain = 0.6f;

} // namespace Shader::Optimization::BounceLight
