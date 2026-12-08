// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#version 450

// VR overlay, a run of beams in one draw: vr_overlay.frag's Beam (ShadeBeam) and its tail, the
// material from the instance (vr_overlay_batch.vert). Keep the two alike.

layout(location = 0) in vec3 in_world;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_aux;
layout(location = 3) flat in vec4 in_base;
layout(location = 4) flat in vec4 in_emissive; // w: the fade

layout(location = 0) out vec4 out_color;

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

void main() {
    const int eye = int(dd.extra.x + 0.5);
    const vec3 V = normalize(fd.eye_pos[eye].xyz - in_world);
    vec3 N = normalize(in_normal);
    if (!gl_FrontFacing) {
        N = -N;
    }
    const float fall = pow(1.0 - clamp(in_aux.y, 0.0, 1.0), 1.5);
    const float core = pow(abs(dot(N, V)), 2.0);
    const float a = in_base.a * fall * (0.3 + 0.7 * core);
    vec4 color = vec4(in_base.rgb * a + in_emissive.rgb * core * fall, a);
    color *= clamp(in_emissive.w, 0.0, 1.0);
    color.rgb *= fd.sky.w;
    out_color = color;
}
