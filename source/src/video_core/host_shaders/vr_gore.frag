// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#version 460

// Severed pieces and wounds as the game's own surfaces (renderer_vulkan/vr_gore_scene.h): what its
// character materials write into the G-buffer, so its lamps, moon, shadows, ambient light, fog and
// reflections light them like the body they came off.
//
// The G-buffer, as those materials fill it:
//   0 world normal * 0.5 + 0.500489 (a: 0)
//   1 r gloss (the lights' power is exp2(13 gloss)), b the light set's row 12
//   2 albedo, linear (a: 1)
//   3 sqrt(specular colour), a the light set's number / 255
//   4 the light set's ambient on this normal, less what is reflected (a: 1)
//   5 its reflection: the surroundings' light along the mirrored view (a: the light set's row 8 a)

layout(location = 0) in vec3 in_world;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec4 in_mesh;

struct Piece {
    vec4 mv[3];
    vec4 light[4];
    vec4 misc;
};
layout(set = 0, binding = 0, std430) readonly buffer Pieces {
    vec4 world_view[3];
    vec4 proj[2];
    vec4 depth_eye;
    Piece piece[];
} pieces;
layout(push_constant, std430) uniform Push {
    uint index;
    uint eye;
    uint bend;
} push;
layout(set = 0, binding = 1) uniform sampler2D albedo_map;
layout(set = 0, binding = 2) uniform sampler2D normal_map;
layout(set = 0, binding = 3) uniform sampler2D specular_map;
layout(set = 0, binding = 4) uniform sampler2D gloss_map;

layout(location = 0) out vec4 out_normal;
layout(location = 1) out vec4 out_gloss;
layout(location = 2) out vec4 out_albedo;
layout(location = 3) out vec4 out_specular;
layout(location = 4) out vec4 out_ambient;
layout(location = 5) out vec4 out_reflection;

#include "vr_flesh.glsl"

vec3 Ambient(vec3 n) {
    return max(vec3(dot(pieces.piece[push.index].light[0], vec4(n, 1.0)),
                    dot(pieces.piece[push.index].light[1], vec4(n, 1.0)),
                    dot(pieces.piece[push.index].light[2], vec4(n, 1.0))), 0.0);
}

// The surface's axes along its texture (u, v), from the position's and the uv's own change over
// the screen: the game's normal maps lean toward +u and +v.
void TextureAxes(vec3 n, out vec3 u_axis, out vec3 v_axis) {
    const vec3 dp1 = dFdx(in_world), dp2 = dFdy(in_world);
    const vec2 d1 = dFdx(in_uv), d2 = dFdy(in_uv);
    const vec3 p2 = cross(dp2, n), p1 = cross(n, dp1);
    u_axis = p2 * d1.x + p1 * d2.x;
    v_axis = p2 * d1.y + p1 * d2.y;
    const float longest = max(dot(u_axis, u_axis), dot(v_axis, v_axis));
    const float k = longest > 1e-20 ? inversesqrt(longest) : 0.0;
    u_axis *= k;
    v_axis *= k;
}

void main() {
    const vec4 misc = pieces.piece[push.index].misc;
    // Its body dissolving (misc.z below 1): the game's bodies thin out by a dither, and so does it.
    // (Thrown away at the end: the axes and the maps below read their neighbours' derivatives.)
    const bool faded =
        abs(misc.z) < 0.999 &&
        fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) > abs(misc.z);
    const vec3 v = normalize(-in_world);
    vec3 n = normalize(in_normal);
    // Two-sided: a face seen from behind (a cloak's lining) is lit on the side you see.
    const vec3 face = cross(dFdx(in_world), dFdy(in_world));
    if (dot(face, n) * dot(face, v) < 0.0) {
        n = -n;
    }
    vec3 u_axis, v_axis;
    TextureAxes(n, u_axis, v_axis);
    Surface s;
    if (misc.z > 0.0) {
        if (in_mesh.w > 6.5) {
            s = LiningSurface(in_mesh.xyz, in_mesh.w - 7.0, n, misc.w);
        } else if (in_mesh.w > 4.5) {
            if (FringeTorn(in_uv, in_mesh.w - 5.0)) {
                discard;
            }
            s = FringeSurface(in_uv, in_mesh.w - 5.0, n, misc.w);
        } else if (in_mesh.w > 2.5) {
            s = BoneSurface(in_mesh.xyz, in_mesh.w - 3.0, n, misc.w);
        } else {
            s = WoundSurface(in_uv, in_mesh.w, n, u_axis, v_axis, misc.w);
        }
    } else {
        const vec4 albedo = texture(albedo_map, in_uv);
        if (albedo.a < 0.4 || SkinTorn(in_mesh.w, in_mesh.xyz)) {
            discard;
        }
        const vec4 m = texture(normal_map, in_uv);
        const vec2 lean = vec2((2.0 * m.x - 1.0) * (2.0 * m.w - 1.0), 2.0 * m.y - 1.0);
        s.normal = normalize(u_axis * lean.x + v_axis * lean.y +
                             n * sqrt(max(1.0 - dot(lean, lean), 0.0)));
        s.albedo = albedo.rgb;
        s.f0 = texture(specular_map, in_uv).rgb;
        s.gloss = texture(gloss_map, in_uv).r;
        SoakSurface(s, min(in_mesh.w, 1.0), in_mesh.xyz);
    }
    if (faded) {
        discard;
    }
    const float facing = dot(s.normal, v);
    const vec3 mirrored = 2.0 * facing * s.normal - v;
    const float back = clamp((1.0 + facing) * (1.0 + facing), 0.0, 1.0);
    const float edge = back * pow(1.0 - clamp(facing, 0.0, 1.0), 5.0);
    const float gloss2 = s.gloss * s.gloss;
    const float over = clamp(dot(mirrored, n) + 1.0, 0.0, 1.0);
    const vec4 room = pieces.piece[push.index].light[3];
    out_normal = vec4(0.5 * s.normal + 0.50048876, 0.0);
    out_gloss = vec4(s.gloss, 0.0, misc.y, 0.0);
    out_albedo = vec4(s.albedo, 1.0);
    out_specular = vec4(sqrt(max(s.f0, vec3(0.0))), misc.x / 255.0);
    out_ambient = vec4((1.0 - s.f0) * Ambient(s.normal), 1.0);
    out_reflection = vec4((s.f0 + (1.0 - s.f0) * edge * gloss2) * Ambient(mirrored) * room.x *
                              over * over, room.w);
}
