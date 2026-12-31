// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>
#include <unordered_map>
#include "common/types.h"

// Skip hidden scenery (core/vr/hidden_scenery.h), the game's half: which "hidden" still counts.
// The GPU's answer about a block's box is a few frames old. It says nothing about what was outside
// the view then: with a turn of the head that comes into view, and a block that reaches into it
// would pop up late. So a block stays hidden only while everything of its box that is in view now
// was in view in the very frame its box was tested in. (What a step reveals from behind a corner
// still comes a few frames late, as in the game itself.)
namespace VR::HiddenScenery {

struct Vec {
    float x{}, y{}, z{};
    friend Vec operator+(Vec a, Vec b) {
        return {a.x + b.x, a.y + b.y, a.z + b.z};
    }
    friend Vec operator-(Vec a, Vec b) {
        return {a.x - b.x, a.y - b.y, a.z - b.z};
    }
    friend Vec operator*(Vec a, float s) {
        return {a.x * s, a.y * s, a.z * s};
    }
};
inline float Dot(Vec a, Vec b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

/// What the two eyes see together, as tangents from the view's middle (0: not known, nothing
/// counts as hidden).
struct Reach {
    float left{}, right{}, up{}, down{};
    [[nodiscard]] bool Valid() const {
        constexpr float Most = 8.0f; // 83 degrees
        return left > 0.0f && right > 0.0f && up > 0.0f && down > 0.0f && left < Most &&
               right < Most && up < Most && down < Most;
    }
};

/// The reach of a camera record (vr_session.h CameraRecord; a template for the tests). Not valid:
/// the game's own camera (a cutscene), a tilted one (DIBR), an eye zoomed in by the Monocular,
/// unknown angles.
template <class Record>
Reach ReachOf(const Record& r) {
    constexpr auto valid = [](float angle) {
        return angle > 0.0f && angle < std::numbers::pi_v<float> / 2.0f;
    };
    if (!r.driven || r.pitch_bias != 0.0f || r.monocular_eye >= 0)
        return {};
    float left = 0.0f, right = 0.0f, up = 1.5f, down = 1.5f;
    for (const auto& fov : r.eye_fov) {
        if (!valid(-fov.angle_left) || !valid(fov.angle_right) || !valid(fov.angle_up) ||
            !valid(-fov.angle_down))
            return {};
        left = std::max(left, -fov.angle_left);
        right = std::max(right, fov.angle_right);
        up = std::min(up, fov.angle_up);
        down = std::min(down, -fov.angle_down);
    }
    return {std::tan(left), std::tan(right), std::tan(up), std::tan(down)};
}

/// The flat screen: all of the game's own picture, by its projection: the scales across and up, and
/// how far its middle is moved (1 = half the picture).
inline Reach ReachOf(float across, float up, float across_shift, float up_shift) {
    if (!(across > 0.0f && up > 0.0f))
        return {};
    return {(1.0f + across_shift) / across, (1.0f - across_shift) / across, (1.0f - up_shift) / up,
            (1.0f + up_shift) / up};
}

/// The game's camera in one frame (its world, metres).
struct View {
    Vec at, right, up, ahead;
    Reach reach;
};

struct Box {
    Vec low, high;
};

inline float DistanceSquared(const Box& box, Vec from) {
    const auto off = [](float low, float high, float x) {
        return std::max({low - x, x - high, 0.0f});
    };
    const Vec d{off(box.low.x, box.high.x, from.x), off(box.low.y, box.high.y, from.y),
                off(box.low.z, box.high.z, from.z)};
    return Dot(d, d);
}

// Nearer than this a box may reach through the camera's near plane, where it has no pixels.
inline constexpr float NearestBox = 1.0f;
// This much past the old view's edge still counts as seen (0.35 degrees: a head held still).
inline constexpr float EdgeSlack = 0.0061f;
// Farther than this between the two views the camera jumped (a dodge makes 0.7 m in the few frames
// an answer takes): what hid a box from there says nothing here.
inline constexpr float FarthestStep = 1.0f;

// A frame usually has hundreds of boxes but only a few different query frames.
// The four rays and old view planes depend only on the two cameras.
struct ViewTest {
    struct Side {
        Vec normal, current;
        float safe_distance_sq, corner_distance_sq;
    };
    Vec now_at{}, then_at{};
    std::array<Side, 4> sides{};
    bool valid{};

    ViewTest() = default;
    ViewTest(const View& now, const View& then) : now_at(now.at), then_at(then.at) {
        const Vec moved = now.at - then.at;
        const Vec all = moved + now.right + now.up + now.ahead + then.right + then.up + then.ahead;
        if (!now.reach.Valid() || !then.reach.Valid() || !std::isfinite(all.x + all.y + all.z) ||
            Dot(moved, moved) > FarthestStep * FarthestStep)
            return;
        std::array<Vec, 4> corners;
        for (u32 i = 0; i < 4; ++i) {
            const Vec ray = now.ahead + now.right * (i & 1 ? now.reach.right : -now.reach.left) +
                            now.up * (i & 2 ? now.reach.up : -now.reach.down);
            const float length = std::sqrt(Dot(ray, ray));
            if (!(length > 0.0f) || !std::isfinite(length))
                return;
            corners[i] = ray * (1.0f / length);
        }
        const auto side = [&](Vec out, float tangent, Vec current) {
            const float scale = 1.0f / std::sqrt(1.0f + tangent * tangent);
            const Vec n = (out - then.ahead * tangent) * scale;
            // Tilt the old plane out by atan(EdgeSlack). A positive distance at
            // normalized corners can underestimate the middle of an edge. Against
            // the tilted plane we require a nonpositive bound, which holds for
            // every direction between the corners too.
            const Vec limit = n - (then.ahead + out * tangent) * (EdgeSlack * scale);
            // Solve most + shift / distance <= slack once per pair of views.
            // The walk then only needs the squared distance it already has.
            const auto distance_sq = [&](Vec plane, float slack) {
                float most = -1.0f;
                for (const Vec& ray : corners)
                    most = std::max(most, Dot(plane, ray));
                const float shift = std::max(Dot(plane, moved), 0.0f);
                if (most >= slack)
                    return std::numeric_limits<float>::infinity();
                const float distance = shift / (slack - most);
                return distance * distance;
            };
            const float corners_only = distance_sq(n, EdgeSlack);
            return Side{n, current, std::max(corners_only, distance_sq(limit, 0.0f)), corners_only};
        };
        sides = {side(then.right, then.reach.right, now.right - now.ahead * now.reach.right),
                 side(then.right * -1.0f, then.reach.left, now.right * -1.0f - now.ahead * now.reach.left),
                 side(then.up, then.reach.up, now.up - now.ahead * now.reach.up),
                 side(then.up * -1.0f, then.reach.down, now.up * -1.0f - now.ahead * now.reach.down)};
        valid = true;
    }

    [[nodiscard]] bool Contains(const Box& box) const {
        // A box clipping the near plane when it was queried can have no pixels
        // even if it has moved clear by the time the answer arrives.
        if (!valid || !(box.low.x <= box.high.x && box.low.y <= box.high.y &&
                        box.low.z <= box.high.z) ||
            !(DistanceSquared(box, then_at) > NearestBox * NearestBox))
            return false;
        const float nearest_sq = DistanceSquared(box, now_at);
        const Vec middle = (box.low + box.high) * 0.5f, half = (box.high - box.low) * 0.5f;
        const Vec all = middle + half;
        if (!std::isfinite(all.x + all.y + all.z) || !std::isfinite(nearest_sq) ||
            !(nearest_sq > NearestBox * NearestBox))
            return false;
        const auto radius = [&](Vec n) {
            return std::abs(n.x) * half.x + std::abs(n.y) * half.y + std::abs(n.z) * half.z;
        };
        for (const auto& [n, current, safe_sq, corners_sq] : sides) {
            if (nearest_sq >= safe_sq || Dot(n, middle - then_at) + radius(n) <= 0.0f)
                continue;
            // Keep every rejection of the old corner test. In the newly uncertain
            // strip, avoid waking boxes wholly beyond the current edge. Leave
            // extra clearance for both eyes even with a wide field of view.
            if (nearest_sq < corners_sq ||
                !(Dot(current, middle - now_at) - radius(current) > 0.15f))
                return false;
        }
        return true;
    }
};

inline bool SeenBefore(const View& now, const View& then, const Box& box) {
    return ViewTest{now, then}.Contains(box);
}

// The game's shown-to frame is exclusive. Recheck a hidden block on its last protected
// frame so a missed mapping pin on the next frame cannot expose a stale answer.
struct VisibilityHold {
    s32 frame;
    s32 until = std::min(frame, INT32_MAX - 2) + 2;

    [[nodiscard]] constexpr bool NeedsCheck(s32 shown_to) const {
        return shown_to < until;
    }
};

/// Which frame the last answer about each of the game's blocks is from. The game asks about a block
/// again as soon as it has taken an answer, so an answer was tested in the frame of the one before
/// it. One thread: the game's.
class Blocks {
public:
    static constexpr u32 Views = 16;

    struct Block {
        u32 asked{};    // the frame its open question is from, 0 = we do not know
        u32 answered{}; // the frame its last answer tested it in, 0 = we do not know
        u32 visited{};  // the last frame the game went through it
        u32 left_out_at{};
        bool fresh{};   // it had no question at that visit
        u64 left_out{}; // tests only: left out in frame left_out_at - 0, - 1, ...
    };

    /// While the game goes through its blocks: it takes an answer, and asks again in this frame.
    Block& Answered(u64 address) {
        Block& b = blocks[address];
        if (b.visited != frame)
            b.asked = 0; // out of sight in between: another question
        b.answered = b.asked;
        b.asked = frame + 1;
        b.visited = frame + 1;
        return b;
    }
    // Age out the whole history without clearing or reallocating the table.
    void Invalidate() {
        frame += Views;
    }
    /// It has gone through them all, in this view.
    void Finish(const View& view) {
        ++frame;
        views[frame % Views] = view;
        ready = 0;
        if (blocks.size() > 16384)
            blocks.clear(); // (areas come and go: the blocks of old ones)
    }
    /// Then each block that asks for itself. `open`: it has a question (else it asks with a new one
    /// before the next frame).
    Block& Visit(u64 address, bool open) {
        Block& b = blocks[address];
        const bool before = b.visited + 1 == frame || b.visited == frame;
        if (!before)
            b.answered = 0; // the same address may now be a different block
        b.visited = frame;
        if (!open || !before) {
            b.asked = 0;
            b.fresh = !open;
        } else if (b.asked == 0 && b.fresh) {
            b.asked = frame - 1; // made after the last frame's visit
        }
        return b;
    }
    /// A hidden block may stay hidden in this frame.
    [[nodiscard]] bool StaysHidden(const Block& b, const Box& box) {
        if (b.answered == 0 || frame - b.answered >= Views)
            return false;
        const u32 i = b.answered % Views;
        if (!(ready & (1u << i))) {
            tests[i] = ViewTest{views[frame % Views], views[i]};
            ready |= 1u << i;
        }
        return tests[i].Contains(box);
    }
    [[nodiscard]] u32 Frame() const {
        return frame;
    }

private:
    u32 frame{1};
    std::array<View, Views> views{};
    static_assert(Views <= 32);
    u32 ready{};
    std::array<ViewTest, Views> tests{};
    std::unordered_map<u64, Block> blocks;
};

// Lists of guest pointers. Pin the whole list once, and share the same budget
// with descendants so a nested walk can stop its parent before the next read.
template <class Read, class Visit>
void VisitPointers(VAddr first, VAddr end, u32& remaining, const Read& read, Visit visit) {
    if (!first || end <= first || (end - first) % sizeof(VAddr) != 0 ||
        (end - first) / sizeof(VAddr) > remaining)
        return;
    const auto entries = read(first, end - first);
    if (entries.size() != end - first)
        return;
    for (size_t i = 0; remaining && i < entries.size(); i += sizeof(VAddr)) {
        --remaining;
        VAddr address;
        std::memcpy(&address, entries.data() + i, sizeof(address));
        if (address)
            visit(address);
    }
}

/// The renderer's: what the eyes saw when it last tested a box.
class SharedReach {
public:
    void Store(const Reach& r) {
        sides.store(u64(std::bit_cast<u32>(r.left)) << 32 | std::bit_cast<u32>(r.right),
                    std::memory_order_relaxed);
        heights.store(u64(std::bit_cast<u32>(r.up)) << 32 | std::bit_cast<u32>(r.down),
                      std::memory_order_relaxed);
    }
    [[nodiscard]] Reach Load() const {
        const u64 s = sides.load(std::memory_order_relaxed),
                  h = heights.load(std::memory_order_relaxed);
        return {std::bit_cast<float>(u32(s >> 32)), std::bit_cast<float>(u32(s)),
                std::bit_cast<float>(u32(h >> 32)), std::bit_cast<float>(u32(h))};
    }

private:
    std::atomic<u64> sides{}, heights{};
};
inline SharedReach reach;

} // namespace VR::HiddenScenery
