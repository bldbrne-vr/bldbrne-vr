// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <iosfwd>
#include <string>

// Physical melee (core/vr/melee_window.h, core/vr/bloodborne_melee.h): its vr.ini keys. Parsed by
// VR::LoadSettings, which hands every key it does not know to ParseMeleeSetting, and written with
// the other defaults when vr.ini is created. Read-only after loading; `melee` is decided at install
// (a restart changes it).
namespace VR::Melee {

struct MeleeSettings {
    // physical: the swing is the attack (no attack animation; the game's own attack on the real
    // blade while it moves fast); vanilla: a swing presses the game's R1 / R2 as before (its canned
    // attack animation). Weapons or forms without physical moves (bow and gun forms; the whips
    // with whip=canned) keep R1 / R2 either way.
    bool physical{true};
    // onset: the window opens as the stroke starts (point-blank hits land) and must pass the swing
    // gate within 0.15 s; commit: it opens only once the swing gate passed (about 80-100 ms later).
    bool open_onset{true};
    bool visceral{true}; // every swing first tries the game's visceral / riposte / backstab
    // Physical viscerals (core/vr/visceral_thrust.h): the visceral is a THRUST of the right hand
    // (fast, forward along the blade, the blade hardly turning), not any swing; a swing at a
    // staggered enemy hits it normally. visceral_swing=1: a swing starts it too (as before).
    bool visceral_thrust{true};
    bool visceral_swing{false};
    // The heartbeat on the right hand when a visceral opens (a target you hit staggers within
    // 6 m): 0 off, 1 once, 2 every 1.1 s while it stays open (3 at most).
    int visceral_cue{1};
    // (1.5 / 10 / 45: the feel review of 2026-10-06; 1.8 / 12 / 37 missed tentative, seated and
    // lunging stabs, core/vr/visceral_thrust.h Config)
    float visceral_thrust_speed{1.5f}; // m/s: the hand's peak speed along the blade
    float visceral_thrust_cm{10.0f};   // cm: the hand's travel along the blade
    float visceral_thrust_align_deg{45.0f}; // deg: the motion this close to the blade's line
    // The interactive visceral (core/vr/visceral_pull.h; 2026-10-12, not yet tried in the game):
    // viscerals, ripostes and backstabs play in first person (whatever cinematic_visceral says),
    // and just before the rip the hunter and his target slow to x visceral_pull_speed with his
    // hand inside it, the enemy's heartbeat in your right hand. Drawing your hand back out (any
    // way but further in) drives the throw toward the rip, and the yank that completes the pull
    // (visceral_pull_cm, at visceral_pull_mps) tears it out: the game's own rip, held for
    // visceral_pull_impact_ms. visceral_pull_timeout_s releases automatically, with 80% damage.
    // The first throw of each animation plays through at full damage and teaches its rip time
    // (kept in visceral_pull_learned); visceral_pull_at_s > 0 holds every throw at that clip time
    // instead (s, before the lead).
    bool visceral_pull{true};
    // Tracked arms; just before the rip the world holds still until you pull (from the catch
    // on, no deadline but a 20 s safety, no penalty; visceral_pull_timeout_s is legacy only).
    bool visceral_freehand{true};
    float visceral_pull_speed{0.04f};
    float visceral_pull_lead_s{0.10f};
    float visceral_pull_at_s{0.0f};
    float visceral_pull_timeout_s{3.0f};
    float visceral_pull_catch_s{0.10f}; // the catch lasts at least this long
    float visceral_pull_entry_speed{1.15f};
    float visceral_pull_rip_speed{1.4f};
    float visceral_pull_recover_s{0.25f}; // clip time after actual damage: visual arm recovery
    float visceral_pull_cm{12.0f};
    float visceral_pull_mps{0.9f}; // the yank's peak speed (m/s)
    float visceral_pull_impact_ms{150.0f}; // the rip's slow-motion beat (0: none)
    std::string visceral_pull_learned{}; // "clip:seconds,..." (written by the game)
    // Damage x [0.75, 1.10] by the blade tip's speed (no full damage from a gentle tap) and, with
    // melee_budget=0, the swing cadence (down to 0.5: no more than the game's own damage per
    // second from flailing); 0 = the row's.
    bool speed_damage{true};
    // A weak arm (core/vr/melee_window.h WeakArm; the user, 2026-12-13: "penalize flicking
    // wrist... to make the game feel more fair", "build it with 3.0"): every one-handed hit of a
    // rigid weapon whose hand peaked under this (m/s; a wrist flick), whatever the attack (light,
    // heavy, charged, the Chikage's draw, a transform attack, a plunge that adds nothing), loses
    // damage down to the slow swing's 0.90, all of it at 2.2 m/s and below (the user, the same
    // day: "if we don't swing a lot, then we get penalized simple as that"); a light one also
    // never staggers (its hit reaction and knock-back off: the enemy's own move carries on).
    // Two-handed swings and whips keep theirs; the split blades' left hand has it too.
    // 0 = off (needs melee_speed_damage).
    float weak_arm_speed{3.0f};
    // The game's attack capsule radius x this (its 0.3-0.5 m hit 40 cm from the visible blade).
    float radius_scale{0.7f};
    // ... and never more than the blade's own reach off the capsule axis (from the weapon's model)
    // + this margin (a thin sword 0.12 m instead of 0.28; core/vr/melee_window.h SwingRadius).
    bool radius_fit{true};
    float radius_margin_cm{10.0f};
    bool haptics{true};     // the hit thump, the wall clank, the window tick, the charge buzz
    bool bite{true};        // the blade bites: the hand lags the controller for a moment on a hit
    bool whoosh{true};      // the weapon's swing sound at the commit
    bool trail{true};       // the blade trail effect while the window is open
    // Time from the trigger press to the full-charge cue. The heavy tick has its own timer.
    static constexpr float DefaultChargeS = 1.46f;
    float charge_s{DefaultChargeS};
    bool charge_135_seen{false};
    bool charge_148_seen{false};
    bool charge_146_seen{false};
    bool UsesOldChargeDefault() const {
        if (charge_148_seen) return charge_s == 1.48f;
        return charge_s == (charge_135_seen ? 1.35f : 1.25f);
    }
    // A swing begun while a kept stagger (or, with dodge_attack=0, a dodge) has not yet handed
    // the attack back waits this long for the game's attack window, then opens its attack on the
    // swing under way (core/vr/melee_window.h SwingBuffer); later: refused (the deny tick). 0 =
    // refused at once (as before).
    float swing_buffer_ms{150.0f};
    // melee_stamina_pct (core/vr/melee_window.h SwingStaminaOf, PartialSwing): the hunter's
    // light physical swings (including form B and the physical whip) cost this percent of the game's own cost for the same attack: the game takes its row's
    // stamina and all but this share goes back in the same call (the gauge dips by the share
    // only; at least 1 of a cost above 0), a swing at 0 or below is refused as the game's own, no
    // regen pause. Heavy/charged attacks always pay 100%; insufficient stamina selects a light.
    // The default is 80%. 100 = the game's cost (melee_regen_pause too);
    // 0 = free (the game's no-stamina-consumption flag held for the call, never refused). Dodges,
    // sprint, jumps, the gun and the game's own canned attacks (melee=vanilla, R1 / R2 forms) keep
    // the game's stamina. The old melee_stamina=1 still means 100 (a melee_stamina_pct line wins);
    // melee_stamina=0, the old default every written vr.ini carries, leaves this as it is.
    int stamina_pct{80};
    bool regen_pause{true}; // no stamina regen just after a swing (as the game's own attack;
                            // full-cost light attacks and all heavy/charged attacks)
    // melee_light_regen_pause_s: the short regen pause after a light swing that pays a share of
    // the game's cost (melee_stamina_pct 1 .. 99; core/vr/melee_window.h RegenPauseSeconds).
    // 0 .. 1 s; 0 = none (as before 2026-12-08). Off with melee_regen_pause=0.
    // That one is a small weapon's; melee_light_regen_pause_medium_s and
    // melee_light_regen_pause_large_s: a medium and a large weapon's (LightRegenPauseFor).
    // 340 / 430 / 780 ms (the user, 2026-12-20: "I feel like I run out of stamina too often...
    // make the stamina regen like 10ms less (just 10ms)"); 350 / 440 / 790 ms (the user, 2026-12-13: "big heavy weapons (eg kirkhammer transformed,
    // ludwig's holy blade transformed etc) add +80ms of stamina regen pause"; 350 / 440 / 710 earlier
    // that day: "up stamina pause regen for all weapons by 20ms
    // more (and for large/heavy weapons by 50ms more?)"; 330 / 420 / 660 from 2026-12-10: "lower
    // it by 10ms across the board", then "660ms for large please"; 340 / 430 / 680 from
    // 2026-12-08). regen_10ms_seen: a vr.ini written before 12-10 carries the first three, moved
    // once (vr_session.cpp); large_660_seen: one written by the 670 ms build (6c5ddf04b) carries
    // 0.67 for large, moved once too; regen_1213_seen: one written between carries 0.33 / 0.42 /
    // 0.66, moved once; large_790_seen: one written by the 710 ms builds carries 0.71 for large,
    // moved once; regen_1220_seen: one written by the 350 / 440 / 790 builds, moved once. Values
    // someone chose stay.
    static constexpr float OldLightRegenPauseS[3] = {0.34f, 0.43f, 0.68f};
    static constexpr float OldLargeRegenPause670S = 0.67f;
    static constexpr float OldLightRegenPause1210S[3] = {0.33f, 0.42f, 0.66f};
    static constexpr float OldLargeRegenPause710S = 0.71f;
    static constexpr float OldLightRegenPause1213S[3] = {0.35f, 0.44f, 0.79f};
    float light_regen_pause_s{0.34f};
    float light_regen_pause_medium_s{0.43f};
    float light_regen_pause_large_s{0.78f};
    bool regen_10ms_seen{false};
    bool large_660_seen{false};
    bool regen_1213_seen{false};
    bool large_790_seen{false};
    bool regen_1220_seen{false};
    // Which swings the enemies may read (core/vr/melee_window.h TelegraphTracker): 1 = heavy (a
    // wind-up, a heavy, charged, long or wide swing sends the game's own "the target attacks"
    // notice to the AIs, as a vanilla attack does; a quick light flick never does), 2 = all (every
    // swing, as vanilla), 0 = off. VR::Melee::TelegraphMode.
    int telegraph{1};
    float telegraph_arc_deg{60.0f}; // a wind-up stroke sweeping this much tells (deg)
    float telegraph_long_s{0.40f};  // a swing whose window is still open after this long tells
    // The combo budget (core/vr/melee_window.h ComboBudget): each weapon has `budget_charges`
    // quick charges; a light swing uses one, a heavy two, a charged one all, and they come back
    // after the move's own recovery in the game (its TAE's R1 cancel, core/vr/melee_moves.h
    // Paces) x budget_scale + budget_offset_ms. A swing with too few left does not register (no
    // attack, a dull buzz). Transforms never use charges. Off: the old rules (one swing per
    // 0.35 s at most, each hit weaker the faster you swing).
    bool budget{true};
    int budget_charges{2};
    float budget_scale{1.0f};
    // The tester's -20 (2026-10-05), -50 (10-06), then 60 ms shorter than -20: -80 (10-07).
    float budget_offset_ms{-80.0f};
    // A chain of swings (core/vr/melee_window.h BudgetConfig::chain_pct; the user, 2026-12-13:
    // "exponentially extends it if the hunter keeps attacking in between or right once it ends",
    // "build it with +15% and 1s reset", then "12% for now - we can revisit it later"): each
    // counted swing within budget_chain_rest_s of the previous counted swing extends its
    // own refill (compounding, at most x3). A rest resets the chain even with charges out. 0 = off.
    float budget_chain_pct{12.0f};
    float budget_chain_rest_s{1.0f};
    // ... the chain's first this many swings at x1 ("make the chain start after the 3rd swing").
    int budget_chain_free{3};
    // Every swing's charges come back this much later too (ms; the user, 2026-12-13: "add 20ms
    // delay for the swing budget for all weapons? (and 30ms for the big ones)"), a large weapon's
    // (core/vr/melee_window.h BudgetExtraMs: light recovery 0.90 s or more) the second instead.
    float budget_extra_ms{20.0f};
    float budget_extra_large_ms{30.0f};
    // Quick weapons (a light recovery of budget_quick_s or less in the form): this many charges,
    // the third a moment later and slower back (core/vr/melee_window.h BudgetConfig; the tester,
    // 2026-10-15). 2: off.
    int budget_quick_charges{3};
    float budget_quick_s{0.64f};
    // A swing that hit nothing gives its charges back as it ends, so the next one registers; the
    // game's stamina and the trigger's charge stay spent (2026-11-11). 0: a miss uses
    // them like a hit (before).
    bool budget_miss_refund{true};
    // The Blade of Mercy and Rakuyo split (core/vr/dual_blades.h; the tester, 2026-11-09): each
    // hand its own budget of dual_charges at the game's own pace and each hit x dual_damage_pct
    // (dual_hands=0: both hands share the right hand's, at full damage); rubbing the blades
    // together dual_sharpen_rubs times hones both, the next hit of each x (1 + dual_sharpen_pct).
    bool dual_hands{true};
    int dual_charges{2};
    float dual_damage_pct{75.0f};
    bool dual_sharpen{true};
    int dual_sharpen_rubs{4};
    float dual_sharpen_pct{30.0f};
    // The physical plunge (core/vr/plunge.h; 2026-10-12, not yet tried in the game): a swing
    // while the hunter falls keeps its attack until he lands (+0.15 s), so the blade you hold out
    // hits what you land on; after a fall at least melee_plunge_min_drop_m deep its hits deal
    // x melee_plunge_damage. No plunge animation (R1 is never pressed). Needs dodge_camera=1 (the
    // landed byte and height are read with its signals).
    bool plunge{true};
    float plunge_min_drop_m{1.2f};
    float plunge_damage{1.35f}; // (1.5 until 2026-10-16: the tester)
    float plunge_hold_s{2.5f}; // the attack never held longer than this after it opened
    // Holding the blade blocks eligible ballistic shots. Swats can redirect a projectile and
    // return it to its shooter, with the best odds inside deflect_snap_deg and none beyond
    // deflect_return_deg. See bullet_deflect.h for collision margins and bottle handling.
    bool deflect{true};
    int deflect_stamina{18}; // passive impact; 0 free, committed swats never pay twice
    float deflect_snap_deg{20.0f};
    float deflect_return_deg{45.0f};
    float deflect_margin_cm{5.0f};
    float deflect_max_radius_m{0.3f};
};

MeleeSettings& GetMeleeSettings();

// VR::LoadSettings: true if `key` is one of ours (and it was applied).
bool ParseMeleeSetting(const std::string& key, const std::string& value);
// The defaults block written into a new vr.ini.
void WriteMeleeDefaults(std::ostream& out);
// "melee=physical melee_open=onset ..." for the install line.
std::string MeleeSettingsText();

} // namespace VR::Melee
