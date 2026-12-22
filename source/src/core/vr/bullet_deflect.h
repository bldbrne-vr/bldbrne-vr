// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "core/vr/arm_ik.h"

// Bullet deflection (vr.ini melee_deflect, core/vr/bloodborne_deflect.cpp): an enemy's bullet that
// meets the right weapon can be blocked. A swing redirects it and can send it
// back at the shooter: by a chance, the likelier the closer its bounce heads at him (ReturnChance,
// within melee_deflect_return_deg). Any other bounce is drawn a little back toward the line it came
// in on (TowardBack) and kept clear of him (AwayFrom). A bullet sent back is steered at the shooter
// on its way (Steer). The geometry only: the bullet a sphere on its next step, the blade the solid
// weapons' capsules (world, game units) where its last update swept them.
namespace VR::Deflect {

using Body::Vec3;

// The tip speed, at the moment of contact, from which a committed swing swats (a bullet or a
// thrown bottle); slower, the blade only blocks. 3.0 until 2026-12-07 (the user: "can we up the
// speed to be 3.7m/s").
constexpr float SwatTipSpeed = 3.7f;

// A held blade's block: where the shot goes, glanced across its own line `dir` (unit) at the
// angle `turn` (0 .. 1: once round its line; 0 and 0.5 level to either side, 0.25 up, 0.75
// down), leaning BlockLean off the blade's face `normal` (out of the blade, against the shot).
// Always 60 degrees or more off both its old line and the way back.
constexpr float BlockLean = 0.3f;
inline Vec3 BlockGlance(Vec3 dir, Vec3 normal, float turn) {
    const Vec3 up{0.0f, 1.0f, 0.0f};
    Vec3 side = Body::Cross(dir, up);
    if (Body::LengthSq(side) < 1e-6f) {
        side = Body::Cross(dir, Vec3{1.0f, 0.0f, 0.0f}); // (a shot straight up or down)
    }
    side = Body::Normalize(side, Vec3{1.0f, 0.0f, 0.0f});
    const Vec3 rise = Body::Normalize(Body::Cross(side, dir), up);
    const float angle = 6.2831853f * (std::isfinite(turn) ? turn : 0.0f);
    const Vec3 across = side * std::cos(angle) + rise * std::sin(angle);
    // (The face's lean, without its part along the shot's line: the glance stays across it.)
    const Vec3 lean = normal - dir * Body::Dot(normal, dir);
    return Body::Normalize(across + lean * BlockLean, across);
}

// A committed stroke already passed the head-relative swing classifier. World-space blade
// speed alone would make walking, a turn or a tracking correction a free swat.
template <class Window>
bool Swatting(const Window& w, std::int64_t now) {
    return w.serial != 0 && w.open && w.committed && !w.aborted && !w.unpaid && !w.powered &&
           w.tip_sample_ns > 0 && w.tip_sample_ns <= w.ns && now >= w.ns &&
           now - w.tip_sample_ns < 100'000'000 && std::isfinite(w.current_tip_speed) &&
           w.current_tip_speed >= SwatTipSpeed;
}

constexpr std::int64_t GuardRegenNs = 350'000'000;
// Active swings get tracking assistance across their sweep. For a guard, the shot's
// centre must cross the current weapon outline, allowing its core and a small tracking margin.
constexpr float SwingAssistM = .045f;
constexpr float ArrowAssistM = .055f;
constexpr float GunshotAssistM = .0575f;

// Arrows get the wider active sweep only. Keep firearm reflexes and return odds separate.
constexpr bool IsArrowOrBolt(std::int32_t effect, std::int32_t bullet) {
    switch (effect) {
    case 5001: // also used by test ballista barrages
        return bullet == 25000 || bullet == 28000 || bullet == 29000;
    case 6001: // also used by oil ignition and bullet impacts
        return bullet == 25500 || bullet == 25600;
    case 6021: case 15320: case 610401: case 628000: case 628100: // arrows
    case 252090: case 252091: case 252092: // Bowblade
    case 610801: case 630542: // crossbow bolts
    case 929205: // dungeon fire arrows
        return true;
    default:
        return false;
    }
}

// BulletParam also contains arrows, spells, shells and impact effects. Match only
// firearm flight effects from 1.09, plus the point-blank pellets with no effect.
constexpr bool IsGunshot(std::int32_t effect, std::int32_t bullet) {
    switch (effect) {
    case 6000: case 6100: case 6105: case 6120: case 6125: // huntsmen and pistols
    case 6300: case 6305: case 6600: case 6605: case 6800: case 6805: // long guns
    case 626201: case 626216: case 627006: // rifle, Gatling, church gun
    case 645211: case 680501: case 680511: case 934211: // Maria, Gehrman, gun traps
        return true;
    case -1:
        return bullet == 600 || bullet == 610 || bullet == 620 || bullet == 630 || bullet == 800;
    default:
        return false;
    }
}
// (The radius 3.8 cm since 2026-12-07, the user: "make the bullet/projectile block a tiny tiny
// bit (tiny) harder to trigger", then "use 3.8 and 1.0": 4 cm before, the tolerance as it was.)
constexpr float GuardCoreRadiusM = .038f;
constexpr float GuardMarginM = .01f;

// A thrown bottle (the user, 2026-11-30: "make the collision check for molotovs bigger, so they
// are easier to swat/shoot"): told by the effect it flies as (BulletParam sfxId_Bullet: the
// Molotov's bottle 20100 / 20101, the Rope Molotov's 20120), whoever threw it. One is followed
// whatever its own hit size up to BottleMaxRadius (the Hemwick women's and the huntsmen's is
// 0.35, over melee_deflect_max_radius_m: before this they could not be swatted at all), and a
// swing catches it as a ball of BottleSwatM at least: a slow bottle is met in time more than in
// place (at 13 m/s half a metre is 40 ms of the swing). Only a swing stops one (Stops; the user,
// 2026-12-01: "Swings only"): a weapon just held in its way is no shield against a fire bomb
// (with the bottle's own size it was one 42 cm wide for 15 stamina), and the bottle stays
// followed for a swing that comes later.
// A ball caught that wide has no true point of contact (its mirror bounce off the nearest point
// of the blade pointed anywhere: the Woods run, 2026-12-01), so a swing hits it square
// (SwatFace) and does not turn it (SwatTurn: a level slash at 3 m/s turns a bullet's bounce 45
// degrees, and a Molotov is swatted with a slash): straight back the way it came, which is at
// its thrower, by the swing's best odds (ReturnChance), when the swing moved his way (AimsBack).
constexpr float BottleMaxRadius = 0.6f; // game units, as the row's
constexpr float BottleSwatM = 0.5f;
constexpr bool IsBottle(std::int32_t flying_effect) {
    return flying_effect == 20100 || flying_effect == 20101 || flying_effect == 20120;
}
// Whether the blade stops it at all: a bullet always (a still blade's block, a swing's swat),
// a bottle in a swing only.
constexpr bool Stops(bool bottle, bool swat) {
    return swat || !bottle;
}
// Whether a projectile of this hit size is followed at all (`max_radius`: the setting).
constexpr bool Followed(float radius, bool bottle, float max_radius) {
    return radius >= 0.0f && radius <= (bottle ? std::max(max_radius, BottleMaxRadius) : max_radius);
}
// The face a projectile flying `dir` (unit) bounces off: the blade's where it touched (`normal`),
// a swatted bottle's square to its own line.
constexpr Vec3 SwatFace(Vec3 dir, Vec3 normal, bool bottle, bool swat) {
    return bottle && swat ? Vec3{-dir.x, -dir.y, -dir.z} : normal;
}
// The blade's own velocity that turns the bounce: none for a swatted bottle.
constexpr Vec3 SwatTurn(Vec3 blade_v, bool bottle, bool swat) {
    return bottle && swat ? Vec3{} : blade_v;
}
// The swat's aim (the user, 2026-12-01: "This needs to have some angle check. It can be generous
// but if the angle sucks it should not fly back to the thrower."): a swatted bottle goes back only
// when the blade at the hit moved (`swing_v`: the hunter's own steps taken out, so backing away
// from a forward slash does not spoil it, nor does running at him make a slash across into one at
// him) within BottleAimDeg of the way at its thrower (`at_him`, unit).
// Generous: a level slash that meets the ball early in its arc (about 65 degrees, the ball being
// half a metre wide) or a chop forward and down passes; a swing across the bottle's line at its
// middle, a chop straight down, or one moving away from him or along with the bottle does not,
// and the bottle goes the way the blade went (as the bounce of any swat not sent back: drawn a
// little back toward its line, BackPull, and kept clear of him, AwayFrom).
constexpr float BottleAimDeg = 76.0f; // (the user: "Make it 76 deg")
inline bool AimsBack(Vec3 swing_v, Vec3 at_him, float max_deg = BottleAimDeg) {
    const float speed = Body::Length(swing_v);
    return speed > 1e-3f && // (false for a swing that is not finite)
           Body::Dot(swing_v, at_him) >= speed * std::cos(max_deg * 0.0174532925f);
}
// A whip's lash at a bottle (the user, 2026-12-01: a whip's chain is no blade for the swat, the
// body gives a whip a plain stick's line, so "a whip lash should make it blow up instead"): the
// chain's points `chain` (`n` of them, in order from the hand) come within `reach` of the
// bottle's centre `at`. The reach is the swat's own ball (BottleSwatM): a chain link moves at
// most as far in a frame, so nothing slips through between two frames.
inline bool LashReaches(const Vec3* chain, int n, Vec3 at, float reach) {
    if (chain == nullptr || n < 1 || !(reach > 0.0f)) {
        return false;
    }
    const float reach2 = reach * reach;
    for (int i = 0; i < n; ++i) {
        const Vec3 a = chain[i];
        const Vec3 d = (i + 1 < n ? chain[i + 1] : a) - a;
        const float len2 = Body::Dot(d, d);
        const float t = len2 > 1e-12f ? std::clamp(Body::Dot(at - a, d) / len2, 0.0f, 1.0f) : 0.0f;
        const Vec3 gap = at - (a + d * t);
        if (Body::Dot(gap, gap) <= reach2) { // (false for a point that is not finite)
            return true;
        }
    }
    return false;
}
// The size it is caught with (game units; `scale` game units per metre).
constexpr float CatchRadius(float radius, bool bottle, bool swat, float scale) {
    const float own = std::max(radius, 0.0f);
    return bottle && swat ? std::max(own, BottleSwatM * scale) : own;
}

// Only paid impacts grant credit to nearby pellets. The launch and hit windows are anchored,
// never extended by another pellet; separate shooters/types never share a charge. Bounded like
// the runtime's 32 tracked projectiles, with no allocations or work until a passive contact.
class GuardCharges {
public:
    int Cost(std::uint32_t owner, std::int32_t bullet, std::int64_t launch, std::int64_t now,
             int full) const {
        if (full <= 0) {
            return 0;
        }
        for (const auto& c : paid) {
            const auto gap = launch >= c.launch ? launch - c.launch : c.launch - launch;
            if (c.at > 0 && c.owner == owner && c.bullet == bullet && now >= c.at &&
                now - c.at <= 100'000'000 && gap <= 10'000'000) {
                return 0;
            }
        }
        return full;
    }
    void Paid(std::uint32_t owner, std::int32_t bullet, std::int64_t launch, std::int64_t now) {
        paid[next] = {owner, bullet, launch, now};
        next = (next + 1) % paid.size();
    }

private:
    struct Charge {
        std::uint32_t owner{};
        std::int32_t bullet{};
        std::int64_t launch{}, at{};
    };
    std::array<Charge, 32> paid{};
    std::size_t next{};
};

inline bool SpendGuard(int& stamina, int maximum, int cost) {
    if (cost <= 0) {
        return true;
    }
    if (maximum <= 0 || stamina > maximum || stamina < cost) {
        return false;
    }
    stamina -= cost;
    return true;
}

constexpr int MaxCapsules = 8;

struct Capsule {
    Vec3 a{};
    Vec3 b{};
    float r{0.0f};
};

// The right weapon's line and fitted capsules, in the same order every update.
struct Blade {
    std::array<Capsule, MaxCapsules> caps{};
    int n{0};
};

struct Contact {
    bool hit{false};
    float s{0.0f};    // along the bullet's step (0 .. 1) where it first touches
    Vec3 point{};     // the bullet's centre there
    Vec3 normal{};    // out of the blade toward the bullet (unit)
    Vec3 blade_v{};   // the blade's own velocity there (units / s)
    float gap{0.0f};  // the centre's distance from the blade's surface there (units)
};

// The shot and both capsule endpoints move linearly over the SAME time interval.
// Work relative to the shot. The plane through the nearest capsule surface separates
// it from the shot until at least one endpoint has closed the gap to that plane.
inline Contact Touch(Vec3 p0, Vec3 p1, float rb, float margin, const Blade& start,
                     const Blade& end, float seconds, float earliest = 0.0f) {
    Contact best{};
    const Vec3 step = p1 - p0;
    for (int k = 0; k < std::min(start.n, end.n); ++k) {
        const Capsule& first = start.caps[k];
        const Capsule& last = end.caps[k];
        const Vec3 da = last.a - first.a;
        const Vec3 db = last.b - first.b;
        const Vec3 relative_a = da - step;
        const Vec3 relative_b = db - step;
        const float radius = std::max(last.r, 0.0f);
        const float reach = radius + rb + margin;
        float t = earliest;
        const float limit = best.hit ? best.s : 1.0f;
        // Most contacts take a few advances; a grazing, rotating tip can converge slowly.
        constexpr int MaxAdvances = 48;
        for (int i = 0; i < MaxAdvances && t <= limit; ++i) {
            const Vec3 a = (first.a - p0) + relative_a * t;
            const Vec3 b = (first.b - p0) + relative_b * t;
            const Vec3 axis = b - a;
            const float len2 = Body::Dot(axis, axis);
            const float u = len2 > 1e-12f ? std::clamp(-Body::Dot(a, axis) / len2, 0.0f, 1.0f)
                                          : 0.0f;
            const Vec3 away = -(a + axis * u);
            const float distance = Body::Length(away);
            if (distance <= reach + 1e-4f) {
                best.hit = true;
                best.s = t;
                best.point = p0 + step * t;
                best.normal = distance > 1e-6f ? away * (1.0f / distance)
                                               : Body::Normalize(-step, {0.0f, 1.0f, 0.0f});
                best.gap = std::max(distance - radius, 0.0f);
                best.blade_v = seconds > 1e-6f ? Body::Lerp(da, db, u) * (1.0f / seconds)
                                               : Vec3{};
                break;
            }
            const auto planeStep = [&](Vec3 endpoint, Vec3 motion) {
                const float closing = Body::Dot(away, motion);
                return closing > 0.0f ? (-Body::Dot(away, endpoint) - reach * distance) / closing
                                      : 2.0f;
            };
            t += std::min(planeStep(a, relative_a), planeStep(b, relative_b));
        }
    }
    return best;
}

// Pose at a signed time relative to the newest blade update. The caller clips the
// interval to one recorded step behind and at most two steps of extrapolation ahead.
inline Blade PoseAt(const Blade& was, const Blade& now, float blade_dt, float offset) {
    Blade out = now;
    if (!(blade_dt > 1e-4f) || was.n != now.n) {
        return out;
    }
    const float k = std::clamp(offset / blade_dt, -1.0f, 2.0f);
    for (int i = 0; i < now.n; ++i) {
        const Capsule& previous = was.caps[i];
        Capsule& c = out.caps[i];
        c.a = c.a + (c.a - previous.a) * k;
        c.b = c.b + (c.b - previous.b) * k;
    }
    return out;
}

// A sphere around every capsule of three blade poses (the sweep behind and the one ahead): Touch
// interpolates between poses, so a bullet's step farther than its reach from the sphere
// touches none of them. Built once per update, it turns away every bullet not at the blade.
struct Bound {
    Vec3 c{};
    float r{-1.0f}; // < 0: no capsules
};

inline Bound BoundOf(const Blade& a, const Blade& b, const Blade& c) {
    const Blade* const blades[] = {&a, &b, &c};
    Vec3 lo{};
    Vec3 hi{};
    float cap = 0.0f;
    bool any = false;
    const auto take = [&](Vec3 e) {
        lo = any ? Vec3{std::min(lo.x, e.x), std::min(lo.y, e.y), std::min(lo.z, e.z)} : e;
        hi = any ? Vec3{std::max(hi.x, e.x), std::max(hi.y, e.y), std::max(hi.z, e.z)} : e;
        any = true;
    };
    for (const Blade* blade : blades) {
        for (int i = 0; i < blade->n; ++i) {
            const Capsule& k = blade->caps[static_cast<std::size_t>(i)];
            take(k.a);
            take(k.b);
            cap = std::max(cap, k.r);
        }
    }
    Bound out{};
    if (any) {
        out.c = (lo + hi) * 0.5f;
        out.r = Body::Length(hi - lo) * 0.5f + cap;
    }
    return out;
}

// The step p0 -> p1 comes within `reach` of the bound (no square root).
inline bool Near(const Bound& bound, Vec3 p0, Vec3 p1, float reach) {
    if (bound.r < 0.0f) {
        return false;
    }
    const Vec3 step = p1 - p0;
    const float len2 = Body::Dot(step, step);
    const float t =
        len2 > 1e-12f ? std::clamp(Body::Dot(bound.c - p0, step) / len2, 0.0f, 1.0f) : 0.0f;
    const Vec3 gap = p0 + step * t - bound.c;
    const float r = bound.r + reach;
    return Body::Dot(gap, gap) < r * r;
}

struct BounceConfig {
    float swing_ref{3.0f}; // m/s of the blade across the bullet that turn it as far as the bounce
    float swing_max{1.5f}; // ... at most this many times the bounce's own weight
    float leave{0.15f};    // the new line leaves the blade's face at least this much (cos)
};

// The new line (unit) of a bullet flying `dir` (unit) off the blade's face `n` (unit) while the
// blade moves `blade_v` (real metres / s): the mirror bounce, turned toward the swing.
inline Vec3 Bounce(Vec3 dir, Vec3 n, Vec3 blade_v, const BounceConfig& c = {}) {
    const float into = Body::Dot(dir, n);
    Vec3 out = into < 0.0f ? dir - n * (2.0f * into) : Body::Normalize(dir + n * 2.0f, n);
    const float speed = Body::Length(blade_v);
    if (speed > 1e-3f && c.swing_ref > 0.0f) {
        const float w = std::clamp(speed / c.swing_ref, 0.0f, c.swing_max);
        out = Body::Normalize(out + blade_v * (w / speed), out);
    }
    const float leaving = Body::Dot(out, n);
    if (leaving < c.leave) {
        out = Body::Normalize(out + n * (c.leave - leaving), n);
    }
    return Body::Normalize(out, n);
}

// A bounce not sent back at the shooter is drawn this share of its angle back toward the line
// the bullet came in on: flatter, back out in front of the hunter, still spread (the user,
// 2026-11-01, after the first headset try: bounces into the ground, the sky and off to the side;
// "halve the bounce's angle ... a bit more softly").
constexpr float BackPull = 0.35f;

// `out` (unit, the bounce) turned `k` of its angle toward `back` (unit, the way the bullet came):
// 0 as it is, 1 straight back.
inline Vec3 TowardBack(Vec3 out, Vec3 back, float k) {
    const float angle = std::acos(std::clamp(Body::Dot(out, back), -1.0f, 1.0f));
    if (!(k > 0.0f) || angle < 1e-4f || angle > 3.1415f) {
        return out; // already straight back, or no plane to turn in
    }
    const float s = std::sin(angle);
    return Body::Normalize(out * (std::sin((1.0f - k) * angle) / s) +
                               back * (std::sin(std::min(k, 1.0f) * angle) / s),
                           out);
}

// The bounce `out` (Bounce's) of a bullet that flew `dir` (unit) at the blade's face `n`, softened
// (BackPull): only a bullet that came into the face, whose way back leaves it as the bounce does
// (so the turn between them leaves it too). One the swing overtook from behind keeps its bounce:
// its way back runs through the blade.
inline Vec3 Soften(Vec3 out, Vec3 dir, Vec3 n) {
    return Body::Dot(dir, n) < 0.0f ? TowardBack(out, dir * -1.0f, BackPull) : out;
}

// A swing that missed its return chance sends the projectile clear of the shooter. A bounce within `min_deg`
// of `at_him` (unit) is turned away to `min_deg` in the plane of the two (within 5 degrees of
// straight at him: to the side, across the world's up), still leaving the blade's face `n` as
// Bounce's does.
inline Vec3 AwayFrom(Vec3 out, Vec3 at_him, float min_deg, Vec3 n, const BounceConfig& c = {}) {
    const float min_rad = std::min(min_deg, 90.0f) * 0.0174532925f;
    const float along = std::clamp(Body::Dot(out, at_him), -1.0f, 1.0f);
    if (!(min_rad > 0.0f) || along < std::cos(min_rad)) {
        return out; // already clear of him
    }
    Vec3 side = out - at_him * along; // its part across the line at him
    if (Body::Length(side) < 0.0872f) { // sin 5 degrees
        side = Body::Cross({0.0f, 1.0f, 0.0f}, at_him);
    }
    side = Body::Normalize(side, Vec3{1.0f, 0.0f, 0.0f});
    Vec3 turned = at_him * std::cos(min_rad) + side * std::sin(min_rad);
    const float leaving = Body::Dot(turned, n);
    if (leaving < c.leave) {
        turned = turned + n * (c.leave - leaving);
    }
    return Body::Normalize(turned, n);
}

// The aim point a bullet falling `gravity` (units / s^2) must head for to arrive at `target` from
// `from` at `speed` (units / s): raised by its drop over the flight.
inline Vec3 AimFor(Vec3 from, Vec3 target, float speed, float gravity) {
    if (!(speed > 1e-3f) || !(gravity > 0.0f)) {
        return target;
    }
    const float t = Body::Length(target - from) / speed;
    return target + Vec3{0.0f, 0.5f * gravity * t * t, 0.0f};
}

// A swing's return (2026-11-02: "a chance to ricochet the bullet back to the shooter
// ... a specific angle where that happens and if it is within that range then have it be a chance
// based on how accurate the swing was"; the odds theirs): the chance that a swing's bounce heading
// `off_deg` from the shooter goes back at him. The first value applies throughout the snap
// angle. The remaining values are spaced evenly out to the edge of the return window.
constexpr std::array<float, 6> ReturnOdds{0.91f, 0.73f, 0.63f, 0.46f, 0.18f, 0.0f};

// A small bump for manual gunshot returns only. Keep the same cutoff and
// interpolation so custom angles and disabled returns behave as before.
constexpr std::array<float, 6> GunshotReturnOdds{0.94f, 0.77f, 0.67f, 0.50f, 0.22f, 0.0f};

inline float ReturnChance(float off_deg, float snap_deg, float window_deg, bool gunshot = false) {
    const auto& odds = gunshot ? GunshotReturnOdds : ReturnOdds;
    if (!std::isfinite(off_deg) || !(window_deg > 0.0f) || off_deg > window_deg) {
        return 0.0f;
    }
    if (off_deg <= snap_deg) {
        return odds[0];
    }
    const float x = (off_deg - snap_deg) / (window_deg - snap_deg) * 5.0f; // off > snap here
    const int i = std::clamp(static_cast<int>(x), 0, 4);
    const float f = std::clamp(x - static_cast<float>(i), 0.0f, 1.0f);
    const auto at = static_cast<std::size_t>(i);
    return odds[at] + (odds[at + 1] - odds[at]) * f;
}

// A bullet sent back keeps heading at its shooter: its line `dir` (unit) turned toward `want`
// (unit, at him), at most `max_rad` this update (all the way when closer). False: he is more than
// SteerGiveUpDeg off its line (it flew past him, or he got behind it), and `dir` stays.
constexpr float SteerGiveUpDeg = 100.0f;

inline bool Steer(Vec3& dir, Vec3 want, float max_rad) {
    const float c = std::clamp(Body::Dot(dir, want), -1.0f, 1.0f);
    if (c < std::cos(SteerGiveUpDeg * 0.0174532925f)) {
        return false;
    }
    const float angle = std::acos(c);
    dir = angle <= max_rad ? want : TowardBack(dir, want, std::max(max_rad, 0.0f) / angle);
    return true;
}

// The return's roll, one per blast and swing: the pellets of one shot (one shooter, one bullet
// type, launched within 10 ms of each other) that one swing meets all go back or none do, so a
// blunderbuss blast is sent back whole or not at all. Bounded (the newest 16 rolls).
class Rolls {
public:
    // The roll already made for this pellet's blast in this swing (`back`); false: none yet.
    bool Find(std::uint32_t owner, std::int32_t bullet, std::int64_t launch, std::uint32_t swing,
              bool& back) const {
        for (const auto& r : rolls) {
            const auto gap = launch >= r.launch ? launch - r.launch : r.launch - launch;
            if (r.swing != 0 && r.swing == swing && r.owner == owner && r.bullet == bullet &&
                gap <= 10'000'000) {
                back = r.back;
                return true;
            }
        }
        return false;
    }
    void Note(std::uint32_t owner, std::int32_t bullet, std::int64_t launch, std::uint32_t swing,
              bool back) {
        rolls[next] = {owner, bullet, launch, swing, back};
        next = (next + 1) % rolls.size();
    }

private:
    struct Roll {
        std::uint32_t owner{};
        std::int32_t bullet{};
        std::int64_t launch{};
        std::uint32_t swing{}; // 0: none
        bool back{};
    };
    std::array<Roll, 16> rolls{};
    std::size_t next{};
};

} // namespace VR::Deflect
