// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <array>
#include <cstdint>

namespace Vulkan {
// Indirect counts live in GPU argument buffers. The default still excludes small
// direct draws (fullscreen passes and sprites), including on the DIBR path.
constexpr bool TemporalDrawUsesJitter(bool indirect, uint32_t count, uint32_t instances) {
    return indirect || count > 6 || instances > 1;
}

inline std::array<float, 2> TemporalDrawJitter(bool indirect, uint32_t count, uint32_t instances,
                                             std::array<float, 2> jitter) {
    return TemporalDrawUsesJitter(indirect, count, instances) ? jitter : std::array<float, 2>{};
}

// Narrow exception for native, camera-paired mesh draws. A depth-only draw can
// precede the G-buffer. A small G-buffer draw can also test against that depth.
struct TemporalMesh {
    bool indexed_triangles;
    bool paired_world;
    bool full_view;
    bool depth_only;
    bool gbuffer;
    bool writes_depth;
    bool matches_depth;
};

constexpr bool TemporalMeshUsesJitter(const TemporalMesh& draw, bool jittered_depth = false) {
    if (!draw.indexed_triangles || !draw.paired_world || !draw.full_view)
        return false;
    if (draw.depth_only)
        return draw.writes_depth;
    // A read-only EQUAL pass must not move away from an unshifted depth prepass.
    return draw.gbuffer && (draw.writes_depth || (draw.matches_depth && jittered_depth));
}
} // namespace Vulkan
