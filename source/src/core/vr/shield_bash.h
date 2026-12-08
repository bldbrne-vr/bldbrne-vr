// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

// The shield bash, made to shove (the user, 2026-12-02): a bash with the Wooden Shield or the Loch
// Shield (the left fist's punch with the shield in that hand: bloodborne_melee.cpp LeftMeleeTick)
// now drives the enemy back a little and makes it flinch, as the Kirkhammer's and the Stake
// Driver's hits push (core/vr/push_policy.h), never knocking it down. Only a little further than
// the flinch's own step back (about 0.3 m on a person-sized enemy) unless the bash is very fast or
// the hunter very strong (Force; the user: "not push too far back.. a little less is fine (unless
// a super fast swing or very high strength)"): 0.05 .. 0.25 m more, a charged one 0.35 .. 0.7 m.
//
// It can be charged: tap the right hand's weapon on the shield three times (each a real strike of
// the two held things, core/vr/weapon_wall.h StrikeSpeed, at least MinGapS apart and each within
// TapWindowS of the last). The third rings (the full charge's ring, a buzz in both hands) and the
// next bash that lands within ChargedS is the charged one: it shoves about a metre, staggers hard
// and hits harder. Then CooldownS before taps can charge it again.
//
// Big heavy enemies are not moved by a shield unless the hunter is strong (the user: "big heavy
// enemies we cannot push back unless we have high strength"): the bulk a bash can move grows with
// Strength (Capacity), and an enemy it moves less than MinShare of the way is not moved at all.
//
// Pure (tests/test_shield_bash.cpp) but for the two atomics the presenter and the game share.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace VR::ShieldBash {

// ---- The charge (the presenter's: OpenXRPresenter UpdateShieldCharge) ---------------------------

inline constexpr int Taps = 3;
inline constexpr double MinGapS = 0.15;    // two strikes closer than this are one contact's bounce
inline constexpr double TapWindowS = 1.5;  // a tap later than this after the last starts again
inline constexpr double ChargedS = 5.0;    // the charge waits this long for a bash that lands
inline constexpr double CooldownS = 7.0;   // from the charged bash until taps charge it again

enum class Tap : std::uint8_t {
    Bounce,  // too soon after the last: the same contact
    Counted, // one more (Charger::Count says how many)
    Charged, // the third: charged now
    Held,    // already charged: nothing more
    Cooling, // in the cooldown: not counted
};

class Charger {
public:
    // A strike of the right weapon on the shield at `t` (s).
    Tap Strike(double t) {
        if (Charged(t)) {
            return Tap::Held;
        }
        if (t < cooldown_until_) {
            count_ = 0;
            return Tap::Cooling;
        }
        if (count_ > 0 && t - last_ < MinGapS) {
            return Tap::Bounce;
        }
        count_ = count_ > 0 && t - last_ <= TapWindowS ? count_ + 1 : 1;
        last_ = t;
        if (count_ >= Taps) {
            count_ = 0;
            charged_until_ = t + ChargedS;
            return Tap::Charged;
        }
        return Tap::Counted;
    }
    int Count() const {
        return count_;
    }
    bool Charged(double t) const {
        return t < charged_until_;
    }
    // Charged once and its time ran out unused (true once).
    bool Faded(double t) {
        if (charged_until_ > 0.0 && t >= charged_until_) {
            charged_until_ = 0.0;
            return true;
        }
        return false;
    }
    // The charged bash landed at `t`: the charge is spent and the cooldown starts.
    void Spend(double t) {
        charged_until_ = 0.0;
        count_ = 0;
        cooldown_until_ = t + CooldownS;
    }
    bool Cooling(double t) const {
        return t < cooldown_until_;
    }
    void Reset() {
        *this = {};
    }

private:
    int count_{0};
    double last_{-1e9};
    double charged_until_{0.0};
    double cooldown_until_{-1e9};
};

// What the presenter tells the game: the charge waits for a bash until this steady-clock time
// (ns; 0: not charged). The game takes it with its first charged hit (compare-exchange to 0) and
// counts it in `used`, which the presenter watches to start the cooldown.
inline std::atomic<std::int64_t> ready_until_ns{0};
inline std::atomic<std::uint32_t> used{0};

// The game's side, for a shield bash's hit at `now`: true when this hit takes the charge.
inline bool TakeCharge(std::int64_t now) {
    std::int64_t until = ready_until_ns.load(std::memory_order_acquire);
    while (until != 0 && now < until) {
        if (ready_until_ns.compare_exchange_weak(until, 0, std::memory_order_acq_rel)) {
            used.fetch_add(1, std::memory_order_release);
            return true;
        }
    }
    return false;
}

// ---- The hit ------------------------------------------------------------------------------------

// A charged bash hits this much harder (the shield's own bash is a fist's punch: little).
inline constexpr float ChargedDamageScale = 1.3f;

// The hit's reaction (the damage record's dmgLevel, AtkParam's: 1 a small flinch, 3 a large
// stagger, 0 none and 8 the smallest flinch; 4 and up throw the enemy down or about). A bash makes
// at least a small flinch; a charged one a large stagger. A level that throws (4..7, 9 and up) the
// row already has is never made smaller. An enemy with its poise up shrugs either off, as ever.
inline constexpr std::int32_t SmallFlinch = 1;
inline constexpr std::int32_t LargeStagger = 3;

constexpr bool Throws(std::int32_t level) {
    return level >= 4 && level != 8;
}

constexpr std::int32_t LevelOf(std::int32_t row_level, bool charged) {
    if (Throws(row_level)) {
        return row_level;
    }
    if (charged) {
        return LargeStagger;
    }
    return row_level == 0 || row_level == 8 ? SmallFlinch : std::max(row_level, SmallFlinch);
}

// ---- How hard: the bash's speed and the hunter's Strength ----------------------------------------

// The share of the push's whole (push_policy.h ShoveOf: 0.25 m, a charged one 0.7 m) a bash gives:
// FloorShare (a charged one ChargedFloorShare) for an ordinary bash, all of it for a very fast one
// (the hand's peak from FastFromMps up to FastFullMps) or a very strong hunter (Strength from
// StrongFrom up to StrongFull), whichever is more. Its speed unknown (0): as an ordinary one.
inline constexpr float FloorShare = 0.2f;         // 0.05 m of 0.25
inline constexpr float ChargedFloorShare = 0.5f;  // 0.35 m of 0.7
inline constexpr float FastFromMps = 4.5f;        // the bash's own floor is 3 m/s (GunPunchSpeed)
inline constexpr float FastFullMps = 8.0f;
inline constexpr int StrongFrom = 30;
inline constexpr int StrongFull = 60;

inline float Force(float hand_mps, int strength, bool charged) {
    const float fast = std::isfinite(hand_mps)
                           ? std::clamp((hand_mps - FastFromMps) / (FastFullMps - FastFromMps),
                                        0.0f, 1.0f)
                           : 0.0f;
    const float strong =
        strength >= 1 && strength <= 99
            ? std::clamp(static_cast<float>(strength - StrongFrom) /
                             static_cast<float>(StrongFull - StrongFrom),
                         0.0f, 1.0f)
            : 0.0f;
    const float floor = charged ? ChargedFloorShare : FloorShare;
    return floor + (1.0f - floor) * std::max(fast, strong);
}

// ---- How far, for its size and the hunter's Strength --------------------------------------------

// The bulk (NpcParam hitRadius x hitHeight, m^2: push_policy.h SizeShare) a bash moves the whole
// way: a person's (0.6) up to Strength 15, then more with each level, three and a third people's
// (2.0) at 50 and above.
inline constexpr float BaseCapacity = 0.6f;
inline constexpr float MaxCapacity = 2.0f;
inline constexpr int StrengthFrom = 15;
inline constexpr int StrengthFull = 50;
// An enemy a bash would move less than this share of the way is not moved at all: so a brick troll
// (bulk 1.47) takes Strength 22 or so, a Scourge Beast (1.8) about 28, and nothing of a boss's
// size (Vicar Amelia 4.4, the Cleric Beast 13) ever moves.
inline constexpr float MinShare = 0.6f;

constexpr float Capacity(int strength) {
    if (strength < 1 || strength > 99 || strength <= StrengthFrom) {
        return BaseCapacity;
    }
    const int s = std::min(strength, StrengthFull);
    return BaseCapacity + (MaxCapacity - BaseCapacity) * static_cast<float>(s - StrengthFrom) /
                              static_cast<float>(StrengthFull - StrengthFrom);
}

// The share of a bash's push the enemy takes (0: not moved). Its size unknown: as a person's.
inline float Share(float radius, float height, int strength) {
    const bool known = std::isfinite(radius) && std::isfinite(height) && radius > 0.0f &&
                       height > 0.0f;
    const float bulk = known ? radius * height : BaseCapacity;
    const float share = std::min(Capacity(strength) / bulk, 1.0f);
    return share < MinShare ? 0.0f : share;
}

} // namespace VR::ShieldBash
