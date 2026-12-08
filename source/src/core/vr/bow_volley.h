// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "core/vr/bow.h"

// Simon's Bowblade's over-drawn arrow (bow_overdraw, core/vr/bow.h Event::Pierce; the user,
// 2026-12-07): it goes through enemies, each one after the first taking less; shot steeply up into
// open sky (bow_volley) it brings a volley down around the hunter. The rules only: the game's side
// is core/vr/bloodborne_gun.cpp (BowOverShot, BowOverTick, BowOverLaunch).
//
// Pure (tests/test_bow.cpp). The game's world: +y up, metres.
namespace VR::Bow {

// The n-th enemy an over-drawn arrow goes through (0: the first) takes this share of its damage.
constexpr float PierceScale(std::uint32_t n) {
    return n == 0 ? 1.0f : n == 1 ? 0.7f : 0.5f;
}
// Which enemy a hit's target is on the arrow's way (`seen`: the ones it hit so far, null = free):
// one it hit before keeps its place (a big enemy hit twice takes the same share twice, and uses up
// no later enemy's), a new one takes the next; more than the list holds share its last place.
template <typename T, std::size_t N>
constexpr std::uint32_t PierceOrder(std::array<T, N>& seen, T target) {
    for (std::size_t i = 0; i < N; ++i) {
        if (seen[i] == target) {
            return static_cast<std::uint32_t>(i);
        }
        if (seen[i] == T{}) {
            seen[i] = target;
            return static_cast<std::uint32_t>(i);
        }
    }
    return static_cast<std::uint32_t>(N);
}

// BulletParam (1.09): isPenetrate (u8, 1: the bullet goes on through a character it hits). The
// neighbours bloodborne_quickitems.cpp already reads fix the layout: the impact's child +0x68,
// shootAngleXZ +0x90, the launch condition +0x99.
// (The row's hit radius, +0x44, does nothing for an arrow's hits on characters: mock, 2026-12-07,
// 0.5 m in the row, and in the projectile's own copies of it at +0x2C0 / +0x670, and 24 arrows
// landing 0.45 m beside a standing enemy all missed. So the volley's arrows are aimed, below.)
constexpr std::uint32_t RowPenetrate = 0x92;
// A row is 0xA0 bytes: every one of the 2136 rows of the game's Bullet.param lies 160 bytes
// after the one before (read from the file, 2026-12-08). 0xA4 until then: the copy read 4 bytes
// of the next row.
constexpr std::size_t RowSize = 0xA0;
static_assert(RowPenetrate < RowSize);

// A shot's line this steep (world, unit; +y up) is a shot at the sky.
inline bool IsSkyShot(float dir_y, const Settings& s) {
    return s.volley && s.over && std::isfinite(dir_y) &&
           dir_y >= std::sin(std::clamp(s.volley_pitch_deg, 45.0f, 85.0f) * 0.0174532925f);
}

// The arrow shot at the sky is looked at from ClearS after it left: still flying, ClearRiseM or
// more above where it started (an arrow's 30 m/s is 9.5 m up by then at 45 degrees, 11.7 m at 60):
// open sky, the volley comes. Flying but not that high yet (a hitch in the game's clock), it is
// looked at again each update until ClearUntilS (its flight is 0.7 s). A ceiling, a branch, a wall
// stopped it: none.
constexpr float ClearS = 0.45f;
constexpr float ClearUntilS = 0.62f;
constexpr float ClearRiseM = 9.0f;
enum class Sky : std::uint8_t { Clear, Wait, Stopped, Low };
constexpr Sky SkyCheck(bool flying, float rise, float age_s) {
    return !flying              ? Sky::Stopped
           : rise >= ClearRiseM ? Sky::Clear
           : age_s < ClearUntilS ? Sky::Wait
                                 : Sky::Low;
}
// The volley's arrows start on that arrow's own path (from `start`, the bow, to `at`, where it
// was seen flying): HeightMarginM below where it got to, never more than MaxPathM along it (an
// arrow's own flight is 18 m, 21 with the bow's longer flight: from 12 m along a 45-degree path
// the far ring is 14.3 m away): air it flew through, so a shot out from under a roof brings the
// volley in from where it went, not down through the roof.
constexpr float HeightMarginM = 1.0f;
constexpr float MaxPathM = 12.0f;
inline V3 VolleyApex(V3 start, V3 at) {
    const float rise = at.y - start.y;
    const float path = Length(Sub(at, start));
    if (!(rise > 1e-3f) || !std::isfinite(rise) || !std::isfinite(path)) {
        return start;
    }
    float t = std::clamp(rise - HeightMarginM, 0.0f, rise) / rise;
    if (t * path > MaxPathM) {
        t = MaxPathM / path;
    }
    return {start.x + (at.x - start.x) * t, start.y + rise * t, start.z + (at.z - start.z) * t};
}

// Where the volley falls: in bursts down a lane ahead of the hunter, the way his body faced as the
// arrow left (the user, 2026-12-08: "it is very hard to hit an enemy if it only fires a tiny range
// around the hunter"; "hunter boom->boom->boom->enemy (and every boom is like 4-5 arrows falling
// from the sky randomly in a circle type of thing)"; the way: "the way the hunter's body faces").
// Bursts circles of BurstRadiusM, the first BurstFirstM ahead of where he stood, each BurstStepM
// further, BurstGapS apart; the volley's arrows are shared out among them in order. Round the
// hunter (rings) until then, and for a few hours 1.5 m ahead of him.
constexpr int Bursts = 3;
constexpr int PerTarget = 2; // (aimed arrows for each one under a burst, below)
constexpr float BurstFirstM = 1.5f;
constexpr float BurstStepM = 1.5f;
constexpr float BurstRadiusM = 1.0f;
constexpr float BurstGapS = 0.21f; // (0.18 first; the user, seeing it: "add 30ms between the volley groups")
// Which burst arrow `i` of `count` belongs to, a burst's first arrow, and how many it has.
constexpr int BurstOf(int i, int count) {
    count = std::max(count, 1);
    i = std::clamp(i, 0, count - 1);
    return std::min(i * Bursts / count, Bursts - 1);
}
constexpr int BurstFirst(int burst, int count) {
    count = std::max(count, 1);
    return burst <= 0 ? 0 : burst >= Bursts ? count : (burst * count + Bursts - 1) / Bursts;
}
constexpr int BurstCount(int burst, int count) {
    return burst < 0 || burst >= Bursts ? 0 : BurstFirst(burst + 1, count) - BurstFirst(burst, count);
}
// How far ahead of the hunter burst `burst`'s middle is (m), the lane shortened to `scale`.
constexpr float BurstAlong(int burst, float scale = 1.0f) {
    return (BurstFirstM + BurstStepM * static_cast<float>(std::clamp(burst, 0, Bursts - 1))) * scale;
}
// The lane's length for the test that looks for a wall across it (the last burst's far edge).
constexpr float LaneTestM = BurstFirstM + BurstStepM * static_cast<float>(Bursts - 1) + BurstRadiusM;
// A wall across the lane `clear_m` ahead of him: the bursts keep their order and are drawn in so
// the last one's middle is LaneBackM short of it. Right at a wall they all but fall on one place,
// round the hunter himself (LaneLeastScale: the last one's middle 0.45 m ahead of him; 0.35 as
// first written would have put the far bursts behind the wall). No wall met (below 0, or not a
// number): the whole lane.
constexpr float LaneBackM = 0.5f;
constexpr float LaneLeastScale = 0.1f;
constexpr float LaneScale(float clear_m) {
    if (!(clear_m >= 0.0f)) {
        return 1.0f;
    }
    const float scale = (clear_m - LaneBackM) / BurstAlong(Bursts - 1);
    return scale < LaneLeastScale ? LaneLeastScale : scale > 1.0f ? 1.0f : scale;
}
// Who is under a burst: within BurstReachM of its middle (level). A place `along` the lane and
// `across` it (m, from where the hunter stood): the burst it is under (the nearest one's), or -1.
constexpr float BurstReachM = 1.3f;
constexpr int BurstUnder(float along, float across, float scale = 1.0f) {
    int best = -1;
    float best_d2 = BurstReachM * BurstReachM;
    for (int b = 0; b < Bursts; ++b) {
        const float d = along - BurstAlong(b, scale);
        const float d2 = d * d + across * across;
        if (d2 <= best_d2) {
            best = b;
            best_d2 = d2;
        }
    }
    return best;
}
// Arrow `k` of a burst's `n`, `targets` of them under that burst: which one it is aimed at (each
// PerTarget times, the burst's first arrows), or -1: its own place in the circle.
constexpr int BurstTarget(int k, int n, int targets) {
    if (targets <= 0 || n <= 0 || k < 0 || k >= n) {
        return -1;
    }
    return k < std::min(targets * PerTarget, n) ? k % targets : -1;
}

// Whoever stands near the hunter as the volley comes is under it: everyone within ReachM of him
// (level; within ReachUpM of his feet's height), the nearest MaxTargets, takes PerTarget arrows,
// each aimed AimUpM above where that one stands at the arrow's launch (knee high: the arrows come
// in on a slant, so a line through a man's knees has come down through his body, and still finds
// a rat), moved up to AimJitterM. An arrow only hits what its own line passes
// through (10 cm), so a volley left to chance fell between everyone: mock, 2026-12-07, 24 arrows
// round a standing enemy, none on it. The other arrows fall on the rings below: the rain's look.
constexpr float ReachM = 3.2f;
constexpr float ReachUpM = 2.5f;
constexpr int MaxTargets = 6;
constexpr float AimUpM = 0.4f;
constexpr float AimJitterM = 0.08f;
// Arrow `i` of `count`, `targets` under the volley: which of them it falls on (0 .. targets - 1,
// nearest first, each PerTarget times, spread through the rain from its first arrow on), or -1:
// its place on the rings.
constexpr int VolleyTarget(int i, int count, int targets) {
    if (targets <= 0 || count <= 0 || i < 0 || i >= count) {
        return -1;
    }
    const int slots = std::min(std::min(targets, MaxTargets) * PerTarget, count);
    return (i * slots) % count < slots ? (i * slots / count) % std::min(targets, MaxTargets) : -1;
}

// Where the volley's other arrows land, from the hunter (m, level: x, z). Two rings (a third of
// the arrows 1.2 m out, the rest 2.6 m), evenly round each from a turn of its own, each arrow
// moved up to JitterM by `seed`: no two volleys fall alike. The arrows come in an order that hops
// round the rings (a rain, not a sweep).
constexpr float InnerRingM = 1.2f;
constexpr float OuterRingM = 2.6f;
constexpr float JitterM = 0.25f;
// Every arrow starts at the volley's place in the sky (VolleyApex), moved this share of its
// landing's distance from the hunter: a fan from one place.
constexpr float FanShare = 0.35f;

struct Landing {
    float x{0.0f};
    float z{0.0f};
};

constexpr std::uint32_t Mix(std::uint32_t v) {
    v ^= v >> 16;
    v *= 0x7FEB352Du;
    v ^= v >> 15;
    v *= 0x846CA68Bu;
    v ^= v >> 16;
    return v;
}
// 0 .. 1
constexpr float Unit(std::uint32_t seed, std::uint32_t i) {
    return static_cast<float>(Mix(seed * 0x9E3779B9u + i * 0x85EBCA6Bu + 1u) >> 8) *
           (1.0f / 16777216.0f);
}

inline Landing VolleyLanding(int i, int count, std::uint32_t seed) {
    count = std::max(count, 1);
    i = std::clamp(i, 0, count - 1);
    const int inner = count / 3;
    const int outer = count - inner;
    // The order: outer and inner arrows in turn (two outer to one inner), each ring stepped by a
    // stride that visits every place once.
    int ring_i = 0;
    bool in_inner = false;
    {
        int o = 0, n = 0;
        for (int k = 0; k <= i; ++k) {
            const bool take_inner = n < inner && (o >= outer || (k % 3) == 2);
            in_inner = take_inner;
            ring_i = take_inner ? n++ : o++;
        }
    }
    const int ring_n = in_inner ? inner : outer;
    const auto stride = [](int n) {
        // The largest step under half the ring that shares no factor with it.
        for (int s = std::max(n / 2, 1); s > 1; --s) {
            int a = n, b = s;
            while (b != 0) {
                const int t = a % b;
                a = b;
                b = t;
            }
            if (a == 1) {
                return s;
            }
        }
        return 1;
    };
    const int place = (ring_i * stride(ring_n)) % ring_n;
    constexpr float Tau = 6.28318531f;
    const float turn = Unit(seed, in_inner ? 1000u : 2000u) * Tau;
    const float angle = turn + Tau * static_cast<float>(place) / static_cast<float>(ring_n);
    const float radius = in_inner ? InnerRingM : OuterRingM;
    const auto u = static_cast<std::uint32_t>(i);
    const float ja = Unit(seed, 2u * u) * Tau;
    const float jr = std::sqrt(Unit(seed, 2u * u + 1u)) * JitterM;
    return {radius * std::cos(angle) + jr * std::cos(ja),
            radius * std::sin(angle) + jr * std::sin(ja)};
}

// When arrow `i` leaves, from the volley's start (s): never one a tick. The user, 2026-12-08: "not
// all at the same time, but with a tiny bit of variation as if it was a real volley fired by many
// people who are not perfectly synchronized", then "the arrows should not have a huge timing gap
// between them. But not be at the same exact beat either". Each gap from the arrow before is
// 0.4 to 1.6 of the even one (`spread_s`, Settings::volley_spread_s, over the arrows: 8 to 33 ms
// for twelve over a quarter of a second), by `seed`: close together, never on a beat, and no two
// volleys alike. At most VolleyPerUpdate leave in one game update (a slow update never dumps the
// rest at once).
constexpr int VolleyPerUpdate = 3;
inline float VolleyTime(int i, int count, std::uint32_t seed, float spread_s) {
    count = std::max(count, 1);
    i = std::clamp(i, 0, count - 1);
    const float even = std::clamp(spread_s, 0.0f, 2.0f) / static_cast<float>(count);
    float t = 0.0f;
    for (int k = 0; k <= i; ++k) {
        t += even * (0.4f + 1.2f * Unit(seed, 9000u + static_cast<std::uint32_t>(k)));
    }
    return t;
}

// Where arrow `i` lands, from its burst's middle (m, level): the burst's arrows evenly round it
// from a turn of the burst's own, each at its own distance from the middle (0.35 .. 1 of the
// circle) and moved a little, by `seed`: a scatter in a circle, no two alike.
inline Landing BurstLanding(int i, int count, std::uint32_t seed) {
    count = std::max(count, 1);
    i = std::clamp(i, 0, count - 1);
    const int burst = BurstOf(i, count);
    const int k = i - BurstFirst(burst, count);
    const int n = std::max(BurstCount(burst, count), 1);
    constexpr float Tau = 6.28318531f;
    const auto u = static_cast<std::uint32_t>(i);
    const float turn = Unit(seed, 3000u + static_cast<std::uint32_t>(burst)) * Tau;
    const float angle = turn + Tau * (static_cast<float>(k) + 0.5f * (Unit(seed, 2u * u) - 0.5f)) /
                                   static_cast<float>(n);
    const float radius = BurstRadiusM * (0.35f + 0.65f * std::sqrt(Unit(seed, 2u * u + 1u)));
    return {radius * std::cos(angle), radius * std::sin(angle)};
}
// When arrow `i` leaves, from the volley's start (s): its burst's beat (BurstGapS apart), and
// within the burst each arrow a little after the one before, never on a beat (`spread_s`,
// Settings::volley_spread_s, is the whole volley's own spread: a burst has its share of it, never
// more than most of the gap to the next). Never earlier than the arrow before it.
inline float BurstTime(int i, int count, std::uint32_t seed, float spread_s) {
    count = std::max(count, 1);
    i = std::clamp(i, 0, count - 1);
    const int burst = BurstOf(i, count);
    const int k = i - BurstFirst(burst, count);
    const int n = std::max(BurstCount(burst, count), 1);
    const float window = std::min(std::clamp(spread_s, 0.0f, 2.0f) / static_cast<float>(Bursts),
                                  0.8f * BurstGapS);
    return BurstGapS * static_cast<float>(burst) +
           window * (static_cast<float>(k) + Unit(seed, 9000u + static_cast<std::uint32_t>(i))) /
               static_cast<float>(n);
}

// An aimed arrow's small miss (m, level), from `seed`.
inline Landing AimJitter(int i, std::uint32_t seed) {
    const auto u = static_cast<std::uint32_t>(i);
    const float a = Unit(seed, 5000u + 2u * u) * 6.28318531f;
    const float r = std::sqrt(Unit(seed, 5001u + 2u * u)) * AimJitterM;
    return {r * std::cos(a), r * std::sin(a)};
}

// A falling arrow: from `apex` (the volley's place in the sky, fanned out) down through the point
// `up` above its landing (0: the ground at the hunter's feet's level; an aimed arrow: its
// target's middle).
struct Fall {
    V3 start{};
    V3 dir{0.0f, -1.0f, 0.0f};
};
inline Fall VolleyFall(V3 feet, V3 apex, Landing land, float up = 0.0f) {
    Fall f{};
    f.start = {apex.x + land.x * FanShare, apex.y, apex.z + land.z * FanShare};
    const V3 to = Sub({feet.x + land.x, feet.y + up, feet.z + land.z}, f.start);
    const float len = Length(to);
    if (len > 1e-3f && std::isfinite(len)) {
        f.dir = {to.x / len, to.y / len, to.z / len};
    }
    return f;
}

// The volley's damage (Settings::volley_damage_pct) and how long after its last arrow left a hit
// still counts as the volley's (an arrow's flight).
inline float VolleyDamageScale(const Settings& s) {
    return std::clamp(s.volley_damage_pct, 10.0f, 200.0f) * 0.01f;
}
constexpr float VolleyHitS = 1.0f;
// ... and an over-drawn arrow's (its own flight, with the bow's longer flight, 0.1 s).
constexpr float PierceHitS = 1.2f;

} // namespace VR::Bow
