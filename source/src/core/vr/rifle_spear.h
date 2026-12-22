// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

#include "common/scope_exit.h"
#include "core/vr/arm_ik.h"
#include "core/vr/boss_target.h"

namespace VR::RifleSpear {
using Body::Vec3;
constexpr int Variation = 1000;
// Retail a104 applies effect 6060 around its shots (judges 395, 500, 660).
// Direct fire bypasses the animation. Use the equivalent, unused 510 row so
// even delayed pellets carry their origin without a timer or shared hit state.
constexpr int DirectJudge = 510;
constexpr int DirectBehavior = 100000000 + Variation * 1000 + DirectJudge;
constexpr int ShotEffect = 6060;
constexpr float PelletDamage(float damage, int behavior, int bullet, int hand, int attack) {
    return behavior == DirectBehavior && (bullet == 801 || bullet == 802) && hand == -1 &&
                   attack == 1000930
               ? damage * 0.1f
               : damage;
}
// The Saw Spear impales too (a player's idea the user took, 2026-12-21: "copy the Rifle Spear's
// impale mechanic when stabbing enemies while holding RT. Plus can do cool stuff with left hand
// this way such as gun or hunters tools"): extended (form B), armed by the RIGHT trigger held
// (its heavy / charged thrust), so the left hand stays free for its gun or a tool while the enemy
// is pinned. The same catch, hold, yank and timeout; no shot of its own (it has no gun).
constexpr int SawSpearVariation = 710;
// A weapon whose form B impales.
constexpr bool Impales(int variation) {
    return variation == Variation || variation == SawSpearVariation;
}
constexpr std::int64_t FreshNs = 100'000'000;

// The impale's flash (the user, 2026-12-02: "a small shader effect when the rifle spear impales
// an enemy (like the red screen flash the beast roar hunter tool has). To make it feel more
// ooomph"): the Beast Roar's own red, wherever the picture mode in use draws that (ImpaleFlashNow:
// no pass or shader of its own), smaller and shorter. Its strength `age_s` after the spear went in: full
// within 12 ms, held to 50 ms, gone by ImpaleFlashS; 0 before, after and for a broken time.
constexpr float ImpaleFlashPeak = 0.6f; // (the roar's: 0.86)
constexpr float ImpaleFlashS = 0.2f;    // (the roar's: 0.3)
constexpr float ImpaleFlash(float age_s) {
    if (!(age_s >= 0.0f) || !(age_s < ImpaleFlashS)) {
        return 0.0f;
    }
    const auto smooth = [](float x) {
        x = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x;
        return x * x * (3.0f - 2.0f * x);
    };
    return ImpaleFlashPeak * smooth(age_s / 0.012f) * (1.0f - smooth((age_s - 0.05f) / 0.15f));
}
// When the spear last went in (steady clock; 0: never). Stored by the game's update at the pin
// and read by whichever pass draws the roar's red in the picture mode in use: native stereo's
// feedback pass on the GPU thread (video_core/native_stereo/native_present.inl), or the late
// warp's vignette channel on the XR frame thread (openxr_presenter.cpp DrawOverlay). One relaxed
// load a frame; nothing else while no flash is due.
inline std::atomic<std::int64_t> impale_ns{};
inline float ImpaleFlashNow(std::int64_t now_ns) {
    const std::int64_t at = impale_ns.load(std::memory_order_relaxed);
    return at != 0 && now_ns >= at ? ImpaleFlash(static_cast<float>(now_ns - at) * 1e-9f) : 0.0f;
}

// One squeeze can pay for either a free shot or an impale. The game and input
// threads race only at release. A negative timestamp reserves the squeeze for a pending or confirmed pin.
// The impale is armed by the left trigger alone (the user, 2026-12-03: "I'd like it if only the
// left trigger held is enough (but the right trigger being held is a nice bonus so it can fire
// quickly)"): it stamps the charge (Arm) while none is live; the gun's full charge stamps it too
// (Full: its squeeze's press, kept the earliest of the two so the shot's press is never before
// it), never over a pin; letting go of the left takes back only its own unpinned stamp (Disarm).
// A pin's stamp goes when the pin ends (Unpin).
struct Charge {
    std::atomic<std::int64_t> stamp{};
    bool Arm(std::int64_t now) {
        std::int64_t none = 0;
        return now > 0 && stamp.compare_exchange_strong(none, now, std::memory_order_acq_rel);
    }
    void Full(std::int64_t press) {
        std::int64_t cur = stamp.load(std::memory_order_acquire);
        while (press > 0 && (cur == 0 || (cur > 0 && press < cur)) &&
               !stamp.compare_exchange_weak(cur, press, std::memory_order_acq_rel)) {
        }
    }
    void Disarm(std::int64_t armed) {
        if (armed > 0) stamp.compare_exchange_strong(armed, 0, std::memory_order_acq_rel);
    }
    bool Pin(std::int64_t full) {
        return full > 0 && stamp.compare_exchange_strong(full, -full);
    }
    void Unpin(std::int64_t full) {
        std::int64_t pinned = -full;
        if (full > 0) stamp.compare_exchange_strong(pinned, 0, std::memory_order_acq_rel);
    }
    [[nodiscard]] auto RollbackUnlessConfirmed(std::int64_t claim) {
        return ::detail::MakeScopeGuard([this, claim] { Unpin(claim); });
    }
    std::int64_t Release() { return stamp.exchange(0, std::memory_order_acq_rel); }
};
inline Charge charge;
// The left trigger held in form B (the impale's), refreshed each input frame; 0: not held.
inline std::atomic<std::int64_t> both_held_ns{};
struct Chord {
    bool owns_left{};
    bool Update(bool eligible, bool left, bool /*right*/) {
        if (!left) owns_left = false;
        const bool armed = eligible && left;
        if (armed) owns_left = true;
        return armed;
    }
};
using BossTarget::SpecialBossRow;
inline bool Fresh(std::int64_t now, std::int64_t sample) {
    return sample > 0 && now >= sample && now - sample <= FreshNs;
}
inline bool CanFire(std::int64_t requested, std::int64_t active, std::int64_t released,
                    std::int64_t deadline, std::int64_t now) {
    return requested > 0 && requested == active && released >= active && released < deadline &&
           Fresh(now, released);
}

// Some runtimes supply tracked positions without a linear velocity. Use two distinct
// samples of this squeeze in the same tracking space. Re-reading a stereo pose never
// creates motion, nor can a recenter or a tracking gap become a thrust.
struct HandMotion {
    Vec3 previous{};
    std::int64_t sample{}, charge{};
    std::uint32_t space{};

    Vec3 Velocity(Vec3 position, Vec3 reported, bool valid, std::int64_t ns,
                  std::int64_t full, std::uint32_t serial) {
        if (charge == full && space == serial && ns <= sample) return {};
        Vec3 velocity{};
        if (valid && Body::IsFinite(reported)) {
            velocity = reported;
        } else if (full == charge && serial == space && Fresh(ns, sample) &&
                   ns - sample >= 1'000'000) {
            velocity = (position - previous) * (1e9f / static_cast<float>(ns - sample));
        }
        previous = position;
        sample = ns;
        space = serial;
        charge = full;
        return velocity;
    }
};
inline bool Thrust(Vec3 axis, Vec3 velocity, float scale) {
    const float along = Body::Dot(velocity, axis);
    return Body::IsFinite(velocity) && std::isfinite(scale) && scale > 0.f && along >= .65f * scale &&
           along * along >= .64f * Body::LengthSq(velocity);
}
// Whether the game's contact point `contact` is on the spear: within ContactM of its blade
// (`base` .. `tip`, as placed now) or of the point as the thrust was judged (`stroke_tip`), in
// world metres `scale` to the metre. Until 2026-12-07 it had to be within ContactM of the POINT
// alone: a thrust that went through a man-sized enemy, or was made from close up, left the point
// well past the contact and was refused ("the contact was not at the spear's point": 14 of 25
// hits in the 12-02 mock runs; the user, headset 12-07: "very hard to trigger", "easy only on big
// enemies"). That it came point first is the thrust's own test (Thrust).
constexpr float ContactM = 0.45f;
// How far `point` is from the spear's blade (`base` .. `tip`), squared, in the units given: from
// its point when it is ahead of that, from its line beside it. (The catch's confirmation and the
// pin's "drawn out of the wound" measured from the point alone until 2026-12-07 as well: a
// thrust run a metre through was caught and then dropped as "over 1 m from the wound".)
inline float FromSpearSq(Vec3 point, Vec3 base, Vec3 tip) {
    const Vec3 shaft = tip - base;
    const float length_sq = Body::LengthSq(shaft);
    const float along =
        length_sq > 1e-8f ? std::clamp(Body::Dot(point - base, shaft) / length_sq, 0.0f, 1.0f)
                          : 1.0f;
    return Body::LengthSq(point - (base + shaft * along));
}
inline bool OnSpear(Vec3 contact, Vec3 base, Vec3 tip, Vec3 stroke_tip, float scale) {
    if (!Body::IsFinite(contact) || !Body::IsFinite(base) || !Body::IsFinite(tip) ||
        !Body::IsFinite(stroke_tip) || !std::isfinite(scale) || !(scale > 0.0f)) {
        return false;
    }
    const float limit = ContactM * ContactM * scale * scale;
    return FromSpearSq(contact, base, tip) <= limit ||
           Body::LengthSq(contact - stroke_tip) <= limit;
}
// A clean catch pins WinPercent of the time, both spears (the user, 2026-12-21: "let's make the
// roll be 86%", then "well maybe 84%"; 80 until then).
constexpr int WinPercent = 84;
inline bool Wins(std::uint64_t roll) { return roll % 100 < WinPercent; }
// How long a pin holds without a yank or a shot (the user, 2026-12-02: "time should be
// 2.3-3.6s"), then the enemy works itself free; "with a vibration to warn us" WarnNs before.
inline std::int64_t Duration(std::uint64_t bits) {
    return 2'300'000'000LL + static_cast<std::int64_t>((bits >> 16) % 1301) * 1'000'000;
}
constexpr std::int64_t WarnNs = 600'000'000;
// The pinned enemy's animation rate (the Amygdalan Arm's standing hold is 0.46: "as if stuck by
// the amygdala, even slower").
constexpr float PinnedRate = 0.18f;
// The hold, forgiving (the user, 2026-12-02: "it needs to work and feel good in vr and be somewhat
// forgiving in our movements"; the first headset try: a catch, then freed at once by the jab's
// own recoil):
// - for SettleNs after the catch only a big pull back (GraceYankM) frees it: the recoil is not
//   a yank;
// - then it re-anchors where the spear settled, and a deliberate pull back of YankM from its
//   deepest since is the yank;
// - a sustained sweep or turn tears it out; give wrist corrections time to come back.
constexpr std::int64_t SettleNs = 450'000'000;
constexpr float GraceYankM = 0.45f;
// (0.30 since 2026-12-07: at 0.22 the arm's own easing back after a thrust was a yank: 3 of the
// user's 13 holds in the headset, "the weapon jolt makes them free".)
constexpr float YankM = 0.30f;
constexpr float SideM = 0.43f; // (0.46 until 2026-12-08, the user: "3cm less to yank out")
constexpr float TurnCos = 0.5f; // 60 degrees
constexpr std::int64_t TearNs = 80'000'000;
enum class HoldStep : std::uint8_t { Keep, Yank, Sweep };

// A brisk withdrawal covers the final 20 cm in a quarter second. Use the
// actual stab damage once, without running a second attack or forcing death.
inline int SawYankBonus(int variation, float damage) {
    if (variation != SawSpearVariation || !std::isfinite(damage) || damage <= 0.f) return 0;
    return static_cast<int>(std::min(40.f, damage * .15f));
}

struct Hold {
    Vec3 base{}, axis{};
    std::int64_t caught{};
    float deepest{};
    bool settled{};
    std::int64_t outside_since{-1};
    std::int64_t near_ns{-1};

    int YankLoss(HoldStep step, std::int64_t now, int bonus, int hp) const {
        if (step != HoldStep::Yank || near_ns < 0 || now <= near_ns ||
            now - near_ns > 250'000'000 || hp <= 1 || bonus <= 0) return 0;
        return std::min(hp - 1, bonus);
    }

    // Only the confirmed pin's release calls this. Skip a concurrent hit
    // instead of writing back an older HP sample or forcing a death.
    int ApplyYank(void* address, HoldStep step, std::int64_t now, int bonus) const {
        using Hp = std::atomic_ref<std::int32_t>;
        if (!address || reinterpret_cast<std::uintptr_t>(address) % Hp::required_alignment)
            return 0;
        Hp hp(*static_cast<std::int32_t*>(address));
        auto before = hp.load(std::memory_order_relaxed);
        const int loss = YankLoss(step, now, bonus, before);
        if (!loss || !hp.compare_exchange_strong(before, before - loss, std::memory_order_relaxed))
            return 0;
        return loss;
    }
    // Current grip and unit spear direction, sampled together. Reused poses do not advance time.
    HoldStep Step(Vec3 current, Vec3 direction, float scale, std::int64_t now) {
        const Vec3 offset = current - base;
        const float depth = Body::Dot(offset, axis);
        deepest = std::max(deepest, depth);
        const float back = deepest - depth;
        const float limit = settled ? YankM : GraceYankM;
        const bool outside = Body::LengthSq(offset - axis * depth) >= SideM * SideM * scale * scale ||
                             Body::Dot(axis, direction) <= TurnCos;
        if (back >= limit * scale) return outside ? HoldStep::Sweep : HoldStep::Yank;
        if (outside) {
            if (outside_since < 0) outside_since = now;
            if (now - outside_since >= TearNs) return HoldStep::Sweep;
        } else {
            outside_since = -1;
            if (back <= (limit - .20f) * scale) near_ns = now;
            if (!settled && now - caught >= SettleNs) {
                settled = true;
                near_ns = now;
                base = current;
                deepest = 0.0f;
                axis = Body::Normalize(direction, axis);
            }
        }
        return HoldStep::Keep;
    }
};
// The enemy kept on the spear (the user, 2026-12-03: "because when the enemy gets hit they get a
// little pushed back it looks as if it is stabbing the air ... can we freeze the enemies position
// so it looks as if they are actually stabbed"): the impaling hit has no knock-back, and while it
// is pinned the wound is kept on the spear's line, between its point and DepthM up the shaft. The
// enemy's own planar step is held (the standing hold); it is moved toward where that puts it
// instead (its walls and floor its own).
constexpr float DepthM = 0.5f;
// Where the wound `wound` should be with the point at `tip` along `axis` (unit), in world metres
// `scale` to the metre: no further out than the point, no deeper than `depth_m` (DepthM, or as
// deep as the catch went: CatchDepth), and no further off the line than `slack_m` (0: on it; as
// far off as the catch was, so the catch itself moves nobody).
inline Vec3 WoundOnSpear(Vec3 wound, Vec3 tip, Vec3 axis, float scale, float depth_m = DepthM,
                         float slack_m = 0.0f) {
    const float deep = std::isfinite(depth_m) && depth_m > DepthM ? depth_m : DepthM;
    const Vec3 rel = wound - tip;
    const float reach = Body::Dot(rel, axis);
    const float along = std::clamp(reach, -deep * scale, 0.0f);
    Vec3 side = rel - axis * reach;
    const float off = std::sqrt(Body::LengthSq(side));
    const float slack = std::isfinite(slack_m) && slack_m > 0.0f ? slack_m * scale : 0.0f;
    side = off > slack && off > 1e-6f ? side * (slack / off) : (off > slack ? Vec3{} : side);
    return tip + axis * along + side;
}
// How deep on the spear a catch may stay (m): where it went in (the contact `along` world metres
// behind the point, `scale` to the metre) plus a little, DepthM at the least, MaxDepthM at the
// most. Since a thrust run through an enemy counts (2026-12-07), the wound can be a metre up the
// shaft: held to DepthM, the enemy was walked that metre out to the point at every catch (the
// user, headset: "they jerk around, or they get pushed around").
constexpr float MaxDepthM = 2.5f;
inline float CatchDepth(float along, float scale) {
    if (!std::isfinite(along) || !std::isfinite(scale) || !(scale > 0.0f)) {
        return DepthM;
    }
    return std::clamp(-along / scale + 0.1f, DepthM, MaxDepthM);
}
// The enemy's planar step for one update toward a gap of (`gx`, `gz`) world metres: none inside
// FollowDeadM, else FollowShare of it and no more than FollowStepM.
// ... and never further than LeashM from where it stood when it was caught (2026-12-07, the
// user's headset log: after a natural thrust the hand eases back and turns, the far end of a 2 m
// spear sweeps a metre, and the enemy was walked after it at up to 8 cm an update, "pushed to the
// side", until the point was 1.2 m from the wound and the hold let go: 7 of 13 holds). The spear
// may now leave the wound while the hold lasts; what ends it is the hand (Hold::Step).
constexpr float LeashM = 0.25f;
inline void Leash(float from_x, float from_z, float scale, float& x, float& z) {
    const float dx = x - from_x, dz = z - from_z;
    const float gap = std::hypot(dx, dz);
    const float limit = LeashM * scale;
    if (!std::isfinite(gap) || !(scale > 0.0f)) {
        x = from_x;
        z = from_z;
    } else if (gap > limit) {
        x = from_x + dx / gap * limit;
        z = from_z + dz / gap * limit;
    }
}
constexpr float FollowDeadM = 0.03f;
constexpr float FollowShare = 0.5f;
constexpr float FollowStepM = 0.08f;
inline void FollowStep(float gx, float gz, float scale, float& dx, float& dz) {
    dx = dz = 0.0f;
    const float gap = std::hypot(gx, gz);
    if (!std::isfinite(gap) || !(scale > 0.0f) || gap <= FollowDeadM * scale) return;
    const float step = std::min(gap * FollowShare, FollowStepM * scale);
    dx = gx / gap * step;
    dz = gz / gap * step;
}
} // namespace VR::RifleSpear
