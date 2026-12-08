// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#version 450

// VR overlay, a run of beams in one draw (video_core/renderer_vulkan/vr_overlay.cpp, the sparks
// off the weapons): vr_overlay.vert with the model and the material per instance
// (VrOverlayRenderer::BeamInstance) instead of per draw. Only the eye comes by push constant.

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_aux;
layout(location = 3) in vec4 in_model0;
layout(location = 4) in vec4 in_model1;
layout(location = 5) in vec4 in_model2;
layout(location = 6) in vec4 in_model3;
layout(location = 7) in vec4 in_base;
layout(location = 8) in vec4 in_emissive; // w: the fade

layout(set = 0, binding = 0, std140) uniform FrameData {
    mat4 view_proj[2];
    vec4 eye_pos[2];
    vec4 key_dir;
    vec4 key_color;
    vec4 fill_dir;
    vec4 fill_color;
    vec4 sky; // w: exposure
    vec4 ground;
    vec4 rim_color;
    vec4 field;
} fd;

layout(push_constant, std430) uniform DrawData {
    mat4 model;
    vec4 base;
    vec4 emissive;
    vec4 params;
    vec4 extra; // x eye
} dd;

layout(location = 0) out vec3 out_world;
layout(location = 1) out vec3 out_normal;
layout(location = 2) out vec2 out_aux;
layout(location = 3) flat out vec4 out_base;
layout(location = 4) flat out vec4 out_emissive;

void main() {
    const mat4 model = mat4(in_model0, in_model1, in_model2, in_model3);
    const vec4 world = model * vec4(in_position, 1.0);
    out_world = world.xyz;
    out_normal = transpose(inverse(mat3(model))) * in_normal;
    out_aux = in_aux;
    out_base = in_base;
    out_emissive = in_emissive;
    gl_Position = fd.view_proj[int(dd.extra.x + 0.5)] * world;
}
