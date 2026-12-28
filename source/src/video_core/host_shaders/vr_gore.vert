// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#version 460
#ifdef GORE_MULTIVIEW
#extension GL_EXT_multiview : require
#endif
#ifdef GORE_LAYER
#extension GL_ARB_shader_viewport_layer_array : require
#endif

// Severed pieces and the wounds they leave, drawn into the game's own scene pass (its G-buffer)
// before its lights (renderer_vulkan/vr_gore_scene.h). Positions: the camera record's view space
// (vr_inframe.vert's: x right, y up, z forward, game units), projected as the scene is.

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal; // its length - 1: what it is of (sever_wound.h)
layout(location = 2) in vec2 in_uv;
#ifdef GORE_SKIN
// A stump's own skin: the body's bones it hangs on (of the frame's), and their shares.
layout(location = 3) in uvec4 in_bones;
layout(location = 4) in vec4 in_shares;
layout(set = 0, binding = 5, std430) readonly buffer Bends {
    vec4 rows[]; // 3 a bone: what it has done since the cut, [R | t] in mesh space
} bends;
#endif

struct Piece {
    vec4 mv[3];    // view <- mesh rows [R | t]
    vec4 light[4]; // the game's light set: rows 9, 10, 11 (ambient, per colour) and 8
    vec4 misc;     // the light set's number, its row 12, how much is drawn (< 0 skin, > 0 wound), blood's age
};
layout(set = 0, binding = 0, std430) readonly buffer Pieces {
    vec4 world_view[3]; // world <- view, rotation rows
    vec4 proj[2];       // an eye: x, y scale, x, y offset (clip = scale * view + offset * z)
    vec4 depth_eye;     // depth = x z + y; z, w: the eyes' places along the view's x
    Piece piece[];
} pieces;
layout(push_constant, std430) uniform Push {
    uint index;
    uint eye; // without multiview: the eye this draw is for
    uint bend; // its first bone
} push;

layout(location = 0) out vec3 out_world;  // from the eye, world axes
layout(location = 1) out vec3 out_normal; // world axes (not unit)
layout(location = 2) out vec2 out_uv;
layout(location = 3) out vec4 out_mesh;   // mesh space; w: the normal's length - 1

void main() {
#ifdef GORE_MULTIVIEW
    const uint eye = gl_ViewIndex;
#else
    const uint eye = push.eye;
#endif
#ifdef GORE_SKIN
    vec4 turn[3] = vec4[3](vec4(0.0), vec4(0.0), vec4(0.0));
    for (int i = 0; i < 4; ++i) {
        const uint row = 3u * (push.bend + in_bones[i]);
        turn[0] += in_shares[i] * bends.rows[row];
        turn[1] += in_shares[i] * bends.rows[row + 1u];
        turn[2] += in_shares[i] * bends.rows[row + 2u];
    }
    const vec4 q = vec4(in_position, 1.0);
    const vec4 p = vec4(dot(turn[0], q), dot(turn[1], q), dot(turn[2], q), 1.0);
    const vec3 normal = vec3(dot(turn[0].xyz, in_normal), dot(turn[1].xyz, in_normal),
                             dot(turn[2].xyz, in_normal));
#else
    const vec4 p = vec4(in_position, 1.0);
    const vec3 normal = in_normal;
#endif
    vec3 view = vec3(dot(pieces.piece[push.index].mv[0], p), dot(pieces.piece[push.index].mv[1], p),
                     dot(pieces.piece[push.index].mv[2], p));
    view.x -= eye == 0u ? pieces.depth_eye.z : pieces.depth_eye.w;
    const vec4 proj = pieces.proj[eye];
    gl_Position = vec4(proj.x * view.x + proj.z * view.z, proj.y * view.y + proj.w * view.z,
                       pieces.depth_eye.x * view.z + pieces.depth_eye.y, view.z);
    const vec3 n = vec3(dot(pieces.piece[push.index].mv[0].xyz, normal),
                        dot(pieces.piece[push.index].mv[1].xyz, normal),
                        dot(pieces.piece[push.index].mv[2].xyz, normal));
    out_world = vec3(dot(pieces.world_view[0].xyz, view), dot(pieces.world_view[1].xyz, view),
                     dot(pieces.world_view[2].xyz, view));
    out_normal = vec3(dot(pieces.world_view[0].xyz, n), dot(pieces.world_view[1].xyz, n),
                      dot(pieces.world_view[2].xyz, n));
    out_uv = in_uv;
    out_mesh = vec4(in_position, max(length(in_normal) - 1.0, 0.0));
#ifdef GORE_LAYER
    gl_Layer = int(eye);
#endif
}
