// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "core/vr/arm_ik.h"
#include "core/vr/corpse_hands.h"
#include "core/vr/seqlock.h"

// Living-enemy hook policy. Enabled by default for every enemy (pulled when it has a ragdoll and
// is light enough, latched otherwise); VR_AMYGDALA_HOOK=0 disables it. Native signature checks
// still gate activation.
namespace VR::AmygdalanHook {
using Body::Vec3;
inline constexpr std::int64_t MaxAgeNs = 100'000'000;
inline constexpr std::uint32_t NoTarget = 0xffffffffu;
// One small, nonlethal puncture on an accepted catch. Never heal or finish an enemy:
// killing and its native reward/death processing remain with ordinary attacks.
inline constexpr std::int32_t CatchDamage = 5;
inline constexpr std::int32_t CatchHp(std::int32_t hp) {
    return hp > 1 ? hp - std::min(CatchDamage, hp - 1) : hp;
}
// The lash's reach (core/vr/amygdalan_arm.h ReachM 3.5 m): the longest rope a catch takes, and
// the most the tether stretches before it breaks (world metres; the adapter removes world scale).
inline constexpr float MinRopeM = .3f, MaxRopeM = 3.55f;
inline constexpr float MaxTetherM = 3.6f;
// Retail form-B hit3 is the rigid club, between the two handle-bone dummies.
// The outer blade (100 -> 130) and middle section (130 -> 110) only catch while squeezing.
inline bool ClubHit(std::int32_t first, std::int32_t second) {
    return (first == 12110 && second == 12120) || (first == 12120 && second == 12110);
}
enum class LashSection { None, Inner, Outer };
inline LashSection Section(std::int32_t a, std::int32_t b) {
    if (b == 12130) std::swap(a, b);
    if (a == 12130 && b == 12100) return LashSection::Outer;
    if (a == 12130 && b == 12110) return LashSection::Inner;
    return LashSection::None;
}

// A native capsule's endpoints can travel in opposite directions as the tentacle curls.
inline Vec3 ContactVelocity(Vec3 hit, Vec3 a, Vec3 b, Vec3 old_a, Vec3 old_b, float dt) {
    const Vec3 axis = b - a;
    const float len2 = Body::LengthSq(axis);
    if (!(dt > 0.f && dt <= .1f && len2 > 1e-8f)) return {};
    const float t = std::clamp(Body::Dot(hit - a, axis) / len2, 0.f, 1.f);
    return ((a - old_a) * (1.f - t) + (b - old_b) * t) * (1.f / dt);
}

struct HaulOwner {
    std::uintptr_t enemy{}, hunter{};
    std::uint32_t handle{};
    bool Protects(std::uintptr_t source, std::uintptr_t victim, std::uint32_t live_handle) const {
        return enemy && enemy == source && hunter && hunter == victim && handle == live_handle;
    }
};
// A tip that moves farther than this in one sample (and more than half a metre) jumped (a load, a
// recentre): never a sweep through the world between. The thrown tip runs 40-45 m/s in a gentle
// swing (probed at 30-90 fps), faster in a hard one; at 45 m/s it read as a jump and disarmed
// the catch for the rest of the squeeze (the mock, 2026-11-06: no hook at all).
inline constexpr float TipJumpMps = 120.0f;
// The enemy's ragdoll heavier than this (kg, its bodies' masses at the catch): the tip latches on
// but it neither goes limp nor moves (2026-11-06: "the heaviest of heaviest shouldn't be
// throwable/movable"); lighter ones are pulled by the Strength-capped tether, a heavy one slowly.
inline constexpr float AnchoredKg = 400.0f;
// The yank (2026-11-06: "the enemy shouldn't be ragdolled immediately, but only when
// it gets pulled forward or swung away"): every hit latches, the enemy still on its feet. One
// light enough to move goes limp and is pulled once the hand, slowed under YankArmMps after the
// throw, moves at YankMps or more other than toward it (pulled or swung away), or the grip has
// retreated YankM along a taut tether (a step back). World m and m/s.
// (YankM was 0.3: the hand easing back after a chop stretched it that much within 0.2 s.)
inline constexpr float YankMps = 2.5f, YankArmMps = 1.2f, YankM = 0.6f;
inline constexpr float YankAfterS = 0.15f; // nothing sooner after the latch
inline constexpr float YankSettleS = .03f, YankStrokeM = .08f;
inline constexpr float StrokeOvershootM = .16f, HandoffOvershootM = .35f;
inline constexpr std::int64_t WarningLeadNs = 350'000'000;

// At full reach the hooked lash has 12 cm of give supplied by the hand. The existing
// settled yank can overshoot farther during the handoff to physics.
inline bool StandingInReach(float distance, float rope, bool movable, bool settled,
                            Vec3 velocity, Vec3 stroke, Vec3 to, Vec3 hand_travel = {}) {
    const float limit = std::min(rope + 1.2f, MaxTetherM);
    if (distance <= limit)
        return true;
    if (movable && rope >= MaxTetherM - StrokeOvershootM && distance <= limit + .12f &&
        -Body::Dot(hand_travel, to) >= (distance - limit) * distance)
        return true;
    return movable && settled && distance <= MaxTetherM + StrokeOvershootM &&
           distance <= rope + 1.2f && Body::LengthSq(velocity) >= YankMps * YankMps &&
           Body::Dot(velocity, to) < 0.f &&
           -Body::Dot(stroke, to) >= (distance - limit) * distance;
}

// A hooked enemy past StandingInReach stays caught this long, while it is within the rope + 1.2 m
// that a near catch always has (MaxTetherM eats that give for a catch made far out: the user,
// 2026-12-20, four catches of a small Woods enemy at 2.6-2.9 m all let go 0.3-0.4 s later during
// the lash's follow-through, before a yank could be read). Back in reach, the clock starts over.
inline constexpr std::int64_t ReachGraceNs = 300'000'000;
inline bool ReachGrace(float distance, float rope, std::int64_t over_ns) {
    return over_ns >= 0 && over_ns < ReachGraceNs && std::isfinite(distance) &&
           distance <= rope + 1.2f;
}

inline bool EdgeHandoff(float rope, float distance) {
    return rope >= MaxTetherM - StrokeOvershootM && distance >= MaxTetherM - YankStrokeM;
}

// Let physics take up the outward stroke. Return to the ordinary range over the
// following frames, rather than breaking on the frame the ragdoll takes ownership.
inline float HeldRange(float rope, bool edge, std::int64_t age_ns) {
    const float grace = edge ? std::clamp(static_cast<float>(800'000'000 - age_ns) /
                                         400'000'000.f, 0.f, 1.f) : 0.f;
    return std::min(rope + 1.2f, MaxTetherM + grace * HandoffOvershootM);
}

inline bool WarnBeforeEscape(std::int64_t sample, std::int64_t deadline, bool& warned) {
    if (warned || sample < deadline - WarningLeadNs || sample >= deadline)
        return false;
    warned = true;
    return true;
}
// The pulled enemy's rope takes up the slack as it comes nearer, down to this (m).
inline constexpr float ReelMinM = 1.0f;
// The enemy's weight before the catch, from its hit capsules' volume (world metres): a living
// ragdoll's bodies still have no mass of their own. The capsules overlap and run wide, so this is
// matched to the game's own ragdolls: the Scourge Beast's (c1000) hold 0.84 m^3 and its ragdoll
// weighs 155 kg; c1170 0.44 m^3, 201 kg. 400 kg is then 2.6 Scourge Beasts' bulk.
inline constexpr float FleshKgPerM3 = 185.0f;

// An enemy too heavy to move, or with no ragdoll: the tip latched on and follows it, the enemy
// itself untouched (the main-player adapter keeps it, core/vr/bloodborne_melee.cpp; the part hook
// aims the tip at `point`, in the game's world units as ArmHookStatus's). Latest value.
// The pause after two catches within 6.32 s (2.87 s until 2026-12-20, the user: "can we reduce
// the cooldown to 2.42s from 2.9s?").
inline constexpr std::int64_t RecoveryNs = 2'420'000'000LL;
struct GrabRecovery {
    std::int64_t first{}, until{};
    bool second{};
    void Caught(std::int64_t now) {
        second = first && now - first <= 6'320'000'000LL;
        first = second ? 0 : now;
    }
    void Released(std::int64_t now) {
        if (second) until = now + RecoveryNs;
        second = false;
    }
};
inline std::atomic<std::int64_t> recovery_until{0};

struct LatchStatus {
    std::int64_t ns{};
    std::uint64_t player{};
    Vec3 point{};
    bool attached{};
    bool escaped{}; // only a standing enemy's timed breakaway requests the snapback
    std::int64_t deadline{}; // identifies the standing hold to its queued warning
};
inline SeqLock<LatchStatus> latch_status{};

// The latch draws blood (whip_arm_latch_blood; the user, 2026-12-02: "for the amygdala latch, it'd
// be cool if it throws some blood when it latches (if it's green blood even better)"): as the tip
// goes into a living enemy the game's update stores where (world) and the way out of the wound,
// and the in-frame list's builder draws the Augur's blood burst there for GushSeconds, smaller
// and in the Arm's green (bloodborne_quickitems.cpp AddArmGush): one draw in the game's own frame
// (behind what is in front of it, in every picture mode, in the desktop window), its drops flown
// by the vertex shader, nothing simulated. `puncture_ns` is all a frame reads while none is due.
struct Puncture {
    Vec3 point{}; // world (game units)
    Vec3 out{};   // unit, world: out of the wound
    std::int64_t ns{0}; // its time (the age is taken from the copy read: never a new wound at an old age)
};
inline SeqLock<Puncture> puncture{};
inline std::atomic<std::int64_t> puncture_ns{}; // steady clock; 0: never
constexpr float GushSeconds = 1.2f; // (the burst's own length: core/vr/augur.h SpraySeconds)
// Of the Augur's fist-sized splatter: that one is seen at arm's length, this at the lash's two
// or three metres (0.55 was a few specks there: the 2026-12-02 mock clips).
constexpr float GushSize = 1.6f;
// Seconds into the gush at `now_ns`; < 0: none to draw (never, over, or a time before it).
constexpr float GushAge(std::int64_t now_ns, std::int64_t at_ns) {
    if (at_ns == 0 || now_ns < at_ns) {
        return -1.0f;
    }
    const float age = static_cast<float>(now_ns - at_ns) * 1e-9f;
    return age < GushSeconds ? age : -1.0f;
}
// The way out of a wound at `contact` made from `grip`: back along the lash toward the hand,
// lifted a little. Unit; straight up for a broken or zero line.
inline Vec3 WoundOut(Vec3 grip, Vec3 contact) {
    const Vec3 up{0.0f, 1.0f, 0.0f};
    if (!Body::IsFinite(grip) || !Body::IsFinite(contact)) {
        return up;
    }
    return Body::Normalize(Body::Normalize(grip - contact, up) + up * 0.45f, up);
}
inline void StorePuncture(std::int64_t now_ns, Vec3 grip, Vec3 contact) {
    if (!Body::IsFinite(contact)) {
        return; // (a broken point: no blood, never a draw at nowhere)
    }
    puncture.Store({contact, WoundOut(grip, contact), now_ns});
    puncture_ns.store(now_ns, std::memory_order_release);
}
inline LatchStatus LatchNow() {
    LatchStatus s{};
    return latch_status.Load(s) ? s : LatchStatus{};
}

inline bool CanPlayEscapeWarning(const LatchStatus& latch, std::int64_t scheduled, std::int64_t now) {
    return latch.attached && latch.deadline - WarningLeadNs == scheduled &&
           now >= scheduled && now >= latch.ns && now - latch.ns <= MaxAgeNs &&
           latch.deadline - now >= 125'000'000; // let the complete tug finish before escape
}

// The Arm part's turn in the world (the hand's), from the part hook (core/vr/bloodborne_whip.cpp)
// every update, for the caught enemy's lever (LeverWay). Latest value.
struct HandTurn {
    std::int64_t ns{};
    std::uint64_t player{};
    Body::Quat q{};
};
inline SeqLock<HandTurn> hand_turn{};
inline HandTurn HandTurnNow() {
    HandTurn s{};
    return hand_turn.Load(s) ? s : HandTurn{};
}

// The caught enemy's swing (2026-11-06: "can you try flinging it around?"): the
// tentacle is a lever from the hand, not a rope. The enemy is pulled toward its tip: the hand plus
// the way it went to the enemy at the yank (`way0`), turned as the hand has turned since (`q0` ->
// `q`), the rope's length out. A quarter turn of the arm drags it a quarter of the way round (with
// a 2.5 m rope the tip moves 4 m), where pulling at the hand moved it the hand's half metre (the
// mock: the limp beast lay still through three swings). Let go mid-swing and it flies on.
inline Vec3 LeverWay(Body::Quat q0, Body::Quat q, Vec3 way0) {
    if (!Body::IsFinite(q0) || !Body::IsFinite(q) || !Body::IsFinite(way0) ||
        Body::LengthSq(way0) < .25f)
        return {};
    return Body::Normalize(Body::Rotate(Body::Normalize(q * Body::Conjugate(q0)), way0));
}
// Pulled toward the lever's tip, the rope slack this much (m) and still pulling this far past it
// (a fast swing runs the tip on ahead of the enemy), with LeverForceScale x the Strength cap up to
// LeverMaxMps (the headset, 2026-11-06: "I wasn't able to make enemies fly, only to drag them near
// me": at 1x, at most 1.4 kN, a 230 kg enemy could not even be lifted, and 7 m/s was a drag).
inline constexpr float LeverSlackM = 0.25f, LeverReachM = 3.5f;
inline constexpr float LeverForceScale = 4.f, LeverMaxMps = 14.f;
// Let go mid-swing: the body thrown on at LaunchShare of the lever tip's speed, up to LaunchMaxMps,
// when the tip went LaunchMinMps or faster (a still hand throws nothing).
inline constexpr float LaunchShare = 0.85f, LaunchMinMps = 3.f, LaunchMaxMps = 14.f;
// Every throw x this, its cap too (the user, 2026-12-03: "I like that the max yank/yeet of an
// enemy we can do is limited - but was it stronger before? I'm ok if it's a tiny bit stronger").
inline constexpr float ThrowBoost = 1.1f;
// A yank short of stamina throws at least this share of its strength (the rest by what it paid:
// proportional from 2026-12-01, so a tug on an empty bar barely moved the enemy). An empty or
// negative bar too, for free (until 2026-12-20 it priced nothing and the latch dropped silently;
// the user, after a headset session where two catches on an empty bar could never yank: "can we
// fix that?").
inline constexpr float YankMinPower = 0.5f;

inline bool EnabledValue(const char* value) {
    return value == nullptr || std::strcmp(value, "1") == 0;
}

inline bool Enabled() {
    static const bool enabled = EnabledValue(std::getenv("VR_AMYGDALA_HOOK"));
    return enabled;
}

// Published only after both native detours and the reset helper pass their
// signature checks. A failed install must not consume the normal heavy trigger.
inline std::atomic<bool> backend_ready{false};
inline bool Active() {
    return Enabled() && backend_ready.load(std::memory_order_acquire);
}

inline bool ProbeEnabled() {
    static const bool enabled = [] {
        const char* value = std::getenv("VR_AMYGDALA_HOOK_PROBE");
        return value && std::strcmp(value, "1") == 0;
    }();
    return enabled;
}

// When testing the hook, its squeeze must not also charge a heavy attack.
// Folded Arm, other weapons and the non-physical fallback retain their controls.
constexpr bool OwnsTrigger(bool enabled, bool physical, int variation, bool transformed) {
    return enabled && physical && variation == 2500 && transformed;
}

// Once a yank has committed, opening the trigger lets the body fly even if its first
// dynamic physics tick has not happened yet. Tracking loss or a blocked line cancels it.
inline bool StartMotion(bool held, bool clear, Vec3 launch) {
    return clear && (held || Body::LengthSq(launch) > 0.f);
}

struct YankBudget {
    int cost{};
    float power{1.f}; // ordinary physics, including non-yank impacts
    int TakeCost() { const int due = cost; cost = 0; return due; }
};

inline YankBudget PriceYank(float speed, int stamina, int maximum) {
    if (!std::isfinite(speed) || speed < 0.f || maximum <= 0)
        return {0, 0.f};
    if (stamina <= 0)
        return {0, YankMinPower};
    // 10% at 1.2 m/s, 25% at 3 m/s, 50% at 6 m/s.
    const double fraction = std::clamp(.1 + (speed - 1.2) / 12., .1, .5);
    const int wanted = std::max(1, static_cast<int>(std::lround(maximum * fraction)));
    const int paid = std::min(stamina, wanted);
    return {paid, YankMinPower + (1.f - YankMinPower) * static_cast<float>(paid) / wanted};
}

struct YankDebit { std::uint64_t player{}; std::int64_t start{}; int points{}; };
inline std::atomic<bool> yank_debit_ready{false};
inline SeqLock<YankDebit> yank_debit; // one physics writer under the recovery lock

// The producer and the native enemy update run at different rates. Once any
// input cancels a hold, later samples must not revive it before the enemy gets
// its next update. BeginArmHook creates a new hold after release/re-grab.
struct HoldInput {
    std::int64_t ns{};
    std::uint64_t player{};
    std::uint32_t space{};
    std::uint32_t target{NoTarget};
    Vec3 grip{}, velocity{};
    Vec3 lever{}; // the tentacle's way out from the hand (unit; zero: the plain rope), LeverWay
    float scale{1.f};
    int strength{};
    bool held{}, clear{};
};

inline bool ContinueHold(HoldInput& current, const HoldInput& next, std::int64_t now) {
    if (!current.held) return false; // preserve the first release or cancellation
    const bool valid = current.clear && next.clear &&
                       next.player == current.player && next.space == current.space &&
                       next.target == current.target && next.scale == current.scale &&
                       std::isfinite(next.scale) && next.scale >= .25f && next.scale <= 4.f &&
                       next.ns > 0 && next.ns >= current.ns &&
                       next.ns - current.ns <= MaxAgeNs && now >= next.ns &&
                       now - next.ns <= MaxAgeNs && Body::IsFinite(next.grip) &&
                       Body::IsFinite(next.velocity) && Body::IsFinite(next.lever);
    if (!valid) {
        current.held = false;
        current.clear = false; // a cancelled hold must not impart launch momentum
        return false;
    }
    current = next;
    return current.held; // a validated open trigger has held=false, clear=true
}

struct Input {
    std::int64_t now{}, sample{};
    std::uint64_t player{}; // session identity supplied by the adapter
    std::uint32_t space{};
    int variation{-1};
    bool transformed{}, ready{}, tracked{};
    float trigger{};
    Vec3 tip{}, grip{}; // world metres (adapter removes world scale)
};

// One catch per squeeze. A load, tracking loss, blocked path or broken tether
// requires release before another catch; holding through a transform cannot grab.
class Catch {
public:
    bool Step(const Input& in, bool automatic = false) {
        released_ = NoTarget;
        searching_ = false;
        const bool fresh = in.sample > 0 && in.now >= in.sample && in.now - in.sample <= MaxAgeNs;
        const bool valid = fresh && in.player != 0 && in.variation == 2500 && in.transformed &&
                           in.ready && in.tracked && std::isfinite(in.trigger) &&
                           Body::IsFinite(in.tip) && Body::IsFinite(in.grip);
        const bool changed = in.player != player_ || in.space != space_;
        if (!valid || changed) {
            Cancel();
            last_ = 0;
            player_ = in.player;
            space_ = in.space;
            // Even a valid first sample must see an open trigger before arming.
            if (!valid)
                return false;
        }
        if (last_ && (in.sample < last_ || in.sample - last_ > MaxAgeNs)) {
            Cancel();
            last_ = 0;
        }
        if (in.trigger <= .35f) {
            released_ = target_;
            target_ = NoTarget;
            armed_ = true;
            held_ = false;
        }
        if (in.sample == last_)
            return false; // stereo duplicate: no second sweep
        const float dt = last_ ? static_cast<float>(in.sample - last_) * 1e-9f : 0.0f;
        // Keep the squeeze armed, but never sweep from or to an autonomous pose.
        // On return the current lash can still catch at its actual position.
        continuous_ = last_ != 0 && !automatic && !previous_auto_;
        previous_auto_ = automatic;
        previous_ = continuous_ ? tip_ : in.tip;
        tip_ = in.tip;
        const float grip_limit = std::max(.5f, 12.f * dt);
        const bool grip_jumped = last_ && Body::LengthSq(in.grip - grip_) > grip_limit * grip_limit;
        grip_ = in.grip;
        last_ = in.sample;
        if (grip_jumped) {
            Cancel();
            return false;
        }
        if (target_ == NoTarget && released_ == NoTarget &&
            Body::Length(tip_ - previous_) > std::max(.5f, TipJumpMps * dt)) {
            // The previous pose is unsafe to sweep from. The lash in the current tracked
            // pose can still touch an enemy, even on the first frame of a fast extension.
            continuous_ = false;
            previous_ = tip_;
        }
        if (armed_ && in.trigger >= .55f)
            held_ = true;
        searching_ = armed_ && held_ && target_ == NoTarget && !automatic;
        return searching_;
    }

    bool Contact(std::uint32_t target, bool eligible, bool clear_path) {
        if (!searching_ || !eligible || !clear_path || (target >> 28) != 1)
            return false;
        target_ = target;
        searching_ = false;
        return true;
    }
    void Cancel() {
        released_ = NoTarget;
        target_ = NoTarget;
        armed_ = held_ = searching_ = false;
    }
    std::uint32_t Target() const {
        return target_;
    }
    std::uint32_t ReleasedTarget() const { return released_; }
    Vec3 PreviousTip() const {
        return previous_;
    }
    bool Continuous() const { return continuous_; }

private:
    std::uint64_t player_{};
    std::uint32_t space_{}, target_{NoTarget}, released_{NoTarget};
    std::int64_t last_{};
    Vec3 previous_{}, tip_{}, grip_{};
    bool armed_{}, held_{}, searching_{}, continuous_{}, previous_auto_{};
};

struct Pull {
    Vec3 anchor{}, point{}, anchor_velocity{}, velocity{};
    float length{}; // rope length captured at contact; slack does not push
    float mass{};   // affected body's native mass, kg
    float dt{};
    int strength{};
    bool path_clear{};
    float reach{1.5f};       // m past `length` it still pulls
    float force_scale{1.f};  // x the Strength cap
    float max_speed{7.f};    // m/s: the body no faster
};

// A tension-only spring: no position writes, no infinite-strength hand target.
// Force is capped by Strength and resulting body speed by 7 m/s.
// Gravity, constraints and map collisions remain the game's own.
inline Vec3 PullImpulse(const Pull& p) {
    if (!p.path_clear || !Body::IsFinite(p.anchor) || !Body::IsFinite(p.point) ||
        !Body::IsFinite(p.anchor_velocity) || !Body::IsFinite(p.velocity) ||
        !std::isfinite(p.length) || p.length < 0 || p.length > MaxTetherM ||
        !std::isfinite(p.mass) ||
        p.mass < .01f || p.mass > 10000.f || !std::isfinite(p.dt) || p.dt <= 0 || p.dt > .05f)
        return {};
    const Vec3 delta = p.anchor - p.point;
    const float distance = Body::Length(delta);
    if (!std::isfinite(distance) || distance <= p.length || !std::isfinite(p.reach) ||
        distance > p.length + p.reach)
        return {};
    const Vec3 direction = delta * (1.0f / distance);
    const float relative = Body::Dot(p.velocity - p.anchor_velocity, direction);
    if (!std::isfinite(relative))
        return {};
    const float stiffness = 900.f;
    const float damping = 2.f * std::sqrt(stiffness * p.mass);
    if (!std::isfinite(p.force_scale) || p.force_scale <= 0.f || !std::isfinite(p.max_speed) ||
        p.max_speed <= 0.f)
        return {};
    const float force = std::clamp(stiffness * (distance - p.length) - damping * relative, 0.f,
                                   Corpse::HookForce(p.strength) * p.force_scale);
    const float speed2 = Body::LengthSq(p.velocity);
    const float MaxSpeed = p.max_speed;
    if (!std::isfinite(speed2) || speed2 >= MaxSpeed * MaxSpeed)
        return {};
    // Largest positive delta-v along the tether that stays inside the speed sphere.
    const float along = Body::Dot(p.velocity, direction);
    const float room = std::max(
        0.f, -along + std::sqrt(std::max(0.f, along * along + MaxSpeed * MaxSpeed - speed2)));
    return direction * std::min(force * p.dt, room * p.mass);
}

// All distances are in world metres. Travel is measured from the grip at contact.
// An enemy walking away (or down stairs) can tension the rope, but cannot supply a pull.
// One deterministic draw per swing serial, independent of capsule count or refresh rate.
inline bool WildStrike(std::uint32_t serial) {
    std::uint32_t x = serial * 0x9e3779b9u;
    x ^= x >> 16;
    x *= 0x85ebca6bu;
    x ^= x >> 13;
    return serial != 0 && x % 20u == 0;
}

inline Vec3 ThrowVelocity(Vec3 stroke, float kg) {
    if (!Body::IsFinite(stroke) || !(kg > 0.f && kg <= AnchoredKg)) return {};
    const float speed = Body::Length(stroke);
    if (!(speed >= YankArmMps) || !std::isfinite(speed)) return {};
    const float gain = 2.f * std::clamp(std::sqrt(90.f / kg), .45f, 1.4f);
    return stroke * (ThrowBoost * std::min(std::min(speed, 8.f) * gain, LaunchMaxMps) / speed);
}

// A thrown body must remain slow for several physics ticks before its get-up can start.
inline bool AtRest(Vec3 limb, Vec3 pelvis, float scale) {
    const float limit2 = .6f * .6f * scale * scale;
    return Body::LengthSq(limb) < limit2 && Body::LengthSq(pelvis) < limit2;
}

// A trapped limb can report collision velocity indefinitely while the pelvis stays put.
struct WedgedFling {
    Vec3 anchor{}, previous{};
    std::int64_t since{}, last{};

    bool Observe(Vec3 pelvis, Vec3 velocity, float scale, std::int64_t now) {
        constexpr std::int64_t wait = 3'000'000'000;
        const float radius = .08f * scale;
        if (!last || now < last || now - last > 500'000'000 ||
            Body::LengthSq(pelvis - anchor) > radius * radius) {
            anchor = pelvis;
            since = now;
        }
        // A collision can report high velocity without moving the body. If the pelvis
        // actually starts falling or sliding in that direction, give it the next tick.
        bool wedged = false;
        if (now - since >= wait && now > last && Body::IsFinite(velocity)) {
            wedged = Body::Dot(pelvis - previous, velocity) <= 0.f;
        }
        previous = pelvis;
        last = now;
        return wedged;
    }
};

struct YankGesture {
    Vec3 last_slow_travel{};
    float quiet_since{-1.f};
    bool settled{};
    float fast_since{-1.f};

    bool Step(Vec3 velocity, Vec3 travel, Vec3 to, float rope, float age) {
        if (!Body::IsFinite(velocity) || !Body::IsFinite(travel) || !Body::IsFinite(to) ||
            !std::isfinite(rope) || !std::isfinite(age))
            return false;
        const float speed = Body::Length(velocity);
        if (speed < YankArmMps) {
            last_slow_travel = travel;
            if (quiet_since < 0.f)
                quiet_since = age;
            settled |= age - quiet_since >= YankSettleS;
        } else {
            quiet_since = -1.f;
        }
        if (age < YankAfterS)
            return false;
        const float distance = Body::Length(to);
        if (!(distance > 0.f))
            return false;
        // A deliberate walking retreat can run continuously through the catch.
        if ((settled || (age >= .5f && speed < YankMps)) && distance > rope + .05f &&
            Body::Dot(travel, to) < -YankM * distance && Body::Dot(velocity, to) < 0.f)
            return true;
        // A side swing or sharp pull needs a fresh stroke after the cast slowed.
        // Project travel onto its velocity so a single jitter sample cannot trigger a yank.
        return settled && speed >= YankMps &&
               Body::Dot(velocity, to) <= .7f * speed * distance &&
               Body::Dot(travel - last_slow_travel, velocity) >= YankStrokeM * speed;
    }
};

// Pick once on contact. Mix the monotonic contact timestamp and handle without
// consuming the game's RNG or sharing mutable state with the pose thread.
inline std::uint64_t ContactBits(std::int64_t contact_ns, std::uint32_t handle) {
    std::uint64_t x = static_cast<std::uint64_t>(contact_ns) + (std::uint64_t{handle} << 32);
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

// Only the terminal marker earns a precise catch. Distances use the same world units.
inline constexpr float PreciseTipRadiusM = .03f;
inline bool PreciseTip(float axis_distance_sq, float hurtbox_radius, float scale) {
    const float radius = hurtbox_radius + PreciseTipRadiusM * scale;
    return axis_distance_sq <= radius * radius;
}

struct BrushAttempt {
    std::int64_t arrival{-1};
    unsigned stroke{};
    bool Try(std::int64_t epoch, unsigned current, std::uint64_t bits, bool tip_graze = false) {
        if (epoch == arrival && current == stroke) return false;
        arrival = epoch;
        stroke = current;
        return bits % 100 < (tip_graze ? 77u : 27u);
    }
};

inline std::int64_t BreakawayDelayNs(std::int64_t contact_ns, std::uint32_t handle) {
    constexpr std::int64_t min_ms = 2400, max_ms = 3600;
    return (min_ms + static_cast<std::int64_t>(ContactBits(contact_ns, handle) % (max_ms - min_ms + 1))) * 1'000'000;
}

enum class StandingAction { Hold, Pull, Escape };
inline StandingAction StandingStep(YankGesture& gesture, std::int64_t start, std::int64_t deadline,
                                   std::int64_t sample, bool movable, Vec3 velocity, Vec3 travel,
                                   Vec3 to, float rope, float controller_speed = 0.f) {
    const float age = static_cast<float>(sample - start) * 1e-9f;
    if (!gesture.settled && (controller_speed >= 3.5f || Body::LengthSq(velocity) >= 3.5f * 3.5f)) {
        gesture.quiet_since = -1.f;
        if (gesture.fast_since < 0.f) gesture.fast_since = age;
        if (age - gesture.fast_since >= .18f) {
            const float distance = Body::Length(to);
            if (distance > rope + .05f && -Body::Dot(travel, to) > .08f * distance)
                return StandingAction::Escape;
        }
    } else {
        gesture.fast_since = -1.f;
    }
    if (sample >= deadline)
        return StandingAction::Escape;
    if (movable && (gesture.settled || controller_speed < 3.5f) &&
        gesture.Step(velocity, travel, to, rope, age))
        return StandingAction::Pull;
    return StandingAction::Hold;
}
// The impulse (kg m/s) that throws a body of `mass` moving at `body` on along the lever tip's
// velocity `tip` (LaunchShare of it, LaunchMaxMps at most); none along the rest, none when the
// body is already that fast that way or the tip was slow. `scale`: the throw's speed and its cap
// (Arcade mode's 10%: core/vr/assist_settings.h PushScale).
inline Vec3 Launch(Vec3 tip, Vec3 body, float mass, float scale = 1.f) {
    const float speed = Body::Length(tip);
    if (!Body::IsFinite(tip) || !Body::IsFinite(body) || !std::isfinite(mass) || mass <= 0.f ||
        mass > 10000.f || !(speed >= LaunchMinMps))
        return {};
    const Vec3 way = tip * (1.f / speed);
    const float want = ThrowBoost * scale * std::min(speed * LaunchShare, LaunchMaxMps);
    const float add = want - Body::Dot(body, way);
    return add > 0.f ? way * (add * mass) : Vec3{};
}
// The pulled enemy's rope as it comes `nearer`: the slack taken up, never under ReelMinM.
inline float Reel(float length, float nearer) {
    return std::isfinite(nearer) ? std::min(length, std::max(nearer, ReelMinM)) : length;
}
} // namespace VR::AmygdalanHook
