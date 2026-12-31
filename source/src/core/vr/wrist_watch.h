// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>
#include <span>
#include <utility>
#include <vector>

// The watch on the hunter's left wrist: one model per arm piece (its own case, dial, strap and
// place round the arm), all on one texture sheet, shaped to the sleeve it is worn over. Pure (no
// emulator dependencies).
//
// The arm's frame, millimetres, the wrist joint at 0: X to the fingers, Y out on the side the
// gauge is on (vitals.h: the dorsal axis), Z toward the palm (against its "thumb" axis).
namespace VR::WristWatch {

using s32 = std::int32_t;
using u32 = std::uint32_t;
using u16 = std::uint16_t;
using u8 = std::uint8_t;

struct V3 {
    float x{}, y{}, z{};
};
constexpr V3 operator+(V3 a, V3 b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
constexpr V3 operator*(V3 a, float s) {
    return {a.x * s, a.y * s, a.z * s};
}
constexpr float Dot(V3 a, V3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

// ---- The sleeves: the outer radius round the wrist, 7 mm rows up the arm from -10 mm, every 10
// degrees (from Y, away from the palm) ---------------------------------------------------------
constexpr int Rows = 24;
constexpr int Columns = 36;
constexpr float FirstRowMm = -10.0f;
constexpr float RowMm = 7.0f;
using Shape = std::array<float, Rows * Columns>;

struct Sleeve {
    s32 id{};   // EquipParamProtector (0 = the bare arm)
    bool male{};
    u8 variant{}; // a glove: the coat's `pattern` it is worn with (0 = any); a coat: the cuff the
                  // glove hides (17 the wide one, 18 the narrow one)
    u8 pattern{}; // a coat: which of a glove's own pieces it hides
    std::array<u8, Rows * Columns> half_mm{};
};

// With no gloves on, the game's equipment holds 902000 (the naked body's arms), never -1.
constexpr s32 WornGlove(s32 equipped) {
    return equipped <= 0 || equipped == 902000 ? -1 : equipped;
}

struct Vertex { // the file's
    std::array<std::int16_t, 3> p; // 1/100 mm
    std::array<std::int8_t, 3> n;  // its length: how open the corner is (1/4 .. 1)
    u8 flex;                       // 0 rides with the case, 255 lies on the sleeve
    std::array<u16, 2> t;
    u8 kind; // 0 a place on the sheet, 1..14 a repeating material, 15 health, 16 stamina, 17 lit glass
    u8 lid; // hinged cover, zero in older packs
};
static_assert(sizeof(Vertex) == 16);

// Gauge part in uv.z. Resolve from the fitted glove, so the colour and
// model change together even while a replacement is being built.
constexpr float GaugePart(s32 glove) {
    switch (glove) {
    case 82000:  // Knight
    case 122000: // Choir
    case 222000: // Doll
    case 372000: // Maria
        return 4.0f;
    default:
        return 3.0f;
    }
}

// Linear RGB multipliers for the shared stained linen tile (kind 13).
// Resolve once for the fitted model, which may outlive an outfit change.
constexpr V3 LinenTint(s32 glove) {
    switch (glove) {
    case 32000: // Graveguard
        return {1.04f, 0.78f, 0.74f};
    case 212000: // Madman
        return {2.05f, 2.38f, 3.04f};
    case 232000: // Sullied Bandage
        return {2.15f, 2.52f, 3.80f};
    case 402000: // Old Hunter
        return {0.55f, 0.65f, 0.95f};
    default:
        return {1.0f, 1.0f, 1.0f};
    }
}

struct Watch {
    s32 glove{}; // -1 = the bare arm
    V3 x, t, n;  // the case: to the fingers, to twelve, out of the dial
    V3 at;       // its middle on the sleeve
    float scale{1.0f};
    std::array<V3, 2> number; // vials, bullets
    float number_scale{1.0f};
    std::vector<Vertex> vertices;
    std::vector<u16> indices;
    std::int16_t lid_indices{}; // trailing indices, drawn separately only while moving or shut
};

namespace Detail {
struct Reader {
    std::span<const u8> d;
    std::size_t at{};
    bool ok{true};
    template <typename T>
    T Get() {
        T v{};
        if (!ok || d.size() - at < sizeof(T)) {
            ok = false;
            return v;
        }
        std::memcpy(&v, d.data() + at, sizeof(T));
        at += sizeof(T);
        return v;
    }
    template <typename T>
    void Take(std::vector<T>& out, std::size_t n) {
        if (!ok || (d.size() - at) / sizeof(T) < n) {
            ok = false;
            return;
        }
        out.resize(n);
        std::memcpy(out.data(), d.data() + at, n * sizeof(T));
        at += n * sizeof(T);
    }
};
} // namespace Detail

struct SleeveTable {
    std::vector<s32> long_gloves; // these hide a coat's wide cuff, the others its narrow one
    std::vector<Sleeve> sleeves;

    [[nodiscard]] const Sleeve* Find(s32 id, bool male, u8 variant) const {
        const auto it = std::ranges::find_if(sleeves, [&](const Sleeve& s) {
            return s.id == id && s.male == male && s.variant == variant;
        });
        return it == sleeves.end() ? nullptr : &*it;
    }
    // What the wrist is round in this outfit. An unknown glove (a mod's): none.
    [[nodiscard]] std::optional<Shape> Worn(s32 glove, s32 coat, bool male) const {
        const bool bare = glove <= 0;
        const bool wide = bare || std::ranges::find(long_gloves, glove) == long_gloves.end();
        const Sleeve* const cuff = Find(coat, male, wide ? 18 : 17);
        const Sleeve* arm = nullptr;
        if (!bare) {
            arm = cuff != nullptr ? Find(glove, male, cuff->pattern) : nullptr;
            arm = arm != nullptr ? arm : Find(glove, male, 0);
            if (arm == nullptr) {
                return std::nullopt;
            }
        }
        const Sleeve* const skin = Find(0, male, 0);
        if (skin == nullptr) {
            return std::nullopt;
        }
        Shape out{};
        for (std::size_t i = 0; i < out.size(); ++i) {
            out[i] = 0.5f * static_cast<float>(skin->half_mm[i]) - (bare ? 0.0f : 1.0f);
            if (arm != nullptr) {
                out[i] = std::max(out[i], 0.5f * static_cast<float>(arm->half_mm[i]));
            }
            if (cuff != nullptr) {
                out[i] = std::max(out[i], 0.5f * static_cast<float>(cuff->half_mm[i]));
            }
        }
        return out;
    }
};

inline std::optional<SleeveTable> ParseSleeves(std::span<const u8> data) {
    Detail::Reader r{data};
    const auto magic = r.Get<std::array<char, 4>>();
    const u32 version = r.Get<u32>();
    const u32 count = r.Get<u32>();
    const u32 longs = r.Get<u32>();
    if (!r.ok || std::memcmp(magic.data(), "SLVE", 4) != 0 || version != 1 || count > 4096 ||
        longs > 256) {
        return std::nullopt;
    }
    SleeveTable t;
    r.Take(t.long_gloves, longs);
    t.sleeves.resize(count);
    for (Sleeve& s : t.sleeves) {
        s.id = r.Get<s32>();
        s.male = r.Get<u8>() != 0;
        s.variant = r.Get<u8>();
        s.pattern = r.Get<u8>();
        r.Get<u8>();
        s.half_mm = r.Get<decltype(s.half_mm)>();
    }
    return r.ok ? std::optional{std::move(t)} : std::nullopt;
}

// The finished case and its open lid were scaled together.
constexpr float CaseScale = 0.98f;
constexpr float CaseRatio = CaseScale / 1.06f;
constexpr float LidPin = -26.08f * CaseRatio;
constexpr float LidHeight(s32 glove) {
    return (glove == 352000 ? 5.6f : 2.4f) * CaseRatio;
}

constexpr int BakedOpening(s32 glove) {
    switch (glove) {
    case 132000: return 175;
    case 222000: return 164;
    case 352000: return 170;
    case 372000: return 150;
    default: return 0;
    }
}

// Group complete triangles once on the asset worker. Keep the order within each
// part, the shared index buffer and the single draw for a watch at rest, open.
inline bool PrepareLid(Watch& w) {
    if (w.indices.size() % 3 != 0 ||
        std::ranges::any_of(w.indices, [&](u16 i) { return i >= w.vertices.size(); })) {
        return false;
    }
    if (!BakedOpening(w.glove)) return true;
    std::vector<u16> cover;
    cover.reserve(1350); // current covers have 1266..1275 indices
    std::size_t body = 0;
    for (std::size_t i = 0; i < w.indices.size(); i += 3) {
        const auto a = w.indices[i], b = w.indices[i + 1], c = w.indices[i + 2];
        const auto lid = w.vertices[a].lid;
        if (lid != w.vertices[b].lid || lid != w.vertices[c].lid || lid > 1) return false;
        if (lid) {
            if (w.vertices[a].flex || w.vertices[b].flex || w.vertices[c].flex ||
                cover.size() + 3 > INT16_MAX) return false;
            cover.insert(cover.end(), {a, b, c});
        } else {
            w.indices[body++] = a;
            w.indices[body++] = b;
            w.indices[body++] = c;
        }
    }
    if (!body) return false;
    std::copy(cover.begin(), cover.end(), w.indices.data() + body);
    w.lid_indices = static_cast<std::int16_t>(cover.size()); // zero in old packs
    return true;
}

inline std::optional<std::vector<Watch>> ParseWatches(std::span<const u8> data) {
    Detail::Reader r{data};
    const auto magic = r.Get<std::array<char, 4>>();
    const u32 version = r.Get<u32>();
    const u32 count = r.Get<u32>();
    if (!r.ok || std::memcmp(magic.data(), "WTCH", 4) != 0 || version != 1 || count == 0 ||
        count > 256) {
        return std::nullopt;
    }
    std::vector<Watch> out(count);
    for (Watch& w : out) {
        w.glove = r.Get<s32>();
        const u32 vertices = r.Get<u32>();
        const u32 indices = r.Get<u32>();
        w.x = r.Get<V3>();
        w.t = r.Get<V3>();
        w.n = r.Get<V3>();
        w.at = r.Get<V3>();
        w.scale = r.Get<float>();
        for (V3& p : w.number) {
            p = r.Get<V3>();
            w.number_scale = r.Get<float>();
        }
        if (vertices > 65535 || indices > 600'000 || indices % 3 != 0) {
            return std::nullopt;
        }
        r.Take(w.vertices, vertices);
        r.Take(w.indices, indices);
        if (indices % 2 != 0) {
            r.Get<u16>();
        }
        if (!r.ok || !PrepareLid(w)) {
            return std::nullopt;
        }
    }
    return out;
}

// The radius `up` mm from the wrist toward the elbow, `deg` from Y toward the palm.
inline float Radius(const Shape& s, float up, float deg) {
    const float r = std::clamp((up - FirstRowMm) / RowMm, 0.0f, Rows - 1.001f);
    float a = std::fmod(-deg / 10.0f, static_cast<float>(Columns));
    a = a < 0.0f ? a + Columns : a;
    const int r0 = static_cast<int>(r), a0 = static_cast<int>(a) % Columns;
    const float fr = r - static_cast<float>(r0), fa = a - std::floor(a);
    const auto at = [&](int i, int j) {
        return s[static_cast<std::size_t>(i * Columns + j % Columns)];
    };
    return (at(r0, a0) * (1 - fa) + at(r0, a0 + 1) * fa) * (1 - fr) +
           (at(r0 + 1, a0) * (1 - fa) + at(r0 + 1, a0 + 1) * fa) * fr;
}

// The same sleeve without its folds, never under them: what a strap is laid over.
inline Shape Soften(const Shape& s) {
    const auto over = [](const Shape& q, int i, int j, bool peak, int reach) {
        float v = 0.0f;
        int n = 0;
        for (int a = -1; a <= 1; ++a) {
            for (int b = -reach; b <= reach; ++b) {
                const float x = q[static_cast<std::size_t>(std::clamp(i + a, 0, Rows - 1) * Columns +
                                                           (j + b + Columns) % Columns)];
                v = peak ? std::max(v, x) : v + x;
                ++n;
            }
        }
        return peak ? v : v / static_cast<float>(n);
    };
    const auto pass = [&](const Shape& q, bool peak) {
        Shape o{};
        for (int i = 0; i < Rows; ++i) {
            for (int j = 0; j < Columns; ++j) {
                o[static_cast<std::size_t>(i * Columns + j)] = over(q, i, j, peak, 1);
            }
        }
        return o;
    };
    Shape q = pass(pass(pass(s, true), false), false);
    for (int round = 0; round < 3; ++round) {
        Shape gap{};
        for (std::size_t k = 0; k < q.size(); ++k) {
            gap[k] = std::max(0.0f, s[k] - q[k]);
        }
        gap = pass(pass(gap, true), false);
        for (std::size_t k = 0; k < q.size(); ++k) {
            q[k] += gap[k];
        }
    }
    return q;
}

// How high the case sits: its back rests on the highest point of the sleeve under it.
inline float SeatMm(const Shape& s, const Watch& w) {
    constexpr float Pi = 3.14159265f;
    const float up0 = -w.at.x, reach = 20.5f * w.scale;
    const float around = std::atan2(w.n.z, w.n.y) * 180.0f / Pi;
    float h = 0.0f;
    // Each radial direction is shared by all the rows under the case.
    for (float d = -80.0f; d <= 80.0f; d += 4.0f) {
        const float a = (around + d) * Pi / 180.0f;
        const float radial_y = std::cos(a), radial_z = std::sin(a);
        for (float up = up0 - reach; up <= up0 + reach; up += 3.0f) {
            const float r = Radius(s, up, around + d);
            const V3 p{up0 - up, r * radial_y, r * radial_z};
            const float u = Dot(p, w.x), v = Dot(p, w.t);
            if (u * u + v * v < reach * reach) {
                h = std::max(h, Dot(p, w.n));
            }
        }
    }
    return h;
}

namespace Detail {
struct LidOpening {
    u8 gascoigne_f, gascoigne_m, doll_f, doll_m;
};
inline constexpr LidOpening BareLid{164, 169, 162, 162};
inline constexpr LidOpening CoatLids[] = {
    BareLid,              // 1000
    {102, 110, 100, 100}, // 11000
    {132, 165, 130, 130}, // 21000
    {180, 180, 180, 180}, // 31000
    BareLid,              // 41000
    {141, 172, 143, 171}, // 51000
    {169, 168, 168, 167}, // 61000
    {174, 151, 173, 148}, // 71000
    {170, 159, 168, 158}, // 81000
    BareLid,              // 91000
    {173, 177, 172, 175}, // 101000
    {164, 180, 162, 180}, // 111000
    BareLid,              // 121000
    {180, 175, 180, 174}, // 131000
    {147, 147, 147, 147}, // 141000
    {174, 177, 173, 175}, // 151000
    BareLid,              // 161000 (unused)
    BareLid,              // 171000 (unused)
    {175, 175, 174, 174}, // 181000
    {180, 180, 180, 180}, // 191000
    {180, 180, 178, 180}, // 201000
    BareLid,              // 211000
    {159, 164, 158, 164}, // 221000
    BareLid,              // 231000
    BareLid,              // 241000
    BareLid,              // 251000 (unused)
    BareLid,              // 261000 (unused)
    BareLid,              // 271000 (unused)
    {157, 151, 154, 148}, // 281000
    {164, 180, 162, 180}, // 291000
    {161, 159, 158, 156}, // 301000
    {150, 146, 149, 135}, // 311000
    {174, 173, 172, 172}, // 321000
    {174, 163, 173, 161}, // 331000
    BareLid,              // 341000
    {138, 149, 129, 138}, // 351000
    {147, 160, 137, 137}, // 361000
    {178, 178, 178, 178}, // 371000
    {180, 180, 180, 180}, // 381000
    {170, 170, 168, 168}, // 391000
    BareLid,              // 401000
};
} // namespace Detail

// Maximum opening in the reading pose, allowing a degree of clearance at
// contact. Each row is a coat. The matching male outfit is already baked
// into the mesh. No weapon lookup or animation is needed when changing grip.
constexpr int LidTurnDegrees(s32 glove, s32 coat, bool male) {
    if (glove == 372000) {
        // Maria is baked at 150 degrees. Three slimmer sleeves clear another four.
        if (!male) {
            return 11;
        }
        return coat == 231000 || coat == 291000 || coat == 391000 ? 4 : 0;
    }
    if (glove != 132000 && glove != 222000) {
        return 0; // Old Hunter clears all cuffs at its baked 170 degrees
    }
    const auto index = static_cast<std::size_t>(coat / 10000);
    const bool known = coat >= 1000 && coat % 10000 == 1000 && index < std::size(Detail::CoatLids);
    const auto& row = known ? Detail::CoatLids[index] : Detail::BareLid;
    if (glove == 132000) {
        return (male ? row.gascoigne_m : row.gascoigne_f) - BakedOpening(glove);
    }
    return (male ? row.doll_m : row.doll_f) - BakedOpening(glove);
}

// The usual seat covers the dial. These mixed outfits have a raised cuff just
// beyond it, under the rim or the open lid. Offsets in mm, applied at equip time.
struct CuffOffset {
    float along{}; // toward the fingers
    float lift{};
    int lid_turn{};
};
constexpr CuffOffset CaseClearance(s32 glove, s32 coat, bool male) {
    // Two flared cuffs end just under the elbow-side rim. Seat the case in
    // front of the fold instead of raising the whole dial above it.
    if (coat == 11000 || coat == 21000) {
        switch (glove) {
        case 132000:
        case 222000:
            return {7.0f, 2.5f};
        case 232000:
            return {5.0f, coat == 11000 ? 2.5f : 0.0f};
        case -1:
        case 32000:
        case 82000:
        case 212000:
        case 382000:
        case 392000:
            return {5.5f, 0.0f};
        }
    }
    if (!male && coat == 81000) {
        switch (glove) {
        case 32000:
        case 232000:
            return {-4.0f, 0.0f};
        case 392000:
            return {0.0f, 1.5f};
        case 82000:
        case 382000:
            return {-3.5f, 2.25f};
        case 132000:
        case 222000:
            return {-3.5f, 0.5f};
        }
    }
    // The Knight band follows the raised trim. Clear the elbow-side fold on
    // flared sleeves and the crown on the opposite edge of coat 151000.
    if (glove == 82000) {
        if (coat == 51000 || (!male && coat == 221000)) {
            return {2.5f, 0.0f};
        }
        if (coat == 351000 || coat == 361000) {
            return {1.5f, 0.0f};
        }
        if (!male && coat == 151000) {
            return {0.0f, 1.75f};
        }
    }
    // The Constable watch sits farther up the sleeve. Clear the raised
    // fold of this cuff without lifting the case off the leather.
    if (!male && coat == 51000 && glove == 382000) {
        return {1.75f, 0.0f};
    }
    if ((coat == 141000 && (glove == 32000 || glove == 82000 || glove == 382000)) ||
        (!male && coat == 51000 && glove == 392000)) {
        return {0.0f, 1.0f};
    }
    // The hinges of the open pocket watches extend past the dial footprint.
    if (glove == 132000 || glove == 222000) {
        if (coat == 141000) {
            return {0.0f, glove == 132000 ? 2.25f : 3.0f};
        }
        if (coat == 351000 || coat == 361000) {
            return {4.0f, 1.25f};
        }
    }
    return {};
}

constexpr CuffOffset CuffClearance(s32 glove, s32 coat, bool male) {
    auto offset = CaseClearance(glove, coat, male);
    offset.lid_turn = LidTurnDegrees(glove, coat, male);
    return offset;
}

// In the dial plane, X points toward the fingers and N out of the glass.
// Rotate the lid and its normals together, retaining baked occlusion in their length.
struct LidTurn {
    float sine{}, cosine_delta{};
    V3 pivot{};

    V3 Rotate(const Watch& w, V3 p) const {
        const float x = Dot(p, w.x), n = Dot(p, w.n);
        return p + w.x * (cosine_delta * x - sine * n) +
               w.n * (sine * x + cosine_delta * n);
    }
};

struct Fitted {
    LidTurn lid;
    V3 case_shift{};            // shared by the case, glance detection and both counters
    float lift_mm{};            // the case, against where the model has it
    std::vector<V3> position;   // mm
    float worst_mm{};           // the furthest any of the strap moved
};

// The watch over `worn`, made over `made`: the case rises or sinks as one, the strap follows the
// sleeve, what joins them stretches.
inline Fitted Fit(const Watch& w, const Shape& made, const Shape& worn,
                  CuffOffset cuff = {}) {
    constexpr float Deg = 180.0f / 3.14159265f;
    Fitted out;
    out.position.reserve(w.vertices.size());
    const bool same = made == worn;
    out.lift_mm = same ? 0.0f : SeatMm(worn, w) - SeatMm(made, w) + cuff.lift;
    const Shape from = same ? made : Soften(made), to = same ? made : Soften(worn);
    out.case_shift = same ? V3{} : w.n * out.lift_mm + w.x * cuff.along;
    if (cuff.lid_turn != 0) {
        const float radians = static_cast<float>(cuff.lid_turn) / Deg;
        // Only Gascoigne, Doll and Maria need a second angle. All three
        // use the standard hinge.
        out.lid = {std::sin(radians), std::cos(radians) - 1.0f,
                   w.at + w.x * LidPin + w.n * LidHeight(w.glove)};
    }
    const bool lift_chain = !same && w.glove == 132000 && cuff.lift > 0.0f;
    const V3 correction = w.n * cuff.lift + w.x * cuff.along;
    for (const Vertex& v : w.vertices) {
        V3 p{0.01f * v.p[0], 0.01f * v.p[1], 0.01f * v.p[2]};
        if (v.lid && cuff.lid_turn != 0) {
            p = out.lid.pivot + out.lid.Rotate(w, p + out.lid.pivot * -1.0f);
        }
        if (!same && v.flex == 0) {
            p = p + out.case_shift;
        } else if (!same) {
            const float f = static_cast<float>(v.flex) / 255.0f, r = std::hypot(p.y, p.z);
            float move = 0.0f;
            if (r > 1.0f) {
                const float deg = std::atan2(p.z, p.y) * Deg;
                move = f * (Radius(to, -p.x, deg) - Radius(from, -p.x, deg));
                out.worst_mm = std::max(out.worst_mm, std::abs(move));
            }
            const V3 radial = V3{0.0f, p.y, p.z} * (r > 1.0f ? move / r : 0.0f);
            // The pocket chain's end links ride with the case. Ease back to the
            // fitted sleeve over the next 16 mm, leaving the far side untouched.
            if (lift_chain && v.flex == 255) {
                const float depth = Dot(p, w.n) - Dot(w.at, w.n);
                p = p + correction * std::clamp((depth + 18.0f) / 16.0f, 0.0f, 1.0f);
            }
            p = p + w.n * (out.lift_mm * (1.0f - f)) + radial;
            if (cuff.along != 0.0f) {
                p = p + w.x * (cuff.along * (1.0f - f));
            }
        }
        out.position.push_back(p);
    }
    return out;
}

// The health and stamina tubes (materials 15 and 16), read off a model once, when it is fitted:
// their liquids lie level with the ground (bloodborne_vitals.cpp).
struct Tube {
    static constexpr int Steps = 8;
    std::array<V3, Steps + 1> along{}, out{}; // unit: to the full end, and away from the middle
    // How far the surface of a liquid filled to `level` leans, for what it takes as down (unit, in
    // the model's axes): along the tube over across it, -1.7 .. 1.7. 0 where the tube lies level.
    [[nodiscard]] float Lean(float level, V3 down) const {
        const float at = std::clamp(level, 0.0f, 1.0f) * Steps;
        const int i = std::min(static_cast<int>(at), Steps - 1);
        const float k = at - static_cast<float>(i);
        const auto step = [&](const auto& v) {
            const auto n = static_cast<std::size_t>(i);
            return Dot(v[n] * (1.0f - k) + v[n + 1] * k, down);
        };
        const float a = step(along), o = step(out);
        return std::clamp(-o * a / (a * a + 0.05f), -1.7f, 1.7f);
    }
};
struct Tubes {
    std::array<Tube, 2> tube{};
    std::vector<float> across; // each vertex: 0 the tube's inner side .. 1 its outer (others 0)
};
inline Tubes TubesOf(const Watch& w) {
    Tubes out;
    out.across.resize(w.vertices.size());
    for (int t = 0; t < 2; ++t) {
        // The rings of vertices round the tube, one to a place along it.
        std::vector<std::pair<u16, std::size_t>> order;
        for (std::size_t i = 0; i < w.vertices.size(); ++i) {
            if (w.vertices[i].kind == 15 + t) {
                order.emplace_back(w.vertices[i].t[0], i);
            }
        }
        std::ranges::sort(order);
        struct Ring {
            float u;
            V3 middle;
            std::size_t from, to;
        };
        std::vector<Ring> rings;
        const auto place = [&](std::size_t i) {
            const auto& p = w.vertices[order[i].second].p;
            return V3{0.01f * p[0], 0.01f * p[1], 0.01f * p[2]};
        };
        for (std::size_t i = 0; i < order.size();) {
            std::size_t j = i;
            V3 sum{};
            for (; j < order.size() && order[j].first == order[i].first; ++j) {
                sum = sum + place(j);
            }
            rings.push_back({static_cast<float>(order[i].first) / 65535.0f,
                             sum * (1.0f / static_cast<float>(j - i)), i, j});
            i = j;
        }
        if (rings.size() < 2) {
            continue;
        }
        const auto unit = [](V3 v) { return v * (1.0f / std::max(std::sqrt(Dot(v, v)), 1e-6f)); };
        const auto along = [&](std::size_t i) {
            return unit(rings[std::min(i + 1, rings.size() - 1)].middle +
                        rings[i > 0 ? i - 1 : 0].middle * -1.0f);
        };
        const auto away = [&](std::size_t i) {
            const V3 a = along(i), side = unit({a.y * w.n.z - a.z * w.n.y, a.z * w.n.x - a.x * w.n.z,
                                                a.x * w.n.y - a.y * w.n.x});
            return Dot(side, rings[i].middle + w.at * -1.0f) < 0.0f ? side * -1.0f : side;
        };
        for (std::size_t i = 0; i < rings.size(); ++i) {
            const V3 side = away(i);
            float lo = 1e9f, hi = -1e9f;
            for (std::size_t j = rings[i].from; j < rings[i].to; ++j) {
                const float d = Dot(side, place(j));
                lo = std::min(lo, d);
                hi = std::max(hi, d);
            }
            for (std::size_t j = rings[i].from; j < rings[i].to; ++j) {
                out.across[order[j].second] =
                    hi - lo > 1e-3f ? (Dot(side, place(j)) - lo) / (hi - lo) : 0.5f;
            }
        }
        std::size_t r = 0;
        for (int i = 0; i <= Tube::Steps; ++i) {
            const float u = static_cast<float>(i) / Tube::Steps;
            while (r + 2 < rings.size() && rings[r + 1].u < u) {
                ++r;
            }
            const float k = std::clamp((u - rings[r].u) / std::max(rings[r + 1].u - rings[r].u, 1e-6f),
                                       0.0f, 1.0f);
            const auto n = static_cast<std::size_t>(i);
            out.tube[static_cast<std::size_t>(t)].along[n] =
                unit(along(r) * (1.0f - k) + along(r + 1) * k);
            out.tube[static_cast<std::size_t>(t)].out[n] =
                unit(away(r) * (1.0f - k) + away(r + 1) * k);
        }
    }
    return out;
}

// The dial, rim and strap fittings all use sheet material 0. Identify the dial once at
// fitting time. Negative material slots keep the full 16-bit sheet coordinates exact.
inline int WatchMaterial(s32 glove, const Vertex& v) {
    if (v.kind != 0) {
        return v.kind;
    }
    const int x = v.t[0] / 32, y = v.t[1] / 32; // texels on the 2048 sheet
    switch (glove) {
    case 42000: // vambrace.py: folded silver dial between lid engravings
        return x >= 384 && x < 640 && y >= 1088 && y < 1216 ? -1 : 0;
    case 122000: // reliquary.py: exclude the two studs inside the tile
        if (x >= 850 && x < 875 && y < 1620) {
            return 0;
        }
        return x >= 640 && x < 896 && y >= 1600 && y < 1856 ? -1 : 0;
    case 112000:
    case 342000: {
        // infirmary.py: four octagonal loops share the cut corners of the plate.
        // The hardware over it samples the interior of the same artwork.
        const int u = std::abs(x - 320), t = std::abs(y - 1696);
        const bool corner = (u >= 257 && t >= 70) || (u >= 294 && t >= 65);
        return u <= 304 && t <= 88 && corner ? -2 : 0;
    }
    default:
        return y < 512 ? -1 : 0; // the four round dials
    }
}

// The four 512px plates at y=1088 on the 2048px sheet, in atlas order.
// The coat picks the engraving. The glove still owns the case and all its metalwork.
enum class LidInlay : u16 { ThornAndChalice, Original, Eclipse, NightSteeples };

constexpr LidInlay InlayForCoat(s32 coat) {
    switch (coat) {
    case 61000:  // Yharnam Hunter
    case 111000: // Black Church
    case 291000: // White Church
    case 381000: // Constable
        return LidInlay::NightSteeples;
    case 41000:  // Bone Ash
    case 141000: // Tomb Prospector
    case 211000: // Madman
        return LidInlay::ThornAndChalice;
    case 21000:  // Yahar'gul
    case 121000: // Choir
    case 191000: // Student Uniform
    case 301000: // Student Uniform (alternate)
        return LidInlay::Eclipse;
    default:
        return LidInlay::Original;
    }
}

// The original engraving is painted once, in Gascoigne's iron. The other three pocket watches
// show it in their own case's metal: the shader turns its colour (ShadeWatch), the relief is one.
constexpr int LidMetal(s32 glove) {
    switch (glove) {
    case 222000: // Doll: silver
        return -3;
    case 352000: // Old Hunter: brass
        return -4;
    case 372000: // Maria: gold
        return -5;
    default:
        return 0;
    }
}

// The renderer's texture coordinate: the material in steps of 16, the place on it below.
inline std::array<float, 2> Surface(s32 glove, const Vertex& v, LidInlay inlay) {
    // Only the inside picture uses sheet coordinates on the hinged part.
    // Replace the column bits, retaining all 14 bits of local U and the original V.
    if (v.lid && v.kind == 0) {
        const auto u = (v.t[0] & 0x3fff) | (static_cast<u16>(inlay) << 14);
        const int metal = inlay == LidInlay::Original ? LidMetal(glove) : 0;
        return {16.0f * static_cast<float>(metal) + static_cast<float>(u) / 65536.0f,
                static_cast<float>(v.t[1]) / 65536.0f};
    }
    const bool tile = v.kind >= 1 && v.kind <= 14;
    const float k = tile ? 1.0f / 4096.0f : 1.0f / 65536.0f;
    return {16.0f * static_cast<float>(WatchMaterial(glove, v)) + static_cast<float>(v.t[0]) * k,
            static_cast<float>(v.t[1]) * k};
}

} // namespace VR::WristWatch
