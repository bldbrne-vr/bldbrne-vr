// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "core/vr/sever_flesh.h"
#include "core/vr/sever_mesh.h"

// The wound a cut leaves, as a thing with depth (the user, 2026-12-27: "improve the graphics of
// the part that is left behind (the wound)"): the cutter closes a cut with a flat cap, and in the
// headset a flat cap is a painted disc. Here each cap becomes: its own surface, finer, the meat
// swelling out of it in lumps but fixed to the skin all round; the bones' stubs standing proud of
// it, their ends broken; and a ribbon of skin along the rim, which vr_flesh.glsl tears into shreds
// and which hides the cut's straight edge. The meat's flesh coordinates stay the cap's
// (vr_flesh.glsl paints by them). A normal's length says what a vertex is of (Meat, BoneOf,
// FringeOf below). On the cut's worker. Pure: no game memory, no Vulkan.
namespace VR::Sever::Wound {

// What a vertex is of, in its normal's length (vr_gore.vert passes it on, less 1; each part has
// vertices of its own, so nothing lies between two of them):
constexpr float MeatOf(float rim) { return 1.0f + rim; }       // 0 inside .. 1 at the skin
constexpr float BoneOf(float marrow) { return 4.0f + marrow; } // 0 its hard wall .. 1 its marrow
constexpr float FringeOf(float up) { return 6.0f + up; }       // 0 at the rim .. 1 at its end
constexpr float LiningOf(float rim) { return 8.0f + rim; }     // a sleeve's inside: as the meat

struct Surface {
    std::vector<Vertex> vertices; // position, normal (its length: the above), uv
    std::vector<std::array<std::uint32_t, 3>> triangles;
};

// Everything below in shares of the cap's mean radius (sqrt(area / pi)).
inline constexpr float Swell = 0.10f;      // the meat's middle height over the rim
inline constexpr float Lumps = 0.11f;      // ... and its lumps', across
inline constexpr float RimBand = 0.12f;    // where the skin, then the fat, are seen
inline constexpr float BoneProud = 0.17f;
inline constexpr float BoneProudMaxM = 0.011f;
inline constexpr float Fringe = 0.24f;     // the longest torn strip of skin
inline constexpr float FringeMaxM = 0.022f;
inline constexpr float FringeTurnM = 0.02f; // of rim to one of its texture's u
inline constexpr float FinestM = 0.005f, CoarsestM = 0.03f, EdgeShare = 0.17f;
inline constexpr std::size_t MaxTriangles = 6000; // of one mesh's caps, all told
inline constexpr float LeastRadiusM = 0.004f;     // a thinner cap (a strand) stays flat

// The bones a cut goes through, in flesh units about the cut bone's line.
struct Bone {
    float u, v, radius;
    bool solid{false}; // a knob without marrow
};
enum class Bones : std::uint8_t { One, Forearm, Calf, Neck };
inline std::span<const Bone> BonesOf(Bones b) {
    static constexpr std::array<Bone, 1> one{{{0.0f, 0.0f, 0.175f}}};
    // (The neck: the vertebra, its two wings and, before it, the windpipe. v is the body's front.)
    static constexpr std::array<Bone, 4> neck{{{0.0f, 0.0f, 0.165f},
                                               {-0.205f, -0.06f, 0.075f, true},
                                               {0.200f, -0.05f, 0.080f, true},
                                               {0.01f, 0.37f, 0.120f}}};
    static constexpr std::array<Bone, 2> forearm{{{-0.27f, 0.0f, 0.130f}, {0.27f, 0.06f, 0.115f}}};
    static constexpr std::array<Bone, 2> calf{{{-0.14f, 0.0f, 0.185f}, {0.38f, 0.12f, 0.075f}}};
    return b == Bones::Forearm ? std::span<const Bone>{forearm}
           : b == Bones::Calf  ? std::span<const Bone>{calf}
           : b == Bones::Neck  ? std::span<const Bone>{neck}
                               : std::span<const Bone>{one};
}

namespace Detail {
inline Vec3 Add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 Sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 Mul(Vec3 a, float k) { return {a.x * k, a.y * k, a.z * k}; }
inline float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float Length(Vec3 a) { return std::sqrt(Dot(a, a)); }
inline Vec3 Unit(Vec3 a, Vec3 otherwise) {
    const float n = Length(a);
    return n > 1e-12f ? Mul(a, 1.0f / n) : otherwise;
}
inline std::uint64_t Edge(std::uint32_t a, std::uint32_t b) {
    return a < b ? std::uint64_t{a} << 32 | b : std::uint64_t{b} << 32 | a;
}
inline float ToSegment(Vec3 p, Vec3 a, Vec3 b) {
    const Vec3 d = Sub(b, a), e = Sub(p, a);
    const float n = Dot(d, d);
    const float t = n > 1e-16f ? std::clamp(Dot(e, d) / n, 0.0f, 1.0f) : 0.0f;
    return Length(Sub(e, Mul(d, t)));
}
} // namespace Detail

// One cap's own triangles (indices into `mesh`), joined through shared vertices.
inline std::vector<std::vector<std::array<std::uint32_t, 3>>> CapsOf(const Mesh& mesh,
                                                                    std::uint32_t cap_material) {
    std::unordered_map<std::uint32_t, std::uint32_t> parent;
    const auto root = [&](std::uint32_t v) {
        while (parent[v] != v) {
            v = parent[v] = parent[parent[v]];
        }
        return v;
    };
    for (const Triangle& t : mesh.triangles) {
        if (t.material != cap_material) {
            continue;
        }
        for (const std::uint32_t v : t.index) {
            parent.try_emplace(v, v);
        }
        const std::uint32_t a = root(t.index[0]);
        parent[root(t.index[1])] = a;
        parent[root(t.index[2])] = root(a);
    }
    std::vector<std::vector<std::array<std::uint32_t, 3>>> caps;
    std::unordered_map<std::uint32_t, std::size_t> at;
    for (const Triangle& t : mesh.triangles) {
        if (t.material != cap_material) {
            continue;
        }
        const auto [it, added] = at.try_emplace(root(t.index[0]), caps.size());
        if (added) {
            caps.emplace_back();
        }
        caps[it->second].push_back(t.index);
    }
    return caps;
}

// A cap's area where the bone passes through it (flesh (0, 0) inside one of its triangles), else 0.
inline float BoneArea(const Mesh& mesh, std::span<const std::array<std::uint32_t, 3>> cap) {
    float area = 0.0f;
    bool bone = false;
    for (const auto& t : cap) {
        const Vertex &a = mesh.vertices[t[0]], &b = mesh.vertices[t[1]], &c = mesh.vertices[t[2]];
        area += 0.5f * Detail::Length(Detail::Cross(Detail::Sub(b.position, a.position),
                                                    Detail::Sub(c.position, a.position)));
        const auto side = [](const Vertex& p, const Vertex& q) {
            return p.uv[0] * q.uv[1] - p.uv[1] * q.uv[0];
        };
        const float x = side(a, b), y = side(b, c), z = side(c, a);
        bone = bone || (x >= 0 && y >= 0 && z >= 0) || (x <= 0 && y <= 0 && z <= 0);
    }
    return bone ? area : 0.0f;
}

// One cap into `out`; its rim's edges (two points each: Soak) into `rim`.
// `bones`: the bones' ends on it, where it has them. `lining`: how deep it goes in, in metres,
// where it is no flesh but the opening of what was worn over it (0: flesh).
inline void Dress(const Mesh& mesh, std::span<const std::array<std::uint32_t, 3>> cap,
                  std::span<const Bone> bones, float lining, Surface& out,
                  std::vector<Vec3>& rim) {
    using namespace Detail;
    std::vector<Vertex> v;
    std::vector<std::array<std::uint32_t, 3>> tris;
    std::unordered_map<std::uint32_t, std::uint32_t> local;
    for (const auto& t : cap) {
        std::array<std::uint32_t, 3> n{};
        for (int i = 0; i < 3; ++i) {
            const auto [it, added] =
                local.try_emplace(t[i], static_cast<std::uint32_t>(v.size()));
            if (added) {
                v.push_back(mesh.vertices[t[i]]);
            }
            n[i] = it->second;
        }
        tris.push_back(n);
    }
    if (tris.empty()) {
        return;
    }
    // Its size, and metres a flesh unit.
    float area = 0.0f, flat = 0.0f;
    Vec3 facing{};
    for (const auto& t : tris) {
        const Vec3 x = Cross(Sub(v[t[1]].position, v[t[0]].position),
                             Sub(v[t[2]].position, v[t[0]].position));
        area += 0.5f * Length(x);
        facing = Add(facing, v[t[0]].normal);
        const auto &a = v[t[0]].uv, &b = v[t[1]].uv, &c = v[t[2]].uv;
        flat += 0.5f * std::abs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]));
    }
    const Vec3 up = Unit(facing, {0.0f, 1.0f, 0.0f});
    const float radius = std::sqrt(area / 3.14159265f);
    const auto put = [&] {
        const auto first = static_cast<std::uint32_t>(out.vertices.size());
        out.vertices.insert(out.vertices.end(), v.begin(), v.end());
        for (const auto& t : tris) {
            out.triangles.push_back({first + t[0], first + t[1], first + t[2]});
        }
    };
    if (!(radius > LeastRadiusM) || !(flat > 1e-8f) || !std::isfinite(radius)) {
        put();
        return;
    }
    const float metres = std::sqrt(area / flat); // a flesh unit
    // Finer: every edge longer than `step` halved, a few times over (each edge once for both its
    // triangles: no cracks).
    const float step = std::clamp(EdgeShare * radius, FinestM, CoarsestM);
    for (int pass = 0; pass < 6; ++pass) {
        std::unordered_map<std::uint64_t, std::uint32_t> middle;
        const auto split = [&](std::uint32_t a, std::uint32_t b) -> std::int64_t {
            const auto key = Edge(a, b);
            if (const auto it = middle.find(key); it != middle.end()) {
                return it->second;
            }
            if (Length(Sub(v[a].position, v[b].position)) <= step) {
                return -1;
            }
            Vertex m = v[a];
            m.position = Mul(Add(v[a].position, v[b].position), 0.5f);
            m.normal = Unit(Add(v[a].normal, v[b].normal), up);
            m.uv = {0.5f * (v[a].uv[0] + v[b].uv[0]), 0.5f * (v[a].uv[1] + v[b].uv[1])};
            v.push_back(m);
            return middle.emplace(key, static_cast<std::uint32_t>(v.size() - 1)).first->second;
        };
        std::vector<std::array<std::uint32_t, 3>> finer;
        finer.reserve(tris.size() * 2);
        for (const auto& t : tris) {
            const std::array<std::int64_t, 3> m{split(t[0], t[1]), split(t[1], t[2]),
                                                split(t[2], t[0])};
            const auto at = [&](int i) { return static_cast<std::uint32_t>(m[i]); };
            const int n = (m[0] >= 0) + (m[1] >= 0) + (m[2] >= 0);
            if (n == 0) {
                finer.push_back(t);
            } else if (n == 3) {
                finer.push_back({t[0], at(0), at(2)});
                finer.push_back({at(0), t[1], at(1)});
                finer.push_back({at(2), at(1), t[2]});
                finer.push_back({at(0), at(1), at(2)});
            } else {
                // Turned so that edge 0 is split and edge 2 is not (one: that one alone).
                int k = 0;
                while (!(m[k] >= 0 && m[(k + 2) % 3] < 0)) {
                    ++k;
                }
                const std::uint32_t a = t[k], b = t[(k + 1) % 3], c = t[(k + 2) % 3], ab = at(k);
                if (n == 1) {
                    finer.push_back({a, ab, c});
                    finer.push_back({ab, b, c});
                } else {
                    const std::uint32_t bc = at((k + 1) % 3);
                    finer.push_back({ab, b, bc});
                    finer.push_back({a, ab, bc});
                    finer.push_back({a, bc, c});
                }
            }
        }
        const bool done = finer.size() == tris.size();
        tris = std::move(finer);
        if (done || tris.size() + out.triangles.size() > MaxTriangles) {
            break;
        }
    }
    // The rim: the edges only one triangle has, turned as that triangle goes round.
    std::unordered_map<std::uint64_t, int> uses;
    for (const auto& t : tris) {
        for (int i = 0; i < 3; ++i) {
            ++uses[Edge(t[i], t[(i + 1) % 3])];
        }
    }
    std::vector<std::array<std::uint32_t, 2>> border;
    std::vector<Vec3> outward(v.size());
    std::vector<std::uint8_t> on_rim(v.size(), 0);
    for (const auto& t : tris) {
        for (int i = 0; i < 3; ++i) {
            const std::uint32_t a = t[i], b = t[(i + 1) % 3], c = t[(i + 2) % 3];
            if (uses[Edge(a, b)] != 1) {
                continue;
            }
            Vec3 side = Cross(Sub(v[b].position, v[a].position), up);
            if (Dot(side, Sub(v[c].position, v[a].position)) > 0.0f) {
                side = Mul(side, -1.0f);
            }
            border.push_back({a, b});
            outward[a] = Add(outward[a], side);
            outward[b] = Add(outward[b], side);
            on_rim[a] = on_rim[b] = 1;
        }
    }
    if (border.empty()) {
        put();
        return;
    }
    // The meat: up from the rim, in lumps, lower round the bone.
    std::vector<Vec3> flat_at(v.size());
    std::vector<float> inside(v.size(), 0.0f);
    for (const auto& e : border) {
        rim.push_back(v[e[0]].position);
        rim.push_back(v[e[1]].position);
    }
    for (std::size_t i = 0; i < v.size(); ++i) {
        flat_at[i] = v[i].position;
        if (on_rim[i]) {
            continue;
        }
        float d = 1e9f;
        for (const auto& e : border) {
            d = std::min(d, ToSegment(flat_at[i], v[e[0]].position, v[e[1]].position));
        }
        inside[i] = d;
    }
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (on_rim[i]) {
            continue;
        }
        const float x = std::min(inside[i] / (0.35f * radius), 1.0f);
        const float ease = x * x * (3.0f - 2.0f * x);
        const float u = v[i].uv[0], w = v[i].uv[1];
        const float bone = std::sqrt(u * u + w * w);
        const float round = 1.0f - 0.8f * (1.0f - Flesh::Smooth(0.2f, 0.45f, bone));
        const float lumps = (Flesh::Noise(u * 2.9f + 31.0f, w * 2.9f + 5.0f) - 0.45f) +
                            0.45f * (Flesh::Noise(u * 7.3f + 3.0f, w * 7.3f + 57.0f) - 0.5f);
        const float h = radius * ease * round * (Swell + Lumps * 2.0f * lumps);
        const float in = std::min(inside[i] / (0.22f * radius), 1.0f);
        v[i].position = Add(
            flat_at[i], Mul(up, lining > 0.0f
                                    ? -lining * in * (2.0f - in) + 0.05f * radius * in * lumps
                                    : std::clamp(h, -0.10f * radius, 0.30f * radius)));
    }
    std::vector<Vec3> normals(v.size());
    for (const auto& t : tris) {
        const Vec3 x = Cross(Sub(v[t[1]].position, v[t[0]].position),
                             Sub(v[t[2]].position, v[t[0]].position));
        const Vec3 n = Dot(x, up) < 0.0f ? Mul(x, -1.0f) : x;
        for (const std::uint32_t i : t) {
            normals[i] = Add(normals[i], n);
        }
    }
    for (std::size_t i = 0; i < v.size(); ++i) {
        const float share = std::clamp(1.0f - inside[i] / (RimBand * radius + 0.001f), 0.0f, 1.0f);
        v[i].normal = Mul(Unit(normals[i], up), lining > 0.0f ? LiningOf(share) : MeatOf(share));
    }
    put();

    // The bones' stubs, about where the cut bone's line meets the cap (flesh (0, 0)).
    for (const auto& t : tris) {
        const auto &a = v[t[0]].uv, &b = v[t[1]].uv, &c = v[t[2]].uv;
        const float d = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
        if (bones.empty()) {
            break;
        }
        if (std::abs(d) < 1e-10f) {
            continue;
        }
        const float s = ((-a[0]) * (c[1] - a[1]) - (-a[1]) * (c[0] - a[0])) / d;
        const float r = ((b[0] - a[0]) * (-a[1]) - (b[1] - a[1]) * (-a[0])) / d;
        if (s < -1e-4f || r < -1e-4f || s + r > 1.0002f) {
            continue;
        }
        const Vec3 pa = flat_at[t[0]], ab = Sub(flat_at[t[1]], pa), ac = Sub(flat_at[t[2]], pa);
        const Vec3 middle = Add(pa, Add(Mul(ab, s), Mul(ac, r)));
        // The cap's axes across the bone, its flesh units along them: y the way the body faces
        // (model space's z), as far as the cap lies that way.
        const Vec3 x = Unit(Cross(up, std::abs(up.z) < 0.9f ? Vec3{0, 0, 1} : Vec3{0, 1, 0}),
                            {1, 0, 0});
        const Vec3 y = Dot(Cross(up, x), {0, 0, 1}) < 0.0f ? Cross(x, up) : Cross(up, x);
        for (const Bone& bone : bones) {
            const Vec3 axis = Add(middle, Mul(Add(Mul(x, bone.u), Mul(y, bone.v)), metres));
            float room = 1e9f;
            for (const auto& e : border) {
                room = std::min(room, ToSegment(axis, v[e[0]].position, v[e[1]].position));
            }
            if (room < 1.25f * bone.radius * metres) {
                continue; // (it would come out through the skin)
            }
            constexpr std::uint32_t Sides = 18;
            // Rings from under the meat up: the wall, the broken edge out and in, the marrow's.
            struct Ring {
                float radius, height, jag, tilt, marrow;
            };
            const float proud = std::min(BoneProud * radius, BoneProudMaxM);
            const std::array<Ring, 5> rings{{{1.06f, -0.12f * radius, 0.0f, 0.0f, 0.0f},
                                             {1.00f, 0.55f * proud, 0.55f, 0.15f, 0.0f},
                                             {0.93f, 0.92f * proud, 1.0f, 0.9f, 0.0f},
                                             {0.66f, 0.80f * proud, 0.8f, 2.5f, 0.15f},
                                             {0.52f, (bone.solid ? 0.85f : 0.30f) * proud, 0.25f,
                                              1.0f, bone.solid ? 0.1f : 0.9f}}};
            const auto first = static_cast<std::uint32_t>(out.vertices.size());
            const auto place = [&](float across, float turn, float height, Vec3 normal, float marrow) {
                Vertex p = v[t[0]];
                const float cx = std::cos(turn), cy = std::sin(turn);
                p.position = Add(axis, Add(Mul(up, height), Mul(Add(Mul(x, cx), Mul(y, cy)),
                                                                across * bone.radius * metres)));
                p.uv = {0.19f * across * cx, 0.19f * across * cy};
                p.normal = Mul(normal, BoneOf(marrow));
                out.vertices.push_back(p);
            };
            for (std::size_t k = 0; k < rings.size(); ++k) {
                const Ring& ring = rings[k];
                for (std::uint32_t i = 0; i < Sides; ++i) {
                    const float turn = 6.2831853f * static_cast<float>(i) / Sides;
                    // Broken: high on one side, splintered; and never a true circle.
                    const float seed = bone.u * 17.0f + bone.v * 7.0f + metres * 900.0f;
                    const float round = 1.0f + 0.34f * (Flesh::Noise(std::cos(turn) * 1.3f + seed,
                                                                     std::sin(turn) * 1.3f + 5.0f) -
                                                        0.5f);
                    const float jag = 0.45f * std::sin(turn + seed) +
                                      0.55f * (Flesh::Noise(turn * 2.4f + seed, 3.0f) - 0.5f) +
                                      0.45f * (Flesh::Hash(static_cast<float>(i) + seed, 9.0f) - 0.5f);
                    const Vec3 side = Add(Mul(x, std::cos(turn)), Mul(y, std::sin(turn)));
                    place(ring.radius * round, turn, ring.height + ring.jag * jag * proud,
                          Unit(Add(k == 4 ? Mul(side, -1.0f) : side, Mul(up, ring.tilt)), up),
                          ring.marrow);
                }
            }
            place(0.0f, 0.0f, (bone.solid ? 0.95f : 0.22f) * proud, up, bone.solid ? 0.0f : 1.0f);
            const std::uint32_t last = first + Sides * static_cast<std::uint32_t>(rings.size());
            for (std::uint32_t k = 0; k + 1 < rings.size(); ++k) {
                for (std::uint32_t i = 0; i < Sides; ++i) {
                    const std::uint32_t p = first + k * Sides + i,
                                        q = first + k * Sides + (i + 1) % Sides;
                    out.triangles.push_back({p, q, q + Sides});
                    out.triangles.push_back({p, q + Sides, p + Sides});
                }
            }
            for (std::uint32_t i = 0; i < Sides; ++i) {
                out.triangles.push_back({last - Sides + i, last - Sides + (i + 1) % Sides, last});
            }
        }
        break;
    }

    // The skin along the rim: a ribbon out of the cut and a little outward, for the shader to tear.
    // Its texture: u along the rim, v out to its end. And one inward, under the skin: the shader
    // eats the skin's own edge away in places, and the fat and the meat show there.
    const float reach = std::min(Fringe * radius, FringeMaxM);
    const float under = std::min(0.30f * radius, 0.013f);
    std::unordered_map<std::uint32_t, std::uint32_t> next;
    for (const auto& e : border) {
        next.try_emplace(e[0], e[1]);
    }
    while (!next.empty()) {
        const std::uint32_t start = next.begin()->first;
        std::uint32_t at = start;
        float along = 0.0f;
        constexpr std::uint32_t Rows = 4, Under = 3;
        std::int64_t before = -1;
        const auto column = [&](std::uint32_t i, float u) {
            const Vec3 side = Unit(outward[i], up);
            const float lean = 0.10f + 0.75f * Flesh::Noise(u * 0.9f + 13.0f, radius * 700.0f);
            const auto first = static_cast<std::int64_t>(out.vertices.size());
            for (std::uint32_t k = 0; k < Rows; ++k) {
                const float h = static_cast<float>(k) / (Rows - 1);
                Vertex p = v[i];
                p.uv = {u, h};
                p.position = Add(v[i].position, Add(Mul(up, reach * (h - 0.05f)),
                                                    Mul(side, reach * lean * h * h)));
                p.normal = Mul(Unit(Add(side, Mul(up, -lean * h)), up), FringeOf(h));
                out.vertices.push_back(p);
            }
            for (std::uint32_t k = 0; k < Under; ++k) {
                const float h = static_cast<float>(k) / (Under - 1);
                Vertex p = v[i];
                p.position = Add(v[i].position,
                                 Add(Mul(up, -under * h), Mul(side, -0.0012f - 0.30f * under * h)));
                p.uv = {v[i].uv[0] * (1.0f + 0.25f * h), v[i].uv[1] * (1.0f + 0.25f * h)};
                p.normal = Mul(side, lining > 0.0f ? LiningOf(0.9f) : MeatOf(0.90f - 0.45f * h));
                out.vertices.push_back(p);
            }
            if (before >= 0) {
                for (std::uint32_t k = 0; k + 1 < Rows + Under; ++k) {
                    if (k + 1 == Rows) {
                        continue; // (two ribbons)
                    }
                    const auto p = static_cast<std::uint32_t>(before) + k,
                               q = static_cast<std::uint32_t>(first) + k;
                    out.triangles.push_back({p, q, q + 1});
                    out.triangles.push_back({p, q + 1, p + 1});
                }
            }
            before = first;
        };
        column(start, 0.0f);
        while (true) {
            const auto it = next.find(at);
            if (it == next.end()) {
                break;
            }
            const std::uint32_t to = it->second;
            next.erase(it);
            along += Length(Sub(v[to].position, v[at].position)) / FringeTurnM;
            column(to, along);
            at = to;
            if (at == start) {
                break;
            }
        }
    }
}

// Every cap of one side of a cut, the body's or the piece's. What is worn over the skin has caps of
// its own over the skin's, the bone's line through them all: the smallest of those is the limb
// (its meat, the bones), a clearly larger one is a sleeve's or a trouser leg's opening, and goes in
// behind it.
inline constexpr float LiningOver = 1.35f;  // of the limb's area
inline constexpr float LiningM = 0.022f, LiningMaxM = 0.12f;
inline void DressAll(std::span<const Mesh* const> meshes, std::uint32_t cap_material, Bones bones,
                     Surface& out, std::vector<Vec3>& rim) {
    struct Cap {
        const Mesh* mesh;
        std::vector<std::array<std::uint32_t, 3>> triangles;
        float bone; // its area, where the bone passes through it
        Vec3 middle{}, up{};
    };
    std::vector<Cap> caps;
    std::size_t limb = 0;
    float least = 0.0f;
    for (const Mesh* mesh : meshes) {
        for (auto& cap : CapsOf(*mesh, cap_material)) {
            Cap c{mesh, std::move(cap), 0.0f};
            c.bone = BoneArea(*mesh, c.triangles);
            for (const auto& t : c.triangles) {
                for (const std::uint32_t i : t) {
                    c.middle = Detail::Add(c.middle, mesh->vertices[i].position);
                    c.up = Detail::Add(c.up, mesh->vertices[i].normal);
                }
            }
            c.middle = Detail::Mul(c.middle, 1.0f / static_cast<float>(3 * c.triangles.size()));
            c.up = Detail::Unit(c.up, {0.0f, 1.0f, 0.0f});
            // (A strand's or a finger's cap the line happens to touch is no limb.)
            if (c.bone > 3.0f * LeastRadiusM * LeastRadiusM && (least == 0.0f || c.bone < least)) {
                least = c.bone;
                limb = caps.size();
            }
            caps.push_back(std::move(c));
        }
    }
    for (std::size_t i = 0; i < caps.size(); ++i) {
        const Cap& c = caps[i];
        float lining = 0.0f;
        if (least > 0.0f && i != limb && c.bone > LiningOver * least) {
            const float behind =
                Detail::Dot(Detail::Sub(c.middle, caps[limb].middle), c.up); // the limb's end, in
            lining = std::clamp(behind + 0.012f, LiningM, LiningMaxM);
        }
        Dress(*c.mesh, c.triangles, least > 0.0f && i == limb ? BonesOf(bones) : std::span<const Bone>{},
              lining, out, rim);
    }
}

// The body's own skin and clothes beside the wound (the stump's collar). The game still draws the
// whole body, its cut part shrunk away inside it, and the skin that blends into that part goes
// with it: a stump of its own drawing alone is pinched to a cone short of the wound. So the skin
// that blends, as it was at the cut, is drawn over it with the wound: every triangle of `mesh`
// (the cut's body side, posed) with a vertex on a detached bone, from just under the game's skin
// where nothing pulls it to just over it at the wound.
inline constexpr float CollarFrom = 0.01f;   // of a vertex's weight
inline constexpr float CollarOverM = 0.0008f, CollarUnderM = -0.0003f;
// Its normals' length: how much of the wound's blood it takes (none at its outer edge, where the
// game's own clean skin goes on), for whoever puts the blood on it.
constexpr float CollarSoak(float share) { return 0.25f + 0.75f * share; }
constexpr float SoakShare(float length) {
    return std::clamp((length - 0.25f) / 0.75f, 0.0f, 1.0f);
}

inline float DetachedShare(const Vertex& v, std::span<const std::uint8_t> detached) {
    float share = 0.0f;
    for (const Influence& i : v.skin) {
        if (i.weight > 0.0f && i.bone < detached.size() && detached[i.bone]) {
            share += i.weight;
        }
    }
    return share;
}

inline Mesh Collar(const Mesh& mesh, std::uint32_t cap_material,
                   std::span<const std::uint8_t> detached) {
    std::vector<float> share(mesh.vertices.size());
    for (std::size_t i = 0; i < share.size(); ++i) {
        share[i] = DetachedShare(mesh.vertices[i], detached);
    }
    Mesh out;
    std::vector<std::uint32_t> at(mesh.vertices.size(), 0xFFFFFFFFu);
    for (const Triangle& t : mesh.triangles) {
        if (t.material == cap_material ||
            std::max({share[t.index[0]], share[t.index[1]], share[t.index[2]]}) < CollarFrom) {
            continue;
        }
        Triangle n = t;
        for (std::uint32_t& i : n.index) {
            if (at[i] == 0xFFFFFFFFu) {
                Vertex v = mesh.vertices[i];
                const float up = CollarUnderM + (CollarOverM - CollarUnderM) *
                                                    Flesh::Smooth(0.0f, 0.12f, share[i]);
                v.position = Detail::Add(v.position, Detail::Mul(v.normal, up));
                v.normal = Detail::Mul(Detail::Unit(v.normal, {0, 1, 0}),
                                       CollarSoak(Flesh::Smooth(0.02f, 0.35f, share[i])));
                at[i] = static_cast<std::uint32_t>(out.vertices.size());
                out.vertices.push_back(v);
            }
            i = at[i];
        }
        out.triangles.push_back(n);
    }
    return out;
}

// Blood soaked into the piece's own skin and clothes: 1 at the rim, 0 from SoakM on.
inline constexpr float SoakM = 0.11f;
class Soak {
public:
    // `rim`: edges, two points each.
    explicit Soak(std::span<const Vec3> rim) : edges_{rim.begin(), rim.end()} {
        const std::size_t stride = std::max<std::size_t>(1, rim.size() / 160);
        for (std::size_t i = 0; i < rim.size(); i += stride) {
            points_.push_back(rim[i]);
            low_ = {std::min(low_.x, rim[i].x), std::min(low_.y, rim[i].y),
                    std::min(low_.z, rim[i].z)};
            high_ = {std::max(high_.x, rim[i].x), std::max(high_.y, rim[i].y),
                     std::max(high_.z, rim[i].z)};
        }
    }
    float At(Vec3 p) const {
        if (points_.empty() || p.x < low_.x - SoakM || p.y < low_.y - SoakM ||
            p.z < low_.z - SoakM || p.x > high_.x + SoakM || p.y > high_.y + SoakM ||
            p.z > high_.z + SoakM) {
            return 0.0f;
        }
        float d2 = SoakM * SoakM;
        for (const Vec3& q : points_) {
            const Vec3 d = Detail::Sub(p, q);
            d2 = std::min(d2, Detail::Dot(d, d));
        }
        float d = std::sqrt(d2);
        if (d < FineM) { // near it, where the skin's edge is torn: from the edges themselves
            for (std::size_t i = 0; i + 1 < edges_.size(); i += 2) {
                d = std::min(d, Detail::ToSegment(p, edges_[i], edges_[i + 1]));
            }
        }
        return 1.0f - d / SoakM;
    }

private:
    static constexpr float FineM = 0.03f;
    std::vector<Vec3> edges_;
    std::vector<Vec3> points_;
    Vec3 low_{1e9f, 1e9f, 1e9f}, high_{-1e9f, -1e9f, -1e9f};
};

} // namespace VR::Sever::Wound
