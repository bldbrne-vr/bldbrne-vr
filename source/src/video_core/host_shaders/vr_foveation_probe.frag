// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#version 460
#extension GL_EXT_fragment_shading_rate : require
layout(location = 0) flat in uint eye;
layout(location = 0) out uint sampleCode;
void main() {
    sampleCode = 0xbb00u | (eye << 4) | uint(gl_ShadingRateEXT);
}
