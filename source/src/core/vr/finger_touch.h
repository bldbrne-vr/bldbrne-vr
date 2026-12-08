// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include "core/vr/body_frame.h"
#include "core/vr/hand_grip.h"
#include "core/vr/hand_rig.h"
#include "core/vr/solid_weapon.h"

// The bare hands' fingers on what they touch (vr.ini hand_touch; the user, 2026-11-29: "do the
// fingers interact with the world, or when touching another gun? like each finger separately?").
// hand_rig.h gives each finger its curl from the controller. Here each finger on its own:
//  - one that would be inside something (a wall, the weapon or the hand in the other hand) takes
//    the nearest curl that keeps it out, up to its surface: pointed into a wall it folds, pressed
//    flat on one it opens;
//  - one just short of something on its palm's side curls on until it rests on it: a hand held
//    over a table sets its fingertips down, a hand laid on a barrel closes over it. From further
//    off it only starts toward it, the less the further (RestWeight: no jump at the reach's end).
// It is only what is drawn: a finger pushes, strikes and sounds nothing (no sparks). What the hand
// feels of it (Taps: a tick as fingers land; their drag along a wall) is the presenter's, with the
// bare hand's own softer touch (core/vr/weapon_wall.h Skin).
//
// The palm and any fingers that have run out of give stop against the other hand's weapon
// (Palm, SolidFingers; core/vr/solid_weapon.h).
//
// Pure math in the hunter's model space, game units. tests/test_finger_touch.cpp.
namespace VR::Body::FingerTouch {

struct Capsule {
    Vec3 a{};
    Vec3 b{};
    float r{0.0f};
};

// A surface near the hand: `n` out of it.
struct Wall {
    Vec3 point{};
    Vec3 n{};
};

constexpr int MaxCapsules = 8;
constexpr int MaxWalls = 2;
constexpr float FingerR = 0.009f; // a finger's half thickness (the hunter's own size)
constexpr float ThumbR = 0.011f;
constexpr float PalmR = 0.02f;    // the palm's
constexpr float TipShare = 0.85f; // the last bone's length, of the one before it
// The bare hand's ball against the walls, round its grip (m, times the world scale; 5 cm without
// hand_touch, as a weapon's hand): the knuckles lie 3.7 cm from the grip, so a fist still stops
// about at them, and an open hand comes near enough for its fingertips to reach what it is over.
constexpr float BareHandR = 0.035f;

// What one hand's fingers may meet: the other hand's capsules and the walls found near it.
struct Near {
    std::array<Capsule, MaxCapsules> caps{};
    int cap_count{0};
    std::array<Wall, MaxWalls> walls{};
    int wall_count{0};

    [[nodiscard]] bool Any() const {
        return cap_count > 0 || wall_count > 0;
    }
    void Add(const Capsule& c) {
        if (cap_count < MaxCapsules) {
            caps[static_cast<std::size_t>(cap_count++)] = c;
        }
    }
    void Add(const Wall& w) {
        if (wall_count < MaxWalls) {
            walls[static_cast<std::size_t>(wall_count++)] = w;
        }
    }
};

// A finger from its parent bone (the hand): where each of its three joints sits in the frame of
// the one before it. The bones run along the way the next joint lies, so the tip continues the
// last one.
struct Finger {
    QsTransform root{};           // the hand, model space
    std::array<Vec3, 3> offset{}; // base, middle and tip joints
    float r{FingerR};
};

// Three joints and the fingertip.
using Points = std::array<Vec3, 4>;

// Finger `f` alone at `share` of the fist (hand_rig.h ShapeOf's blend: 0 flat, 1 the fist; below 0
// bent back a little).
inline void ShareShape(Grip::Shape& out, int f, float share) {
    constexpr Grip::Shape fist = Grip::ShapeOf(Grip::Kind::Handle);
    const auto i = static_cast<std::size_t>(f);
    for (std::size_t j = 0; j < 3; ++j) {
        out.bend[i][j] = fist.bend[i][j] * share;
    }
    out.spread[i] = fist.spread[i] * share;
    if (f == 0) {
        out.thumb_oppose = fist.thumb_oppose * share;
    }
}

[[nodiscard]] inline Points PointsOf(const Finger& finger, int f, float share,
                                     const C0000::Skeleton& sk, C0000::Side side) {
    Grip::Shape shape{};
    ShareShape(shape, f, share);
    QsTransform x = finger.root;
    Points out{};
    for (int j = 0; j < 3; ++j) {
        x = Compose(x, {finger.offset[static_cast<std::size_t>(j)],
                        Grip::ShapeLocal(shape, f, j, 1.0f, 1.0f, sk, side), {1.0f, 1.0f, 1.0f}});
        out[static_cast<std::size_t>(j)] = x.t;
    }
    out[3] = x.t + Rotate(x.q, finger.offset[2] * TipShare);
    return out;
}

// The knuckle belongs to the hand. Only the middle joint onward can move with the curl.
[[nodiscard]] inline float WallDepth(const Points& p, float r, const Wall& w) {
    return r - std::min({Dot(p[1] - w.point, w.n), Dot(p[2] - w.point, w.n),
                         Dot(p[3] - w.point, w.n)});
}

// How far the finger is inside what is near it (0 or less: clear by that much).
[[nodiscard]] inline float Inside(const Points& p, float r, const Near& near_by) {
    float worst = -1.0f;
    for (int c = 0; c < near_by.cap_count; ++c) {
        const Capsule& cap = near_by.caps[static_cast<std::size_t>(c)];
        for (std::size_t k = 0; k < 3; ++k) {
            float s = 0.0f, t = 0.0f;
            Solid::Closest(p[k], p[k + 1], cap.a, cap.b, s, t);
            const float d = Length(Lerp(p[k], p[k + 1], s) - Lerp(cap.a, cap.b, t));
            worst = std::max(worst, r + cap.r - d);
        }
    }
    for (int i = 0; i < near_by.wall_count; ++i) {
        const Wall& w = near_by.walls[static_cast<std::size_t>(i)];
        worst = std::max(worst, WallDepth(p, r, w));
    }
    return worst;
}

constexpr float OpenMost = -0.10f;  // bent back this much of the fist at most (a flat hand pressed)
constexpr int FitSteps = 10;        // shares tried between that and the fist
// Then up to the surface. (3 until the 2026-11-29 re-review: a resting fingertip moved in steps of
// about 2 mm as the hand did; 6: a fifth of a millimetre.)
constexpr int FitHalvings = 6;
constexpr float FitSlack = 0.0005f; // inside by less than this is touching (0.5 mm)
constexpr float TouchNear = 0.002f; // clear by less than this is on it

// All inputs are in model axes. At a corner a finger can trail along either contacted face.
[[nodiscard]] inline float WallDragSpeed(Vec3 velocity, const Near& near_by,
                                         unsigned touched_walls, float max_speed) {
    if (!(LengthSq(velocity) <= max_speed * max_speed)) return 0.0f;
    float fastest_sq = 0.0f;
    for (int i = 0; i < near_by.wall_count; ++i) {
        if (touched_walls & (1u << i)) {
            fastest_sq = std::max(fastest_sq, LengthSq(Perp(velocity, near_by.walls[i].n)));
        }
    }
    return std::sqrt(fastest_sq);
}
// A finger curls on to rest on something this much of the fist away at most: all the way within
// RestFull (about 1.5 cm under a relaxed fingertip), then less and less of the way, none at
// RestMost (about 4 cm). (One reach of 0.35, all or nothing, until the 2026-11-29 re-review: at its
// end, 4 to 5 cm off, 1 mm of the hand's travel threw the fingertip 6 to 7 cm.)
constexpr float RestFull = 0.07f;
constexpr float RestMost = 0.25f;
constexpr int RestSteps = 5;

// How much of the way a finger goes to something `extra` of the fist away (1 .. 0, smooth).
[[nodiscard]] constexpr float RestWeight(float extra) {
    const float t = (extra - RestFull) / (RestMost - RestFull);
    const float k = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    return 1.0f - k * k * (3.0f - 2.0f * k);
}

// The finger's share of the fist. Inside something at `want`: the nearest share where it is not,
// taken up to the surface; where none is, the one it is least inside (the nearest of those).
// Clear at `want` and `rest`: curled on toward what it would touch within RestMost, onto it within
// RestFull (RestWeight); else `want`. `inside`: float(float share), as Inside. `touching`: whether
// the finger is on something at the share returned.
// (`at_want`: Inside at `want`, where the caller has it already.)
template <class InsideAt>
[[nodiscard]] inline float FitFrom(float want, float at_want, InsideAt&& inside, bool rest = true,
                                   bool* touching = nullptr) {
    const auto on = [touching](bool is) {
        if (touching != nullptr) {
            *touching = is;
        }
    };
    const auto halve = [&inside](float clear, float in_at) {
        for (int i = 0; i < FitHalvings; ++i) {
            const float mid = 0.5f * (clear + in_at);
            if (inside(mid) > FitSlack) {
                in_at = mid;
            } else {
                clear = mid;
            }
        }
        return clear;
    };
    if (!(at_want > FitSlack)) {
        on(at_want > -TouchNear);
        if (!rest || !(want < 1.0f)) {
            return want;
        }
        float clear = want;
        for (int i = 1; i <= RestSteps; ++i) {
            const float share =
                std::min(want + RestMost * static_cast<float>(i) / RestSteps, 1.0f);
            if (inside(share) > FitSlack) {
                const float extra = halve(clear, share) - want;
                const float w = RestWeight(extra);
                on(!(w < 1.0f));
                return want + extra * w;
            }
            clear = share;
            if (!(share < 1.0f)) {
                break;
            }
        }
        return want; // nothing within its reach
    }
    on(true);
    const float step = (1.0f - OpenMost) / static_cast<float>(FitSteps);
    float clear = want, clear_gap = 1e9f;
    float least = want, least_in = at_want;
    for (int i = 0; i <= FitSteps; ++i) {
        const float share = OpenMost + step * static_cast<float>(i);
        const float in = inside(share);
        const float gap = std::abs(share - want);
        if (!(in > FitSlack)) {
            if (gap < clear_gap) {
                clear = share;
                clear_gap = gap;
            }
        } else if (in < least_in - FitSlack ||
                   (in < least_in + FitSlack && gap < std::abs(least - want))) {
            least = share;
            least_in = std::min(in, least_in);
        }
    }
    if (clear_gap > 1e8f) {
        return least;
    }
    // Toward the wanted share from the clear one: within one step it goes in.
    return halve(clear, clear + std::copysign(std::min(step, clear_gap), want - clear));
}

template <class InsideAt>
[[nodiscard]] inline float Fit(float want, InsideAt&& inside, bool rest = true,
                               bool* touching = nullptr) {
    const float at_want = inside(want);
    return FitFrom(want, at_want, inside, rest, touching);
}

// The five fingers' shares as the rig wants them (hand_rig.h ShapeOf's: thumb, index, then the
// grip's two ranges).
[[nodiscard]] inline std::array<float, 5> SharesOf(const Rig::Curl& c) {
    const float grip = Rig::Clamp01(c.grip);
    const float lower = Rig::Clamp01((grip - 0.02f) / 0.08f);
    const float middle = Rig::Clamp01((grip - 0.35f) / 0.50f);
    std::array<float, 5> out{};
    for (std::size_t f = 0; f < 5; ++f) {
        const float curl = f == 0 ? c.thumb : f == 1 ? c.index : f == 2 ? middle : lower;
        out[f] = Rig::OpenShare + (1.0f - Rig::OpenShare) * Rig::Clamp01(curl);
    }
    return out;
}

// The hand's shape from its fingers' shares (ShapeOf's, each finger its own).
[[nodiscard]] inline Grip::Shape ShapeOf(const std::array<float, 5>& shares) {
    Grip::Shape out{};
    for (int f = 0; f < 5; ++f) {
        ShareShape(out, f, shares[static_cast<std::size_t>(f)]);
    }
    return out;
}

constexpr float SettleS = 0.03f; // a finger takes about 3x this onto or off what it meets (no snap)

// Each finger's change from the rig's share, eased (kept per hand between updates).
struct Held {
    std::array<float, 5> off{};

    void Reset() {
        off = {};
    }
    // `fit`: the share each finger takes now; `want`: the rig's. The shares to draw.
    [[nodiscard]] std::array<float, 5> Step(const std::array<float, 5>& want,
                                            const std::array<float, 5>& fit, float dt) {
        const float k = dt > 0.0f ? 1.0f - std::exp(-dt / SettleS) : 1.0f;
        std::array<float, 5> out{};
        for (std::size_t f = 0; f < 5; ++f) {
            const float to = fit[f] - want[f];
            off[f] = std::isfinite(to) ? off[f] + (to - off[f]) * k : 0.0f;
            if (std::abs(off[f]) < 1e-4f && to == 0.0f) {
                off[f] = 0.0f;
            }
            out[f] = std::clamp(want[f] + off[f], OpenMost, 1.0f);
        }
        return out;
    }
    [[nodiscard]] bool Resting() const {
        return off[0] == 0.0f && off[1] == 0.0f && off[2] == 0.0f && off[3] == 0.0f &&
               off[4] == 0.0f;
    }
};

// The fingers' landings, for a tick in the hand (the presenter's): a finger that comes onto
// something counts once it had been off everything for TapOffS (one trembling on and off a surface
// ticks once).
constexpr float TapOffS = 0.15f;
struct Taps {
    std::array<float, 5> off_s{TapOffS, TapOffS, TapOffS, TapOffS, TapOffS};

    void Reset() {
        off_s.fill(TapOffS);
    }
    // `touching`: each finger on something now (Fit's). How many landed this update.
    [[nodiscard]] int Step(const std::array<bool, 5>& touching, float dt) {
        int landed = 0;
        for (std::size_t f = 0; f < 5; ++f) {
            if (touching[f]) {
                landed += off_s[f] >= TapOffS ? 1 : 0;
                off_s[f] = 0.0f;
            } else {
                off_s[f] = std::min(off_s[f] + std::max(dt, 0.0f), 10.0f);
            }
        }
        return landed;
    }
};

// Haptic history advances on fresh hand poses. Finger animation can still run for both eyes.
struct Feedback {
    std::uint32_t serial{};
    int count{};
    float drag{};
    std::int64_t tap_ns{}, sample_ns{};

    void Reset(bool snap_turn = false) {
        count = 0;
        drag = 0.f;
        tap_ns = sample_ns = 0;
        have_grip = false;
        seed_contact = snap_turn;
        taps.Reset();
    }

    int Sample(bool fresh, std::int64_t now, const std::array<bool, 5>& on, const Vec3* grip,
               const ChrFrame& frame, float scale, const Near& near_by, unsigned faces,
               float max_speed) {
        if (!fresh || now <= sample_ns) return 0;
        const float dt = sample_ns ? static_cast<float>(now - sample_ns) * 1e-9f : 0.f;
        drag = 0.f;
        if (faces && grip && have_grip && dt > 0.f && dt <= .25f) {
            const Vec3 v = RotateToModel(frame, *grip - previous) * (1.f / (dt * scale));
            drag = WallDragSpeed(v, near_by, faces, max_speed);
        }
        if (grip) previous = *grip;
        have_grip = grip != nullptr;
        sample_ns = now;
        const int landed = taps.Step(on, dt);
        // A snap may place the hand on a different surface. Seed the first real contact
        // silently; lifting the fingers and touching again still counts as a landing.
        if (seed_contact) {
            if (grip) seed_contact = false;
            return 0;
        }
        if (landed) {
            ++serial;
            count = landed;
            tap_ns = now;
        }
        return landed;
    }

private:
    Taps taps{};
    Vec3 previous{};
    bool have_grip{}, seed_contact{};
};

// The bare hand's palm against the other hand's weapon, in its weapon bone's frame: across the
// knuckles (index to little finger), and from the wrist to the middle knuckle. `weapon`: the
// weapon bone under the hand; `knuckle`: the fingers' base joints under the hand (thumb first).
// False: the bones do not make a hand (it stays the bare hand: not solid against a weapon).
[[nodiscard]] inline bool Palm(const QsTransform& weapon, const std::array<Vec3, 5>& knuckle,
                               Solid::Shape& out) {
    const Quat inv = Conjugate(weapon.q);
    const auto in_bone = [&](Vec3 hand) { return Rotate(inv, hand - weapon.t); };
    const Vec3 index = in_bone(knuckle[1]), middle = in_bone(knuckle[2]);
    const Vec3 little = in_bone(knuckle[4]), wrist = in_bone({});
    const float width = Length(little - index), length = Length(middle - wrist);
    if (!std::isfinite(width) || !std::isfinite(length) || width < 0.02f || width > 0.2f ||
        length < 0.03f || length > 0.25f) {
        return false;
    }
    out.line = true;
    out.base = index;
    out.tip = little;
    out.line_r = PalmR;
    out.more[0] = {wrist, middle, PalmR};
    out.extra = 1;
    return true;
}

// ---- Fingers that hug, on a hand that is solid ---------------------------------------------------
//
// The user, 2026-12-01, after the soft fingers in the headset ("didn't feel good... at all"): "I
// liked before where the fingers would hug the weapon. I just don't want the fingers to phase
// through the weapon so easily", "the hand shouldn't just clip through the weapon ... it should
// hug it and do the 2cm push", "if I push the other way then the fingers open and bend", and "this
// needs to be SUPER efficient cpu wise". Worked out in a test rig first:
// before, a finger was more than 2 mm inside the other weapon in a
// quarter to half of the frames of a hand moving on it, with hundreds of fingertip jumps (Fit
// takes the nearest clear curl either way, so it jumps through to the far side); with this, in
// none.
//
//  - A finger moves only through curls that keep it clear, from where it was drawn last (FitBase):
//    toward the curl the controller asks for until it touches, then curled on to rest as before.
//    It never jumps through to the far side of anything.
//  - Something coming onto a finger pushes it the way a real finger gives: open (bent back) when
//    the thing is on its palm side, curled when it is on its back. It keeps that side while it is
//    near (KeepSide), and gives only as far as that press can move it in one update.
//  - Past where its base stops, a finger's outer joints close on, each until it touches (the
//    wrap, WrapLevel): a squeeze always, and by themselves a little way round what the finger is
//    on. A sweep from the open side to the first touch, so nothing is ever passed through.
//  - A finger that has run out of give is solid, as the palm is: at the end of its bend (bent
//    right back, the fist, the thumb lifted flat) or wedged, SolidFingers gives the hand's solid
//    shape (Palm) a capsule or two where that finger is. It is held as it is while it is part of
//    that shape (its outer joints still close onto what it is on), and gives again once it is
//    1 cm clear. (Not held, it crept: the capsule that stands for it is up to 3 mm thicker than
//    it, so the hand held on that capsule left the finger room to close a little, which moved
//    the capsule, and so on until it counted as moved off and the hand lunged in.) Everything
//    the palm has against the
//    other weapon is then the fingers' too (solid_weapon.h Separate: the side kept, the give
//    2 cm in, the pass at CrossM, the skin's feel).
//    (The lab stood a finger where it WOULD be at the end of its give from its first touch on, so
//    the hand stopped there without the finger ever being pressed in. In the game's own loop
//    that stand-in held the hand off things the finger itself had slid past: the right thumb
//    past the flank of a bar, held 1 cm off it and then let go at once, 2026-12-01. A finger is
//    solid only where it is. The price: the update it runs out of give, it is in by what the
//    hand moved that update (1 mm at 10 cm/s), and out again the next.)
//  - The thumb, pushed from its palm side, also lifts: its first joint un-opposes until it lies
//    flat beside the hand (ThumbLift; Grip::Shape::thumb_lift, about the mirrored axis on the right
//    hand). It hangs 6 to 7 cm under the fingers, on the hunter's rig as on the test one, and a
//    hand laid on a weapon would else be held up on it.
//
// Cost: nothing at all for a finger that could not reach anything at any curl (Reachable: one
// distance per thing near); else about 15 to 40 poses of that finger an update, each three joint
// rotations and a segment test per thing in reach. test_finger_touch.cpp times a whole hand.

using Joints = std::array<float, 3>; // base, middle and tip joints, each its share of the fist

constexpr float ThumbLift = -1.5f; // the thumb's first joint, un-opposed: flat beside the hand
constexpr float SideNear = 0.004f; // a finger takes the side of a thing it is this near ...
constexpr float SideClear = 0.01f; // ... and keeps it until it is this clear of everything
constexpr float GiveTravel = 0.01f; // pushed, a fingertip moves at most this far in one update ...
constexpr float GivePerM = 8.0f;    // ... and this much more for each metre it is pressed in
constexpr int GiveSteps = 12;
constexpr float SolidNear = 0.03f;   // pushed to within this of the end of its bend: solid from there,
constexpr float SolidClear = 0.01f;  // held as it is, until it is this clear of everything (m:
                                     // SideClear's; at 5 mm a hand held on two fingers at once,
                                     // whose solve moved it 4 mm for an update, let one go)
// A finger whose solid capsules are at most this far in the other hand's things (of its
// thickness) when it runs out of give goes solid thinned by that (Hug::solid_in), touching them;
// further in, it waits, unsolid (a capsule thinned to nearly nothing holds nothing up).
constexpr float SolidMostIn = 0.7f;
constexpr float SolidEaseM = 0.0005f; // the thinning eases off this much an update (well under any
                                      // pair's "inside" line in Separate: a quarter of the two)
constexpr float SweepStep = 0.07f; // the base's way to the wanted curl, tried in such steps
constexpr float WrapReach = 0.45f; // the outer joints close on by themselves this far at most ...
constexpr float WrapFull = 0.6f;   // ... all the way within this much of that, then less and less
constexpr float WrapNear = 0.015f; // ... on a finger this near something (m), fading from touching
// (The first touch is looked for in steps this coarse, then halved in: nothing a finger can meet
// is thin enough to be stepped over, and the fit ends within 1% of the fist, a third of a
// millimetre at a fingertip. 0.08 and 5 halvings cost a third more poses for nothing seen.)
constexpr float WrapStep = 0.15f;
constexpr int WrapHalvings = 4;

// How far finger `f` opens: the thumb also lifts.
[[nodiscard]] constexpr float OpenLimit(int f) {
    return f == 0 ? ThumbLift : OpenMost;
}

// Finger `f`'s joints for a base curl: all three alike; the thumb below the others' open limit only
// lifts (its first joint), the outer two staying at that limit.
[[nodiscard]] constexpr Joints JointsOf(int f, float base) {
    return f == 0 && base < OpenMost ? Joints{base, OpenMost, OpenMost} : Joints{base, base, base};
}

// Finger `f` with each joint at its own share of the fist (ShareShape's, a joint at a time). The
// thumb's first joint below OpenMost: opened that far, and lifted by the rest (Shape::thumb_lift).
inline void JointShape(Grip::Shape& out, int f, const Joints& share) {
    constexpr Grip::Shape fist = Grip::ShapeOf(Grip::Kind::Handle);
    const auto i = static_cast<std::size_t>(f);
    const float first = f == 0 ? std::max(share[0], OpenMost) : share[0];
    out.bend[i][0] = fist.bend[i][0] * first;
    out.bend[i][1] = fist.bend[i][1] * share[1];
    out.bend[i][2] = fist.bend[i][2] * share[2];
    out.spread[i] = fist.spread[i] * first;
    if (f == 0) {
        out.thumb_oppose = fist.thumb_oppose * first;
        out.thumb_lift = fist.thumb_oppose * (first - share[0]);
    }
}

[[nodiscard]] inline Grip::Shape ShapeOf(const std::array<Joints, 5>& joints) {
    Grip::Shape out{};
    for (int f = 0; f < 5; ++f) {
        JointShape(out, f, joints[static_cast<std::size_t>(f)]);
    }
    return out;
}

// A finger ready to be posed many times an update: its joints' rest rotations read once, with the
// fist's angles (what Grip::ShapeLocal looks up for every joint of every pose).
struct Chain {
    QsTransform root{};
    std::array<Vec3, 3> offset{};
    std::array<Quat, 3> rest{};
    std::array<float, 3> bend{}; // the fist's, rad
    float spread{0.0f};
    float oppose{0.0f};
    float r{FingerR};
    bool thumb{false};
    bool right{false}; // the right hand's (its thumb lifts about the mirrored axis)
};

[[nodiscard]] inline Chain ChainOf(const Finger& finger, int f, const C0000::Skeleton& sk,
                                   C0000::Side side) {
    constexpr Grip::Shape fist = Grip::ShapeOf(Grip::Kind::Handle);
    const auto& bones = side == C0000::Right ? Grip::RightFingers : Grip::LeftFingers;
    const auto i = static_cast<std::size_t>(f);
    Chain c{};
    c.root = finger.root;
    c.offset = finger.offset;
    c.r = finger.r;
    c.thumb = f == 0;
    c.right = side == C0000::Right;
    for (std::size_t j = 0; j < 3; ++j) {
        const auto& q = sk.local[static_cast<std::size_t>(bones[i][j])].q;
        c.rest[j] = {q[0], q[1], q[2], q[3]};
        c.bend[j] = fist.bend[i][j];
    }
    c.spread = fist.spread[i];
    c.oppose = f == 0 ? fist.thumb_oppose : 0.0f;
    return c;
}

// Joint `j`'s rotation under its parent at `share` of the fist (Grip::ShapeLocal's own steps).
[[nodiscard]] inline Quat JointLocal(const Chain& c, std::size_t j, float share) {
    Quat q = c.rest[j];
    if (c.thumb) {
        // (Its first joint below OpenMost: opened that far, and lifted by the rest.)
        const float first = j == 0 ? std::max(share, OpenMost) : share;
        if (j == 0 && c.oppose != 0.0f) {
            q = q * AxisAngle(Grip::ThumbOpposeAxis, c.oppose * first);
            if (share < first) {
                q = q * AxisAngle(c.right ? Grip::ThumbLiftAxisRight : Grip::ThumbOpposeAxis,
                                  -(c.oppose * (first - share)));
            }
        }
        if (const float bend = c.bend[j] * first; bend != 0.0f) {
            q = q * AxisAngle(Grip::ThumbBendAxis, bend);
        }
    } else {
        if (j == 0 && c.spread != 0.0f) {
            q = q * AxisAngle(Grip::SpreadAxis, c.spread * share);
        }
        // The bend about Grip::BendAxis, -Y, written out (AxisAngle normalises its axis each
        // time; this is posed a hundred times an update).
        const float half = 0.5f * c.bend[j] * share;
        return q * Quat{0.0f, -std::sin(half), 0.0f, std::cos(half)};
    }
    return Normalize(q);
}

[[nodiscard]] inline QsTransform JointAt(const QsTransform& parent, const Chain& c, std::size_t j,
                                         float share) {
    return Compose(parent, {c.offset[j], JointLocal(c, j, share), {1.0f, 1.0f, 1.0f}});
}

[[nodiscard]] inline Vec3 TipOf(const QsTransform& last, const Chain& c) {
    return last.t + Rotate(last.q, c.offset[2] * TipShare);
}

[[nodiscard]] inline Points PointsOf(const Chain& c, const Joints& share) {
    Points out{};
    QsTransform x = c.root;
    for (std::size_t j = 0; j < 3; ++j) {
        x = JointAt(x, c, j, share[j]);
        out[j] = x.t;
    }
    out[3] = TipOf(x, c);
    return out;
}

// Inside, of the finger from segment `first` on (0: the whole finger; the joints before it have
// not moved, and were clear). A wall counts the joints past the knuckle, as WallDepth.
[[nodiscard]] inline float InsideFrom(const Points& p, float r, const Near& near_by,
                                      std::size_t first) {
    float worst = -1.0f;
    for (int c = 0; c < near_by.cap_count; ++c) {
        const Capsule& cap = near_by.caps[static_cast<std::size_t>(c)];
        float nearest_sq = std::numeric_limits<float>::infinity();
        for (std::size_t k = first; k < 3; ++k) {
            float s = 0.0f, t = 0.0f;
            Solid::Closest(p[k], p[k + 1], cap.a, cap.b, s, t);
            const Vec3 gap = Lerp(p[k], p[k + 1], s) - Lerp(cap.a, cap.b, t);
            nearest_sq = std::min(nearest_sq, LengthSq(gap));
        }
        worst = std::max(worst, r + cap.r - std::sqrt(nearest_sq));
    }
    for (int i = 0; i < near_by.wall_count; ++i) {
        const Wall& w = near_by.walls[static_cast<std::size_t>(i)];
        for (std::size_t k = first + 1; k < 4; ++k) {
            worst = std::max(worst, r - Dot(p[k] - w.point, w.n));
        }
    }
    return worst;
}

// What of `all` the finger could come within `margin` of at any curl, into `out`: by its knuckle,
// which no curl moves. Nothing: the finger is free, at no further cost.
inline void Reachable(const Chain& c, const Near& all, float margin, Near& out) {
    const Vec3 knuckle = Compose(c.root, {c.offset[0], {}, {1.0f, 1.0f, 1.0f}}).t;
    const float grown =
        std::max({std::abs(c.root.s.x), std::abs(c.root.s.y), std::abs(c.root.s.z), 1.0f});
    const float reach =
        (Length(c.offset[1]) + Length(c.offset[2]) * (1.0f + TipShare)) * grown + c.r + margin;
    out.cap_count = 0;
    out.wall_count = 0;
    for (int k = 0; k < all.cap_count; ++k) {
        const Capsule& cap = all.caps[static_cast<std::size_t>(k)];
        const Vec3 along = cap.b - cap.a;
        const float len2 = LengthSq(along);
        const float t =
            len2 > 1e-12f ? std::clamp(Dot(knuckle - cap.a, along) / len2, 0.0f, 1.0f) : 0.0f;
        const float within = reach + cap.r;
        if (LengthSq(knuckle - (cap.a + along * t)) <= within * within) {
            out.Add(cap);
        }
    }
    for (int k = 0; k < all.wall_count; ++k) {
        const Wall& w = all.walls[static_cast<std::size_t>(k)];
        if (Dot(knuckle - w.point, w.n) <= reach) {
            out.Add(w);
        }
    }
}

// Which side of a finger the thing it is meeting lies on: +1 its palm side (curling more goes
// into it), -1 its back. `inside`: float(float base share).
template <class InsideAt>
[[nodiscard]] inline int SideAt(InsideAt&& inside, float share, float lo) {
    return inside(std::min(share + 0.03f, 1.0f)) >= inside(std::max(share - 0.03f, lo)) ? 1 : -1;
}

struct BaseFit {
    float share{0.0f};
    bool touching{false};
    bool pushed{false}; // something came onto it: it gave (drawn there at once, never eased in)
    bool stuck{false};  // ... and could not get clear
};

// The finger's base curl (all three joints together, JointsOf). `from`: where it was drawn last,
// `p_from` and `d_from` its points and Inside there now; `at`: Points(float share); `depth`:
// float(const Points&), as Inside. Clear at `from`: toward `want` through clear curls only, up to
// the first touch, and at `want` curled on to rest as Fit does. Something on it at `from`: away
// from it (`side` kept, else read here), as far as a fingertip travel of GiveTravel and GivePerM
// of its depth clears it; else the least inside of those, stuck.
template <class PointsAt, class DepthOf>
[[nodiscard]] inline BaseFit FitBase(float want, float from, int side, float lo,
                                     const Points& p_from, float d_from, PointsAt&& at,
                                     DepthOf&& depth) {
    const auto inside = [&](float share) { return depth(at(share)); };
    const auto halve = [&inside](float clear, float in_at) {
        for (int i = 0; i < FitHalvings; ++i) {
            const float mid = 0.5f * (clear + in_at);
            if (inside(mid) > FitSlack) {
                in_at = mid;
            } else {
                clear = mid;
            }
        }
        return clear;
    };
    if (d_from > FitSlack) {
        const float dir =
            side != 0 ? static_cast<float>(-side) : static_cast<float>(-SideAt(inside, from, lo));
        const float step = (1.0f - lo) / 40.0f;
        const float travel = GiveTravel + GivePerM * d_from;
        float prev = from, best = from, best_in = d_from;
        for (int i = 1; i <= GiveSteps; ++i) {
            const float share = std::clamp(from + dir * step * static_cast<float>(i), lo, 1.0f);
            const Points p = at(share);
            if (LengthSq(p[3] - p_from[3]) > travel * travel) {
                break;
            }
            const float in = depth(p);
            if (!(in > FitSlack)) {
                return {halve(share, prev), true, true, false};
            }
            if (in < best_in) {
                best = share;
                best_in = in;
            }
            prev = share;
            if (share <= lo || share >= 1.0f) {
                break;
            }
        }
        return {best, true, true, true};
    }
    float at_want = d_from; // (Inside at `want`: known from the way there)
    if (std::abs(want - from) > 1e-6f) {
        const int n =
            std::clamp(static_cast<int>(std::ceil(std::abs(want - from) / SweepStep)), 1, 16);
        float prev = from;
        for (int i = 1; i <= n; ++i) {
            const float share = i == n ? want
                                       : from + (want - from) *
                                                    (static_cast<float>(i) / static_cast<float>(n));
            at_want = inside(share);
            if (at_want > FitSlack) {
                return {halve(prev, share), true, false, false};
            }
            prev = share;
        }
    }
    BaseFit out{};
    // Clear at `want`: its rest, as before.
    out.share = FitFrom(want, at_want, inside, true, &out.touching);
    return out;
}

// How much of the way an outer joint goes to something `extra` of the fist further on, of a reach
// of `most` (RestWeight's curve).
[[nodiscard]] constexpr float WrapWeight(float extra, float most) {
    const float full = WrapFull * most;
    const float t = most > full ? (extra - full) / (most - full) : 1.0f;
    const float k = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    return 1.0f - k * k * (3.0f - 2.0f * k);
}

// One wrap level: the joints from one on closed `e` further (0 ..) from the open side until the
// first touch. `was`: last update's, eased from; `cmd`: what the controller's squeeze asks of
// them past where the base stopped (taken whole, up to the touch); past that they close on by
// `reach` at most, by themselves, on a finger `near_w` (0 .. 1) near something, the less the
// further the touch (WrapWeight); `room`: up to the fist. `depth_at`: float(float e), Inside of
// the joints that move. Never past the first touch, eased or not.
template <class DepthAt>
[[nodiscard]] inline float WrapLevel(float was, float cmd, float room, float reach, float near_w,
                                     float k, DepthAt&& depth_at, bool& wrapped) {
    const float by_itself = near_w > 0.0f ? reach : 0.0f;
    const float most = std::min(cmd + by_itself, room);
    if (!(most > 1e-4f)) {
        // Nothing asked: back out, eased, where that is clear.
        const float e = std::clamp(was * (1.0f - k), 0.0f, std::max(room, 0.0f));
        return e > 1e-3f && !(depth_at(e) > FitSlack) ? e : 0.0f;
    }
    const int n = std::clamp(static_cast<int>(std::ceil(most / WrapStep)), 1, 16);
    float limit = most, prev = 0.0f;
    bool hit = false;
    for (int i = 1; i <= n; ++i) {
        const float e = most * (static_cast<float>(i) / static_cast<float>(n));
        if (depth_at(e) > FitSlack) {
            float clear = prev, in_at = e;
            for (int h = 0; h < WrapHalvings; ++h) {
                const float mid = 0.5f * (clear + in_at);
                if (depth_at(mid) > FitSlack) {
                    in_at = mid;
                } else {
                    clear = mid;
                }
            }
            limit = clear;
            hit = true;
            break;
        }
        prev = e;
    }
    const float to = !hit           ? std::min(cmd, limit)
                     : limit <= cmd ? limit
                                    : cmd + (limit - cmd) * WrapWeight(limit - cmd, reach) * near_w;
    wrapped = wrapped || (hit && to > limit - 0.01f);
    return std::clamp(was + (to - was) * k, 0.0f, limit);
}

// One hand's fingers between updates.
struct Hug {
    std::array<float, 5> from{}; // each finger's base curl as drawn last
    std::array<float, 5> off{};  // ... less the rig's then: eased as Held's, so a free finger is
                                 // the rig's own at once (no lag of its own)
    std::array<float, 5> e1{};   // its outer two joints' wrap past the base, and its last joint's
    std::array<float, 5> e2{};
    std::array<std::int8_t, 5> side{}; // KeepSide's: +1 the thing on its palm side, -1 its back
    std::array<bool, 5> solid{};       // out of give: part of the hand's solid shape, as it is ...
    std::array<float, 5> solid_at{};   // ... since its base curl was this
    // ... and how far each of its solid capsules (CapsulesOf: the ones SolidFingers makes) was in
    // the other hand's things then: that capsule is that much thinner, so it starts just touching
    // them, and the thinning eases off by SolidEaseM an update (the hand is eased out until the
    // finger rests on the surface; never more than the finger is in now). Taken whole, a finger
    // found a few millimetres in made the hand "inside" the weapon for Separate, which let them
    // pass, which cleared the finger, which caught again: the jitter (2026-12-04).
    std::array<std::array<float, 2>, 5> solid_in{};
    bool have{false};    // `from` is this hand's
    bool passing{false}; // it is passing through the other weapon (PassStep until it is out)

    void Reset() {
        *this = {};
    }
    [[nodiscard]] bool AnySolid() const {
        return solid[0] || solid[1] || solid[2] || solid[3] || solid[4];
    }
};

[[nodiscard]] inline int CapsulesOf(const Points& p, float r, std::array<Capsule, 2>& out);

// How far each solid capsule of the finger posed at `p` (CapsulesOf's, at most 2) is in the other
// hand's things (the walls left out; 0 when clear).
[[nodiscard]] inline std::array<float, 2> SolidIn(const Points& p, float r, const Near& near_by) {
    if (near_by.cap_count == 0) {
        return {};
    }
    std::array<Capsule, 2> caps{};
    const int n = CapsulesOf(p, r, caps);
    std::array<float, 2> in{};
    for (int k = 0; k < n; ++k) {
        const Capsule& f = caps[static_cast<std::size_t>(k)];
        float worst = 0.0f;
        for (int c = 0; c < near_by.cap_count; ++c) {
            const Capsule& cap = near_by.caps[static_cast<std::size_t>(c)];
            float s = 0.0f, t = 0.0f;
            Solid::Closest(f.a, f.b, cap.a, cap.b, s, t);
            const float d = Length(Lerp(f.a, f.b, s) - Lerp(cap.a, cap.b, t));
            worst = std::max(worst, f.r + cap.r - d);
        }
        in[static_cast<std::size_t>(k)] = std::isfinite(worst) ? worst : 0.0f;
    }
    return in;
}

struct Hugged {
    std::array<Joints, 5> joints{}; // to draw
    std::array<bool, 5> on{};       // each finger on something
    int posed{0};                   // (the count of poses taken: the cost, for the tests)
    bool clear{true};               // PassStep: every finger, as the rig wants it, is out of it
};

// One finger for an update. `c`: it under the hand as the hand is now; `all`: what is near the
// hand (model space, as `c`); `k`: this update's easing (Held's: 1 - exp(-dt / SettleS)).
[[nodiscard]] inline Joints HugFinger(Hug& h, int f, float want, const Chain& c, const Near& all,
                                      float k, bool& on, int& posed) {
    const auto i = static_cast<std::size_t>(f);
    const float lo = OpenLimit(f);
    want = std::isfinite(want) ? std::clamp(want, OpenMost, 1.0f) : Rig::OpenShare;
    float from = h.have && std::isfinite(h.from[i]) ? std::clamp(h.from[i], lo, 1.0f) : want;
    const auto outer = [&c](float base) { return c.thumb ? std::max(base, OpenMost) : base; };
    on = false;
    Near mine;
    Reachable(c, all, SideClear, mine);
    if (!mine.Any()) {
        // Nothing it could touch at any curl: the rig's finger, eased back from where it was.
        h.side[i] = 0;
        h.solid[i] = false;
        float off = h.have && std::isfinite(h.off[i]) ? h.off[i] * (1.0f - k) : 0.0f;
        if (std::abs(off) < 1e-4f) {
            off = 0.0f;
        }
        const float e1 = h.e1[i] * (1.0f - k) > 1e-3f ? h.e1[i] * (1.0f - k) : 0.0f;
        const float e2 = h.e2[i] * (1.0f - k) > 1e-3f ? h.e2[i] * (1.0f - k) : 0.0f;
        const float base = std::clamp(want + off, lo, 1.0f), o = outer(base);
        h.from[i] = base;
        h.off[i] = off;
        h.e1[i] = e1;
        h.e2[i] = e2;
        return {base, std::min(o + e1, 1.0f), std::min(o + e1 + e2, 1.0f)};
    }
    const auto at = [&](float share) {
        ++posed;
        return PointsOf(c, JointsOf(f, share));
    };
    const auto depth = [&](const Points& p) { return InsideFrom(p, c.r, mine, 0); };
    const auto inside = [&](float share) { return depth(at(share)); };
    // Out of give, it is part of the hand's solid shape: held as it is until it is clear again.
    if (h.solid[i]) {
        from = std::clamp(h.solid_at[i], lo, 1.0f);
    }
    const Points p_from = at(from);
    const float d_from = depth(p_from);
    BaseFit fit{};
    float base = from;
    if (h.solid[i] && !(d_from < -SolidClear)) {
        fit.share = from;
        fit.touching = true;
        // Its thinning eases off (the hand eased out until it rests on the surface), and is never
        // more than it is in now.
        auto& remaining = h.solid_in[i];
        if (std::max(remaining[0], remaining[1]) > SolidEaseM) {
            const auto now = SolidIn(p_from, c.r, mine);
            for (std::size_t j = 0; j < remaining.size(); ++j) {
                remaining[j] = std::clamp(remaining[j] - SolidEaseM, 0.0f, now[j]);
            }
        } else {
            remaining = {};
        }
    } else {
        h.solid[i] = false;
        if (h.side[i] == 0) {
            if (d_from > -SideNear) {
                h.side[i] = static_cast<std::int8_t>(SideAt(inside, from, lo));
            }
        } else if (d_from < -SideClear && inside(want) < -SideClear) {
            h.side[i] = 0;
        }
        fit = FitBase(want, from, h.side[i], lo, p_from, d_from, at, depth);
        base = fit.share;
        if (!fit.pushed) {
            // Its change from the rig's eased (Held's way: a free finger is the rig's at once),
            // kept between where it was and where it goes: every curl between those is clear.
            const float was = h.have && std::isfinite(h.off[i]) ? h.off[i] : 0.0f;
            const float off = was + ((fit.share - want) - was) * k;
            base = std::clamp(want + off, std::min(from, fit.share), std::max(from, fit.share));
        }
        // Out of give (pushed to the end of its bend, or wedged): solid where it is, from the
        // next update's solid shape on.
        // Thinned by how far it is in the other hand's things, so it starts just touching them;
        // one too far in for that (SolidMostIn of its thickness) waits, unsolid, as before.
        if (fit.stuck || (fit.pushed && ((base <= from && base <= lo + SolidNear) ||
                                         (base >= from && base >= 1.0f - SolidNear)))) {
            const auto in = mine.cap_count == 0 ? std::array<float, 2>{}
                                                : SolidIn(base == from ? p_from : at(base), c.r, mine);
            if (std::max(in[0], in[1]) < SolidMostIn * c.r) {
                h.solid[i] = true;
                h.solid_at[i] = base;
                h.solid_in[i] = in;
            } else {
                // Too far in to hold anything up (a fast slam): it folds clear the nearest way, as
                // fingers did before the hug, never left deep in the weapon while the palm holds
                // the hand (up to 17 mm in, 2026-12-04 review). Its side is read afresh.
                base = Fit(want, inside, true, &fit.touching);
                fit.stuck = false;
                h.side[i] = 0;
            }
        }
    }
    h.from[i] = base;
    h.off[i] = base - want;
    // The outer joints close on: joints 1 and 2 together, then joint 2.
    float e1 = 0.0f, e2 = 0.0f;
    bool wrapped = false;
    const float o = outer(base);
    if (!fit.stuck) {
        const QsTransform x0 = JointAt(c.root, c, 0, base);
        const float cmd1 = std::clamp(want - o, 0.0f, 1.0f - o);
        // How near the finger is to something (1 touching .. 0 at WrapNear): the pose it has
        // already measured where it has not moved.
        const float d_base = base == from ? d_from : inside(base);
        const float near_w = std::clamp(1.0f + std::min(d_base, 0.0f) / WrapNear, 0.0f, 1.0f);
        Points p{};
        p[0] = x0.t;
        e1 = WrapLevel(
            h.e1[i], cmd1, 1.0f - o, WrapReach, near_w, k,
            [&](float e) {
                ++posed;
                const QsTransform x1 = JointAt(x0, c, 1, o + e);
                const QsTransform x2 = JointAt(x1, c, 2, o + e);
                p[1] = x1.t;
                p[2] = x2.t;
                p[3] = TipOf(x2, c);
                return InsideFrom(p, c.r, mine, 1);
            },
            wrapped);
        const float j1 = o + e1;
        const QsTransform x1 = JointAt(x0, c, 1, j1);
        p[1] = x1.t;
        e2 = WrapLevel(
            h.e2[i], std::clamp(want - j1, 0.0f, 1.0f - j1), 1.0f - j1, WrapReach, near_w, k,
            [&](float e) {
                ++posed;
                const QsTransform x2 = JointAt(x1, c, 2, j1 + e);
                p[2] = x2.t;
                p[3] = TipOf(x2, c);
                return InsideFrom(p, c.r, mine, 2);
            },
            wrapped);
    }
    h.e1[i] = e1;
    h.e2[i] = e2;
    on = fit.touching || wrapped;
    return {base, std::min(o + e1, 1.0f), std::min(o + e1 + e2, 1.0f)};
}

// One hand's five fingers for an update (`chains`: thumb first; `want`: SharesOf's).
[[nodiscard]] inline Hugged HugStep(Hug& h, const std::array<Chain, 5>& chains,
                                    const std::array<float, 5>& want, const Near& near_by,
                                    float dt) {
    const float k = dt > 0.0f ? 1.0f - std::exp(-dt / SettleS) : 1.0f;
    Hugged out{};
    for (int f = 0; f < 5; ++f) {
        const auto i = static_cast<std::size_t>(f);
        out.joints[i] = HugFinger(h, f, want[i], chains[i], near_by, k, out.on[i], out.posed);
    }
    h.have = true;
    return out;
}

// While the hand and the other weapon pass through each other (solid_weapon.h Separate, past
// CrossM): the fingers as before the hug (Fit: folded away or through), nothing of them solid,
// until the hand is out again (`clear`: every finger, where the rig wants it, out of the other
// hand's capsules; the caller keeps to this step until then, Hug::passing, so fingers still
// through a weapon the palm has left are never taken for fingers it came onto).
[[nodiscard]] inline Hugged PassStep(Hug& h, const std::array<Chain, 5>& chains,
                                     const std::array<float, 5>& want, const Near& near_by,
                                     float dt) {
    const float k = dt > 0.0f ? 1.0f - std::exp(-dt / SettleS) : 1.0f;
    Hugged out{};
    // Fitted to the walls alone: the other hand's things are being passed through, and Fit's
    // nearest clear curl on either side of them flipped a finger from one side to the other
    // between updates (flicker, 2026-12-04). Its capsules only tell when the hand is out.
    Near walls_only;
    walls_only.cap_count = 0;
    walls_only.wall_count = near_by.wall_count;
    walls_only.walls = near_by.walls;
    for (int f = 0; f < 5; ++f) {
        const auto i = static_cast<std::size_t>(f);
        const float was = h.have && std::isfinite(h.off[i]) ? h.off[i] : 0.0f;
        if (near_by.cap_count > 0) {
            Near caps_only;
            caps_only.wall_count = 0;
            caps_only.cap_count = near_by.cap_count;
            caps_only.caps = near_by.caps;
            ++out.posed;
            out.clear = out.clear && !(Inside(PointsOf(chains[i], JointsOf(f, want[i])),
                                              chains[i].r, caps_only) > FitSlack);
        }
        const float fit =
            walls_only.Any() ? Fit(
                                   want[i],
                                   [&](float share) {
                                       ++out.posed;
                                       return Inside(PointsOf(chains[i], JointsOf(f, share)),
                                                     chains[i].r, walls_only);
                                   },
                                   true, &out.on[i])
                             : want[i];
        const float base = std::clamp(want[i] + was + ((fit - want[i]) - was) * k, OpenMost, 1.0f);
        h.from[i] = base;
        h.off[i] = base - want[i];
        h.e1[i] = h.e2[i] = 0.0f;
        h.side[i] = 0;
        h.solid[i] = false;
        out.joints[i] = {base, base, base};
    }
    h.have = true;
    return out;
}

// A posed finger as one or two capsules: nearly straight, one along it (its axis moved half its
// bow toward the bow, so it is at most half the bow too thick anywhere); curled, its first bone,
// then the rest of it (to the fingertip where that is nearly straight too, else its second bone:
// the tip is then curled in toward the palm). Returns the number written.
constexpr float StraightM = 0.007f;
[[nodiscard]] inline int CapsulesOf(const Points& p, float r, std::array<Capsule, 2>& out) {
    const auto off = [](Vec3 q, Vec3 a, Vec3 b) {
        const Vec3 along = b - a;
        const float len2 = LengthSq(along);
        const float t = len2 > 1e-12f ? std::clamp(Dot(q - a, along) / len2, 0.0f, 1.0f) : 0.0f;
        return q - (a + along * t);
    };
    const Vec3 d1 = off(p[1], p[0], p[3]), d2 = off(p[2], p[0], p[3]);
    const float d1_sq = LengthSq(d1), d2_sq = LengthSq(d2);
    const float bend2 = std::max(d1_sq, d2_sq);
    const Vec3 shift = (d1_sq >= d2_sq ? d1 : d2) * 0.5f;
    if (bend2 <= StraightM * StraightM) {
        out[0] = {p[0] + shift, p[3] + shift, r + 0.5f * std::sqrt(bend2)};
        return 1;
    }
    out[0] = {p[0], p[1], r};
    const float bow = Length(off(p[2], p[1], p[3]));
    // A solid finger sliding over the weapon can hover at this bend. Retract its
    // collision tip continuously so a tiny pose change cannot drop a whole bone.
    if (bow <= StraightM) {
        out[1] = {p[1], p[3], r + bow};
    } else if (bow >= 2.0f * StraightM) {
        out[1] = {p[1], p[2], r};
    } else {
        const Vec3 end = Lerp(p[3], p[2], (bow - StraightM) / StraightM);
        out[1] = {p[1], end, r + Length(off(p[2], p[1], end))};
    }
    if (bend2 < 4.0f * StraightM * StraightM) {
        // At the split the two capsules start as the same straight finger, joined on its axis.
        // As it curls their shared joint moves out to the knuckle.
        const float bend = std::sqrt(bend2);
        const float t = (bend - StraightM) / StraightM;
        const Vec3 joint = Lerp(p[1] - d1 + shift, p[1], t);
        const float straight_r = r + 0.5f * bend;
        out[0] = {p[0] + shift * (1.0f - t), joint, std::lerp(straight_r, r, t)};
        out[1] = {joint, Lerp(p[3] + shift, out[1].b, t), std::lerp(straight_r, out[1].r, t)};
    }
    return 2;
}

// The fingers of a hand that are out of give, for its solid shape (Palm's `out`, appended): each
// as it was drawn last (its base curl; the outer joints' wrap is only ever up to a touch).
// `chains`: the five fingers under the hand bone itself (root: identity); `weapon`: the weapon
// bone under the hand, as Palm's. A hand in the open has none, at no cost. How many capsules.
inline int SolidFingers(const Hug& h, const std::array<Chain, 5>& chains, const QsTransform& weapon,
                        Solid::Shape& out) {
    if (!out.line || !h.have) {
        return 0;
    }
    const Quat inv = Conjugate(weapon.q);
    int added = 0;
    // Palm uses one extra. Even with every finger curled there is room for the whole thumb.
    static_assert(Solid::MaxMore >= 1 + 2 * 5);
    for (const int f : {1, 2, 3, 4, 0}) {
        const auto i = static_cast<std::size_t>(f);
        if (!h.solid[i] || !std::isfinite(h.from[i])) {
            continue;
        }
        const float share = std::clamp(h.from[i], OpenLimit(f), 1.0f);
        std::array<Capsule, 2> caps{};
        const int n = CapsulesOf(PointsOf(chains[i], JointsOf(f, share)), chains[i].r, caps);
        // Each thinned by how far it was in (Hug::solid_in, eased off since): touching, not inside.
        for (int k = 0; k < n && out.extra < Solid::MaxMore; ++k) {
            const Capsule& c = caps[static_cast<std::size_t>(k)];
            const float in = h.solid_in[i][static_cast<std::size_t>(k)];
            const float thin = std::isfinite(in) ? std::max(in, 0.0f) : 0.0f;
            const float r = std::max(c.r - thin, 0.25f * chains[i].r);
            out.more[static_cast<std::size_t>(out.extra++)] = {Rotate(inv, c.a - weapon.t),
                                                               Rotate(inv, c.b - weapon.t), r};
            ++added;
        }
    }
    return added;
}

} // namespace VR::Body::FingerTouch
