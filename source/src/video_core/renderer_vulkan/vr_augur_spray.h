// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include "core/vr/augur.h"
#include "video_core/renderer_vulkan/vr_overlay_meshes.h"

namespace Vulkan::VrOverlay {
// The crushed Augur's splatter (core/vr/augur.h Drops): one quad per particle, its corner in xy,
// its kind (DropKind) in z, its velocity as the normal, its radius and stretch as aux. z also
// carries the particle's number as a fraction (n / 1024, under 0.11: every use of the kind
// compares it against x.5), for the bursts that draw an exact few of them (the weapons' sparks,
// vr_inframe.vert SparkVertex).
inline MeshData AugurSprayMesh() {
    MeshData mesh{};mesh.closed=false;
    const auto& drops=VR::Augur::Drops();
    mesh.vertices.reserve(drops.size()*4);
    mesh.indices.reserve(drops.size()*6);
    u32 number=0;
    for(const auto& drop:drops) {
        const u32 base=static_cast<u32>(mesh.vertices.size());
        const float z=static_cast<float>(drop.kind)+static_cast<float>(number++)/1024.0f;
        for(const auto c:std::array<Vec2,4>{{{-1,-1},{1,-1},{1,1},{-1,1}}})
            mesh.vertices.push_back({{c.x,c.y,z},
                {drop.velocity[0],drop.velocity[1],drop.velocity[2]},
                {drop.radius,drop.stretch}});
        mesh.indices.insert(mesh.indices.end(),{base,base+1,base+2,base,base+2,base+3});
    }
    return mesh;
}
} // namespace Vulkan::VrOverlay
