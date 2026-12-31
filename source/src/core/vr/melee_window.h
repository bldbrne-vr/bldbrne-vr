// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "core/vr/beast_claw.h"
#include "core/vr/melee_moves.h"
#include "core/vr/melee_settings.h"
#include "core/vr/swing_detector.h"

// Physical melee: the swing IS the attack (melee=physical). No attack animation plays: the hunter
// stays in his idle or locomotion state, the VR body's arm IK keeps the weapon on the controller,
// and while the real blade moves fast the game's own attack is opened on the weapon's dummy polys
// (the TAE's InvokeAttack, called from the pose-copy wrapper; core/vr/bloodborne_melee.h). The
// game sweeps that capsule along the blade's path every frame and does the rest: damage with the
// row's motion value, stamina, poise, rally, blood, sounds.
//
// This header is the pure part, unit-tested in tests/test_melee_window.cpp:
//  - ChooseMove: which of the weapon's rows (core/vr/melee_moves.h) a swing opens: light, heavy
//    (a wound-up stroke, or the right trigger held 0.22 s) or charged (the trigger held
//    melee_charge_s), in the weapon's current form; a missing heavier move falls back to a lighter
//    one of the same form.
//  - WindowTracker (the presenter, every XR frame): when a swing's window opens and closes. It
//    opens at the stroke's start (melee_open=onset: the blade turning fast with the hand moving
//    fast, not toward the body, not upward, not a recovery stroke bringing the weapon back) so
//    point-blank hits land, and must then commit through
//    the swing classifier's gate (2 m/s for 40 ms, 15 cm, the blade turning 15 deg or a stab)
//    within 0.15 s, or it is aborted (its stamina is given back if it hit nothing). It stays open
//    while the blade still turns fast (max(1.5 rad/s, 30% of the stroke's peak)) or the hand
//    moves (1.4 m/s), and closes 30 ms after both slowed, or after 0.6 s.
//  - WindowLatch (the game's pose-copy wrapper, every game frame): one attack per window, created
//    once (stamina once, one hit list), kept alive every frame while the window is open (at least
//    two game frames, so a window that opened and closed between two frames still sweeps), and
//    ended for good when a gate fails mid-swing (a dodge, a hit taken: never re-created).
//  - ComboBudget (melee_budget, the default): the swing rate. Each weapon has two quick charges
//    that come back at the weapon's own pace in the game (core/vr/melee_moves.h Paces); a swing
//    with too few left does not register (no attack, a dull buzz). Transforms never use them.
//  - DamageFactor: hits scaled by the blade tip's speed (0.90 at a gentle tap, the row's own for
//    an ordinary swing, 1.08 at full speed, the bonus also needing the arm's speed); with melee_budget=0 (and for a flick's transform attack, as before the budget) also
//    by the swing cadence (swinging faster than the game's own recovery lowers each hit, down to
//    0.5), so waggling never beats the game's own damage per second.
//  - BiteFollow: the blade "bites" on a hit: for a moment the hunter's hand follows the controller
//    only halfway (a felt hit stop on our side, the game never freezes), then catches up.
//  - TelegraphTracker (the presenter): which swings the enemies may read (melee_telegraph): a
//    wind-up, a heavy, charged, long or wide swing sends the game's own "the target attacks"
//    notice to the AIs, as a vanilla attack does; a quick light flick never does.
namespace VR::Melee {

enum class MoveKind : std::uint8_t { Light, Heavy, Charged };

inline const char* MoveKindName(MoveKind k) {
    switch (k) {
    case MoveKind::Light:
        return "light";
    case MoveKind::Heavy:
        return "heavy";
    case MoveKind::Charged:
        return "charged";
    }
    return "?";
}

// ---- Which row a swing opens --------------------------------------------------------------------

struct MoveChoice {
    const MoveRow* row{nullptr}; // null: no physical move for this weapon and form
    MoveKind kind{MoveKind::Light};
    bool lighter{false}; // a lighter move than asked for (the heavier one does not exist)
};

inline MoveChoice ChooseMove(const WeaponMoves& moves, bool form_b, MoveKind want) {
    const std::size_t base = form_b ? 3 : 0;
    for (int k = static_cast<int>(want); k >= 0; --k) {
        const MoveRow& row = moves.rows[base + static_cast<std::size_t>(k)];
        if (row.Valid()) {
            return {&row, static_cast<MoveKind>(k), k != static_cast<int>(want)};
        }
    }
    return {};
}

// Resolve stamina before creating the hit list: an unaffordable ordinary strong swing
// uses the light row itself. A powered charged discharge retains its native attack.
inline MoveChoice AffordableMove(MoveChoice choice, const MoveRow* light,
                                 std::int32_t stamina, bool powered = false) {
    // Powered releases use the native charged attack even with less than its full cost.
    // The caller still refuses empty stamina; the game performs the actual deduction.
    const bool native_discharge = powered && choice.kind == MoveKind::Charged;
    if (!native_discharge && choice.row && choice.kind != MoveKind::Light &&
        stamina < choice.row->stamina) {
        return {light, MoveKind::Light, true};
    }
    return choice;
}

// ---- Damage -------------------------------------------------------------------------------------

struct DamageConfig {
    bool speed{true};     // melee_speed_damage
    bool cadence{true};   // ... and by the swing rate (melee_budget=0, a flick's attack)
    float tip_slow{3.5f};   // m/s blade tip: the floor's speed ...
    float tip_normal{6.0f}; // ... an ordinary swing's, the row's own damage (< 0: one ramp) ...
    float tip_fast{12.0f};  // ... and full speed (9 until 2026-11-04)
    // The factor of a gentle tap that still committed, and of a full-speed swing: -10% .. +8%, an
    // ordinary swing (tip_normal) the row's own (2026-11-04: "make it be -10% to +8%
    // (but also expand its range like the limits of arc speed)", "they should be weighted nicely,
    // like users shouldn't constantly do -8%"; -5% .. +5% on one ramp from 2026-11-01, "cap the
    // speed bonus to +5% but also do a -5% penalty if the swing is too anemic and slow"; 0.75 ..
    // 1.10 before, when every VR swing, far past tip_fast, had +10%: enemies "died too easily").
    float floor{0.90f};
    float full{1.08f};
    // The bonus also needs the arm (2026-11-04: a wrist flick could earn it, "gate the
    // bonus"): its share is the lower of the blade's (tip_normal .. tip_fast) and the swing's peak
    // hand speed's (head-relative, hand_normal .. hand_fast m/s); the penalty is the blade's alone.
    // hand_fast <= hand_normal: no gate (a two-handed swing's lever, a whip's chain).
    float hand_normal{0.0f};
    float hand_fast{0.0f};
    // The weak arm (melee_weak_arm_speed; the user, 2026-12-13: "I want to penalize flicking
    // wrist... to make the game feel more fair"): a one-handed swing whose hand peaked under
    // hand_weak m/s (a flick: the blade's tip fast, the arm barely moving) loses damage too, down
    // to `floor` at hand_weakest ("up the bottom ... to 2.2"), whatever its tip and whatever the
    // attack ("if we don't swing a lot, then we get penalized simple as that"); a light hit also
    // never staggers (WeakArm; bloodborne_melee.cpp takes its hit reaction off). 0: no weak arm.
    float hand_weak{0.0f};
    float hand_weakest{0.0f};
    float min{0.5f}; // the total factor's bounds (the cadence's floor)
    float max{1.08f};
    float max_heavy{1.08f};
};

// The game's own recovery after each move (its R1 cancel start: the Saw Cleaver's 0.57 s, its
// heavy 0.80 s, its charged 0.93 s; TAE ChrActionFlag 4).
inline float RecoverSeconds(MoveKind k) {
    switch (k) {
    case MoveKind::Light:
        return 0.57f;
    case MoveKind::Heavy:
        return 0.80f;
    case MoveKind::Charged:
        return 0.93f;
    }
    return 0.57f;
}

// The speed scale per kind of swing (bloodborne_melee.cpp MeleeDamage):
//  - a one-handed blade: -10% at OneHandTipSlow or less, the row's own at OneHandTipNormal, +8%
//    from OneHandTipFast. The 2026-11-01 headset log had committed hits with the 80 cm tip at
//    18-47 m/s and the slowest swing that opened at 12.7: an ordinary hit never loses damage, only
//    a swing that barely counted does (the user: one "too anemic and slow"), and the bonus grows
//    across the real swings (0 at 18, about +2% at 25, +4.5% at 30, +7% at 35);
//  - a two-handed grip's swing: the defaults, -10% at 3.5 m/s, its own at 6, +8% from 12;
//  - a whip's chain (its blade-equivalent tip, whip_spin.h): its factor as before 2026-11-01,
//    0.75 .. 1.10 on one ramp over 3.5 .. 9 m/s (the user: the Beast Cutter not changed yet).
constexpr float OneHandTipSlow = 10.0f;
constexpr float OneHandTipNormal = 18.0f;
constexpr float OneHandTipFast = 40.0f;
// ... and its arm: a swing opens at 2 m/s of the hand (TrackerConfig::onset_hand), slow real
// forehands peak about 2.6-3, solid strikes 4-8: no bonus at 3 m/s or less, all of it from 7.
constexpr float OneHandArmNormal = 3.0f;
constexpr float OneHandArmFast = 7.0f;
// ... and a weak arm (DamageConfig::hand_weak): under melee_weak_arm_speed (3.0 m/s, where the
// bonus starts) the damage eases down to the 0.90 floor, all of it at 2.2 m/s and below (a swing
// opens at 2). The user's 38 hits of the 2026-12-01 headset session peaked at 3.5 m/s or more.
constexpr float OneHandArmWeak = 3.0f;
constexpr float OneHandArmWeakest = 2.2f;
inline DamageConfig SwingDamageConfig(bool whip, bool two_hand, float weak_arm = 0.0f) {
    DamageConfig c{};
    if (whip) {
        c.tip_normal = -1.0f;
        c.tip_fast = 9.0f;
        c.floor = 0.75f;
        c.full = 1.10f;
        c.max = 1.10f;
        c.max_heavy = 1.15f;
    } else if (!two_hand) {
        c.tip_slow = OneHandTipSlow;
        c.tip_normal = OneHandTipNormal;
        c.tip_fast = OneHandTipFast;
        c.hand_normal = OneHandArmNormal;
        c.hand_fast = OneHandArmFast;
        if (weak_arm > 0.0f) {
            c.hand_weak = weak_arm;
            c.hand_weakest = std::min(OneHandArmWeakest, weak_arm);
        }
    }
    return c;
}

// A weak arm's hit (DamageConfig::hand_weak): the hand's peak known (> 0: a swing opens at 2 m/s,
// so 0 or less is unknown) and under the line.
inline bool WeakArm(float hand_peak, const DamageConfig& c) {
    return c.hand_weak > 0.0f && hand_peak > 0.0f && hand_peak < c.hand_weak;
}

// ... its damage: the floor at hand_weakest and below, easing to none at hand_weak.
inline float WeakArmFactor(float hand_peak, const DamageConfig& c) {
    if (!WeakArm(hand_peak, c)) {
        return 1.0f;
    }
    if (!(c.hand_weak > c.hand_weakest)) {
        return c.floor;
    }
    return c.floor + (1.0f - c.floor) * Smoothstep(c.hand_weakest, c.hand_weak, hand_peak);
}

// A streak advances once per damaging swing, across all its capsules and victims.
// Keep the original whole-point count for ordinary weapons and native knockback.
// Large forms also remember how much of the previous swings' momentum penalty remains.
struct LargeHitScale {
    float damage{1.f};
    float poise{1.f};
};

inline LargeHitScale LargeHitAt(float points) {
    static constexpr LargeHitScale hits[] = {{1.f, 1.f}, {.95f, .85f}, {.78f, .60f},
                                      {.65f, .40f}, {.55f, .25f}};
    if (!(points > 1.f)) return hits[0];
    if (points >= 5.f) return hits[4];
    const int whole = static_cast<int>(points);
    const float part = points - whole;
    const auto& a = hits[whole - 1];
    const auto& b = hits[whole];
    return {a.damage + part * (b.damage - a.damage), a.poise + part * (b.poise - a.poise)};
}

struct WeakSwingChain {
    static constexpr std::uint64_t ResetNs = 1'100'000'000;
    static constexpr std::uint8_t MaxPoints = 9;
    std::uint64_t last_ns{};
    std::uint8_t count{};
    float rapid_points{};

    // A weak arm costs two points. Extra enemies and capsules of the same
    // swing never advance the count or refresh the clock.
    void Record(std::uint8_t& position, bool weak, float damage, std::uint64_t now) {
        if (position || !(damage > 0.0f) || !std::isfinite(damage)) return;
        if (now < last_ns || now - last_ns >= ResetNs) count = 0;
        last_ns = now;
        count = static_cast<std::uint8_t>(std::min<int>(count + (weak ? 2 : 1), MaxPoints));
        position = count;
    }
};

// Original knockback curve for all weapons, also the damage curve for small forms.
inline float StreakStrongScale(std::uint8_t position, bool large) {
    if (large) {
        return position <= 2 ? 1.0f : position == 3 ? 0.85f : position == 4 ? 0.72f : 0.62f;
    }
    return position <= 3 ? 1.0f : position == 4 ? 0.88f : 0.80f;
}
// A weak hit's on top of its weak-arm scale (WeakArmFactor, 0.90 at the slow end): 0.80, 0.69 and
// 0.58 from the 3rd point (a weak hit counts two, so a second flick in a row is already at 0.69),
// easing back towards whole as the arm speeds up; never above a proper hit's at that position.
inline float StreakScale(std::uint8_t position, bool weak, bool large, float hand_peak,
                         const DamageConfig& c) {
    const float strong = StreakStrongScale(position, large);
    if (!weak || !WeakArm(hand_peak, c)) return strong;
    const float softness = c.hand_weak > c.hand_weakest
                               ? 1.0f - Smoothstep(c.hand_weakest, c.hand_weak, hand_peak)
                               : 1.0f;
    const float table = position <= 2 ? 1.0f : position == 3 ? 0.80f : position == 4 ? 0.69f : 0.58f;
    return std::min(strong, 1.0f - softness * (1.0f - table));
}

// The streak's hit reaction (the record's dmgLevel: 1 a small flinch, 2 medium, 3 a large stagger,
// 8 the smallest flinch, 4 and up (not 8) a throw; 0 none stays none): one step lighter from the
// 4th point (a large weapon: the 3rd), two from the 5th, down throw -> 3 -> 2 -> 1 -> 8.
constexpr std::int32_t LighterReaction(std::int32_t level) {
    if (level >= 4 && level != 8) return 3;
    return level == 3 ? 2 : level == 2 ? 1 : level == 1 ? 8 : level;
}
constexpr int StreakReactionSteps(std::uint8_t position, bool large) {
    return position >= 5 ? 2 : position >= (large ? 3 : 4) ? 1 : 0;
}
constexpr std::int32_t StreakReaction(std::int32_t level, std::uint8_t position, bool large) {
    for (int i = StreakReactionSteps(position, large); i > 0; --i) level = LighterReaction(level);
    return level;
}

constexpr bool FullyChargedHit(MoveKind kind, bool transform, bool judged_light) {
    return kind == MoveKind::Charged && !transform && !judged_light;
}

enum class StreakSize : std::uint8_t { Small, Medium, Large };

// Both hands use this for split blades. The first three proper hits retain full poise damage.
constexpr float SmallStreakPoise(std::uint8_t position) {
    return position <= 3 ? 1.f : position == 4 ? .85f : position == 5 ? .70f : .60f;
}
struct StreakEffect {
    float damage{1.f};
    float poise{1.f};
    float knockback{1.f};
    std::uint8_t reaction_position{};
};

struct SwingStreak {
    std::uint8_t position{};
    std::uint8_t reaction_position{};
    LargeHitScale large{};

    void Record(WeakSwingChain& chain, bool weak, float damage, std::uint64_t now,
                float large_recovery_s) {
        if (position) return;
        const auto previous = chain.last_ns;
        chain.Record(position, weak, damage, now);
        if (!position) return;
        if (!(large_recovery_s > 0.f)) {
            chain.rapid_points = 0.f;
            return;
        }

        // Keep the full penalty through 75% of this form's light recovery.
        // At 115% the history clears, so a quick follow-up starts at hit two.
        float carried = 0.f;
        if (chain.rapid_points > 0.f && now >= previous && std::isfinite(large_recovery_s)) {
            const float seconds = static_cast<float>(now - previous) * 1.e-9f;
            const float rest =
                Smoothstep(.75f * large_recovery_s, 1.15f * large_recovery_s, seconds);
            carried = chain.rapid_points * (1.f - rest);
        }
        chain.rapid_points = std::min(5.f, carried + (weak ? 2.f : 1.f));
        // A first weak swing already has its arm penalty. Its extra point
        // counts against repeats, never against a lone hit after resting.
        const float points = 1.f + carried + (weak ? std::min(carried, 1.f) : 0.f);
        large = LargeHitAt(points);
        reaction_position = static_cast<std::uint8_t>(points + .5f);
    }

    // Keep native knockback on the original curve. A weak flick can reduce
    // the result further, but never multiply two streak penalties together.
    StreakEffect Effect(StreakSize size, bool charged, bool weak, float hand_peak,
                        const DamageConfig& cfg) const {
        if (!position || (size == StreakSize::Large && charged)) return {};
        const float original = StreakScale(position, weak, size == StreakSize::Large, hand_peak, cfg);
        if (size == StreakSize::Large)
            return {large.damage, large.poise, original, reaction_position};
        if (size == StreakSize::Small)
            return {original, std::min(original, SmallStreakPoise(position)), original, position};

        // Medium forms reach their floor on the sixth point.
        static constexpr float damage[] = {1.f, 1.f, 1.f, .95f, .85f, .78f, .75f};
        static constexpr float poise[] = {1.f, 1.f, 1.f, .85f, .70f, .55f, .45f};
        const auto i = std::min<int>(position, 6);
        return {std::min(original, damage[i]), std::min(original, poise[i]), original, position};
    }
};

// The penalty eases in below an ordinary swing, the bonus above it (its share the lower of the
// blade's and the arm's, `hand_peak` < 0: unknown, the blade's); one ramp without an ordinary swing.
// A weak arm (WeakArmFactor) has the lower of that and its own penalty.
inline float SpeedFactor(float tip_speed, const DamageConfig& c, float hand_peak = -1.0f) {
    if (!(c.tip_normal > c.tip_slow && c.tip_normal < c.tip_fast)) {
        return c.floor + (c.full - c.floor) * Smoothstep(c.tip_slow, c.tip_fast, tip_speed);
    }
    float f = 1.0f;
    if (tip_speed <= c.tip_normal) {
        f = c.floor + (1.0f - c.floor) * Smoothstep(c.tip_slow, c.tip_normal, tip_speed);
    } else {
        float share = Smoothstep(c.tip_normal, c.tip_fast, tip_speed);
        if (c.hand_fast > c.hand_normal && hand_peak >= 0.0f) {
            share = std::min(share, Smoothstep(c.hand_normal, c.hand_fast, hand_peak));
        }
        f = 1.0f + (c.full - 1.0f) * share;
    }
    return WeakArm(hand_peak, c) ? std::min(f, WeakArmFactor(hand_peak, c)) : f;
}

// `since_s`: from the previous window that counted (it committed or hit) to this one's opening.
// Proportional, so hits per second x damage per hit never beats the game's own rate (the swing
// gate allows a swing every 0.35 s at most: x0.61 for a light's 0.57 s; the 0.5 floor only bounds
// the heavier rows).
inline float CadenceFactor(float since_s, float recover_s) {
    if (recover_s <= 0.0f) {
        return 1.0f;
    }
    return std::clamp(since_s / recover_s, 0.5f, 1.0f);
}

inline float DamageFactor(float tip_speed, float since_s, MoveKind kind, const DamageConfig& c,
                         float hand_peak = -1.0f) {
    if (!c.speed) {
        return 1.0f;
    }
    const float f = SpeedFactor(tip_speed, c, hand_peak) *
                    (c.cadence ? CadenceFactor(since_s, RecoverSeconds(kind)) : 1.0f);
    return std::clamp(f, c.min, kind == MoveKind::Light ? c.max : c.max_heavy);
}

// ---- The hit capsule's radius -------------------------------------------------------------------
//
// The game's capsule radii are fat for its canned swings (0.3-0.5 m round a 2-3 cm sword blade):
// in VR they hit far from the blade you see. melee_radius_scale (0.7) trims every row; never below
// the row's own radius up to `floor` (0.2 m: a thin capsule stays the game's, the Kirkhammer's
// hammer 0.20 m rather than 0.14). With melee_radius_fit the radius also never exceeds the blade's
// own reach off the capsule's axis (MoveRow::blade, from the weapon model) + melee_radius_margin_cm,
// at least `min` (a thin sword 0.12 m instead of 0.28; the Saw Cleaver's wide blade keeps 0.28).
// The fit holds only for a capsule row while the part in the hand has the model's shape: its
// dmy1 -> dmy2 span within `span_tol` of MoveRow::span (the Saw Cleaver's form B unfolds its blade:
// no fit there). A sphere row has no span to check it by (the Hunter Axe's head is a sphere on a
// haft its form A shortens): never fitted.

struct RadiusConfig {
    float scale{0.7f};      // melee_radius_scale
    bool fit{true};         // melee_radius_fit
    float margin{0.10f};    // melee_radius_margin_cm / 100
    float min{0.12f};       // the fit never below
    float floor{0.20f};     // the scale never below min(the row's radius, this)
    float span_tol{0.03f};  // m: the live span must match the model's this well
};

// `span_now`: the live dmy1 -> dmy2 distance (< 0: unknown, no fit).
inline float SwingRadius(float row_radius, float blade, float span, float span_now,
                         const RadiusConfig& c) {
    if (!(row_radius > 0.0f)) {
        return row_radius;
    }
    float r = row_radius * std::clamp(c.scale, 0.0f, 1.0f);
    r = std::max(r, std::min(row_radius, c.floor));
    if (c.fit && blade > 0.0f && span > 0.0f && span_now >= 0.0f &&
        std::abs(span_now - span) <= c.span_tol) {
        r = std::min(r, std::max(blade + c.margin, c.min));
    }
    return std::min(r, row_radius);
}

// ---- The combo budget (melee_budget) ------------------------------------------------------------
//
// The swing rate, so flicking the wrist never kills everything: each weapon has `charges` (2) quick
// charges. A light swing uses one, a heavy two, a charged one all of them; a swing with too few
// left does not register (no attack: the game plays its whoosh and trail only, the presenter a dull
// "empty" buzz), and every swing that registers does the row's full damage (the tip-speed factor
// only). The charges a swing used come back together, after that move's own recovery in the game
// (WeaponPace: its TAE's R1 cancel, the Saw Cleaver's light 0.567 s, heavy 0.867, charged 0.933)
// x melee_budget_scale + melee_budget_offset_ms (-80 ms: 0.487 s), counted from the swing or from
// the previous block's return, whichever is later. So swings at the game's own pace always
// register, two quick ones in a row do too, and flailing gets the game's own rate (plus the banked
// charge); a light then a heavy waits for the light's charge, as the game's R1 -> R2. A charged
// attack's come back a little sooner (BudgetConfig::charged_scale, x0.85). A wound-up
// stroke (not trigger-armed) with one charge left is a light swing. Swings that never committed
// (and hit nothing), the game refused, or that became a flick's transform attack before their own
// attack hit anything give theirs back. Transforms (a squeeze, a flick and its transform attack)
// never use or need charges. melee_budget=0: the old rules (TrackerConfig::min_interval between
// swings, the cadence damage factor).

inline constexpr int BudgetMaxCharges = 8;

// Quick weapons (2026-10-15, the tester: their real combos are three quick hits): a weapon whose
// light swing recovers within `quick_s` in its form in the game's own TAE (TrackerInput::
// light_pace: the Saw Cleaver's 0.567 s, the Blade of Mercy's, the Beast Claw's, the
// Reiterpallasch's, the Rakuyo's twin blades' 0.633...; never a form without a pace of its own,
// nor a whip form) has `quick_charges` (3). The third swing in a row (two charges already out)
// comes a moment later and slower back: it waits `quick_gap_s` after the swing before it, and its
// block takes `quick_last_scale` x its refill.
struct BudgetConfig {
    bool enabled{true};      // melee_budget
    int charges{2};          // melee_budget_charges (1 .. BudgetMaxCharges)
    float scale{1.0f};       // melee_budget_scale: x the game's recovery
    float offset_s{-0.080f}; // melee_budget_offset_ms: + this (s)
    // ... + this too (s): the weapon's own extra wait (BudgetExtraMs: melee_budget_extra_ms, a
    // large weapon's melee_budget_extra_large_ms; the presenter sets it per weapon and form).
    float extra_s{0.0f};
    float min_s{0.05f};      // a block never comes back sooner
    // The charges a heavy swing uses (BudgetCost). The whip forms: 1 (2026-10-17, the tester: a
    // lash is nearly always heavy, and at 2 every lash emptied the budget for its whole refill,
    // so the next one's chain passed through enemies unregistered).
    int heavy_cost{2};
    int quick_charges{2};    // melee_budget_quick_charges (the settings' 3; <= charges: off)
    float quick_s{0.64f};    // melee_budget_quick_s: a light recovery this short is quick
    float quick_gap_s{0.10f};       // the third charge waits this long after the swing before
    float quick_last_scale{1.25f};  // ... and comes back this much slower
    // melee_budget_miss_refund: a swing that hit nothing gives its charges back as it ends
    // (2026-11-11, the user: a miss, then a retry that did not register, gave pause). The game's
    // stamina and the trigger's charge stay spent; misses do no damage, so the pace of hits is
    // the same. A hit reported up to MissLateHitS after it ended uses them again. Off in the
    // struct (a miss uses them like a hit, as before); the setting's default is on.
    bool miss_refund{false};
    // A charged attack's charges come back this much sooner (x its refill; a light's and a
    // heavy's keep theirs): after a charged hit a quick follow-up passed through for the whole
    // charged recovery (2026-11-13, the user: "shorten it a tiny bit ... not by too much"). The
    // Saw Cleaver's 0.853 s -> 0.725 s, the Boom Hammer's 1.587 -> 1.349.
    float charged_scale{0.85f};
    // A chain of swings (ComboBudget::SetChain; the user, 2026-12-13: "exponentially extends it
    // if the hunter keeps attacking in between or right once it ends", "+15% and 1s reset"): each
    // swing of a chain has its charges come back chain_pct % slower than the one before it,
    // compounding (x1, x1.12, x1.25, x1.40 ... at most BudgetChainMaxScale; 12% since the same
    // day, the settings' default). After chain_rest_s since the last counted swing, the
    // next swing starts at x1. Refunded swings are removed from the chain. 0: off.
    float chain_pct{0.0f};
    float chain_rest_s{1.0f};
    // ... its first this many swings at x1 (the user, 2026-12-13: "make the chain start after the
    // 3rd swing"): x1, x1, x1, x1.12, x1.25 ...
    int chain_free{0};
};

// A chain's refills never grow past this many times their own (x1.12 to the 10th: 3.11).
inline constexpr float BudgetChainMaxScale = 3.0f;

// A swing's enemy hit can be reported after its window closed: the game keeps a window closed up
// to 150 ms before it opens (bloodborne_melee.cpp StaleCloseNs) and takes its hits 120 ms past its
// end (HitGraceNs), then the report's own frame or two.
inline constexpr float MissLateHitS = 0.40f;
// How many windows given back as misses wait for a late hit at once (TrackerInput::recent_hits).
inline constexpr int MissPending = 4;

// The charges of a weapon whose light swing recovers in `light_recover_s` in the game (its form's
// own pace; 0: none, not quick).
inline int BudgetCapacity(const BudgetConfig& c, float light_recover_s) {
    const bool quick = c.quick_charges > c.charges && light_recover_s > 0.0f &&
                       light_recover_s <= c.quick_s;
    return std::clamp(quick ? c.quick_charges : c.charges, 1, BudgetMaxCharges);
}

// The charges a move uses: light 1, heavy `heavy_cost` (2; the whip forms 1), charged all.
inline int BudgetCost(MoveKind k, int charges, int heavy_cost = 2) {
    charges = std::clamp(charges, 1, BudgetMaxCharges);
    switch (k) {
    case MoveKind::Light:
        return 1;
    case MoveKind::Heavy:
        return std::clamp(heavy_cost, 1, charges);
    case MoveKind::Charged:
        return charges;
    }
    return 1;
}

// The game's recovery of `kind` for the weapon in its form (s): its WeaponPace, else the generic
// RecoverSeconds.
inline float PaceRecover(const WeaponPace* pace, bool form_b, MoveKind kind) {
    if (pace != nullptr) {
        const float r = pace->recover[(form_b ? 3u : 0u) + static_cast<std::size_t>(kind)];
        if (r > 0.0f) {
            return r;
        }
    }
    return RecoverSeconds(kind);
}

// How long a move's charges take to come back (s).
inline float BudgetRefill(float recover_s, const BudgetConfig& c) {
    return std::max(recover_s * c.scale + c.offset_s + c.extra_s, c.min_s);
}

class ComboBudget {
public:
    int Capacity() const {
        return cap;
    }
    // A new charge count empties the queue (all charges free; a transform between a quick form
    // and a slower one too: fine, the tester 2026-10-15).
    void SetCapacity(int n) {
        n = std::clamp(n, 1, BudgetMaxCharges);
        if (n != cap) {
            cap = n;
            Clear();
        }
    }
    void Clear() {
        count = 0;
        prior_used = -1e9;
        prior_ready = 0.0;
        prior_step = 0;
    }
    // The chain (BudgetConfig::chain_pct / chain_rest_s / chain_free): from the next Spend on.
    void SetChain(float pct, float rest_s, int free = 0) {
        chain_pct = std::max(pct, 0.0f);
        chain_rest_s = std::max(rest_s, 0.0f);
        chain_free = std::clamp(free, 0, 32);
    }
    // The refill scale of the last Spend, and which swing of its chain it was (0: the first).
    float LastScale() const {
        return count ? blocks[count - 1].scale : 1.0f;
    }
    int LastStep() const {
        return count ? blocks[count - 1].step : 0;
    }
    // The charges free at `now` (s, the caller's clock).
    int Available(double now) const {
        int used = 0;
        for (int i = count - 1; i >= 0 && blocks[i].ready > now; --i) {
            used += blocks[i].charges;
        }
        return std::max(cap - used, 0);
    }
    // Seconds since the last counted swing (large when there is no history).
    double SinceLastUse(double now) const {
        return count > 0 ? now - blocks[count - 1].used : 1e9;
    }
    // Seconds until the next block comes back (0: all free).
    float NextIn(double now) const {
        for (int i = 0; i < count; ++i) {
            if (blocks[i].ready > now) {
                return static_cast<float>(blocks[i].ready - now);
            }
        }
        return 0.0f;
    }
    // The charges window `serial` holds now (0: none, or back already).
    int Held(std::uint32_t serial, double now) const {
        for (int i = 0; i < count; ++i) {
            if (blocks[i].serial == serial && blocks[i].ready > now) {
                return blocks[i].charges;
            }
        }
        return 0;
    }
    // Window `serial` uses `charges`; they come back `refill_s` after now or after the previous
    // block, whichever is later. A late hit restores its original place in the chain even
    // if a newer swing has already spent the refunded charge.
    bool Spend(std::uint32_t serial, int charges, float refill_s, double now) {
        return Available(now) >= charges && Record(serial, charges, refill_s, now, now);
    }
    bool Restore(std::uint32_t serial, int charges, float refill_s, double used, double now) {
        return Record(serial, charges, refill_s, used, now);
    }

    // Window `serial`'s charges come back now, as if it never used them: the blocks after it move
    // up (the time a returning block had already waited goes to the next one). False when it held
    // none.
    bool Refund(std::uint32_t serial, double now, double* original_use = nullptr) {
        for (int i = 0; i < count; ++i) {
            if (blocks[i].serial != serial) {
                continue;
            }
            if (original_use) {
                *original_use = blocks[i].used;
            }
            const bool held = blocks[i].ready > now;
            for (int j = i; j + 1 < count; ++j) {
                blocks[j] = blocks[j + 1];
            }
            --count;
            Rechain(i);
            return held; // An expired reservation can affect the chain, but returns no charge.
        }
        return false;
    }
    // Window `serial` uses `charges` with `refill_s` instead, from when it was used (a heavy the
    // classifier judged light). False when it held none.
    bool Rebill(std::uint32_t serial, int charges, float refill_s, double now) {
        for (int i = 0; i < count; ++i) {
            if (blocks[i].serial != serial || blocks[i].ready <= now) {
                continue;
            }
            blocks[i].charges = std::max(charges, 1);
            blocks[i].refill = std::max(refill_s, 0.0f);
            Rechain(i);
            return true;
        }
        return false;
    }

private:
    bool Record(std::uint32_t serial, int charges, float refill_s, double used, double now) {
        if (charges <= 0 || used < prior_used) {
            return false;
        }
        // Keep recent returned charges available for a late abort or off-hand refund.
        // Only fold a settled entry into the history when its slot is needed.
        if (count == static_cast<int>(blocks.size())) {
            if (blocks[0].ready > now || used < blocks[0].used) {
                return false;
            }
            prior_step = blocks[0].step;
            prior_used = blocks[0].used;
            prior_ready = blocks[0].ready;
            std::move(blocks.begin() + 1, blocks.end(), blocks.begin());
            --count;
        }
        int index = count;
        while (index > 0 && blocks[index - 1].used > used) {
            blocks[index] = blocks[index - 1];
            --index;
        }
        Block& b = blocks[index];
        b.serial = serial;
        b.charges = charges;
        b.refill = std::max(refill_s, 0.0f);
        b.used = used;
        ++count;
        Rechain(index);
        return true;
    }

    struct Block {
        std::uint32_t serial{0};
        int charges{0};
        float refill{0.0f}; // base duration before the chain multiplier
        float scale{1.0f}; // multiplier applied to the base refill duration
        double used{0.0};  // when the swing used them
        int step{0};       // zero-based position among counted swings
        double ready{0.0}; // ... and are back
    };
    // Reprice only the affected tail. Rest is measured between swing times. Actual
    // charge recovery still queues behind the preceding swing's outstanding debt.
    void Rechain(int from) {
        for (int i = from; i < count; ++i) {
            Block& b = blocks[i];
            const double last_use = i ? blocks[i - 1].used : prior_used;
            const int last_step = i ? blocks[i - 1].step : prior_step;
            b.step = b.used - last_use >= chain_rest_s ? 0 : std::min(last_step + 1, 64);
            const int exponent = b.step - std::max(chain_free - 1, 0);
            b.scale = chain_pct > 0 && exponent > 0
                          ? std::min(static_cast<float>(std::pow(1.0 + chain_pct * .01, exponent)),
                                     BudgetChainMaxScale)
                          : 1.0f;
            const double previous_ready = i ? blocks[i - 1].ready : prior_ready;
            b.ready = std::max(b.used, previous_ready) + b.refill * b.scale;
        }
    }
    // A full pool can still owe both hands' recently reported hits.
    std::array<Block, BudgetMaxCharges + 2 * MissPending> blocks{};
    int count{0};
    int cap{2};
    double prior_used{-1e9};
    double prior_ready{};
    int prior_step{};
    float chain_pct{0.0f};
    float chain_rest_s{1.0f};
    int chain_free{0};
};

// ---- The presenter's window ---------------------------------------------------------------------

// The right hand's wound-up heavies at most one in this many seconds (TrackerConfig::
// heavy_cooldown_s; the user, 2026-11-01: wide, large swings may be heavies, "but in that case
// that needs to have a cooldown so not all of them count"). The whip forms keep theirs. 3 s since
// 2026-12-03 (4 before; the user, with the heavy's speed check doing the rest: "shorten it to 3s":
// in a 2 minute session it had turned 20 of 59 wound-up swings into lights).
constexpr float HeavyCooldownS = 3.0f;

struct TrackerConfig {
    bool onset{true};            // melee_open=onset (else the window opens at the commit)
    float onset_rate{3.0f};      // rad/s: the blade turning this fast (the stroke's start) ...
    float onset_hand{2.0f};      // m/s: ... with the hand this fast (head-relative)
    float confirm_s{0.15f};      // an onset window must commit within this
    float commit_tip{0.0f};      // m/s: a window whose far end got this fast commits when it
                                 //   would be aborted (the whip forms: the chain flung out is the
                                 //   swing; the gate still vetoes raises and wind-ups; 0 = off)
    // s: a wound-up stroke opened within this of the last committed one, when that one was a
    // heavy, is a light swing (the Beast Cutter's whip, 0.8; 0 = off). In a flurry the backswing
    // is the last lash coming back, not a wind-up: with a heavy costing one charge
    // (BudgetConfig::heavy_cost) every such lash was a 50-stamina heavy, two of them a whole bar
    // (2026-10-18). The one after a flurry's light may be heavy again (feedback: heavy,
    // light, heavy...). Trigger-armed swings are never changed.
    float flurry_s{0.0f};
    // A wound-up stroke is a heavy at most this often (s since the last such heavy committed;
    // 0: always). The trigger's charge is never held back.
    float heavy_cooldown_s{0.0f};
    float keep_rate{1.5f};       // open while the blade turns faster than max(keep_rate,
    float keep_frac{0.30f};      //   keep_frac x the stroke's peak) ...
    float keep_hand{1.4f};       // ... or the hand moves this fast
    float end_hold{0.03f};       // both slower this long: closed
    float max_open{0.6f};        // s
    bool contact_hold{false};   // Cane/Cutter whip: a committed moving chain keeps its attack
    float contact_follow_s{0.25f}; // protect the same multi-enemy sweep after its first hit
    // A carried window's later lashes (Window::lashes; each pays its stamina, bloodborne_melee.cpp
    // PayCarriedLashes): a revolution, a crack or a new stroke it takes in, at most one this
    // often (s). One motion can be both a revolution and a stroke; a spin's revolutions come some
    // 0.5 s apart (2026-11-20).
    float carried_lash_gap_s{0.3f};
    float min_interval{0.35f};   // between windows that counted (melee_budget=0 only)
    float merge_s{0.5f};         // a commit this soon after a window that hit stays that window
    // Holding the right trigger this long arms the heavy and gives its ready tick.
    float charge_heavy_s{0.22f};
    float charge_full_s{MeleeSettings::DefaultChargeS};
    float charge_keep_s{0.9f};   // armed this long after it is let go (a fresh squeeze restarts)
    BudgetConfig budget{};       // the swing rate (melee_budget; replaces min_interval)
    float hold_s{0.15f};         // melee_left's counter-motion window (TrackerInput::hold_ago)
};

// A wound-up swing that lands before the classifier's verdict (it comes with the stroke's end, up
// to 0.3 s after the commit; a close enemy is hit in the first milliseconds): a heavy only once
// the weapon hand has reached its weapon's own heavy speed (`heavy_speed`, m/s; 0: no rule), else
// a light (the user, 2026-12-01: "a heavy should be hard to happen (unless we actually hold the
// trigger then it's easy), it should feel exhilarating and with force"). A trigger-armed heavy
// or charged swing has its verdict from its opening (`verdict_known`), so the trigger's is never
// asked. `force_peak`: the hand's peak in its stroke so far (m/s, from the head;
// Window::force_peak). Each hit asks for itself: nothing is kept from one hit to the next, and the
// classifier's verdict, once it is there, is the swing's own.
// Loosened a bit (the user, 2026-12-01 night: "losen a bit the early check. Eg if trigger
// (250ms) + early maybe always heavy. And for no trigger then just relax it a tiny bit"): a swing
// armed by the trigger is not asked for a hit in its first ArmedEarlyS (an enemy at arm's length
// is touched before the hand is up to speed; `since_open_s`, from its attack's opening), and
// without the trigger the hit asks EarlyHitShare of the weapon's speed.
inline constexpr float EarlyHitShare = 0.95f;
inline constexpr float ArmedEarlyS = 0.15f;
inline constexpr float ArmedVerdictWaitS = 0.1f; // (WindowTracker: its light verdict after a close)
constexpr bool HitIsLight(MoveKind kind, bool verdict_known, float force_peak, float heavy_speed,
                          bool armed = false, float since_open_s = 0.0f) {
    if (kind != MoveKind::Heavy || verdict_known || !(heavy_speed > 0.0f)) {
        return false;
    }
    return armed ? since_open_s > ArmedEarlyS && !(force_peak >= heavy_speed)
                 : !(force_peak >= heavy_speed * EarlyHitShare);
}

// The game's attack is over: a heavy's stamina goes back down to a light's when no hit of it was
// paid as a heavy's and it was judged light or did hit (every hit landed without the force). A
// heavy that hit nothing and was not judged light keeps its cost: a missed heavy is a heavy.
constexpr bool HeavyCostBack(MoveKind kind, bool heavy_hit, bool verdict_light, int hits) {
    return kind == MoveKind::Heavy && !heavy_hit && (verdict_light || hits > 0);
}

struct TrackerInput {
    float dt{0.0f};
    bool swings{false}; // swings may attack now (SwingGate, talk guard, ...)
    // The classifier this frame (core/vr/swing_detector.h).
    bool stroke_live{false};
    unsigned stroke{0};
    bool cocked{false};
    // m/s: the hand speed the weapon's heavy takes (0: none, as it was; core/vr/windup_weapon.h).
    float heavy_speed{0.0f};
    // ... and the classifier's stroke in progress (`stroke`): its hand's peak so far (it began
    // before a window that opens at the commit; Classifier::CurrentHandPeak) and whether the
    // hand's tracking was lost in it (the benefit of the doubt, as the classifier's own).
    float stroke_hand_peak{0.0f};
    bool stroke_hand_lost{false};
    bool result_hand_lost{false}; // classifier result for kind_stroke, possibly an earlier stroke
    bool hand_tracked{true};
    float fired_hand_peak{0.0f}; // ... and the committed stroke's own peak (with `fired`)
    // m/s: the hand speed a swing armed by the trigger as a heavy still takes (0: none, as it
    // was; core/vr/windup_weapon.h TriggerHeavySpeed).
    float armed_speed{0.0f};
    bool recovery{false};    // the stroke brings the weapon back (Classifier::Recovery)
    float blade_rate{0.0f};  // rad/s
    float stroke_peak{0.0f}; // rad/s
    bool fired{false};       // the commit gate passed (for fired_stroke)
    unsigned fired_stroke{0};
    Kind kind{Kind::None};   // a decision: Light / Heavy ...
    unsigned kind_stroke{0}; // ... for this stroke (Output::stats.id)
    Kind gate{Kind::None};   // Ignored / Rejected
    // The weapon hand (head-relative) and the horizontal view.
    float hand_speed{0.0f};
    V3 hand_v{};
    V3 fwd_flat{0.0f, 0.0f, -1.0f};
    float tip_speed{0.0f}; // m/s, the blade's far end
    float stroke_arc{0.0f}; // rad: the classifier's stroke, swept so far (CurrentArcDeg)
    bool chain_motion{false}; // fresh, extended, fast chain; false during recall
    bool trigger{false};   // the right trigger held
    // The game: the newest window serial that hit an enemy (Hit events).
    std::uint32_t hit_serial{0};
    // ... and the newest whose hit the game paid as a heavy's (MeleeEvent::heavy).
    std::uint32_t heavy_hit_serial{0};
    // ... and the last few Hit events' serials, any order (0: none): a hit of a window given back
    // as a miss, reported after a newer window's (the newest alone hid it).
    std::array<std::uint32_t, MissPending> recent_hits{};
    // ... and the newest whose contact-held attack it ended (Ended events: a dodge, a kept hit).
    std::uint32_t ended_serial{0};
    // The weapon in hand (its current form): the game's recovery of its light, heavy and charged
    // move (s; PaceRecover), the pace of the combo budget.
    std::array<float, 3> recover{RecoverSeconds(MoveKind::Light), RecoverSeconds(MoveKind::Heavy),
                                 RecoverSeconds(MoveKind::Charged)};
    // ... and its light's recovery in the game's own TAE (WeaponPace; 0: no pace of its own in
    // this form, or a whip form): what makes it a quick weapon (BudgetCapacity).
    float light_pace{0.0f};
    // ... and the heaviest move it has in that form (ChooseMove's fallback: a heavy swing of a
    // weapon without a heavy row opens its light row, and costs a light's charge).
    MoveKind top{MoveKind::Charged};
    bool rear_strike{false}; // joined Rakuyo only
    bool scrape_ready{false};
    // melee_left: an off-hand stroke that holds a charge started this long ago (s; < 0: none).
    // Within TrackerConfig::hold_s of a swing's own start (either first) it may be that swing's
    // counter-motion: a wound-up swing one short waits (unpaid) for its commit or that charge back
    // (PayLate) before it settles for a light. Measured against each window's own start (a swing
    // replacing an open window is held by its own).
    float hold_ago{-1.0f};
};

enum class Charge : std::uint8_t { None, Heavy, Full };

// m/s, head-relative: the weapon hand's peak in a window a lean's own motion opened stays under this
// (2026-12-20/21, two headset sessions: 2.0 - 3.6 in the seven a lean carried; three real strikes in
// four peak over 5.4).
inline constexpr float CarriedHandMax = 4.0f;

struct Window {
    std::uint32_t serial{0};
    MoveKind kind{MoveKind::Light};
    bool open{false};
    bool committed{false}; // through the swing gate (an onset window until then)
    // Committed by its blade's contact alone, the swing gate not having called it a swing (yet). A
    // quick lean carries the weapon along and opens such a window (2026-12-21: about one quick
    // dodge in three). Touch alone doesn't block starting a lean (BlocksLean).
    // Confirmed damage can still shorten an active lean via the melee event.
    bool touched{false};
    bool aborted{false};   // closed without committing: no stamina for it unless it hit
    bool interrupted{false}; // a context reset or swings disabled, even if already committed
    bool cocked{false};    // the stroke started wound up
    // The classifier's light / heavy for a heavy window opened on a wound-up stroke (a lighter
    // verdict: its hits from then on are lights, and the game's update gives the stamina
    // difference back when no hit of it was a heavy's; before it, HitIsLight).
    bool verdict_known{false};
    MoveKind verdict{MoveKind::Light};
    unsigned stroke{0};
    float open_t{0.0f}; // tracker clock (s)
    float close_t{0.0f};
    float tip_speed{0.0f};      // now
    float tip_peak{0.0f};       // the window's peak so far
    float hand_peak{0.0f};      // m/s: the weapon hand's peak (head-relative) so far
    bool hand_tracking_lost{false}; // incomplete evidence for the weak-arm penalty
    bool independent_hand{false}; // the hand alone reached OwnSpeed, or its tracking was lost
    bool head_led{false};         // head supplied most of the opposing motion during this stroke
    bool balancing{false};        // a light stroke carried by a lean, for dodge protection only
    float force_peak{0.0f};     // m/s: ... of its whole stroke so far, for its heavy (HitIsLight)
    // m/s: armed by the trigger as a heavy, the hand speed it still takes (TrackerInput::
    // armed_speed; 0: none). Its verdict is open until the hand has had that speed (then a
    // heavy), or its window closes without (then a light, as a wound-up swing judged light).
    float armed_speed{0.0f};
    float arc_peak{0.0f};       // rad: the widest its stroke swept while it was open
    float since_counted{10.0f}; // from the last window that counted to this one's opening (s)
    bool hit{false};            // the game reported an enemy hit by it
    bool heavy_hit{false};      // ... and paid one as a heavy's (TrackerInput::heavy_hit_serial)
    bool carried{false};       // this attack has followed a contact-held chain
    // The lashes it carried after its own (TrackerConfig::carried_lash_gap_s): the count, when the
    // last was counted (tracker clock, s; its opening at first) and the last stroke counted.
    std::uint16_t lashes{0};
    float lash_t{0.0f};
    unsigned lash_stroke{0};
    bool contact_hold{false};  // policy frozen when this window opened
    float hit_t{0.0f};         // first reported enemy contact, on the tracker clock
    const char* why{""};        // how it opened / closed
    bool armed{false};          // the right trigger chose its kind (heavy / charged)
    bool powered{false};        // a released Stake Driver charge: independent of hand speed
    // The combo budget (melee_budget): a swing it could not pay does not register: no attack
    // (the game plays its whoosh and trail only), unless a transform flick joins its stroke.
    bool unpaid{false};
    bool late{false};         // paid at its commit (nothing was free at the stroke's start)
    bool downgraded{false};   // wound up with one charge left: a light swing
    bool own_recovery{false}; // opened on a stroke previously marked as a recovery
    bool flurry{false};       // wound up right after the last lash (TrackerConfig::flurry_s): light
    bool wait_back{false};    // judged light without the force of a heavy: no heavy's wait from it
    bool cooled{false};       // wound up within heavy_cooldown_s of the last heavy: light
    std::uint8_t charges{0};  // the charges it holds (0: none, given back, or no budget)
    std::uint8_t left{0};     // free after it was paid (or when it could not be)
    std::uint8_t capacity{0}; // melee_budget_charges (0: no budget)
    float refill_s{0.0f};     // its charges come back this long after they are used
    float chain_scale{1.0f};  // ... times this, its swing chain's (BudgetConfig::chain_pct)
    std::uint8_t chain_step{0}; // which swing of its chain it was (0: the first)
    float next_s{0.0f};       // not paid: the next charge back in this long (s)
    // Its attack lands long after it closes (KeepCharges: a plunge, at the landing): a miss never
    // gives its charges back.
    bool keep_charges{false};
    // A transform flick was squeezed during it or just before it opened (NoteFlick): its stroke
    // is the transform's. Opened after the squeeze: never paid; open at the squeeze: never paid
    // at its commit, no empty buzz (what it paid at its start comes back from the game when the
    // transform attack takes over and its own attack had hit nothing).
    bool flick{false};
    bool rakuyo_rear{false};
    bool scrape_heavy{false};
};

struct TrackerOutput {
    bool scrape_spent{false};
    bool opened{false};
    bool committed{false}; // this frame
    bool closed{false};
    bool aborted{false};
    bool verdict{false};      // the verdict arrived this frame
    bool charge_heavy{false}; // the trigger charge reached heavy / full this frame
    bool charge_full{false};
    Charge charge{Charge::None};
    bool empty{false};    // a swing the combo budget could not pay committed (the dull buzz)
    bool paid_late{false}; // ... or it could at the commit (it registers after all)
    bool refunded{false};  // the window's charges came back this frame (aborted, judged light)
    bool miss_refunded{false}; // ... because the swing ended having hit nothing (miss_refund)

    // A paid strike, including a commit and close on the same step. Preparation is free, and so is
    // a carried blade's touch.
    bool BlocksLean(const Window& w) const {
        return !w.unpaid && !w.touched && (committed || (w.open && w.committed));
    }
};

enum class PoweredMove { Discharge, CuttingDraw };
// The Chikage's quick draw stays live at least CuttingDrawS, and on while the draw's own stroke
// is (a wide cut carried on from the scabbard; the tester, 2026-11-20: "if I take the blade and make
// a wide swing, then it misses"), up to CuttingDrawMaxS.
inline constexpr float CuttingDrawS = 0.38f;
inline constexpr float CuttingDrawMaxS = 0.8f;
// ... and on while the tip still moves this fast (m/s): the classifier may not call the draw's
// motion a stroke at all (the 1120j run: six draws, every window shut at 0.39 s).
inline constexpr float CuttingDrawFollowTip = 2.5f;

class WindowTracker {
public:
    const Window& Current() const {
        return w;
    }

    // A swing can start on the frame of the early lean, before the presenter
    // grants it. Include that undecided stroke, never a previous paid attack.
    std::uint32_t BeforeLean() const {
        return w.open && !w.committed && !w.hit ? w.serial - 1u : w.serial;
    }

    // Called after Step for each hand. A sideways lean and a modest counter-motion can
    // add up to a real commit in head space. Only change whether it cuts protection.
    // Remember that verdict through the slow tail, or the next frame cuts it anyway.
    bool StrikeBlocksLean(const TrackerOutput& out, const TrackerInput& in, V3 hand,
                          bool leaning) {
        if (!w.open && !out.committed) return false;
        if (w.committed && !out.committed && !w.balancing) return out.BlocksLean(w);

        constexpr float limit = SwingDetector::OwnSpeed;
        const float speed2 = Dot(hand, hand);
        if (!in.hand_tracked || !(speed2 < limit * limit)) w.independent_hand = true;
        if ((!w.committed || (out.committed && in.fired)) && leaning && !w.independent_hand &&
            in.hand_speed >= SwingDetector::FireSpeed) {
            const V3 head = hand - in.hand_v;
            const float opposed = -(hand.x * head.x + hand.z * head.z);
            const float horizontal2 = head.x * head.x + head.z * head.z;
            // The head may have slowed by the commit. It must have led this
            // stroke, and the hand must still be moving against it now.
            const bool against = opposed > 0.f && opposed * opposed >= 0.5f * horizontal2 * speed2;
            constexpr float min_hand = SwingDetector::WorldFrac * SwingDetector::FireSpeed;
            w.head_led |= against && horizontal2 >= speed2 && speed2 >= min_hand * min_hand;
            if (out.committed) w.balancing = against && w.head_led;
        }
        if (w.balancing &&
            (w.independent_hand || w.hand_tracking_lost || w.hit || w.heavy_hit ||
             w.kind != MoveKind::Light || w.cocked || w.armed || w.powered || w.flick ||
             w.rakuyo_rear || in.trigger || w.hand_peak >= StabSpeed || w.force_peak >= StabSpeed ||
             w.arc_peak >= 45.0f * Deg)) {
            w.balancing = false;
        }
        return !w.balancing && out.BlocksLean(w);
    }

    std::uint32_t PreviousCompletedStroke() const {
        return previous_completed;
    }
    bool InFollowThrough(float seconds) const {
        return w.committed && (w.open || t - w.close_t < seconds);
    }
    Charge ChargeState() const {
        return charge;
    }
    float ChargeHeld() const {
        return charge_hold;
    }
    // The combo budget (its clock: BudgetClock, the real time of the steps).
    const ComboBudget& Budget() const {
        return Pool();
    }
    double BudgetClock() const {
        return Clock();
    }
    int BudgetFree() const {
        return Pool().Available(Clock());
    }

    // melee_left: both hands swing at one pace. This tracker pays from `owner`'s combo budget, on
    // the owner's clock (the right hand's), so a left swing takes the weapon's next swing slot; its
    // windows' charges are kept apart from the owner's own (PooledKey). nullptr: its own budget.
    void PayFrom(WindowTracker* owner) {
        pool = owner;
    }

    // A charge came back while this window was open and could not be paid (melee_left: the off
    // hand's counter-motion that took it was dropped): paid now if it can be, as at its commit.
    // True when it was.
    bool PayLate(const TrackerConfig& cfg) {
        if (!w.open || !w.unpaid || w.flick) {
            return false;
        }
        hold_ago = -1.0f; // (the charge it waited for is back, or never will be)
        Bill(cfg);
        w.late = !w.unpaid;
        return !w.unpaid;
    }

    // The open window's stroke is no swing after all (melee_left: the off hand's counter-motion to
    // a right swing): it closes as aborted, committed or not, and its charges come back (the game
    // gives its stamina back the same way). Nothing when it hit something.
    TrackerOutput Drop(const char* why) {
        TrackerOutput out{};
        if (w.open && !w.hit) {
            w.committed = false;
            Close(out, why);
        }
        return out;
    }

    // A transform flick squeezed now: the open window, else the next one opening within
    // `attach_s`, is its stroke (one window, as the game's FlickJoins joins one per transform).
    void NoteFlick(float attach_s = 0.35f) {
        flick_attach = attach_s;
        if (w.open) {
            w.flick = true;
            flick_t = -10.0f;
        } else {
            flick_t = t;
        }
    }

    // The game refused window `serial`, or its stroke became a flick's transform attack before
    // its own attack hit anything: its charges come back. True when it held any.
    bool RefundWindow(std::uint32_t serial) {
        if (!Pool().Refund(Key(serial), Clock()) && !rear_budget.Refund(serial, Clock())) {
            return false;
        }
        if (w.serial == serial) {
            w.charges = 0;
            w.left = static_cast<std::uint8_t>((w.rakuyo_rear ? rear_budget : Pool()).Available(Clock()));
        }
        return true;
    }

    // A wound-up stroke now would open light (the heavy's wait runs, no trigger charge armed):
    // the presenter keeps the heavy's cues, the ready click and the arc's buzz, quiet.
    bool HeavyCooling() const {
        return charge == Charge::None && heavy_cooldown_s > 0.0f &&
               t - last_heavy_t < heavy_cooldown_s;
    }

    // The game-side stamina check can downgrade after the XR thread reserved a strong
    // swing. Rebill that same window as a light, without creating another attack.
    bool ResolveLightAttack(std::uint32_t serial, const BudgetConfig& cfg) {
        if (!serial || w.serial != serial || w.kind == MoveKind::Light)
            return false;
        GiveBackHeavy(serial);
        w.kind = MoveKind::Light;
        w.verdict = MoveKind::Light;
        w.verdict_known = true;
        w.downgraded = true;
        const float refill = BudgetRefill(w_recover[0], cfg) * w_refill_mult;
        if (w.charges > 0 && Pool().Rebill(Key(serial), 1, refill, Clock())) {
            w.charges = 1;
            w.refill_s = refill;
            w.left = static_cast<std::uint8_t>(Pool().Available(Clock()));
        }
        RebillMiss(serial, refill); // given back as a miss: a late hit pays a light's
        return true;
    }

    // The open window's attack lands long after it closes (a plunge: at the landing): it keeps its
    // charges whether or not it hits (no miss refund).
    void KeepCharges() {
        if (w.open) {
            w.keep_charges = true;
        }
    }

    // Time that passed with no Step (a game menu, the virtual screen, focus loss, the R1 / R2
    // route of the whip forms): the combo budget refills and the cadence / flick clock runs on
    // real time whatever the route. The presenter adds the gap since its last Step (seconds).
    void Advance(double seconds) {
        if (!(seconds > 0.0)) {
            return;
        }
        bt += std::min(seconds, 86400.0);
        if (!w.open) {
            // Past every interval the clock times. An open window keeps the steps' clamped
            // clock (a slow frame never closes it early).
            t += static_cast<float>(std::min(seconds, 30.0));
        }
    }

    // A new revolution of a spun whip (core/vr/whip_spin.h SpinCounter, the presenter): a swing
    // of its own, as a committed window (the open one closes: a new hit list), paid from the combo
    // budget like any other, so continuous spinning costs a charge per revolution. Call after Step
    // in a frame where Step opened nothing; `in` as given to Step (its stroke is the window's). A
    // whip's crack (core/vr/whip_spin.h CrackGate: the chain lashed by the wrist alone) opens the
    // same way, `why` "a whip crack".
    TrackerOutput OpenRevolution(const TrackerInput& in, const TrackerConfig& cfg,
                                 const char* why = "a whip revolution") {
        TrackerOutput out{};
        if (!in.swings) {
            return out;
        }
        if (KeepsContactSweep(in, cfg)) {
            CountCarriedLash(cfg); // a revolution or a crack the carried attack takes in
            return out;
        }
        refund_misses = cfg.budget.miss_refund;
        if (w.open) {
            Close(out, "a new revolution");
        }
        TrackerInput r = in;
        r.cocked = false; // a revolution is light (heavy / charged: the trigger's charge)
        r.armed_speed = 0.0f; // ... and no swing of the hand: the trigger's heavy is not asked
        Open(r, cfg, out, true, in.stroke, why);
        out.charge = charge;
        return out;
    }

    // A charged mechanism discharged on trigger release. The caller owns charge/cooldown
    // gating; this window still pays the ordinary charged-attack combo and stamina costs.
    TrackerOutput OpenPowered(const TrackerInput& in, const TrackerConfig& cfg,
                              PoweredMove move = PoweredMove::Discharge) {
        TrackerOutput out{};
        if (!in.swings || in.top != MoveKind::Charged) {
            return out;
        }
        refund_misses = cfg.budget.miss_refund;
        if (w.open) {
            Close(out, "a powered discharge");
        }
        flick_t = -10.0f; // a discharge cannot inherit a free transform-flick attack
        charge = Charge::Full;
        TrackerInput release = in;
        release.trigger = false;
        draw_free_ = move == PoweredMove::CuttingDraw;
        Open(release, cfg, out, true, 0, "charged trigger release");
        draw_free_ = false;
        powered_move = move;
        if (move == PoweredMove::CuttingDraw) draw_stroke = std::max(in.stroke, in.fired_stroke);
        w.powered = true;
        charge_used = Charge::None; // a refused discharge never arms a later ordinary swing
        charge_hold_used = 0.0f;    // ... or gives a hold back
        return out;
    }

    // Context switch, recenter, focus loss: closes an open window (aborted if it had not
    // committed) and drops the charge.
    TrackerOutput Reset(const char* why) {
        TrackerOutput out{};
        w.interrupted = true;
        previous_completed = 0;
        if (w.open) {
            Close(out, why);
        }
        charge = charge_used = Charge::None;
        charge_hold = charge_hold_used = 0.0f;
        charge_trigger_down = false;
        return out;
    }

    // The classifier feeding this tracker was reset (Classifier::Reset, a context switch): it
    // numbers its strokes from 1 again, so the onset and refused strokes remembered are from
    // before and must not block a new stroke of the same number (2026-10-31 review: a refused
    // stroke 1, a reset, a new stroke 1 had no onset window). The tracker's own Reset keeps them:
    // a hand transform or the bow going up does not renumber the strokes.
    void StrokesRestart() {
        contact_covered_stroke = 0;
        draw_stroke = 0;
        onset_stroke = 0;
        refused_stroke = 0;
        recovery_stroke = 0;
        w.own_recovery = false;
    }

    TrackerOutput Step(const TrackerInput& in, const TrackerConfig& cfg) {
        TrackerOutput out{};
        hold_ago = in.hold_ago;
        hold_s = cfg.hold_s;
        t += std::clamp(in.dt, 0.0f, 0.1f);
        bt += static_cast<double>(std::clamp(in.dt, 0.0f, 10.0f)); // the budget's: real time
        // The pool's size is its owner's (a quick weapon's 3): a tracker paying from another's
        // (PayFrom: the left hand's) never sets it, or the two would flip it every frame (a whip
        // form's left reads the game's recovery, the right its own) and each flip empties it.
        if (cfg.budget.enabled && pool == nullptr) {
            Pool().SetCapacity(BudgetCapacity(cfg.budget, in.light_pace));
        }
        refund_misses = cfg.budget.miss_refund;
        StepCharge(in, cfg, out);
        if (in.heavy_hit_serial != 0 && in.heavy_hit_serial == w.serial) {
            w.heavy_hit = true;
        }
        if (in.hit_serial != 0 && in.hit_serial == w.serial && !w.hit) {
            w.hit = true;
            w.hit_t = t;
            if (!w_counted) {
                w_counted = true;
                last_counted_t = w.open_t;
            }
        }
        for (MissRefund& m : misses) {
            if (m.serial == 0) {
                continue;
            }
            const bool late_hit =
                in.hit_serial == m.serial ||
                std::find(in.recent_hits.begin(), in.recent_hits.end(), m.serial) !=
                    in.recent_hits.end();
            if (late_hit) {
                // The swing given back as a miss hit after all (reported after it ended): its
                // charges are used again, even if the next swing took them (they come back that
                // much later): a hit is never free.
                ComboBudget& paid = m.rear ? rear_budget : Pool();
                if (paid.Restore(Key(m.serial), m.charges, m.refill_s, m.used, Clock()) &&
                    w.serial == m.serial) {
                    w.charges = m.charges;
                    w.left = static_cast<std::uint8_t>(paid.Available(Clock()));
                }
                m = {};
            } else if (t - m.t > MissLateHitS) {
                m = {};
            }
        }
        // The swing detector turned this stroke down (not a swing; a non-whip's "too soon", as the
        // abort below): no onset window opens for it from now on. Its verdict comes in one frame
        // only; an onset opening in that frame (below) or later in the stroke escaped the abort and
        // could hit for a stroke already refused (2026-10-30 review). A window already open is
        // aborted below unless its blade hit first (the damage is done: the hit commits it).
        if (in.gate == Kind::Ignored || (in.gate == Kind::Rejected && cfg.commit_tip <= 0.0f)) {
            refused_stroke = in.stroke;
        }
        if (in.stroke_live && in.recovery) {
            recovery_stroke = in.stroke;
        }
        // A window opened on a recovery can follow through once, on the gate's explicit
        // commit for the very next stroke. Speed or a change of live stroke alone is not proof.
        // The gate can report a stroke just after it ends, so use its ID, not the live ID.
        if (in.fired && in.swings && w.open && w.own_recovery &&
            in.fired_stroke != 0 && in.fired_stroke == w.stroke + 1u &&
            !w.hit && !w.heavy_hit && !w.armed && !w.verdict_known && !w.contact_hold &&
            cfg.commit_tip <= 0.0f) {
            w.stroke = in.fired_stroke;
            w.hand_tracking_lost = false;
            onset_stroke = w.stroke; // already represented by this window
            w.own_recovery = false;
        }
        if (w.open) {
            w.tip_speed = in.tip_speed;
            w.tip_peak = std::max(w.tip_peak, in.tip_speed);
            w.hand_tracking_lost |= HandTrackingLost(in, w.stroke);
            w.hand_peak = std::max(w.hand_peak, in.hand_speed);
            w.force_peak = std::max(
                w.force_peak, ForcePeak(in, w.stroke, w.contact_hold, w.lash_stroke));
            w.arc_peak = std::max(w.arc_peak, in.stroke_arc);
            if (w.armed_speed > 0.0f && !w.verdict_known && w.force_peak >= w.armed_speed) {
                w.verdict_known = true; // the trigger's heavy, swung for real
                w.verdict = w.kind;
                out.verdict = true;
            }
        }
        if (!in.swings) {
            previous_completed = 0;
            w.interrupted = true;
            if (w.open) {
                Close(out, "swings off");
            }
        }
        if (w.powered) {
            // Give the stationary capsule time to reach the game thread. Motion during this
            // short impulse cannot replace it with a second attack or extend its lifetime.
            const bool draw = powered_move == PoweredMove::CuttingDraw;
            // A verdict already consumed during the draw cannot open again. A different
            // stroke still being measured can qualify once this window has closed.
            if (draw && w.open && in.fired)
                draw_stroke = std::max(draw_stroke, in.fired_stroke ? in.fired_stroke : in.stroke);
            // (The draw 0.32 s until 2026-11-20: its follow-through, the user's misses.)
            const bool draw_follows =
                draw && t - w.open_t < CuttingDrawMaxS &&
                ((in.stroke_live && in.stroke != 0 && in.stroke <= draw_stroke) ||
                 in.tip_speed >= CuttingDrawFollowTip);
            if (w.open && t - w.open_t >= (draw ? CuttingDrawS : 0.20f) && !draw_follows) {
                Close(out, draw ? "the draw's cut ended" : "powered discharge ended");
            }
            if (w.open || out.closed) {
                out.charge = charge;
                return out;
            }
        }
        // An onset window commits or is aborted. One whose blade already hit something at speed
        // is a swing whatever the swing gate says later (the gate is often still measuring).
        if (w.open && !w.committed) {
            const bool struck =
                in.fired && (in.fired_stroke == w.stroke || in.fired_stroke == 0);
            if (w.hit || struck) {
                w.touched = !struck;
                Commit(cfg, out);
            } else if (in.gate == Kind::Ignored ||
                       (in.gate == Kind::Rejected && cfg.commit_tip <= 0.0f)) {
                // A whip's "too soon" (the detector's 0.35 s since its last fire) is left to
                // the chain's tip below: a quick backhand after a forehand is a lash of its own
                // (2026-10-16: 99% of them never registered).
                Close(out, in.gate == Kind::Ignored ? "not a swing (ignored)" : "too soon");
            } else if (const bool ended = !in.stroke_live || in.stroke != w.stroke;
                       ended || t - w.open_t > cfg.confirm_s) {
                if (cfg.commit_tip > 0.0f && w.tip_peak >= cfg.commit_tip) {
                    // A whip's lash: the chain is out and flying whatever the swing detector (it
                    // reads a blade's stroke) made of the arm.
                    Commit(cfg, out);
                } else {
                    Close(out, ended ? "the stroke ended before the commit" : "no commit");
                }
            }
        }
        // Contact-held whips carry one accepted attack across strokes/revolutions until contact.
        // Once its chain settles or recalls, it cannot leave a stored attack behind.
        if (w.open && w.carried && (!cfg.contact_hold || !in.chain_motion)) {
            Close(out, "chain settled or recalled");
        }
        // ... nor one the game has ended (a dodge, a kept hit): the moving chain would keep the
        // window and turn down every new lash until it slowed.
        if (w.open && w.contact_hold && in.ended_serial != 0 && in.ended_serial == w.serial) {
            Close(out, "the game ended its attack");
        }
        // A measured rear strike replaces the front hit list. Never keep both
        // ends live, or let the same stroke's delayed verdict open a front hit.
        if (in.rear_strike && in.swings && !pool && t - flick_t > flick_attach &&
            (!w.open || !w.flick)) {
            if (w.open) Close(out, "turn to the short blade");
            onset_stroke = in.stroke;
            draw_stroke = std::max(draw_stroke, std::max(in.stroke, in.fired_stroke));
            Open(in, cfg, out, true, in.stroke, "Rakuyo short blade", true);
            out.charge = charge;
            return out;
        }
        const bool keep_contact = KeepsContactSweep(in, cfg);
        if (keep_contact && in.fired) {
            // A new stroke the carried attack takes in is a lash of its own (stamina).
            const unsigned fired = in.fired_stroke != 0 ? in.fired_stroke : in.stroke;
            if (fired > w.lash_stroke) {
                w.lash_stroke = fired;
                CountCarriedLash(cfg);
            }
        }
        if (keep_contact) {
            // These strokes belong to the continuing sweep, including a verdict delivered
            // after its grace expires. Classifier IDs increase until StrokesRestart().
            contact_covered_stroke = std::max(contact_covered_stroke, w.stroke);
            if (in.stroke_live) {
                contact_covered_stroke = std::max(contact_covered_stroke, in.stroke);
            }
            if (in.fired) {
                contact_covered_stroke = std::max(
                    contact_covered_stroke, in.fired_stroke != 0 ? in.fired_stroke : in.stroke);
            }
        }
        const auto covered = [&](unsigned stroke) {
            return (draw_stroke != 0 && stroke != 0 && stroke <= draw_stroke) ||
                   (cfg.contact_hold && contact_covered_stroke != 0 && stroke <= contact_covered_stroke);
        };
        // A commit with no window of its own: a new one (the previous stroke's ends). A commit
        // that follows a window which hit, in the same motion (the classifier split it into two
        // strokes), stays that window: one hit list, one stamina cost for one motion.
        if (cfg.commit_tip <= 0.0f && in.fired && in.swings && w.open && w.hit && !w.rakuyo_rear &&
            w.stroke != in.fired_stroke && t - w.open_t < cfg.merge_s) {
            // (A whip's next stroke is a lash of its own, never the last one's.)
            w.stroke = in.fired_stroke != 0 ? in.fired_stroke : w.stroke;
        }
        // A strike after all: the swing gate's verdict after the contact ("too soon" is a swing too,
        // only soon after the last), a hand faster than a lean carries it (the gate gives a quick
        // second stroke no verdict), a whip's lash flying.
        if (w.open && w.touched &&
            ((in.fired && (in.fired_stroke == w.stroke || in.fired_stroke == 0)) ||
             in.gate == Kind::Rejected || w.hand_peak >= CarriedHandMax ||
             (cfg.commit_tip > 0.0f && w.tip_peak >= cfg.commit_tip))) {
            w.touched = false;
        }
        if (!keep_contact && in.fired && in.swings &&
            !covered(in.fired_stroke != 0 ? in.fired_stroke : in.stroke) &&
            !(w.open && w.committed && w.stroke == in.fired_stroke)) {
            if (!(w.open && !w.committed)) { // (an onset window of this stroke committed above)
                if (w.open) {
                    Close(out, "a new swing");
                }
                Open(in, cfg, out, true, in.fired_stroke != 0 ? in.fired_stroke : in.stroke,
                     "commit");
            }
        }
        // A stroke's start (the combo budget, not a minimum interval, sets the rate).
        const float min_interval = cfg.budget.enabled ? 0.0f : cfg.min_interval;
        // A whip's new stroke takes over from a committed window of the last one still winding
        // down (a quick reversal never stays slow long enough for it to close).
        const bool whip_takeover =
            cfg.commit_tip > 0.0f && w.open && w.committed && in.stroke != w.stroke;
        if (!keep_contact && (!w.open || whip_takeover) && cfg.onset && in.swings &&
            !covered(in.stroke) &&
            in.stroke_live && !in.recovery &&
            in.stroke != onset_stroke && in.stroke != refused_stroke &&
            in.blade_rate >= cfg.onset_rate &&
            in.hand_speed >= cfg.onset_hand && t - last_counted_t >= min_interval &&
            DirectionOk(in)) {
            onset_stroke = in.stroke;
            if (w.open) {
                Close(out, "a new stroke");
            }
            Open(in, cfg, out, false, in.stroke, "onset");
        }
        // Open while the blade (or the hand) is still fast.
        if (w.open) {
            const bool fast = in.blade_rate >= std::max(cfg.keep_rate, cfg.keep_frac * w_peak) ||
                              in.hand_speed >= cfg.keep_hand;
            if (in.stroke_live && in.stroke == w.stroke) {
                w_peak = std::max(w_peak, in.stroke_peak);
            }
            w_peak = std::max(w_peak, in.blade_rate);
            slow = fast ? 0.0f : slow + std::clamp(in.dt, 0.0f, 0.1f);
            if (CarriesContact(in, cfg)) {
                w.carried = true;
                slow = 0.0f;
            } else if (slow >= cfg.end_hold) {
                Close(out, w.committed ? "slowed" : "slowed before the commit");
            } else if (t - w.open_t >= cfg.max_open) {
                Close(out, w.committed ? "maximum duration" : "maximum duration before the commit");
            }
        }
        // The classifier's light / heavy for this window's stroke (a wound-up stroke's decision
        // comes up to 0.3 s after its commit, or with it).
        // ... and the trigger's heavy whose hand never had a real swing's speed (armed_speed): a
        // light, once its window has closed (the classifier's verdict is never its own).
        // (Held ArmedVerdictWaitS after the close: the game's report of a hit paid as a heavy's
        // comes a tick and a frame after the hit, and a tap that hits may close at once.)
        const bool armed_light = w.serial != 0 && !w.open && w.armed_speed > 0.0f &&
                                 !w.verdict_known && t - w.close_t >= ArmedVerdictWaitS;
        if (armed_light ||
            ((in.kind == Kind::Light || in.kind == Kind::Heavy) && w.serial != 0 && !w.armed &&
             !w.verdict_known && (in.kind_stroke == w.stroke || in.kind_stroke == 0) &&
             (w.open || t - w.close_t < 0.35f))) {
            Settle(in, cfg, out, armed_light);
            out.verdict = true;
        }
        if (CarriesContact(in, cfg) && w.unpaid && PayLate(cfg)) {
            out.paid_late = true;
            out.empty = false;
        }
        out.charge = charge;
        return out;
    }

private:
    // A lash the carried window took in: counted when the last was at least
    // TrackerConfig::carried_lash_gap_s before (one motion seen as a revolution and a stroke).
    void CountCarriedLash(const TrackerConfig& cfg) {
        if (w.open && t - w.lash_t >= cfg.carried_lash_gap_s && w.lashes < 0xFFFF) {
            ++w.lashes;
            w.lash_t = t;
        }
    }
    bool CarriesContact(const TrackerInput& in, const TrackerConfig& cfg) const {
        return cfg.contact_hold && in.swings && in.chain_motion && w.open && w.committed &&
               !w.powered && !w.flick;
    }
    bool KeepsContactSweep(const TrackerInput& in, const TrackerConfig& cfg) const {
        return CarriesContact(in, cfg) &&
               (!w.hit || t - w.hit_t < cfg.contact_follow_s);
    }
    // Not a pull-back toward the body, not a raise (the swing gate's own direction tests).
    static bool DirectionOk(const TrackerInput& in) {
        const V3 v = in.hand_v;
        const float speed = Length(v);
        if (speed < 1e-3f) {
            return false;
        }
        if (v.y > 0.75f * speed) {
            return false;
        }
        const float flat = std::sqrt(v.x * v.x + v.z * v.z);
        const float forward =
            std::sqrt(in.fwd_flat.x * in.fwd_flat.x + in.fwd_flat.z * in.fwd_flat.z);
        if (flat > 0.1f * speed && forward > 0.1f && -v.y < flat &&
            (v.x * in.fwd_flat.x + v.z * in.fwd_flat.z) / (flat * forward) < -0.8f) {
            return false;
        }
        return true;
    }

    void StepCharge(const TrackerInput& in, const TrackerConfig& cfg, TrackerOutput& out) {
        const float dt = std::clamp(in.dt, 0.0f, 0.1f);
        if (in.trigger) {
            if (!charge_trigger_down) {
                // A fresh squeeze starts over, even inside the release grace. An older
                // unconfirmed swing must not refund its charge into this new squeeze.
                charge = charge_used = Charge::None;
                charge_hold = charge_hold_used = 0.0f;
            }
            charge_hold += dt;
            if (charge_hold >= cfg.charge_full_s && charge != Charge::Full) {
                charge = Charge::Full;
                out.charge_full = true;
            } else if (charge_hold >= cfg.charge_heavy_s && charge == Charge::None) {
                charge = Charge::Heavy;
                out.charge_heavy = true;
            }
            released_t = t;
        } else {
            charge_hold = 0.0f;
            if (charge != Charge::None && t - released_t > cfg.charge_keep_s) {
                charge = Charge::None;
            }
        }
        charge_trigger_down = in.trigger;
    }

    // The window's verdict is in (`armed_light`: the trigger's heavy whose hand never had a real
    // swing's speed, else the classifier's `in.kind`): its heavy wait and its charges follow it.
    void Settle(const TrackerInput& in, const TrackerConfig& cfg, TrackerOutput& out,
                bool armed_light) {
        w.verdict_known = true;
        // (The trigger's heavy that hit in its first moments was paid as one, HitIsLight: the
        // game says which, so the budget ends as the hit was paid. A code review found a guess
        // from this clock keeping two charges for a hit paid as a light's.)
        const bool armed_hit = armed_light && w.heavy_hit;
        w.verdict = armed_hit ? w.kind
                    : !armed_light && in.kind == Kind::Heavy ? MoveKind::Heavy
                                                             : MoveKind::Light;
        // A wound-up swing judged light whose hand never reached its weapon's heavy speed dealt
        // no heavy hit (HitIsLight): the heavy's wait is as it was before it, so a gentle swing
        // from a raised blade does not use up the next forceful one's heavy.
        // (One that was fast and then judged light, too short an arc, keeps the wait: its hit may
        // have been a heavy's. One judged heavy whose hits all landed before the hand had the
        // speed keeps it too, with its charges: the swing was a heavy, only its contact came too
        // early, and the game gives the stamina's difference back.)
        if (w.kind == MoveKind::Heavy && w.verdict == MoveKind::Light && !w.armed &&
            in.heavy_speed > 0.0f && w.force_peak < in.heavy_speed * EarlyHitShare) {
            w.wait_back = true;
            GiveBackHeavy(w.serial);
        }
        // A wound-up swing judged light holds a light's charges and refill (from when it was
        // used; a heavy of one charge too, BudgetConfig::heavy_cost 1: its refill is a light's).
        if (cfg.budget.enabled && w.kind == MoveKind::Heavy && w.verdict == MoveKind::Light &&
            w.charges == 0) {
            // Given back as a miss already: a late hit pays a light's (RebillMiss).
            RebillMiss(w.serial, BudgetRefill(w_recover[0], cfg.budget) * w_refill_mult);
        }
        if (cfg.budget.enabled && w.kind == MoveKind::Heavy && w.verdict == MoveKind::Light &&
            w.charges > 0) {
            const float refill = BudgetRefill(w_recover[0], cfg.budget) * w_refill_mult;
            if (Pool().Rebill(Key(w.serial), 1, refill, Clock())) {
                w.charges = 1;
                w.refill_s = refill;
                w.left = static_cast<std::uint8_t>(Pool().Available(Clock()));
                out.refunded = true;
            }
        }
    }

    void Open(const TrackerInput& in, const TrackerConfig& cfg, TrackerOutput& out, bool committed,
              unsigned stroke, const char* why, bool rear = false) {
        // The trigger's heavy still waiting for its verdict (ArmedVerdictWaitS after its close,
        // or closed this frame by this very swing) is settled now, as the game has paid it so
        // far: once this swing takes its place nothing settles it, and it kept a heavy's two
        // charges, so a swing begun within 0.1 s of it found the budget empty and passed
        // through (found in review, 2026-12-01). The game ends its attack the same way
        // (bloodborne_melee.cpp: "the light it was"). Its own recovery is still in w_recover.
        if (w.serial != 0 && !w.open && w.armed_speed > 0.0f && !w.verdict_known) {
            Settle(in, cfg, out, true);
        }
        const float since = t - last_counted_t;
        if (w_counted) {
            // The last counted lash, as it ended (flurry_s): a wound-up one the classifier
            // judged light is a light.
            last_counted_kind = w.verdict_known && w.verdict == MoveKind::Light &&
                                        (!w.armed || w.armed_speed > 0.0f)
                                    ? MoveKind::Light
                                    : w.kind;
        }
        // Preserve the actual close verdict, including a commit and close within one Step.
        previous_completed =
            !w.open && w.committed && !w.interrupted && !w.unpaid && !w.flick ? w.serial : 0;
        w = {};
        w.serial = ++serial;
        w.open = true;
        w.lash_t = t; // (its own lash is paid by its attack: CountCarriedLash counts the later)
        w.lash_stroke = stroke;
        w.contact_hold = cfg.contact_hold;
        w.committed = committed;
        w.stroke = stroke;
        w.cocked = in.cocked;
        w.own_recovery = recovery_stroke != 0 && recovery_stroke == stroke;
        w.open_t = t;
        w.tip_speed = in.tip_speed;
        w.tip_peak = in.tip_speed;
        w.hand_peak = in.hand_speed;
        w.hand_tracking_lost = HandTrackingLost(in, stroke);
        w.force_peak = ForcePeak(in, stroke, w.contact_hold);
        w.arc_peak = in.stroke_arc;
        w.since_counted = std::min(since, 10.0f);
        w.why = why;
        // A wound-up stroke is a heavy once its cooldown has run (TrackerConfig::heavy_cooldown_s).
        const bool cooled = in.cocked && charge == Charge::None && cfg.heavy_cooldown_s > 0.0f &&
                            t - last_heavy_t < cfg.heavy_cooldown_s;
        const bool cocked = in.cocked && !cooled;
        w.cooled = cooled;
        w.kind = charge == Charge::Full              ? MoveKind::Charged
                 : charge == Charge::Heavy || cocked ? MoveKind::Heavy
                                                     : MoveKind::Light;
        if (charge != Charge::None) {
            // Trigger-armed: the classifier's light / heavy does not change it. The trigger's
            // heavy still takes a real swing (armed_speed): its verdict is open until the hand
            // has had that speed. The charged attack is not asked.
            w.armed = true;
            w.armed_speed = w.kind == MoveKind::Heavy ? in.armed_speed : 0.0f;
            w.verdict_known = !(w.armed_speed > 0.0f) || w.force_peak >= w.armed_speed;
            w.verdict = w.kind;
            charge_used = charge;
            charge_hold_used = charge_hold;
            if (!in.trigger) {
                charge = Charge::None; // used up
            } else {
                // Held through the swing: the next swings stay heavies, and the full charge
                // builds from nothing again (the user, 2026-12-01: "every swing while trigger is
                // held, resets the charged charging (so it needs 1.35s of no swing charging)").
                // Until then a held full charge made every swing after it a charged attack.
                charge = Charge::Heavy;
                charge_hold = 0.0f;
            }
        } else if (!cocked) {
            w.verdict_known = true; // a stroke that did not start wound up is light at once
            w.verdict = MoveKind::Light;
        } else if (cfg.flurry_s > 0.0f && since < cfg.flurry_s &&
                   last_counted_kind != MoveKind::Light) {
            // Wound up right after a heavy lash (a whip form's flurry): light at once, and the
            // classifier's verdict does not make it heavy again.
            w.kind = MoveKind::Light;
            w.verdict_known = true;
            w.verdict = MoveKind::Light;
            w.flurry = true;
        }
        if (!w.armed && in.trigger) {
            // Held but not yet armed: this swing restarts the build-up too, so the full charge
            // is its whole time of holding with no swing after it (a code review: a swing 0.17 s
            // into the hold left the full charge 1.19 s away). A window that never commits gives
            // the hold back (Close).
            charge_hold_used = charge_hold;
            charge_hold = 0.0f;
        }
        w_peak = in.stroke_peak;
        w_counted = false;
        slow = 0.0f;
        w_recover = in.recover;
        w_light_pace = in.light_pace;
        w_top = in.top;
        w.flick = t - flick_t <= flick_attach;
        if (w.flick) {
            flick_t = -10.0f; // that transform's stroke (one)
        }
        if (rear) {
            w.rakuyo_rear = true;
            w.kind = w.verdict = MoveKind::Light;
            w.verdict_known = true;
            w.armed = w.cocked = false;
            w.armed_speed = 0.0f;
        }
        if (in.scrape_ready && !w.flick && w.kind != MoveKind::Charged &&
            in.top >= MoveKind::Heavy && !draw_free_) {
            w.scrape_heavy = true;
            w.kind = w.verdict = MoveKind::Heavy;
            w.verdict_known = true;
            w.armed_speed = 0.0f;
        }
        Bill(cfg);
        out.opened = true;
        if (committed) {
            Commit(cfg, out);
        }
    }

    // The combo budget pays for the window (its kind's charges), or the window is unpaid.
    void Bill(const TrackerConfig& cfg) {
        const BudgetConfig& b = cfg.budget;
        w.unpaid = false;
        if (!b.enabled) {
            return;
        }
        ComboBudget& pay = w.rakuyo_rear ? rear_budget : Pool();
        const double now = Clock();
        if (pool == nullptr) {
            pay.SetCapacity(w.rakuyo_rear ? 1 : BudgetCapacity(b, w_light_pace)); // (the owner's, as in Step)
        }
        w.capacity = static_cast<std::uint8_t>(pay.Capacity());
        const int free = pay.Available(now);
        if (w.flick || draw_free_) {
            // The transform's stroke, and the Chikage's quick draw (its seating in the scabbard
            // is its pace; the user's run, 2026-11-20 night: two draws within 21 cm and 3 cm of an
            // enemy refused, "combo budget 1/3"): free.
            w.left = static_cast<std::uint8_t>(free);
            return;
        }
        // The move the game will open (ChooseMove: no heavier row, the lighter one): its cost. A
        // wound-up swing the classifier already judged light (paid late: nothing opened yet) is
        // the light it is.
        if (w.verdict_known && w.verdict == MoveKind::Light &&
            (!w.armed || w.armed_speed > 0.0f)) {
            w.kind = MoveKind::Light;
        }
        MoveKind kind = std::min(w.kind, w_top);
        int need = w.scrape_heavy ? 1 : BudgetCost(kind, pay.Capacity(), b.heavy_cost);
        const bool hold = hold_ago >= 0.0f && std::abs(hold_ago - (t - w.open_t)) < hold_s;
        if (free < need && kind == MoveKind::Heavy && !w.armed && free >= 1 && !hold) {
            kind = MoveKind::Light; // wound up with one charge left: a light swing
            need = 1;
        }
        // A quick weapon's charges past the first two: the third waits a moment after the swing
        // before it, and comes back slower.
        const bool past_two = pay.Capacity() > std::max(b.charges, 1) &&
                              pay.Capacity() - free >= std::max(b.charges, 1);
        const double since = pay.SinceLastUse(now);
        if (free >= need && past_two && since < b.quick_gap_s) {
            w.unpaid = true;
            w.charges = 0;
            w.left = static_cast<std::uint8_t>(free);
            w.next_s = static_cast<float>(b.quick_gap_s - since);
            return;
        }
        if (free < need) {
            w.unpaid = true;
            w.charges = 0;
            w.left = static_cast<std::uint8_t>(free);
            w.next_s = pay.NextIn(now);
            return;
        }
        if (kind != std::min(w.kind, w_top)) {
            w.downgraded = true;
            w.kind = kind;
            w.verdict_known = true;
            w.verdict = kind;
        }
        w_refill_mult = past_two ? std::max(b.quick_last_scale, 1.0f) : 1.0f;
        w.refill_s = BudgetRefill(w_recover[static_cast<std::size_t>(kind)], b) *
                     (kind == MoveKind::Charged ? b.charged_scale : 1.0f) * w_refill_mult;
        pay.SetChain(b.chain_pct, b.chain_rest_s, b.chain_free);
        pay.Spend(Key(w.serial), need, w.refill_s, now);
        w.chain_scale = pay.LastScale();
        w.chain_step = static_cast<std::uint8_t>(std::min(pay.LastStep(), 255));
        w.charges = static_cast<std::uint8_t>(need);
        w.left = static_cast<std::uint8_t>(free - need);
        w.next_s = 0.0f;
    }

    void Commit(const TrackerConfig& cfg, TrackerOutput& out) {
        w.committed = true;
        out.committed = true;
        if (!w_counted) {
            w_counted = true;
            last_counted_t = w.open_t;
        }
        if (w.unpaid && !w.flick) {
            // Opened at the stroke's start with nothing free: a charge back since pays for it.
            Bill(cfg);
            w.late = !w.unpaid;
            out.paid_late = !w.unpaid;
            out.empty = w.unpaid;
        }
        if (w.scrape_heavy && !w.unpaid) out.scrape_spent = true;
        // A wound-up heavy that registered as one starts the next one's wait (heavy_cooldown_s):
        // not one the budget could not pay or made light, or a transform's flick. The classifier's
        // later light (it stopped short of the arc) does not give it back when the hand had the
        // weapon's heavy speed: its hits land in the first milliseconds, as the heavy (the
        // 2026-11-02 headset log: two short heavy chops that hit 1 ms after their open, the next
        // heavy 1.8 and 2.6 s later). Given back: by the game's stamina making it light before it
        // opens (ResolveLightAttack), and by a light verdict on a swing that never had the force
        // (`wait_back`: no hit of it was a heavy's).
        if (w.kind == MoveKind::Heavy && !w.armed && !w.unpaid && !w.flick && !w.wait_back &&
            heavy_serial != w.serial) {
            heavy_prev_t = last_heavy_t;
            last_heavy_t = t;
            heavy_serial = w.serial;
            heavy_cooldown_s = cfg.heavy_cooldown_s;
        }
    }

    // The window that started the heavy's wait was made light by the game's stamina before its
    // attack opened (ResolveLightAttack), or judged light without ever having a heavy's force
    // (Window::wait_back): the wait is as it was before it.
    void GiveBackHeavy(std::uint32_t serial) {
        if (serial != 0 && heavy_serial == serial) {
            last_heavy_t = heavy_prev_t;
            heavy_serial = 0;
        }
    }

    static bool HandTrackingLost(const TrackerInput& in, unsigned stroke) {
        if (!stroke) return !in.hand_tracked;
        return (in.stroke == stroke && (!in.hand_tracked || in.stroke_hand_lost)) ||
               (!in.stroke && !in.hand_tracked) ||
               (in.kind_stroke == stroke && in.result_hand_lost);
    }

    // The hand's peak for a heavy's force: its own stroke's alone. While the classifier is in
    // that stroke: the hand's speed now and the stroke's peak so far (a hand whose tracking was
    // lost in it is taken as fast enough); at its commit, when the classifier may have moved on:
    // the committed stroke's own peak. Another stroke's motion is not this swing's force: a fast
    // way back must not make a gentle swing's late hit a heavy's, or its trigger heavy a real
    // swing (found by a code review, 2026-12-01). A window with no stroke of its own takes the
    // hand as it is.
    // `carried`: a whip's window that takes later lashes in (TrackerConfig::contact_hold): a
    // later lash is its own once it commits (the swing gate's own tests: a way back, which the
    // classifier stops calling a recovery from 3 m/s, never does), and from then on for as long
    // as the classifier is still in it (`lash`: Window::lash_stroke, the newest lash taken in).
    // The commit comes early in a stroke, as the hand passes the swing gate's speed: its peak at
    // that moment alone left a hard lash after a gentle first one under the trigger's floor.
    static float ForcePeak(const TrackerInput& in, unsigned stroke, bool carried,
                           unsigned lash = 0) {
        if (stroke == 0) {
            return in.hand_speed;
        }
        float peak = 0.0f;
        if (in.stroke == stroke || (carried && lash != 0 && in.stroke == lash)) {
            peak = std::max(in.hand_speed, in.stroke_hand_peak);
            if (in.stroke_hand_lost) {
                peak = std::max(peak, std::max(in.heavy_speed, in.armed_speed));
            }
        }
        if (in.fired && (in.fired_stroke == stroke || carried)) {
            peak = std::max(peak, in.fired_hand_peak);
        }
        return peak;
    }

    void Close(TrackerOutput& out, const char* why) {
        w.open = false;
        w.close_t = t;
        w.why = why;
        w.aborted = !w.committed;
        out.closed = true;
        out.aborted = w.aborted;
        ComboBudget& paid = w.rakuyo_rear ? rear_budget : Pool();
        const bool unhit = !w.hit && w.charges > 0;
        if (w.aborted && unhit && paid.Refund(Key(w.serial), Clock())) {
            // Not a swing (a wind-up, a reach, a gesture): its charges come back.
            w.charges = 0;
            w.left = static_cast<std::uint8_t>(paid.Available(Clock()));
            out.refunded = true;
        } else if (refund_misses && w.committed && unhit && !w.flick && !w.keep_charges) {
            // A swing that hit nothing (BudgetConfig::miss_refund): its charges come back, so the
            // next swing registers. Kept a moment for a late hit report (Step).
            const std::uint8_t held = w.charges;
            double used = -1.0;
            const bool returned = paid.Refund(Key(w.serial), Clock(), &used);
            if (used >= 0.0) {
                // A free slot, else the oldest.
                MissRefund* slot = &misses[0];
                for (MissRefund& m : misses) {
                    if (m.serial == 0) {
                        slot = &m;
                        break;
                    }
                    if (m.t < slot->t) {
                        slot = &m;
                    }
                }
                *slot = {w.serial, held, w.refill_s, t, used, w.rakuyo_rear};
                w.charges = 0;
                w.left = static_cast<std::uint8_t>(paid.Available(Clock()));
                out.refunded = returned;
                out.miss_refunded = returned;
            }
        }
        if ((w.aborted || w.unpaid) && !w.hit && charge_used == Charge::None &&
            charge_trigger_down) {
            charge_hold += charge_hold_used; // (opened before the trigger had armed anything)
        } else if ((w.aborted || w.unpaid) && !w.hit && charge_used != Charge::None) {
            // A wind-up the gate refused (or a swing the budget could not pay) does not use up
            // the trigger's charge: the strike does. Still held through it: nor does it restart
            // the full charge's build-up.
            // (Let go inside it: the charge it had, kept from now as from a release.)
            charge = std::max(charge, charge_used);
            if (charge_trigger_down) {
                charge_hold += charge_hold_used;
            } else {
                released_t = t;
            }
        }
        charge_used = Charge::None;
        charge_hold_used = 0.0f;
    }

    // The budget this tracker pays from (PayFrom), its clock, and a window's key in it: a pooled
    // tracker's serials get the top bit (the owner's own never get that high).
    static constexpr std::uint32_t PooledKey = 0x80000000u;
    ComboBudget& Pool() {
        return pool != nullptr ? pool->budget : budget;
    }
    const ComboBudget& Pool() const {
        return pool != nullptr ? pool->budget : budget;
    }
    double Clock() const {
        return pool != nullptr ? pool->bt : bt;
    }
    std::uint32_t Key(std::uint32_t s) const {
        return pool != nullptr ? s | PooledKey : s;
    }

    Window w{};
    std::uint32_t previous_completed{};
    // The windows whose charges came back because they hit nothing, waiting MissLateHitS for a
    // late hit (Close; serial 0: a free slot).
    struct MissRefund {
        std::uint32_t serial{0};
        std::uint8_t charges{0};
        float refill_s{0.0f};
        float t{0.0f}; // when it ended (tracker clock)
        double used{}; // when it was billed (shared budget clock)
        bool rear{};
    };
    std::array<MissRefund, MissPending> misses{};
    // Window `serial`, given back as a miss, was judged light after: a late hit pays a light's.
    void RebillMiss(std::uint32_t serial, float refill_s) {
        for (MissRefund& m : misses) {
            if (m.serial != 0 && m.serial == serial) {
                m.charges = 1;
                m.refill_s = refill_s;
            }
        }
    }
    bool refund_misses{false}; // BudgetConfig::miss_refund, from the last Step / Open*
    std::uint32_t serial{0};
    float t{0.0f};
    float last_counted_t{-10.0f};
    MoveKind last_counted_kind{MoveKind::Light}; // the kind of that window (flurry_s)
    float last_heavy_t{-1000.0f};                // the last wound-up heavy's commit (cooldown)
    float heavy_prev_t{-1000.0f};                // ... the one before it (GiveBackHeavy)
    std::uint32_t heavy_serial{0};               // the window that set last_heavy_t
    float heavy_cooldown_s{0.0f};                // its wait (HeavyCooling)
    bool w_counted{false};
    float w_peak{0.0f};
    float slow{0.0f};
    PoweredMove powered_move{PoweredMove::Discharge};
    bool draw_free_{false}; // (OpenPowered: the quick draw's window is not billed)
    unsigned draw_stroke{}; // a delayed verdict after a draw or rear strike cannot attack twice
    unsigned onset_stroke{0};
    unsigned contact_covered_stroke{0};
    unsigned refused_stroke{0}; // the stroke the swing detector turned down (0: none)
    unsigned recovery_stroke{0}; // the last stroke the classifier called a way back (0: none)
    Charge charge{Charge::None};
    Charge charge_used{Charge::None}; // the charge the open window used up
    float charge_hold_used{0.0f};     // ... and the hold it restarted (a swing with the trigger held)
    bool charge_trigger_down{false};
    float charge_hold{0.0f};
    float released_t{-10.0f};
    ComboBudget budget{};
    ComboBudget rear_budget{}; // independent, one light follow-up at the joined blade pace
    double bt{0.0}; // the budget's clock (s)
    WindowTracker* pool{nullptr}; // PayFrom: the tracker whose budget this one pays from
    float hold_ago{-1.0f};        // TrackerInput::hold_ago, this step's ...
    float hold_s{0.15f};          // ... and TrackerConfig::hold_s
    float flick_t{-10.0f}; // the newest transform flick's squeeze (tracker clock)
    float flick_attach{0.35f};
    MoveKind w_top{MoveKind::Charged};
    float w_refill_mult{1.0f}; // the window's refill factor (a quick weapon's third charge)
    float w_light_pace{0.0f};  // TrackerInput::light_pace at the window's opening
    std::array<float, 3> w_recover{RecoverSeconds(MoveKind::Light), RecoverSeconds(MoveKind::Heavy),
                                   RecoverSeconds(MoveKind::Charged)};
};

// ---- The telegraph: enemies may read a big swing ------------------------------------------------
//
// A physical swing plays no attack animation, so by itself it gives the enemies nothing to read.
// The game tells its AIs about an attack in two messages, both sent when a vanilla attack starts
// (core/vr/bloodborne_melee.cpp): "the target attacks" (PlayerIns vt+0x440, AI message 0: the AI's
// FindAttack interrupt 0.2-0.7 s later, which input-reading enemies answer with a step, a guard or
// a counter) and "parry timing" (vt+0x448, message 7: INTERUPT_ParryTiming). melee_telegraph=heavy
// sends them for the swings a player can see coming: a wind-up (the blade raised, cocked back or
// taken out wide over melee_telegraph_arc_deg in one stroke), a strike that starts wound up or is
// trigger-armed (heavy / charged), a long one (its window still open after melee_telegraph_long_s)
// and a wide one (the stroke sweeping the classifier's heavy arc). A quick light flick from guard
// never tells (a deliberate small advantage). `all`: every swing tells, as every vanilla attack
// does; `off`: none. One telegraph covers the swing it announces: no other for TelegraphGap and
// while that swing's window is still open (a vanilla attack chain notifies once, and re-arming the
// AI's reaction timer every few frames would keep it from ever firing).

enum class TelegraphMode : std::uint8_t { Off, Heavy, All };

inline const char* TelegraphModeName(TelegraphMode m) {
    switch (m) {
    case TelegraphMode::Off:
        return "off";
    case TelegraphMode::Heavy:
        return "heavy";
    case TelegraphMode::All:
        return "all";
    }
    return "?";
}

struct TelegraphConfig {
    TelegraphMode mode{TelegraphMode::Heavy};
    float windup_arc{60.0f * Deg}; // rad: a wind-up stroke this long (melee_telegraph_arc_deg)
    float wide_arc{140.0f * Deg};  // rad: a strike sweeping this much (the classifier's heavy arc)
    float long_s{0.40f};           // a window still open after this long (melee_telegraph_long_s)
    float gap_s{0.80f};            // TelegraphGap: no new telegraph sooner
};

struct TelegraphInput {
    float dt{0.0f};
    bool swings{false}; // swings may attack now, and are the game's attack (physical)
    // The classifier this frame (core/vr/swing_detector.h).
    bool stroke_live{false};
    unsigned stroke{0};
    const char* windup{nullptr}; // the stroke takes the blade away from the front (a wind-up)
    float stroke_arc{0.0f};      // rad, swept so far
    float blade_angle{0.0f};     // rad, the blade from horizontal-forward now
    bool wound_up{false};        // the weapon is held wound up (WoundUpPose)
    // The window after this frame's WindowTracker::Step.
    const Window* window{nullptr};
    bool opened{false}; // it opened this frame
    bool spin{false};   // ... as a spun whip's revolution (OpenRevolution): a wide swing
};

struct TelegraphOutput {
    bool fire{false};
    const char* why{""}; // a static string
};

class TelegraphTracker {
public:
    void Reset() {
        active = false;
        covers = 0;
        pose_prev = false;
        swings_prev = false;
    }

    TelegraphOutput Step(const TelegraphInput& in, const TelegraphConfig& cfg) {
        t += std::clamp(in.dt, 0.0f, 0.1f);
        const Window* w = in.window;
        const bool open = w != nullptr && w->open;
        if (open && w->serial != seen_serial) {
            seen_serial = w->serial;
            seen_open_t = t;
        }
        // Raised slowly (no stroke): a stroke's own follow-through ending out wide is not one.
        const bool pose_entered =
            in.wound_up && !pose_prev && swings_prev && !in.stroke_live && !open;
        pose_prev = in.wound_up;
        swings_prev = in.swings;
        if (cfg.mode == TelegraphMode::Off || !in.swings) {
            active = false;
            covers = 0;
            return {};
        }
        if (active) {
            // A telegraph made before its swing's window covers the next one to open.
            if (covers == 0 && open && seen_open_t >= fired_t) {
                covers = w->serial;
            }
            const bool covered_open = covers != 0 && open && w->serial == covers;
            if (t - fired_t >= cfg.gap_s && !covered_open) {
                active = false;
                covers = 0;
            } else {
                return {};
            }
        }
        const char* why = nullptr;
        // A wind-up takes the blade high, back or out wide (WindupPoseAngle from the front): the
        // weapon brought back up to guard after a chop is not one.
        if (in.stroke_live && in.windup != nullptr && in.stroke_arc >= cfg.windup_arc &&
            (in.wound_up || in.blade_angle >= WindupPoseAngle)) {
            why = in.windup[0] == 'r'   ? "a wind-up (raised)"
                  : in.windup[0] == 'c' ? "a wind-up (cocked back)"
                                        : "a wind-up (out wide)";
        } else if (pose_entered) {
            why = "the weapon raised into a wound-up hold";
        } else if (in.opened && open && w->kind != MoveKind::Light) {
            why = w->kind == MoveKind::Charged ? "a charged swing" : "a heavy swing";
        } else if (in.opened && open && in.spin) {
            why = "a whip spin (a wide swing)";
        } else if (open && t - seen_open_t >= cfg.long_s) {
            why = "a long swing";
        } else if (open && in.stroke_live && in.stroke == w->stroke &&
                   in.stroke_arc >= cfg.wide_arc) {
            why = "a wide swing";
        } else if (cfg.mode == TelegraphMode::All && in.opened && open) {
            why = "a swing";
        }
        if (why == nullptr) {
            return {};
        }
        active = true;
        fired_t = t;
        covers = open ? w->serial : 0;
        return {true, why};
    }

private:
    float t{0.0f};
    bool active{false};
    float fired_t{-10.0f};
    std::uint32_t covers{0}; // the window the telegraph announced (0: the next one to open)
    std::uint32_t seen_serial{0};
    float seen_open_t{0.0f}; // when the newest window was first seen open
    bool pose_prev{false};
    bool swings_prev{false};
};

// ---- The game's side: one attack per window ----------------------------------------------------

enum class LatchStep : std::uint8_t {
    Idle,    // nothing to do this frame
    Wait,    // a new window waits (the visceral check first)
    Create,  // call InvokeAttack: creates the attack (stamina, a new hit list)
    Refresh, // call it again: keeps it alive this frame
    End,     // stop calling: the game ends it this frame
    Deny,    // a new window the gates refuse
};

inline const char* LatchStepName(LatchStep s) {
    switch (s) {
    case LatchStep::Idle:
        return "idle";
    case LatchStep::Wait:
        return "wait";
    case LatchStep::Create:
        return "create";
    case LatchStep::Refresh:
        return "refresh";
    case LatchStep::End:
        return "end";
    case LatchStep::Deny:
        return "deny";
    }
    return "?";
}

struct LatchState {
    std::uint32_t serial{0}; // the window served (or the last one)
    bool active{false};      // our attack is alive
    bool done{false};        // this window is over (ended, denied, a gap): never again
    std::uint32_t frames{0}; // game frames it has been alive
    std::uint32_t waited{0}; // game frames a new window has waited (Wait)
    bool waiting_for_payment{false};
};

struct LatchInput {
    bool have{false}; // a window was published (and is fresh)
    std::uint32_t serial{0};
    bool open{false};
    bool stale{false}; // closed long ago (a window from before a load or a stall)
    bool gates{false}; // everything allows an attack now
    bool ready{true};  // the visceral check saw this window (else wait up to max_wait)
    std::uint32_t min_frames{2};
    std::uint32_t max_wait{2};
    bool paid{true}; // false: wait for the combo budget, without the ready/max_wait timeout
};

inline LatchStep StepLatch(LatchState& s, const LatchInput& in) {
    if (!in.have) {
        if (s.active) {
            s.active = false;
            s.done = true;
            return LatchStep::End;
        }
        return LatchStep::Idle;
    }
    if (in.serial != s.serial) {
        // A new window: the old attack (if any) ends by not being called again (its slot is not
        // refreshed: the game ends it this frame); the new one uses the other slot.
        s = {};
        s.serial = in.serial;
        if (in.stale || (!in.open && in.min_frames == 0)) {
            s.done = true;
            return LatchStep::Idle;
        }
    }
    if (s.done) {
        return LatchStep::Idle;
    }
    if (!s.active) {
        if (in.stale && s.waiting_for_payment) {
            s.done = true;
            return LatchStep::Idle;
        }
        if (!in.ready && s.waited < in.max_wait) {
            ++s.waited;
            return LatchStep::Wait;
        }
        if (!in.gates) {
            s.done = true;
            return LatchStep::Deny;
        }
        if (!in.paid) {
            s.waiting_for_payment = true;
            return LatchStep::Wait;
        }
        s.waiting_for_payment = false;
        s.active = true;
        s.frames = 1;
        return LatchStep::Create;
    }
    if (!in.gates || !in.paid) {
        s.active = false;
        s.done = true; // a gap ends it for good: never a second attack (stamina, hit list)
        return LatchStep::End;
    }
    if (in.open || s.frames < in.min_frames) {
        ++s.frames;
        return LatchStep::Refresh;
    }
    s.active = false;
    s.done = true;
    return LatchStep::End;
}

// ---- The swing buffer (vr.ini swing_buffer_ms) ------------------------------------------------
//
// A new swing the gates refuse only because the game takes no attack yet (a kept stagger's attack
// window about to open: MeleeBody::attack_wait) waits up to `buffer_ns` for it (the latch's Wait),
// as the game buffers R1 and as the gun (gun_buffer_ms) and the transform (transform_buffer_ms)
// wait: the moment the game takes attacks again its attack opens on the swing still under way
// (the motion went on; its damage starts then). Past the time, once the swing's window has closed,
// or for any other refusal (a menu, a grab, a cinematic, death, the game's arm...): refused as
// before, with the deny tick. A swing already attacking is never held (a gap still ends it).
struct SwingBuffer {
    std::uint32_t serial{0};  // the window held (0: none yet)
    std::int64_t since_ns{0}; // when it was first held
    // Whether window `window` waits this tick. `pending`: its attack is neither created nor
    // refused yet; `only_wait`: the gates' one refusal is "the game takes no attack yet".
    bool Hold(std::uint32_t window, bool pending, bool only_wait, bool open, std::int64_t now,
              std::int64_t buffer_ns) {
        if (!pending || !only_wait || !open || buffer_ns <= 0) {
            return false;
        }
        if (window != serial) {
            serial = window;
            since_ns = now;
        }
        return now - since_ns < buffer_ns;
    }
    // How long window `window` has been held (0: never).
    std::int64_t HeldNs(std::uint32_t window, std::int64_t now) const {
        return serial != 0 && window == serial ? now - since_ns : 0;
    }
};

// ---- A flick mid-swing: the stroke becomes the transform attack ---------------------------------
//
// The weapon-only transform (core/vr/transform.h) snaps the weapon into its other form when the
// right grip is squeezed during a swing or with the hand moving (a flick). The window of that
// stroke ends its old-form attack as the switch is handed to the game (before the old part's
// dummies leave the blade) and, once the new form is in the hand, opens the game's own transform
// attack (core/vr/melee_moves.h TransformMoves) for the rest of the window: its damage, poise and
// hit capsule on the new form's blade, one new hit list.
//
// FlickJoins: whether window `window` is the flick's stroke: open at the squeeze, or opened while
// the transform had not switched yet, or within `attach_ns` of the squeeze (the stroke's start
// came a moment after the squeeze).
struct FlickJoinInput {
    bool enabled{false};      // physical melee, the transform's flick on
    std::uint32_t window{0};  // the newest window (0: none)
    bool open{false};         // ... open now
    std::int64_t open_ns{0};  // when it opened (steady clock, the presenter's = the game's)
    std::int64_t close_ns{0}; // when it closed (0: open)
    std::uint32_t run{0};     // the newest transform run (0: none)
    bool run_active{false};
    bool switched{false};     // its form switch happened
    std::int64_t press_ns{0}; // its squeeze
    std::int64_t now{0};
    std::int64_t attach_ns{350'000'000};
    std::int64_t max_age_ns{1'500'000'000}; // a run this old joins nothing
};

inline bool FlickJoins(const FlickJoinInput& in) {
    if (!in.enabled || in.window == 0 || in.run == 0 || in.now - in.press_ns > in.max_age_ns) {
        return false;
    }
    if (in.close_ns != 0 && in.close_ns < in.press_ns) {
        return false; // over before the squeeze
    }
    if (in.open_ns <= in.press_ns) {
        return true; // open at the squeeze
    }
    // Opened after it: while the transform had not switched yet, or right after the squeeze.
    return (in.run_active && !in.switched) || in.open_ns - in.press_ns <= in.attach_ns;
}

// ---- The blade's bite ---------------------------------------------------------------------------

// How much of the controller's motion the hunter's hand follows `since_s` after a hit: `depth` for
// `hold_s`, then back to 1 over `ease_s` (smoothstep). 1 = no bite.
inline float BiteFollow(float since_s, float hold_s, float ease_s, float depth) {
    if (since_s < 0.0f) {
        return 1.0f;
    }
    if (since_s < hold_s) {
        return depth;
    }
    if (ease_s <= 0.0f || since_s >= hold_s + ease_s) {
        return 1.0f;
    }
    return depth + (1.0f - depth) * Smoothstep(0.0f, 1.0f, (since_s - hold_s) / ease_s);
}

// ---- The stamina of a physical swing (melee_stamina_pct) ----------------------------------------
//
// A physical swing (light, heavy, charged, form B, a flick's transform attack, the physical whip)
// Light attacks cost `pct` percent (melee_stamina_pct, 80 by default) of what the game's own attack costs:
// - 1 .. 99: InvokeAttack's CreateAttack takes the row's full stamina, exactly as for the game's own
//   attack (down to -50), and in the same call all but pct% of that drop goes back (PartialSwing;
//   nothing reads the stamina in between, so the gauge only ever shows the pct% dip). A swing at 0
//   or below is refused ("no stamina"), as the game refuses its own; the regen is not paused (a
//   tenth of the cost with the game's whole pause would not feel like a tenth).
// - 100: the game's own cost; with `regen_pause` (melee_regen_pause) no stamina comes back for the
//   move's recovery.
// - 0: free. InvokeAttack runs with the game's own per-character no-stamina-consumption flag
//   (ChrData +0x200 bit 0x80, which every stamina subtraction of the game checks) set for the call
//   and put back after it, so no cost is created at all; nothing is refused for stamina and the
//   regen is never paused. Should the stamina still drop (the flag's bytes did not match), the
//   value before goes back in the same call: the gauge never dips.
// Dodges, sprint, jumps, the gun and the game's own canned attacks are not physical swings and keep
// the game's stamina either way.
struct SwingStamina {
    int pct{100};            // the share of the game's cost a swing pays (0 .. 100)
    bool charge{true};       // InvokeAttack may take the row's stamina (pct > 0; else the flag)
    bool refuse_empty{true}; // a swing at 0 or below is refused (pct > 0)
    bool regen_pause{true};  // the regen paused for the move's recovery (pct 100 only)
};

constexpr SwingStamina SwingStaminaOf(int pct, bool regen_pause) {
    const int p = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    return {p, p > 0, p > 0, p >= 100 && regen_pause};
}
constexpr SwingStamina AttackStaminaOf(MoveKind kind, int light_pct, bool regen_pause) {
    return SwingStaminaOf(kind == MoveKind::Light ? light_pct : 100, regen_pause);
}

// (A bool would be 0 or 1 percent: the old melee_stamina=1 is 100, see MeleeSettings::stamina_pct.)
SwingStamina SwingStaminaOf(bool, bool) = delete;

// How long the stamina regen stays paused after a swing that the game made (s). A swing at the
// game's full cost: the move's own recovery `recover_s` (`rule.regen_pause`). A light swing that
// pays a share of the cost (1 .. 99%): a short pause `light_s` (melee_light_regen_pause_s, never
// longer than the recovery), so that light swings one after the other run the gauge down as the
// game's do (the user, 2026-12-08: players said "attacking uses almost no stamina": at about 42
// stamina a second coming back, a 16 point light every half second never emptied the gauge).
// Nothing for a free swing (0%), or with melee_regen_pause off (`pause_on`).
constexpr float RegenPauseSeconds(const SwingStamina& rule, bool pause_on, MoveKind kind,
                                  float recover_s, float light_s) {
    if (rule.regen_pause) {
        return recover_s;
    }
    if (!pause_on || !rule.charge || rule.pct >= 100 || kind != MoveKind::Light ||
        !(light_s > 0.0f)) {
        return 0.0f;
    }
    return light_s < recover_s ? light_s : recover_s;
}

// One hand's swing pause of the regen. A swing that the game opened and that then never
// committed (aborted: the hand only moved the weapon) gives its stamina back and part of its
// pause: it pauses the regen for AbortedSwingPauseShare of its own time from when it opened (the
// user, 2026-12-12: "only pause for half 50% the time of the regen? so it isn't fully
// trivialized"; 2026-12-14: "can we make that 45%?"; it gave all of it back before, a code
// review 2026-12-08), and the pause of a swing before it runs on.
inline constexpr float AbortedSwingPauseShare = 0.45f;
struct SwingRegenPause {
    float left{0.0f};     // s
    float prev{0.0f};     // what was left before the last swing opened, run down with it
    float own{0.0f};      // what is left of the last swing's own pause, run down with it
    float own_full{0.0f}; // the last swing's own pause, whole

    constexpr void Open(float seconds, bool replace = false) {
        prev = left;
        own = own_full = seconds > 0.0f ? seconds : 0.0f;
        left = replace || seconds > left ? seconds : left;
    }
    constexpr void Abort() {
        // (Half its time from its opening: what of that is still to come, or what ran before.)
        const float kept = own - own_full * (1.0f - AbortedSwingPauseShare);
        left = kept > prev ? kept : prev;
        own = own_full = 0.0f;
    }
    // Final verdict only. Count the light pause from the original opening, preserving any
    // earlier recovery. A late verdict must never restart or lengthen this swing's pause.
    constexpr void FinishDowngrade(MoveKind kind, bool confirmed_light, bool strong_contact,
                                   float light_s) {
        if (kind != MoveKind::Heavy || !confirmed_light || strong_contact || own_full <= 0.0f) {
            return;
        }
        const float excess = std::max(own_full - light_s, 0.0f);
        left = std::max(prev, own - excess);
        own = own_full = 0.0f;
    }
    constexpr void Tick(float dt) {
        left = left > dt ? left - dt : 0.0f;
        prev = prev > dt ? prev - dt : 0.0f;
        own = own > dt ? own - dt : 0.0f;
    }
    constexpr bool On() const {
        return left > 0.0f;
    }
};

// The short pause by the weapon's size (the user, 2026-12-08: "340ms for small weapons, 430ms for
// medium weapons, 680ms for large weapons"), read from the game's own light of the weapon in its
// form (its WeaponPace). Small: it recovers in under 0.6 s (the Saw Cleaver and Saw Spear folded,
// the Blade of Mercy, the Threaded Cane, the Beast Claw). Medium: 0.6 to 0.9 s (the Chikage, the
// short Hunter Axe, the Kirkhammer's sword, the saws unfolded, the Church Pick). Large: 0.9 s or
// more (the Kirkhammer's hammer 1.13 s, Ludwig's greatsword 1.0, the long Hunter Axe 0.97,
// Logarius' Wheel, the Amygdalan Arm, the Boom Hammer, the Bloodletter's flail, the Whirligig's
// saw, the Moonlight Sword's sword form).
inline constexpr float MediumLightRecoverS = 0.60f;
inline constexpr float LargeLightRecoverS = 0.90f;
constexpr float LightRegenPauseFor(float light_recover_s, float small_s, float medium_s,
                                   float large_s) {
    return light_recover_s >= LargeLightRecoverS    ? large_s
           : light_recover_s >= MediumLightRecoverS ? medium_s
                                                    : small_s;
}
// The weapons that are small in both forms whatever their recovery (the user, 2026-12-08:
// "Reiterpallasch = small, always. rakuyo/blade of mercy = small always -- (even transformed)").
constexpr bool AlwaysSmallWeapon(std::int32_t variation) {
    return variation == 400 || variation == 1010 || variation == 2700;
}
// Classify the equipped form once, using the same thresholds as light stamina recovery.
struct StreakProfile {
    StreakSize size{StreakSize::Small};
    float large_recovery_s{};
};

inline StreakProfile StreakFor(std::int32_t variation, bool form_b) {
    if (AlwaysSmallWeapon(variation)) return {};
    const float seconds = PaceRecover(FindPace(variation), form_b, MoveKind::Light);
    if (seconds >= LargeLightRecoverS) return {StreakSize::Large, seconds};
    if (seconds >= MediumLightRecoverS) return {StreakSize::Medium, 0.f};
    return {};
}

constexpr float LightRegenPauseOf(std::int32_t variation, float light_recover_s, float small_s,
                                  float medium_s, float large_s) {
    return AlwaysSmallWeapon(variation)
               ? small_s
               : LightRegenPauseFor(light_recover_s, small_s, medium_s, large_s);
}

// The whips' stamina pause after a light is a little shorter (the user, 2026-12-14: "lessen the
// stamina pause regen for whips (slightly)... so they are a bit more fun to use? just a tiny
// bit"): the Beast Cutter in both forms and the Threaded Cane's whip form, WhipLightPauseShare of
// what their size gives them.
inline constexpr float WhipLightPauseShare = 0.85f;
constexpr bool WhipLightPause(std::int32_t variation, bool form_b) {
    return variation == 2400 || (variation == 2200 && form_b);
}

// The right hand's light recovery, both for an actual light and a provisional heavy.
// Full-cost lights and physical chain lashes keep their native pause rules (a whip's a little
// shorter, WhipLightPause).
inline float RightLightPause(const MeleeSettings& ms, const SwingStamina& rule,
                             std::int32_t variation, bool form_b, float lash_s) {
    if (!ms.regen_pause || !rule.charge) {
        return 0.0f;
    }
    const float whip = WhipLightPause(variation, form_b) ? WhipLightPauseShare : 1.0f;
    if (rule.regen_pause) {
        const float pause = lash_s > 0.0f ? lash_s : RecoverSeconds(MoveKind::Light);
        return whip * BeastClaw::LightPause(pause, variation, form_b);
    }
    const float own = PaceRecover(FindPace(variation), form_b, MoveKind::Light);
    const float light = LightRegenPauseOf(variation, own, ms.light_regen_pause_s,
                                          ms.light_regen_pause_medium_s,
                                          ms.light_regen_pause_large_s);
    return whip * BeastClaw::LightPause(
        RegenPauseSeconds(rule, true, MoveKind::Light, own, light), variation, form_b);
}

// The extra wait of a swing's charges (BudgetConfig::extra_s; the user, 2026-12-13: "add 20ms
// delay for the swing budget for all weapons? (and 30ms for the big ones) ... (to make it a tiny
// bit harder)"): `extra_ms` for every weapon, `large_ms` for a large one, sized as the stamina
// pause's (its light swing recovers in LargeLightRecoverS or more in that form; never the
// AlwaysSmallWeapon ones).
constexpr float BudgetExtraMs(std::int32_t variation, float light_recover_s, float extra_ms,
                              float large_ms) {
    return LightRegenPauseOf(variation, light_recover_s, extra_ms, extra_ms, large_ms);
}

// The game's floor of the stamina (InvokeAttack's cost block clamps it to -50 .. max).
inline constexpr std::int32_t StaminaFloor = -50;

// pct% of a full cost: rounded to the nearest and at least 1 of a cost above 0 (10% of a 7 is 1:
// a partial swing is never free); nothing of a cost of 0 or at pct 0; the whole cost at 100.
constexpr std::int32_t PartialCost(std::int32_t full, int pct) {
    if (full <= 0 || pct <= 0) {
        return 0;
    }
    if (pct >= 100) {
        return full;
    }
    const std::int32_t part = (full * pct + 50) / 100;
    return part < 1 ? 1 : part;
}

// What a paying swing's InvokeAttack leaves (PartialSwing).
struct SwingPaid {
    std::int32_t stamina{0}; // the stamina to leave after the call
    std::int32_t full{0};    // the game's full cost of the call
    std::int32_t paid{0};    // what the swing pays of it (stamina before - `stamina`)
};

// The game took its full cost (`before` -> `after`); all but pct% of it goes back. The floor (-50)
// may have clipped the game's drop: then the row's own cost `row_cost` (BehaviorParam stamina) is
// the full one when it is larger. pct 100 = the game's own (`after`), pct 0 = nothing (`before`,
// as a free swing). Nothing taken (or the stamina rose meanwhile): left as it is.
constexpr SwingPaid PartialSwing(std::int32_t before, std::int32_t after, int pct,
                                 std::int32_t row_cost) {
    if (after >= before) {
        return {after, 0, 0};
    }
    std::int32_t full = before - after;
    if (after <= StaminaFloor && row_cost > full) {
        full = row_cost;
    }
    if (pct >= 100) {
        return {after, full, before - after};
    }
    std::int32_t left = before - PartialCost(full, pct);
    left = left < StaminaFloor ? StaminaFloor : left;
    return {left, full, before - left};
}

// Whether a swing is refused for the game's stamina now.
constexpr bool StaminaRefuses(const SwingStamina& s, std::int32_t stamina) {
    return s.refuse_empty && stamina <= 0;
}

// ChrData +0x200: the no-stamina-consumption bit, set for a free swing's InvokeAttack ...
inline constexpr std::uint8_t NoStaminaBit = 0x80;
constexpr std::uint8_t FreeSwingFlags(std::uint8_t flags) {
    return static_cast<std::uint8_t>(flags | NoStaminaBit);
}
// ... and after it the bit as it was before the call (the other bits as the call left them).
constexpr std::uint8_t RestoredFlags(std::uint8_t now, std::uint8_t before) {
    return static_cast<std::uint8_t>((now & ~NoStaminaBit) | (before & NoStaminaBit));
}

// The stamina a free swing's InvokeAttack leaves: never less than `before`.
constexpr std::int32_t FreeSwingStamina(std::int32_t before, std::int32_t after) {
    return after < before ? before : after;
}

} // namespace VR::Melee
