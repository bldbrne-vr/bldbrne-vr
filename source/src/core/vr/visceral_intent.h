// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <cmath>

#include "core/vr/visceral_channel.h"
#include "core/vr/visceral_thrust.h"
#include "core/vr/melee_window.h"

namespace VR::Melee::Thrust {

// The visceral reach (the user, 2026-12-21: "I'd like to have them working but to not feel too
// jarring. So maybe we can increase the range, especially if we hold a long weapon"). In the
// session before it every stab at an open visceral was refused by the game's own check
// (TryThrowAll: none possible): a stagger throws the enemy back 1.8 - 2.6 m, and the game takes a
// visceral only near (VR_VISCERAL_TEST steps the hunter in to 1.2 m). A warp of either breaks it
// (the mock, 2026-10-27), so a stab the game refuses at an open visceral, with its target in
// front of the hunter and within reach, slides the target in through its own movement (the push,
// core/vr/bloodborne_push.h PushChr: the game moves it, walls stop it) to PullCloseM over
// PullSeconds, and the check is asked again while it comes (ReachRetry::BeginPull). The hunter
// never moves. The reach grows with the blade: PullReachOverBladeM past its length (grip to tip),
// at least PullReachBaseM, at most PullReachMaxM: a short blade 2.2 m, the Saw Cleaver folded
// about 2.25, unfolded 2.6, Ludwig's greatsword 3.
inline constexpr float PullCloseM = 1.2f;
inline constexpr float PullReachBaseM = 2.2f;
inline constexpr float PullReachOverBladeM = 1.4f;
inline constexpr float PullReachMaxM = 3.0f;
inline constexpr float PullMaxOffDeg = 45.0f; // the target this far off the hunter's facing at most
inline constexpr float PullMaxRiseM = 0.8f;   // ... and this far above or below him
inline constexpr float PullSeconds = 0.2f;
inline constexpr std::int64_t PullHoldNs = 400'000'000; // the check asked again for this long
// A bigger body than a person's (its hit capsule's radius past PersonRadiusM) stops that much
// further out: centre to centre a troll is never pulled into the hunter.
inline constexpr float PullPersonRadiusM = 0.35f;
inline float PullCloseFor(float radius_m) {
    return PullCloseM + (std::isfinite(radius_m) ? std::max(0.0f, radius_m - PullPersonRadiusM) : 0.0f);
}

inline float PullReach(float blade_m) {
    const float blade = std::isfinite(blade_m) && blade_m > 0.0f ? blade_m : 0.0f;
    return std::clamp(PullReachOverBladeM + blade, PullReachBaseM, PullReachMaxM);
}

// How far to slide the target in (m), 0: no pull. `distance` level, `off_deg` the target's bearing
// off the hunter's facing, `rise` its height over his, `radius_m` its hit capsule's (0 not known).
// The reach counts from the same stop: a bigger body is reached as far past it.
inline float PullMetres(float distance, float off_deg, float rise, float blade_m,
                        float radius_m = 0.0f) {
    const float close = PullCloseFor(radius_m);
    if (!std::isfinite(distance) || !std::isfinite(off_deg) || !std::isfinite(rise) ||
        distance <= close + 0.05f || distance > PullReach(blade_m) + (close - PullCloseM) ||
        std::abs(off_deg) > PullMaxOffDeg || std::abs(rise) > PullMaxRiseM) {
        return 0.0f;
    }
    return distance - close;
}

struct RetryHold {
    std::uint32_t window{};
    std::int64_t until{};
    // A pull's (BeginPull): the next stab held too while the target slides in (it must not land as
    // a plain hit on the enemy coming in). Only a stroke judged a thrust (`stab`): any other goes
    // out as ever (every new stroke was held for a few hours of 2026-12-21, and a slash at another
    // enemy in those 0.4 s hit nothing).
    bool stabs{false};
    bool Holds(std::uint32_t serial, std::int64_t now, bool stab = false) const {
        return serial != 0 && ((stabs && stab) || (window != 0 && window == serial)) &&
               now < until && until - now <= PullHoldNs;
    }
};

// The presenter's verdict on the stroke `serial` (Pending: none for it yet). A stab right after
// another is no thrust event of its own but a stab here (the next stab of the 12-21 session came
// 0.1 - 0.2 s after the first).
inline Verdict StrokeVerdict(const Combat::ThrustState &hand, std::uint32_t serial) {
    if (serial == 0 || hand.verdict_window != serial)
        return Verdict::Pending;
    return hand.repeat ? Verdict::Thrust : static_cast<Verdict>(hand.verdict);
}

// At most MaxPulls slides for one opening: a target a wall or another body keeps out is not pulled,
// and the stabs at it held, again and again for as long as its stagger lasts. A second one: the
// first may have met the stagger's own knock-back.
struct PullBudget {
    static constexpr std::uint32_t MaxPulls = 2;
    std::uint32_t opening{}, pulls{};
    bool Allows(std::uint32_t serial) const {
        return serial != 0 && (serial != opening || pulls < MaxPulls);
    }
    void Count(std::uint32_t serial) {
        pulls = serial == opening ? pulls + 1 : 1;
        opening = serial;
    }
};

// A brief reservation of an unresolved forward stab, never the entire stagger.
// Both channels must refer to the same opening. Stale input, a pull-back, a slash,
// a stopped hand or a changed target releases ordinary combat immediately.
inline bool ForwardIntent(const Combat::ThrustState &hand, const Combat::VisceralOpen &target,
                          std::int64_t now) {
    const auto fresh = [now](std::int64_t stamp) {
        return stamp > 0 && now >= stamp && now - stamp < 100'000'000;
    };
    const auto verdict = static_cast<Verdict>(hand.motion_verdict);
    return hand.enabled && hand.forward && hand.motion != 0 && fresh(hand.ns) && fresh(target.ns) &&
           target.open && target.target != nullptr && hand.target == target.target &&
           hand.opportunity == target.serial && hand.motion_age >= 0.0f &&
           hand.motion_age < 0.25f && (verdict == Verdict::Pending || verdict == Verdict::Thrust);
}

// Only defer a new off-hand attack. A held stroke that closes must not become a late hit;
// untouched strokes retain the normal short-window grace, and live attacks keep their identity.
inline LatchStep StepOffhand(LatchState &latch, LatchInput in, std::uint32_t &held, bool intent) {
    const bool reserve =
        intent && in.have && in.open && (!latch.active || latch.serial != in.serial);
    if (reserve)
        held = in.serial;
    if (in.have && in.serial == held && held != 0) {
        in.min_frames = 0;
        in.gates = in.gates && in.open;
    }
    return reserve ? LatchStep::Wait : StepLatch(latch, in);
}

// Only a rejected native check starts this. At most three extra checks over 120 ms,
// for the same moving hand, player and opening (a pull's: BeginPull, up to 13 over PullHoldNs,
// whatever the hand does). No native pointers are dereferenced.
class ReachRetry {
  public:
    RetryHold hold{};
    void Begin(const void *player, const Combat::ThrustState &hand,
               const Combat::VisceralOpen &target, std::uint32_t window, std::int64_t now) {
        hold = {window, now + 120'000'000};
        owner = player;
        victim = target.target;
        opportunity = target.serial;
        motion = hand.motion;
        thrust = hand.thrust_serial;
        started = last = now;
        attempts = 1;
        pull = false;
    }
    // A stab the game refused while the target slides in (PullMetres): asked again for PullHoldNs
    // whatever the hand does now (the stab is done), for the same player, target and opening.
    // `newest`: the newest stroke's serial now (strokes after it are NewSince).
    void BeginPull(const void *player, const Combat::VisceralOpen &target, std::uint32_t window,
                   std::int64_t now, std::uint32_t newest) {
        hold = {window, now + PullHoldNs, true};
        seen = newest;
        owner = player;
        victim = target.target;
        opportunity = target.serial;
        motion = thrust = 0;
        started = last = now;
        attempts = 1;
        pull = true;
    }
    bool Pulling() const { return pull && Active(); }
    bool Keep(const void *player, const Combat::ThrustState &hand,
              const Combat::VisceralOpen &target, std::int64_t now) const {
        if (pull) {
            return owner != nullptr && player == owner && target.open &&
                   target.target == victim && target.serial == opportunity && now >= started &&
                   now - started < PullHoldNs;
        }
        if (owner == nullptr || player != owner || target.target != victim ||
            target.serial != opportunity || hand.motion != motion || hand.thrust_serial != thrust ||
            static_cast<Verdict>(hand.motion_verdict) != Verdict::Thrust ||
            !ForwardIntent(hand, target, now) || now < started || now - started >= 120'000'000) {
            return false;
        }
        return true;
    }
    bool Due(std::int64_t now) {
        if (!Active() || now >= hold.until || attempts >= (pull ? 14u : 4u) || now < last ||
            now - last < 30'000'000)
            return false;
        last = now;
        ++attempts;
        return true;
    }
    bool Active() const { return owner != nullptr; }
    bool AcceptWindow(std::uint32_t serial, bool open, bool belongs) {
        if (hold.window == 0 && belongs)
            hold.window = serial;
        return hold.window == 0 ? !open : serial == hold.window && open;
    }
    // A pull's window: the stab's own, bound when it shows up. The next stab does not end the pull
    // (the headset, 2026-12-21: both pulls were called off by it 0.1 - 0.2 s later, before the
    // target had come in): it is held (RetryHold::stabs), the checks go on until the visceral
    // closes or PullHoldNs ends. Another stroke judged a swing ends it: ordinary combat again.
    // `live`: open, or closed already but begun after the pull (a quick slash: NewSince).
    bool NewSince(std::uint32_t serial) const { return serial != 0 && serial != seen; }
    bool AcceptPullWindow(std::uint32_t serial, bool live, bool belongs, Verdict verdict) {
        if (hold.window == 0 && belongs)
            hold.window = serial;
        return !(live && serial != 0 && serial != hold.window && verdict == Verdict::Swing);
    }
    void Reset() { *this = {}; }

  private:
    const void *owner{};
    const void *victim{};
    std::uint32_t opportunity{}, motion{}, thrust{}, attempts{};
    std::int64_t started{}, last{};
    bool pull{false};
    std::uint32_t seen{}; // a pull's: the newest stroke when it began
};

} // namespace VR::Melee::Thrust
