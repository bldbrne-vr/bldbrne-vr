#version 460
// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#extension GL_EXT_multiview : require
// One triangle pair covering x -0.5..0.5, moved right by a quarter of the width in the second eye.
layout(push_constant) uniform Push { int from_last_stage; };
void main() {
    const vec2 corner[6] = vec2[](vec2(-.5, -.5), vec2(.5, -.5), vec2(-.5, .5),
                                  vec2(.5, -.5), vec2(.5, .5), vec2(-.5, .5));
    gl_Position = vec4(corner[gl_VertexIndex], .25, 1);
    if (from_last_stage == 0) gl_Position.x += .25 * gl_ViewIndex;
}
