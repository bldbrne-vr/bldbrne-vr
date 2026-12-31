// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include "core/vr/amygdalan_arm.h"
#include "core/vr/amygdalan_hook.h"

namespace VR::ArmHunger {
namespace B = Body;
using Ns = std::int64_t;
constexpr Ns Ms = 1'000'000;
constexpr Ns Strike = 230 * Ms, Return = 300 * Ms, End = 560 * Ms;
constexpr float Reach = 2.4f, RestSpeed = .85f, ReachSpeed = 1.15f;
constexpr float Range(bool folded) { return folded ? 1.55f : Reach; }
// Published by the part hook only when the folded tentacle is actually animating.
struct FoldedRig {
    Ns ns{};
    std::uint64_t player{};
    B::Vec3 grip{};
    bool FreshFor(Ns now, std::uint64_t hunter) const {
        return ns > 0 && now >= ns && now - ns <= AmygdalanHook::MaxAgeNs &&
               player == hunter && B::IsFinite(grip);
    }
};
inline SeqLock<FoldedRig> folded_rig;

// Either a landed hit or a nearby hostile attack can draw attention. Identity
// values are compared with freshly resolved actors, never dereferenced.
struct Hit {
    Ns ns{};
    std::uint64_t player{}, victim{};
    std::uint32_t handle{};
    int hp{}, damage{};
};
// Separate producers, serialized by their existing attack and cast locks.
inline SeqLock<Hit> incoming, outgoing;
inline std::atomic<bool> listening{};

constexpr bool Fresh(const Hit& hit, Ns now, Ns arrival, std::uint64_t player) {
    return hit.ns > 0 && hit.ns >= arrival && hit.ns <= now && now - hit.ns <= 5000 * Ms &&
           hit.player == player && hit.victim && hit.victim != player && hit.handle != AmygdalanHook::NoTarget;
}

struct ReachPose {
    Ns start{};
    std::uint64_t player{};
    B::Vec3 point{};
    bool curious{}, folded{};
};
struct Contact {
    Ns start{}, ns{};
    B::Vec3 tip{};
};
inline SeqLock<ReachPose> pose;
inline SeqLock<Contact> contact;

// A separate request from the projectile tick. No weapon or projectile pointer
// crosses into animation. An incoming round never overrides a deliberate swing.
struct Guard {
    Ns ns{};
    std::uint64_t player{};
    B::Vec3 grip{};
    Ns since{}; // uninterrupted idle interval, including trigger and weapon changes
};
inline SeqLock<Guard> guard;
inline SeqLock<ReachPose> reflex;
inline SeqLock<Contact> reflex_tip;
constexpr Ns ReflexStrike = 80 * Ms, ReflexReturn = 180 * Ms, ReflexEnd = 390 * Ms;

inline bool ReflexIdle(const SeqLock<ReachPose>& channel, Ns now) {
    ReachPose r{};
    return channel.Load(r) ? !r.start || now - r.start >= ReflexEnd : channel.Count() == 0;
}

inline bool Intercept(B::Vec3 at, B::Vec3 velocity, B::Vec3 chest, B::Vec3 grip,
                      float scale, B::Vec3& point) {
    const float speed2 = B::LengthSq(velocity);
    if (!(speed2 > 1.f && scale > 0.f)) return false;
    const float closest = B::Dot(chest - at, velocity) / speed2;
    if (!(closest > .10f && closest < .5f) ||
        B::LengthSq(at + velocity * closest - chest) > .45f * .45f * scale * scale)
        return false;
    const float when = closest - .85f * scale / std::sqrt(speed2);
    if (!(when >= .10f && when <= .17f)) return false;
    point = at + velocity * when;
    return B::IsFinite(point) && B::LengthSq(point - grip) <= Reach * Reach * scale * scale;
}

struct ReflexGate {
    Ns next{};
    bool Try(Ns now, std::uint64_t bits) {
        if (now < next) return false;
        const bool attempt = bits % 100 < 12;
        // One chance per burst, never one per frame or pellet.
        next = now + (attempt ? 12000 : 600) * Ms;
        return attempt;
    }
};

// Which part of its prey it goes for: a near one, but rather the chest or an arm than a shin.
// The nearest alone was a leg at the edge of your view whenever the enemy stood close.
inline float PreyScore(B::Vec3 grip, B::Vec3 part, float scale) {
    return B::Length(part - grip) + 1.5f * std::max(0.f, grip.y + .10f * scale - part.y);
}

inline int SlapLoss(int hp, int damage) {
    return hp > 1 ? std::clamp(damage, 0, hp - 1) : 0;
}

// What a slap does besides its damage. Half of them nothing; the other half make the enemy recoil a
// little (its small flinch) and take a small bite out of its own stagger gauge (a big villager's is
// 40, most small enemies have none). Only one that was nearly staggered anyway is staggered by it.
enum class Stagger : std::uint8_t { None, Recoil, Break };
constexpr float StaggerBite = 5.f;
inline Stagger SlapStagger(float& gauge, std::uint64_t bits) {
    if (!std::isfinite(gauge) || bits % 100 >= 50) return Stagger::None;
    if (gauge <= 0.f) return Stagger::Recoil;
    gauge = std::max(0.f, gauge - StaggerBite);
    return gauge > 0.f ? Stagger::Recoil : Stagger::Break;
}

inline int Chip(float damage) {
    return std::isfinite(damage) && damage >= 6.f
               ? static_cast<int>(std::min(damage, 1000.f) * .18f + .5f) : 0;
}

// Game thread. A successful slap may reserve one more try on the same actor.
// The long cooldown is already running even if that second try is cancelled.
struct Opportunity {
    Ns seen{}, ready{}, cooldown{}, last_start{}, quiet_since{};
    bool pending{}, curious{}, second{};

    void Cancel() {
        pending = second = false;
        quiet_since = 0;
    }

    // The club's short reach: a hit throws the enemy out of it. Look again shortly, for as long
    // as the hit is recent (Due), and strike as it comes back.
    void Wait(Ns now) {
        if (second) return;
        pending = true;
        ready = now + 120 * Ms;
    }

    void HookReleased(Ns now) {
        Cancel();
        cooldown = std::clamp(cooldown + 3000 * Ms, now + 12000 * Ms, now + 21000 * Ms);
    }

    void Observe(Ns hit, std::uint64_t bits, bool folded = false, bool threat = false) {
        if (hit <= seen || second) return;
        seen = hit;
        if (pending || hit < cooldown) return;
        // The club mostly responds to threats. Don't roll again on each pose tick.
        if (folded && !threat && (bits >> 32) % 100 >= 35) return;
        pending = true;
        quiet_since = 0;
        ready = hit + (600 + static_cast<Ns>(bits % 601)) * Ms;
        curious = (bits >> 16) % 100 < 20;
    }

    bool Due(Ns now, bool free) {
        if (!pending) return false;
        if (now < seen || now - seen > 5000 * Ms ||
            (second && now > last_start + 1500 * Ms)) {
            Cancel();
            return false;
        }
        // Let the player finish the stroke. Don't restart the reaction timer.
        if (!free) {
            quiet_since = 0;
            return false;
        }
        if (!quiet_since) quiet_since = now;
        if (now < ready || now - quiet_since < 140 * Ms) return false;
        pending = false;
        return true;
    }

    void Started(Ns now, std::uint64_t bits, bool folded) {
        pending = false;
        last_start = now;
        // The folded arm has fewer eligible targets, so let it try again a little sooner.
        cooldown = now + (6000 + static_cast<Ns>(folded ? bits % 6001 : bits % 7001)) * Ms;
    }

    void Landed(bool folded, std::uint64_t bits) {
        if (folded || second || curious || bits % 100 >= 9) return;
        second = pending = true;
        quiet_since = 0;
        ready = last_start + (700 + static_cast<Ns>((bits >> 16) % 751)) * Ms;
    }
};

// Sample the same body part once, early in extension. Leave at least 70 ms
// for the enemy to evade. A discontinuity must never drag the tip along.
struct Windup {
    size_t part{};
    bool sampled{};
    bool Adjust(Ns elapsed) {
        if (sampled || elapsed < 115 * Ms || elapsed > 160 * Ms) return false;
        sampled = true;
        return true;
    }
    static B::Vec3 Follow(B::Vec3 point, B::Vec3 centre, float scale) {
        const auto delta = centre - point;
        const float d2 = B::LengthSq(delta);
        if (!(scale > 0.f && d2 > 0.f && d2 <= .36f * scale * scale)) return point;
        return point + delta * std::min(1.f, .25f * scale / std::sqrt(d2));
    }
};

inline bool AtContact(const ReachPose& reach, const Contact& hit, Ns now) {
    return reach.start > 0 && !reach.curious && hit.start == reach.start &&
           hit.ns >= reach.start + Strike && hit.ns <= reach.start + Return &&
           now >= hit.ns && now - hit.ns <= 50 * Ms && B::IsFinite(hit.tip) &&
           B::LengthSq(hit.tip - reach.point) <= .08f * .08f;
}

// A brief curl, reach, then settle back into the live idle pose. Never
// advance the physical whip, which must remain ready for a real swing.
inline bool Animate(AmygdalanArm::Pose& out, B::Vec3 local, Ns elapsed, bool curious, bool quick = false) {
    const Ns curl = quick ? 0 : 90 * Ms;
    const Ns strike = quick ? ReflexStrike : Strike;
    const Ns back = quick ? ReflexReturn : Return;
    const Ns end = quick ? ReflexEnd : End;
    if (elapsed < 0 || elapsed >= end || !B::IsFinite(local)) return false;
    const auto ease = [](float x) { return x*x*(3.f-2.f*x); };
    if (elapsed < curl) {
        const float phase = float(elapsed) / curl;
        out[3].q = B::Normalize(out[3].q * B::AxisAngle({0,1,0}, .24f * 4.f*phase*(1.f-phase)));
        return true;
    }
    const float weight = elapsed < strike ? ease(float(elapsed - curl) / (strike - curl))
                       : elapsed < back ? 1.f : ease(float(end - elapsed) / (end - back));
    auto aimed = out;
    if (!AmygdalanArm::AimTip(aimed, local)) return false;
    for (int i=1; i<=3; ++i)
        out[i] = B::Blend(out[i], aimed[i], weight * (curious ? .38f : 1.f));
    return true;
}

// A reach broken off midway (your swing, a hit taken, a wall) folds back in from where it was
// drawn last: at once, but never in a single frame. Part-animation thread only.
struct FoldBack {
    static constexpr Ns Time = 90 * Ms;
    std::array<B::QsTransform, 3> bones{};
    Ns last{};
    // The pose as drawn; true while any of it is the reach's.
    bool Step(AmygdalanArm::Pose& pose, bool reaching, Ns now) {
        if (reaching) {
            bones = {pose[1], pose[2], pose[3]};
            last = now;
            return true;
        }
        if (!last || now < last || now - last >= Time) {
            last = 0;
            return false;
        }
        const float t = static_cast<float>(now - last) / static_cast<float>(Time);
        const float left = 1.f - t * t * (3.f - 2.f * t);
        for (int i = 1; i <= 3; ++i) pose[i] = B::Blend(pose[i], bones[i - 1], left);
        return true;
    }
};
} // namespace VR::ArmHunger
