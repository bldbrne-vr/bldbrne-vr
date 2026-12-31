// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#version 460
#ifdef LAYER_DRAWS
#extension GL_ARB_shader_viewport_layer_array : require
#else
#extension GL_EXT_multiview : require
#endif

layout(location = 0) flat out uint eye;

void main() {
    vec2 corner = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
#ifdef LAYER_DRAWS
    gl_Layer = gl_InstanceIndex;
    eye = uint(gl_InstanceIndex);
#else
    eye = uint(gl_ViewIndex);
#endif
}
