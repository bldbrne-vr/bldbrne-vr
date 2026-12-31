// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <cstdint>

#include "core/vr/beast_claw.h"
#include "core/vr/whip_moves.h"
#include "core/vr/whip_spin.h"

// Which wind-up rule (core/vr/swing_detector.h WindupFor) the weapon in each hand takes (the user,
// 2026-11-11: softer for everyone, softer still for the Amygdalan Arm's lash, none for the whips).
// Header-only and pure: tests/test_swing_arc.cpp.
namespace VR::Melee {

// The Kos Parasite's tendrils (the Milkweed rune's weapon; core/vr/trick_weapons.h
// KosRuneVariation, checked equal where both are in scope) and the Amygdalan Arm.
inline constexpr std::int32_t KosTendrilVariation = 3800;
inline constexpr std::int32_t AmygdalanArmVariation = 2500;

struct WindupWeapon {
    bool whip{false};     // no wind-up rule
    bool arm_lash{false}; // the Amygdalan Arm's lash: softer still
};

// The right hand: on the physical melee route only (`physical_melee`; on the R1 / R2 route a
// stroke's verdict presses the button, and a wind-up must not). Whips: the Threaded Cane's and the
// Beast Cutter's whip forms with physical whips (`physical_whips`), not the Cutter held compact by
// its trigger (a club then), and the Kos Parasite's tendrils in either form. The Arm: its form B
// with physical whips.
inline WindupWeapon RightWindupWeapon(std::int32_t variation, bool form_b, bool physical_melee,
                                      bool physical_whips, bool trigger) {
    if (!physical_melee) {
        return {};
    }
    const bool whip_form = physical_whips && form_b && VR::Whip::FindWhip(variation) != nullptr &&
                           !VR::Whip::CompactCutter(variation, form_b, physical_whips, trigger);
    return {whip_form || variation == KosTendrilVariation,
            physical_whips && form_b && variation == AmygdalanArmVariation};
}

// A whip's heavy (the user, 2026-12-01: "most of my attacks with the beast cutter (and even the
// crane whip) were considered as heavies"; "small swing = light. Wide swing = light, fast wide
// swing = heavy"): since the whips lost the wind-up rule (2026-11-11) a whip's wind-up is an
// attack itself, and a lash sweeps a heavy's arc with ease (half of all strokes in the user's
// recorded Cutter sessions passed the heavy test). So the Threaded Cane's and the Beast Cutter's
// whip forms need the hand FAST as well as the stroke wide: `whip_speed` (vr.ini
// whip_heavy_speed, m/s, the hand's peak from the head) in place of every weapon's `base`
// (2.5 m/s; seated 2.2: the same share less). Not the Kos tendrils. A `whip_speed` not above
// `base`: as every weapon.
// The Amygdalan Arm's lash (`arm_lash`: its form B with physical whips) has the same rule, a
// bit weaker: `arm_speed` (vr.ini whip_arm_heavy_speed, 7.8). The user, 2026-12-01: "the
// amygdala whip, I want to make it not do accidental heavies as well (same we did for beast
// cutter)", then "maybe we add the same rule but a bit weaker". The Arm keeps its wind-up rule
// (softer than every weapon's), so fewer of its strokes reach the heavy test to begin with.
inline constexpr float SeatedHeavySpeedShare = 2.2f / 2.5f;
// The whips' heavy speed for a weapon: the Beast Cutter's own when it has one (vr.ini
// whip_cutter_heavy_speed; 0: the whips'), else the whips' (whip_heavy_speed).
constexpr float WhipHeavySpeed(std::int32_t variation, float whips, float cutter) {
    return variation == 2400 && cutter > 0.0f ? cutter : whips;
}

constexpr float HeavySpeedFor(std::int32_t variation, bool whip, float base, float whip_speed,
                              bool seated, bool arm_lash = false, float arm_speed = 0.0f) {
    const bool lash = whip && (variation == 2200 || variation == 2400);
    const bool arm = arm_lash && variation == AmygdalanArmVariation;
    const float speed =
        (lash ? whip_speed : arm ? arm_speed : 0.0f) * (seated ? SeatedHeavySpeedShare : 1.0f);
    return (lash || arm) && speed > base ? speed : base;
}

// A rigid weapon's heavy takes real effort, its own for each weapon (the user, 2026-12-01: "Make
// effort count for every weapon. A heavy is wide and fast for that weapon ... a hammer needs less
// hand speed than a saw", then, shown a formula from each weapon's weight: "maybe we set the heavy
// thing not based on a formula but for each weapon separately"). Until then every weapon's heavy
// was wide and 2.5 m/s of hand, which any real swing passes (that night's wide swings were
// announced at 6 to 7 m/s): a wound-up wide sweep was a heavy however gently it was swung, and
// 72% of the transformed Kirkhammer's swings were.
// The hand's peak speed (from the head, m/s) a wide stroke needs with each weapon, its form A
// and its form B (0: none, as before), held in one hand. Set from the user's own headset session
// of that night (the hand's peak at each hit: with one hand 7 m/s at the median, 8 at the upper
// quarter, 9 the fastest): originally 8.5 for the lightest and 7.5 for the heaviest, in the order of how much each
// weighs to turn, so that a swing-made heavy is a hard swing, about one hit in five of that
// session (the user: "a heavy should be hard to happen (unless we actually hold the trigger then
// it's easy), it should feel exhilarating and with force"). 6.0 down to 3.5 at first (a formula
// from the weight), raised three times that day. The last four rows have no weight to go by.
// 2026-12-02 (the user, after a session of 5 heavies in 36 swings, his own numbers): the
// Kirkhammer's hammer 7.36 (7.4 before: 18.4 m/s two-handed); every other row as it was.
// 2026-12-03: the 8.5, 8.4 and 8.3 tiers now use 8.36, 8.20 and 8.05 at full arc.
// VR_SWING_LOG=1 prints each swing's hand speed beside it; every closed window's line has both.
// The whips' forms are not here (HeavySpeedFor, above); the Cane's and the Cutter's form B rows
// are for those forms without the physical whip, the Cutter's held compact too.
struct HeavySpeedRow {
    std::int32_t variation;
    float form_a, form_b;
};
inline constexpr HeavySpeedRow HeavySpeeds[] = {
    {200, 8.20f, 8.20f},  // Chikage
    {500, 8.20f, 7.9f},  // Hunter Axe
    {510, 8.20f, 7.7f},  // Burial Blade
    {700, 8.20f, 8.05f},  // Saw Cleaver
    {710, 8.20f, 8.20f},  // Saw Spear
    {800, 8.20f, 7.36f}, // Kirkhammer
    {810, 8.20f, 8.0f},  // Ludwig's Holy Blade
    {1000, 8.20f, 8.1f}, // Rifle Spear
    {1010, 8.20f, 8.36f}, // Reiterpallasch
    {1200, 8.1f, 8.1f}, // Logarius' Wheel
    {1300, 8.05f, 8.05f}, // Tonitrus
    {2200, 8.36f, 8.36f}, // Threaded Cane
    {2300, 8.20f, 8.36f}, // Beasthunter Saif
    {2400, 8.1f, 8.1f}, // Beast Cutter
    {2500, 7.6f, 8.0f}, // Amygdalan Arm
    {2600, 8.05f, 8.0f}, // Holy Moonlight Sword
    {2800, 8.0f, 8.0f}, // Boom Hammer
    {2900, 8.20f, 7.5f}, // Bloodletter
    {3000, 8.20f, 8.1f}, // Church Pick
    {3100, 8.05f, 7.5f}, // Whirligig Saw
    {3200, 8.20f, 0.0f}, // Simon's Bowblade (its bow has no heavy swing)
    {400, 8.36f, 8.36f},  // Blade of Mercy
    {2700, 8.36f, 8.36f}, // Rakuyo
    {1100, 8.05f, 8.05f}, // Stake Driver
    {BeastClaw::Variation, 8.36f, 8.36f},
};
constexpr float TableHeavySpeed(std::int32_t variation, bool form_b) {
    // Share only the motion threshold. Embrace keeps its own attack and recovery rows.
    if (form_b && variation == BeastClaw::Embrace)
        variation = BeastClaw::Variation;
    for (const HeavySpeedRow& row : HeavySpeeds) {
        if (row.variation == variation) {
            return form_b ? row.form_b : row.form_a;
        }
    }
    return 0.0f;
}
// With both hands on the weapon the swing is read at a point 30 cm up the blade, not at the hand
// (core/vr/two_hand_motion.h BladeLeverM): the push and pull of the two hands turn it, and that
// point moves about this many times as fast as one hand swinging alone (the same session: the
// Kirkhammer's hammer 12 to 20 m/s at its hits, 18 at the median).
inline constexpr float TwoHandLeverShare = 2.5f;
// The right hand's rigid weapon: its own speed times `scale` (vr.ini heavy_speed_scale: 1 as
// the table has it, 0 = off), seated the same share less, `lever` (both hands on it now) the
// lever point's share more; never under `base` (every weapon's 2.5 m/s, already the seated one
// if seated), which bare fists, the Kos tendrils and unknown weapons keep.
// The trigger's heavy still takes a real swing (vr.ini trigger_heavy_speed, 4.4 m/s of hand; the
// user, 2026-12-01: "it needs to be at least 4.6m/s otherwise it's a light", then 4.4): the speed asked of
// a swing armed by the trigger as a heavy, seated as a rigid weapon's own (nine in ten of the
// user's one-handed hits of that night's session had it; the charged attack is not asked). The
// same with both hands on the weapon, where the speed is read up the blade: a two-handed swing
// passes it with ease, and a two-handed thrust, which has no lever's gain, still can. 0: none.
constexpr float TriggerHeavySpeed(float speed, bool seated) {
    return speed > 0.0f ? speed * (seated ? SeatedHeavySpeedShare : 1.0f) : 0.0f;
}

constexpr float RigidHeavySpeed(std::int32_t variation, bool form_b, float base, float scale,
                                bool seated, bool lever = false) {
    const float speed = scale > 0.0f // (false if not a number)
                            ? TableHeavySpeed(variation, form_b) * scale *
                                  (seated ? SeatedHeavySpeedShare : 1.0f) *
                                  (lever ? TwoHandLeverShare : 1.0f)
                            : 0.0f;
    return speed > base ? speed : base;
}

// The left hand: a whip only with the Kos Parasite's form-B tendrils on it (no gun there); a gun or
// an off-hand blade has the general rule, whatever the right hand holds.
constexpr bool LeftWindupWhip(std::int32_t variation, bool form_b, bool left_gun) {
    return variation == KosTendrilVariation && form_b && !left_gun;
}

} // namespace VR::Melee
