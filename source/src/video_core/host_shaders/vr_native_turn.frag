// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

// Native turn warp (renderer_vulkan/vr_native_turn.h), every XR frame: one eye of the shown native
// pair seen again with the world turned by the game camera's motion since it was drawn (a stick
// turn), the hunter's body (vr_native_body.comp's mask) left where it was drawn.
//   output pixel p, its ray d (the eye's FOV tangents): the body at p -> p's colour; else the
//   world from the source ray M d (M: the eye's turn, the same rotation the runtime's reprojection
//   would apply to a moved pose); where that world texel lies behind the body in the source, the
//   nearest uncovered world texel along the motion, else the original visible world texel.
// Colours are the eye image's bytes (an 8-bit UNORM view: no sRGB decode), written as they are.
#version 450
#extension GL_EXT_samplerless_texture_functions : require

layout(constant_id = 0) const bool canted = false;
layout(location = 0) in vec2 output_uv; // fs_tri.vert, local to the submitted eye
layout(location = 0) out vec4 out_colour;
layout(set = 0, binding = 0) uniform sampler2D colour_tex;   // this eye's image, linear, clamped
layout(set = 0, binding = 1) uniform texture2DArray inv_z_tex; // 1/z, the render's size, layer = eye
layout(set = 0, binding = 3) uniform sampler2D body_mask; // vr_native_body.comp, this eye

layout(push_constant) uniform Push {
    vec4 m0;    // homogeneous output UV to world UV
    vec4 m1;
    vec4 m2;
    vec4 tan;   // the eye image's FOV: tan(left), tan(right), tan(up), tan(down)
    vec4 crop;  // the eye image in the render's pixels: offset x, y, size x, y
    ivec4 dims; // the eye image's width, height, output x, layer
    vec4 body;  // x: 1 / the capsules' reach (a smaller 1/z is never the body);
                // z > 0.5: the body tinted magenta (VR_NATIVE_TURN_DEBUG, tests)
    ivec4 rect; // mask pixels valid for this capture
} pc;

float InvZ(vec2 uv) {
    const ivec2 size = textureSize(inv_z_tex, 0).xy;
    const ivec2 w = clamp(ivec2(pc.crop.xy + clamp(uv, 0.0, 1.0) * pc.crop.zw), ivec2(0), size - 1);
    return texelFetch(inv_z_tex, ivec3(w, pc.dims.w), 0).r;
}

// The hunter's body (vr_native_body.comp's mask, the eye image's pixels).
bool Masked(ivec2 p) {
    // A negative offset wraps above the extent, so one unsigned test
    // rejects either side of the half-open rectangle.
    const uvec2 offset = uvec2(p - pc.rect.xy);
    if (any(greaterThanEqual(offset, uvec2(pc.rect.zw - pc.rect.xy)))) return false;
    return texelFetch(body_mask, p, 0).r > 0.5;
}

vec4 Colour(vec2 uv) {
    return textureLod(colour_tex, uv, 0.0);
}

// The world at uv: bilinear when none of its four texels is the body; else its nearest world
// texel among them; false when all four are the body.
bool World(vec2 uv, out vec4 c) {
    const vec2 size = vec2(pc.dims.xy);
    const vec2 base = floor(uv * size - 0.5);
    // The four taps straddle this integer corner. Where the mask reaches
    // an image edge, the sampler repeats that edge texel indefinitely.
    // Extend the corresponding bound instead of clamping both taps per axis.
    const vec2 corner = base + 1.0;
    const vec2 lo = mix(vec2(pc.rect.xy), vec2(-1e30), equal(pc.rect.xy, ivec2(0)));
    const vec2 hi = mix(vec2(pc.rect.zw), vec2(1e30), equal(pc.rect.zw, pc.dims.xy));
    if (any(equal(pc.rect.xy, pc.rect.zw)) || any(lessThan(corner, lo)) ||
        any(greaterThan(corner, hi))) {
        c = Colour(uv);
        return true;
    }
    // Sample at the corner between the four texels, away from gather
    // rounding thresholds. Vulkan gather order is 01, 11, 10, 00.
    vec4 mask = textureGather(body_mask, corner / size, 0).wzxy;
    // Only a corner exactly on an interior boundary straddles stale data.
    if (any(equal(corner, lo)) || any(equal(corner, hi))) {
        const bvec2 a = greaterThan(corner, lo);
        const bvec2 b = lessThan(corner, hi);
        mask = mix(vec4(0.0), mask, bvec4(a.x && a.y, b.x && a.y, a.x && b.y, b.x && b.y));
    }
    if (all(lessThan(mask, vec4(0.5)))) {
        c = Colour(uv);
        return true;
    }
    if (all(greaterThan(mask, vec4(0.5)))) return false;
    float best = 1e9;
    vec2 best_uv = uv;
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            const vec2 t = (base + vec2(i, j) + 0.5) / size;
            if (mask[j * 2 + i] < 0.5) {
                const float dist = dot(t - uv, t - uv);
                if (dist < best) {
                    best = dist;
                    best_uv = t;
                }
            }
        }
    }
    if (best < 1e9) {
        c = Colour(best_uv);
        return true;
    }
    return false;
}

void main() {
    // The per-eye viewport and scissor cover exactly this eye.
    const ivec2 p = ivec2(gl_FragCoord.xy) - ivec2(pc.dims.z, 0);
    const vec2 size = vec2(pc.dims.xy);
    vec2 uv = (vec2(p) + 0.5) / size;
    if (canted) {
        // Homogeneous UV rows packed by RecordNative. The body and depth
        // stay in the parallel source. Only the world gets the extra yaw.
        const vec3 d = vec3(output_uv, 1.0);
        const vec3 b = vec3(dot(pc.tan.xyz, d), dot(vec3(pc.tan.w, pc.m0.w, pc.m1.w), d),
                            dot(vec3(pc.m2.w, pc.body.y, pc.body.w), d));
        uv = b.xy / max(b.z, 1e-4);
        if (b.z <= 1e-4 || any(lessThan(uv, vec2(0))) || any(greaterThan(uv, vec2(1)))) {
            out_colour = vec4(0, 0, 0, 1);
            return;
        }
    }
    vec4 c;
    const ivec2 pixel = canted ? clamp(ivec2(uv * size), ivec2(0), pc.dims.xy - 1) : p;
    const bool body = Masked(pixel);
    if (body) {
        c = Colour(uv);
        if (pc.body.z > 0.5) {
            c.rgb = mix(c.rgb, vec3(1.0, 0.0, 1.0), 0.5);
        }
    } else if (pc.body.z > 1.5 && InvZ(uv) >= pc.body.x) {
        // (VR_NATIVE_TURN_DEBUG=2: near enough for a capsule but outside them all: green.)
        c = Colour(uv);
        c.rgb = mix(c.rgb, vec3(0.0, 1.0, 0.0), 0.5);
    } else {
        const vec3 d = vec3(output_uv, 1.0);
        const vec3 s = vec3(dot(pc.m0.xyz, d), dot(pc.m1.xyz, d), dot(pc.m2.xyz, d));
        // Only constrain rays approaching a border. Keep at least half the
        // original distance to that edge so successive pixels still sample
        // distinct positions instead of repeating the final column or row.
        const vec2 half_uv = uv * 0.5;
        const vec2 q = clamp(s.xy / max(s.z, 1e-4), half_uv, half_uv + 0.5);
        if (!World(q, c)) {
            // Look for uncovered world along the motion, then in reverse.
            // If the search is exhausted, pixel is already known to be world.
            vec2 dir = (q - uv) * size;
            const float len = length(dir);
            dir = len > 1e-3 ? dir / len : vec2(1.0, 0.0);
            // Probe both directions together. Fetch precisely the winning
            // texel: a bilinear footprint can pull the occluder back in.
            const vec2 origin = q * size;
            ivec2 pick = pixel;
            for (int k = 1; k <= 48; ++k) {
                const vec2 step_px = dir * float(k);
                const ivec2 a = clamp(ivec2(origin + step_px), ivec2(0), pc.dims.xy - 1);
                const ivec2 b = clamp(ivec2(origin - step_px), ivec2(0), pc.dims.xy - 1);
                const bool blocked_a = Masked(a);
                const bool blocked_b = Masked(b);
                if (!blocked_a || !blocked_b) {
                    pick = blocked_a ? b : a;
                    break;
                }
            }
            c = texelFetch(colour_tex, pick, 0);
        }
    }
    out_colour = c;
}
