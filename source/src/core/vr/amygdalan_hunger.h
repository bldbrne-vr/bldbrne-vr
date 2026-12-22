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
constexpr float Reach = 2.4f, RestSpeed = .85f;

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
    bool curious{};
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
        const bool attempt = bits % 100 < 7;
        // One chance per burst, never one per frame or pellet.
        next = now + (attempt ? 12000 : 600) * Ms;
        return attempt;
    }
};

inline int SlapLoss(int hp, int damage) {
    return hp > 1 ? std::clamp(damage, 0, hp - 1) : 0;
}

inline int Chip(float damage) {
    return std::isfinite(damage) && damage >= 6.f
               ? static_cast<int>(std::min(damage, 1000.f) * .18f + .5f) : 0;
}

struct Opportunity {
    Ns seen{}, ready{}, cooldown{};
    bool pending{}, curious{};
    void Observe(Ns hit, std::uint64_t bits) {
        if (hit <= seen) return;
        seen = hit;
        // Consecutive cast samples must not postpone a ready slap.
        if (pending) return;
        pending = hit >= cooldown;
        ready = hit + (1500 + static_cast<Ns>(bits % 501)) * Ms;
        curious = (bits >> 16) % 100 < 35;
    }
    bool Due(Ns now, bool idle) {
        if (!pending) return false;
        if (now < seen || now - seen > 5000 * Ms) pending = false;
        if (!idle) ready = std::max(ready, now + 1500 * Ms);
        if (!pending || now < ready) return false;
        pending = false;
        return true;
    }
    void Started(Ns now, std::uint64_t bits) {
        pending = false;
        cooldown = now + (8000 + static_cast<Ns>(bits % 7001)) * Ms;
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
} // namespace VR::ArmHunger
