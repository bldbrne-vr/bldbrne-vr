// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <string_view>

#include "core/vr/beast_claw.h"
#include "core/vr/sever_mesh.h"
#include "core/vr/moonlight.h"

// Dismemberment rules. Pure: no guest
// memory, no allocation. Which hit severs, which limb, and where its cut goes:
//  - Beast Claw heavies/charged hits in either form, lights in form B; Burial Blade in scythe
//    form only, with a lower chance for lights (including light-judged wind-ups); the Hunter Axe's
//    wide, strong heavies and charged hits in either form, rarely (AxeChance). Never a
//    transform attack, and only a kill as the instant ragdoll counts
//    one (core/vr/ragdoll_kill.h ClassifyBlow == Kill: the hunter's right-hand weapon, lethal,
//    the target not in a visceral). A corpse is cut once;
//  - the limb is the struck collision body's (its ragdoll body name, core/vr/headshot.h
//    Resolve): the head (head or neck: cut through the neck), an arm or a leg of a known side.
//    Torso/pelvis: in half, subject to MaxHalfKg. Clavicles, tails and unnamed bodies: no cut.
//    A creature's own names (2026-11-16: six legs a side, "Ragdoll_L_leg3_002"; a head hung off
//    the body, no neck) are cut by the struck body's own bone (Site::key, FindChain's fallback);
//  - the cut crosses the limb's bone between its joints (never at one, where skin weights
//    blend and the contour gets ragged), at the contact, its plane square to the bone and
//    turned toward the claw's own slash (its edge swept along its motion) by up to the site's
//    tilt: the cut follows your swing, the stump stays a clean convex section (sever_mesh.h).
//    A short thick bone tilts less (the neck: 12 degrees; at 30 a neck's cut would leave its
//    span and catch the shoulders or the jaw, and the cutter would refuse it), and given the
//    limb's thickness the tilt never lets the cut reach a joint.
namespace VR::Sever {

inline constexpr std::int32_t BeastClawVariation = BeastClaw::Variation;
inline constexpr std::int32_t BurialBladeVariation = 510;
// Only the Chikage's quick draw from its scabbard can cut, in either form.
inline constexpr std::int32_t ChikageVariation = 200;
inline constexpr float ChikageDrawChance = 0.70f;
// The Hunter Axe (the user, 2026-12-21: "can we give the hunter's axe a small dismemberment chance
// for wide/strong swings? (like we did for burial blade), low chance for single handed, higher
// chance for two handed"): its heavy and charged kills in either form (AxeChance).
inline constexpr std::int32_t HunterAxeVariation = 500;

// The hit policy: the folded Burial Blade never cuts; the Chikage only with its quick draw; the
// Hunter Axe in either form.
constexpr bool CanSever(std::int32_t variation, bool form_b, bool chikage_draw = false,
                       bool awakened = false) {
    if (variation == Moonlight::Variation) return form_b && awakened;
    return variation == BeastClawVariation ||
           ((variation == BeastClaw::Embrace || variation == BurialBladeVariation) && form_b) ||
           (variation == ChikageVariation && chikage_draw) || variation == HunterAxeVariation;
}

// The equipment wake-up: the weapon in either form. The Burial Blade folds and unfolds all fight
// long; waking by form stopped the worker and freed what it read at every fold, so the next cut
// read its model from disk again and the game thread started a new thread at every unfold (the
// review, 2026-11-16). Each hit still checks CanSever.
constexpr bool CanWake(std::int32_t variation) {
    return BeastClaw::IsVariation(variation) || variation == BurialBladeVariation ||
           variation == ChikageVariation || variation == HunterAxeVariation ||
           variation == Moonlight::Variation;
}
inline constexpr float MaxTiltDeg = 30.0f;  // a long bone's (upper arm, forearm, thigh, calf)
inline constexpr float NeckTiltDeg = 12.0f; // the neck: short and thick
inline constexpr float EndTiltDeg = 20.0f;  // the wrist and the ankle: near the joint
inline constexpr float MinBoneM = 0.02f;    // a shorter bone (or none): no cut
// Cut in half only up to this weight (its hit capsules as flesh, the live adapter's weighing; the
// user, 2026-11-13: 180 kg). A heavier enemy's torso blow takes its head or the limb nearest the
// blow instead: every enemy loses something.
inline constexpr float MaxHalfKg = 180.0f;
// The most one blow takes off (the user, 2026-12-27: "it should be realistic in terms of the max size
// of what can be cut, especially for bosses and the biggest enemies"; then "the head could actually be
// fun"): a limb or a tail as thick as this where it is cut, and as big, thickness and length together,
// as a Brick troll's whole leg. So the Cleric Beast loses its head, its hands and its feet, not a leg
// 4 m long; a giant spider still loses its long thin legs. Heads always; in half: MaxHalfKg.
// (Which part of which enemy that leaves is a table made ahead with it: sever_parts.h.)
inline constexpr float MaxCutThickM = 0.52f;
inline constexpr float MaxPieceM3 = 0.28f;
inline constexpr float MaxUnknownLongM = 2.0f; // its thickness not measured: no longer than this
// The share of the way to the nearer joint a tilted cut may reach at the limb's surface.
inline constexpr float JointClearance = 0.8f;

// Torso: cut in half at the waist (the upper body, arms and head with it, comes off the legs).
// Tail: a chain with no side, a tail, a tentacle, a worm's end: off where it was struck (NearestChain).
enum class Limb : std::uint8_t { None, Head, LeftArm, RightArm, LeftLeg, RightLeg, Torso, Tail };
// The bone a limb's cut crosses (the live adapter finds it by name in the enemy's skeleton;
// DetachedMask gives the detached piece's bones).
// Segment: a creature's limb bone by its own name (Site::key), "L_leg3_2" or "L_Arm_1".
enum class Bone : std::uint8_t { None, Neck, UpperArm, Forearm, Thigh, Calf, Spine, Segment };

// A struck body's own bone name, as a key (Detail::KeyOf): lower case, ' ' as '_', its ragdoll
// prefix and copy counter off ("Ragdoll_L_leg3_002" -> "l_leg3_2", "Ragdoll_head001" -> "head").
inline constexpr std::size_t KeyChars = 32;
using Key = std::array<char, KeyChars>;

struct Site {
    Limb limb{Limb::None};
    Bone bone{Bone::None};
    float t_min{0.0f}, t_max{0.0f}; // along the bone, its parent joint 0 -> its child joint 1
    float max_tilt_deg{0.0f};       // how far the slash may turn the cut off square
    // The struck body's own bone (FindChain's fallback where the skeleton has none of the names
    // the sites expect: a creature's). Empty: none known.
    Key key{};
    // The number its name had glued on (Detail::GluedNumber: "Neck003" 3), dropped from the key as
    // a copy counter ("Head001" is bone "Head") but a segment's for some (c5510's "Neck003" is bone
    // "Neck3", c1210's "L_Leg004" bone "L_Leg04"): tried after the key, exactly, as written and
    // zero-padded (KeyChain). -1: none.
    std::int16_t key_number{-1};
    // The cut goes at the bone's far joint, the wrist or the ankle: only what hangs from there, the
    // hand or the foot, comes off (AtEnd, PieceRoot). Else the bone and all below it: the skin's
    // blend decides (sever_mesh.h by_skin), so a cut anywhere on a forearm opens at the elbow.
    bool end{false};
};

namespace Detail {
constexpr char Lower(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}
// ASCII case-insensitive substring.
constexpr bool Has(std::string_view name, std::string_view word) {
    if (word.empty() || word.size() > name.size()) {
        return false;
    }
    for (std::size_t i = 0; i + word.size() <= name.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < word.size() && match; ++j) {
            match = Lower(name[i + j]) == word[j];
        }
        if (match) {
            return true;
        }
    }
    return false;
}
// -1 left, 1 right, 0 unknown. Bloodborne's skeletons (the game files, 2026-11-12: c2000's)
// name sides as a word of its own: "L UpperArm", "R Calf", "Collidable_L UpperArm001",
// "Support_Knee_L", or glued to a capital: "LUpArmTwist"; also "L_Hand", "LeftHand".
constexpr int Side(std::string_view name) {
    bool left = Has(name, "left");
    bool right = Has(name, "right");
    for (std::size_t i = 0; i < name.size(); ++i) {
        const char c = name[i];
        const bool word = i == 0 || name[i - 1] == ' ' || name[i - 1] == '_';
        if (!word || (Lower(c) != 'l' && Lower(c) != 'r')) {
            continue;
        }
        const char next = i + 1 < name.size() ? name[i + 1] : '\0';
        const bool alone = next == '\0' || next == ' ' || next == '_';
        const bool glued = (c == 'L' || c == 'R') && next >= 'A' && next <= 'Z';
        if (alone || glued) {
            (Lower(c) == 'l' ? left : right) = true;
        }
    }
    return left == right ? 0 : left ? -1 : 1;
}
// Helper bones that are no limb's own segment (twists, supports, ends, collision proxies count
// only where asked for).
constexpr bool Helper(std::string_view name) {
    return Has(name, "twist") || Has(name, "support") || Has(name, "nub");
}
// A struck body's name as its bone's key (Key). A trailing number after '_' is a segment's, its
// zeros dropped ("_002" -> "_2"); one glued to a word is the ragdoll's copy counter, its last
// three digits dropped ("head001" -> "head"). Too long for a key: empty (no fallback).
constexpr Key KeyOf(std::string_view name) {
    if (name.size() >= 8 && Has(name.substr(0, 8), "ragdoll_")) {
        name.remove_prefix(8);
    }
    Key out{};
    if (name.empty() || name.size() >= KeyChars) {
        return out;
    }
    std::size_t n = 0;
    for (const char ch : name) {
        out[n++] = ch == ' ' ? '_' : Lower(ch);
    }
    std::size_t d = n;
    while (d > 0 && out[d - 1] >= '0' && out[d - 1] <= '9') {
        --d;
    }
    if (d < n && d > 0 && out[d - 1] == '_') {
        std::size_t z = d;
        while (z + 1 < n && out[z] == '0') {
            ++z;
        }
        std::size_t w = d;
        for (std::size_t r = z; r < n; ++r) {
            out[w++] = out[r];
        }
        for (std::size_t r = w; r < n; ++r) {
            out[r] = 0;
        }
    } else if (d < n && d > 0 && n - d >= 3) {
        out[n - 1] = out[n - 2] = out[n - 3] = 0;
    }
    return out;
}
// A bone's whole name as a key (lower case, ' ' as '_', nothing dropped: "Head001" stays
// "head001", where KeyOf reads a struck name's "001" as its counter). Too long: empty.
constexpr Key ExactKey(std::string_view name) {
    Key out{};
    if (name.empty() || name.size() >= KeyChars) {
        return out;
    }
    for (std::size_t i = 0; i < name.size(); ++i) {
        out[i] = name[i] == ' ' ? '_' : Lower(name[i]);
    }
    return out;
}
// The number glued to a struck body's name's last word, its zeros dropped ("Ragdoll_Neck003" 3,
// "Ragdoll_head001" 1, "Ragdoll_L_Leg000" 0); -1 none, or a segment's after '_' (KeyOf keeps that
// one in the key).
constexpr std::int16_t GluedNumber(std::string_view name) {
    std::size_t d = name.size();
    while (d > 0 && name[d - 1] >= '0' && name[d - 1] <= '9') {
        --d;
    }
    if (d == name.size() || d == 0 || name[d - 1] == '_' || name[d - 1] == ' ' ||
        name.size() - d < 3 || name.size() - d > 4) {
        return -1;
    }
    std::int16_t n = 0;
    for (std::size_t i = d; i < name.size(); ++i) {
        n = static_cast<std::int16_t>(n * 10 + (name[i] - '0'));
    }
    return n;
}
constexpr std::size_t KeyLength(const Key& key) {
    std::size_t n = 0;
    while (n < KeyChars && key[n] != 0) {
        ++n;
    }
    return n;
}
// How a bone's name meets a key: 2 the same, 1 a key ending in a segment's number then another
// digit ("l_arm4_1" meets "L_Arm4_11": a model numbering its segments 11, 12, 2; "l_arm" never
// meets "L_Arm4_Collarbone"), 0 not.
constexpr int KeyMatch(std::string_view bone, const Key& key, bool any_number = false) {
    std::size_t k = 0;
    while (k < KeyChars && key[k] != 0) {
        ++k;
    }
    if (k == 0 || bone.size() < k) {
        return 0;
    }
    for (std::size_t i = 0; i < k; ++i) {
        if ((bone[i] == ' ' ? '_' : Lower(bone[i])) != key[i]) {
            return 0;
        }
    }
    if (bone.size() == k) {
        return 2;
    }
    const bool numbered = any_number || (key[k - 1] >= '0' && key[k - 1] <= '9');
    return numbered && bone[k] >= '0' && bone[k] <= '9' ? 1 : 0;
}
// A chain of another limb (c1400's arms hung off its neck): not a helper, an ornament or a strand.
constexpr bool LimbChain(std::string_view name) {
    return Has(name, "arm") || Has(name, "leg") || Has(name, "wing");
}
} // namespace Detail

// Ghosts are never cut (the user, 2026-12-27: "Nor ghosts"): Cainhurst's (c2150, its materials an
// ordinary enemy's), the glowing woman (c3120), and the see-through copies of other characters
// (every material C_Ghost_SP*.mtd; they have no ragdoll, so no hit of theirs names a body either).
constexpr bool Ghost(std::int32_t chr) {
    switch (chr) {
    case 2150: case 3120:
    case 1095: case 1115: case 1135: case 2525: case 4025: case 4026: case 4027:
    case 4055: case 4095: case 4515: case 5045: case 5135: case 8035: case 8045:
        return true;
    default:
        return false;
    }
}

// The one boss never cut (the user, 2026-12-27: "Ludwig should be exempt: the only exempt boss"): the
// game takes his head off itself after the fight, and it talks (c4511); a second one would lie there.
constexpr bool KeptWhole(std::int32_t chr) {
    return chr == 4510 || chr == 4511;
}

// The cut at the far joint of the site's bone (Site::end), and the whole bone's again.
constexpr Site AtEnd(Site site) {
    site.t_min = site.t_max = 1.0f;
    site.max_tilt_deg = EndTiltDeg;
    site.end = true;
    return site;
}
constexpr Site WholeBone(Site site) {
    if (site.end) {
        site.t_min = 0.3f;
        site.t_max = 0.7f;
        site.max_tilt_deg = MaxTiltDeg;
        site.end = false;
    }
    return site;
}

// The cut site of a struck ragdoll body, by its name. Unverified per enemy: the live adapter
// still checks the bone exists in that enemy's skeleton before anything is cut.
constexpr Site SiteOf(std::string_view body) {
    using Detail::Has;
    const Key key = Detail::KeyOf(body);
    const std::int16_t number = Detail::GluedNumber(body);
    const auto keyed = [&](Site s) {
        s.key = key;
        s.key_number = number;
        return s;
    };
    if (Has(body, "head") || (Has(body, "neck") && !Has(body, "necklace"))) {
        // Clear of the shoulders' and clavicles' skin at the neck's root (0) and of the jaw,
        // which hangs below the head's joint (1).
        return keyed({Limb::Head, Bone::Neck, 0.3f, 0.6f, NeckTiltDeg});
    }
    if (Has(body, "spine") || Has(body, "waist") || Has(body, "pelvis") || Has(body, "hips")) {
        // In half: the spine's lowest segment, clear of the pelvis' skin and of the chest's.
        return keyed({Limb::Torso, Bone::Spine, 0.3f, 0.7f, MaxTiltDeg});
    }
    // What a head carries: the head (no key: the plain head's cut, never the jaw's own bone).
    if (Has(body, "jaw") || Has(body, "horn") || Has(body, "tongue") || Has(body, "lip_") ||
        Has(body, "palate") || Has(body, "_ear_") || Has(body, "eyelid")) {
        return {Limb::Head, Bone::Neck, 0.3f, 0.6f, NeckTiltDeg};
    }
    // A chain with no side of its own (a creature's: "Tail003", "tentacle_E_002", "UrosomeB_002",
    // "Wing_L001" too): off at the segment nearest the blow.
    const int side = Detail::Side(body);
    if (Has(body, "tail") || Has(body, "tentacle") || Has(body, "urosome") ||
        (side == 0 && (Has(body, "wing") || Has(body, "leg") || Has(body, "bone_chain")))) {
        return keyed({Limb::Tail, Bone::Segment, 0.3f, 0.7f, MaxTiltDeg});
    }
    if (side == 0) {
        return {};
    }
    const Limb arm = side < 0 ? Limb::LeftArm : Limb::RightArm;
    const Limb leg = side < 0 ? Limb::LeftLeg : Limb::RightLeg;
    if (Has(body, "clavicle") || Has(body, "collarbone") || Has(body, "shoulder")) {
        // The shoulder's blow takes its arm, at the upper arm (no key: a skeleton with no such arm
        // is not cut there; the clavicle's own subtree is no limb).
        return {arm, Bone::UpperArm, 0.3f, 0.7f, MaxTiltDeg};
    }
    if (Has(body, "upperarm")) {
        return keyed({arm, Bone::UpperArm, 0.3f, 0.7f, MaxTiltDeg});
    }
    if (Has(body, "forearm")) {
        return keyed({arm, Bone::Forearm, 0.3f, 0.7f, MaxTiltDeg});
    }
    if (Has(body, "hand") || Has(body, "wrist") || Has(body, "finger")) {
        return AtEnd(keyed({arm, Bone::Forearm})); // the wrist: the hand comes off
    }
    if (Has(body, "thigh")) {
        return keyed({leg, Bone::Thigh, 0.3f, 0.7f, MaxTiltDeg});
    }
    if (Has(body, "calf") || Has(body, "shin") || Has(body, "knee")) {
        return keyed({leg, Bone::Calf, 0.3f, 0.7f, MaxTiltDeg});
    }
    if (Has(body, "horselink")) {
        // A dog's or a horse's hock: the leg's lowest long bone.
        return keyed({leg, Bone::Segment, 0.3f, 0.7f, MaxTiltDeg});
    }
    if (Has(body, "wing")) {
        return keyed({arm, Bone::Segment, 0.3f, 0.7f, MaxTiltDeg});
    }
    if (Has(body, "foot") || Has(body, "toe") || Has(body, "ankle")) {
        return AtEnd(keyed({leg, Bone::Calf})); // the ankle
    }
    // A creature's own limb names ("L_leg3_002", "L_Leg_A_001", "L_Arm_002"): its struck
    // segment, by its bone (Site::key).
    if (Has(body, "leg")) {
        return keyed({leg, Bone::Segment, 0.3f, 0.7f, MaxTiltDeg});
    }
    if (Has(body, "arm")) {
        return keyed({arm, Bone::Segment, 0.3f, 0.7f, MaxTiltDeg});
    }
    return {};
}

// A forearm struck by its wrist loses the hand, a shin by its ankle the foot (the user,
// 2026-12-27: "like cutting a hand at the wrist"): `t` is where along the bone the blow landed.
inline constexpr float EndFromT = 0.72f;
constexpr Site NearEnd(Site site, float t) {
    return (site.bone == Bone::Forearm || site.bone == Bone::Calf) && t > EndFromT ? AtEnd(site)
                                                                                   : site;
}

// The facts of one hit, gathered by the damage detour (no reads here).
struct Hit {
    std::int32_t weapon_variation{-1}; // the swing's, captured when it opened
    bool swing{false};      // a physical swing's attack (bloodborne_melee.h MeleeHitInfoOf)
    bool heavy{false};      // its row: heavy or charged ...
    bool judged_light{false}; // ... not a wind-up the classifier judged light
    bool transform{false};  // not a flick's transform attack
    bool kill{false};       // ClassifyBlow == Kill
    float tip_mps{0.0f};    // its blade tip's peak speed (m/s; 0 unknown: the weakest's chance)
    float arc_deg{0.0f};    // how far its stroke swept the blade (deg; 0 unknown: as tip_mps)
    float roll{0.0f};       // a uniform draw in [0, 1): it cuts below its chance (0: it always does)
    bool form_b{false};     // the form captured when this attack opened
    Site site{};            // SiteOf(the struck body)
    bool supported{false};  // this enemy's skeleton and mesh are verified for cutting
    bool severed{false};    // this corpse was cut (or tried) before
    bool charged{false};    // a genuine charged attack, not a light-judged wind-up
    bool chikage_draw{false}; // the Chikage's quick draw (CanSever, ChikageDrawChance)
    bool two_handed{false};   // the VR two-handed swing mark: grip on the handle, both hands moved (the Axe's odds)
    bool awakened{}; // both hands on the transformed Moonlight Sword, trigger fully lit
};

// A heavy or charged kill cuts by chance, the stronger the swing the surer (the user,
// 2026-11-13: a cut wants "a heavy/charged attack that is wide and fast. And is a killing blow
// always"; then "based on chance if the swing is weaker (like 15%, 25% etc, and make it be almost
// sure the stronger and faster it is)"). Its strength: the blade tip's peak speed (melee_window.h
// DamageConfig: an ordinary swing's 6 m/s, full speed 12) and how wide its stroke had swept when
// it struck (a heavy's whole stroke, the swing classifier's, is 140 deg; the mock's scripted
// heavy chop strikes at 83), each on a ramp, their geometric mean (both count: a fast stab or a
// slow wide push is weak). The chance runs from the weakest's to the strongest's, in a line.
// (Then "make it a little easier": the weakest 25% (15%), the strongest from 10 m/s and 90 deg
// (12, 110); an ordinary heavy about half (a third).)
// 2026-12-03 (the user: "up a tiny bit the dismemberment chance for burial blade and beast claw
// (at least for heavies and charged) ... make sure the heavy attack speed/swing threshold makes
// sense and isn't too punitive"): the weakest 33% (25%), the strongest 99% (98%), and the tip's
// ramp from 4.4 m/s, the trigger's heavy floor (vr.ini trigger_heavy_speed), to 9 m/s (5 to 10):
// a swing-made heavy already takes about 8 m/s of hand since 12-01 (windup_weapon.h
// HeavySpeeds), so its tip is past 9 and the swing's own width decides the rest.
inline constexpr float SeverTipLowMps = 4.4f;
inline constexpr float SeverTipHighMps = 9.0f;
inline constexpr float SeverArcLowDeg = 30.0f;
inline constexpr float SeverArcHighDeg = 90.0f;
inline constexpr float SeverChanceMin = 0.33f;
inline constexpr float SeverChanceMax = 0.99f;
// The transformed claw's lights cut too (the user: "in transformed mode, make regular light
// attacks also trigger it (with some percentage over how strong the swing is)"), less often: the
// same strength, from 20% to 80% (the user, later: "up the chances", then "a tiny bit" more;
// 5% to 50% at first).
inline constexpr float SeverLightChanceMin = 0.2f;
inline constexpr float SeverLightChanceMax = 0.8f;
// Scythe kills scale with swing strength. Even the strongest cuts remain a roll. (2026-12-22, the
// user: "let's up a little bit the dismemberment chance of transformed burial blade, and hunter's
// axe too": 5 points more; lights 25-65%, heavies from 63%, charged from 87% before.)
inline constexpr float ScytheLightChanceMin = 0.30f, ScytheLightChanceMax = 0.70f;
inline constexpr float ScytheHeavyChanceMin = 0.68f, ScytheHeavyChanceMax = 0.99f;
inline constexpr float ScytheChargedChanceMin = 0.92f, ScytheChargedChanceMax = 0.99f;

// The Hunter Axe: a small chance, and only for a wide, strong swing: none up to AxeStrongFrom of
// SwingStrength (a heavy whose stroke swept less than about 45 degrees when it struck, or a slow
// one), then up in a line to the most at full strength (from 9 m/s at the tip and 90 degrees).
// One-handed (the short axe) low; two-handed (the long axe, which form B is while both hands hold
// it, or a swing VR marked two-handed: both hands on it and moving) higher. Lights never cut.
// (Up a little 2026-12-22, as the scythe's: 10%, 15%, 22% and 32% before.)
inline constexpr float AxeStrongFrom = 0.5f;
inline constexpr float AxeOneHandHeavyMax = 0.13f, AxeOneHandChargedMax = 0.19f;
inline constexpr float AxeTwoHandHeavyMax = 0.28f, AxeTwoHandChargedMax = 0.40f;

// 0 (a weak swing, or unknown) .. 1 (fast and wide).
inline float SwingStrength(float tip_mps, float arc_deg) {
    const auto ramp = [](float v, float lo, float hi) {
        return std::isfinite(v) ? std::clamp((v - lo) / (hi - lo), 0.0f, 1.0f) : 0.0f;
    };
    return std::sqrt(ramp(tip_mps, SeverTipLowMps, SeverTipHighMps) *
                     ramp(arc_deg, SeverArcLowDeg, SeverArcHighDeg));
}

inline float SeverLightChance(float tip_mps, float arc_deg) {
    return SeverLightChanceMin +
           (SeverLightChanceMax - SeverLightChanceMin) * SwingStrength(tip_mps, arc_deg);
}

// A light hit (a light row, or a wind-up the classifier judged light).
inline bool LightHit(const Hit& h) {
    return !h.heavy || h.judged_light;
}

inline float SeverChance(float tip_mps, float arc_deg) {
    return SeverChanceMin + (SeverChanceMax - SeverChanceMin) * SwingStrength(tip_mps, arc_deg);
}

// The Hunter Axe's chance for a heavy or charged hit (see AxeStrongFrom).
inline float AxeChance(const Hit& h) {
    const bool two = h.form_b || h.two_handed;
    const float most = h.charged ? (two ? AxeTwoHandChargedMax : AxeOneHandChargedMax)
                                 : (two ? AxeTwoHandHeavyMax : AxeOneHandHeavyMax);
    const float wide = (SwingStrength(h.tip_mps, h.arc_deg) - AxeStrongFrom) / (1.0f - AxeStrongFrom);
    return most * std::clamp(wide, 0.0f, 1.0f);
}

// This hit's chance: a heavy's or charged's, or (form B) a light's.
inline float HitChance(const Hit& h) {
    if (h.weapon_variation == Moonlight::Variation) {
        if (!h.form_b || !h.awakened) return 0.f;
        return LightHit(h) ? .15f : h.charged ? .75f : .45f;
    }
    if (h.weapon_variation == ChikageVariation && h.chikage_draw) {
        return ChikageDrawChance;
    }
    if (h.weapon_variation == HunterAxeVariation) {
        return LightHit(h) ? 0.0f : AxeChance(h);
    }
    if (h.weapon_variation == BurialBladeVariation) {
        const bool light = LightHit(h);
        const float lo = light ? ScytheLightChanceMin
                               : h.charged ? ScytheChargedChanceMin : ScytheHeavyChanceMin;
        const float hi = light ? ScytheLightChanceMax
                               : h.charged ? ScytheChargedChanceMax : ScytheHeavyChanceMax;
        return lo + (hi - lo) * SwingStrength(h.tip_mps, h.arc_deg);
    }
    return LightHit(h) ? SeverLightChance(h.tip_mps, h.arc_deg) : SeverChance(h.tip_mps, h.arc_deg);
}

enum class Verdict : std::uint8_t {
    Sever,
    NotWeapon,
    NotSwing,
    NotHeavy,
    NotKill,
    NoLimb,
    Unsupported,
    Severed,
    Spared, // its roll lost (SeverChance)
};

inline Verdict Decide(const Hit& h) {
    if (!CanSever(h.weapon_variation, h.form_b, h.chikage_draw, h.awakened)) {
        return Verdict::NotWeapon;
    }
    if (!h.swing) {
        return Verdict::NotSwing;
    }
    // A transform's own attack never cuts; lights only in transformed form (the Hunter Axe's
    // never).
    if (h.transform ||
        (LightHit(h) && (!h.form_b || h.weapon_variation == HunterAxeVariation))) {
        return Verdict::NotHeavy;
    }
    if (!h.kill) {
        return Verdict::NotKill;
    }
    if (h.site.limb == Limb::None) {
        return Verdict::NoLimb;
    }
    if (!h.supported) {
        return Verdict::Unsupported;
    }
    if (h.severed) {
        return Verdict::Severed;
    }
    return h.roll < HitChance(h) ? Verdict::Sever : Verdict::Spared;
}

constexpr const char* VerdictName(Verdict v) {
    switch (v) {
    case Verdict::Sever:
        return "sever";
    case Verdict::NotWeapon:
        return "not a dismembering weapon/form";
    case Verdict::NotSwing:
        return "not a physical swing";
    case Verdict::NotHeavy:
        return "not a heavy or charged hit";
    case Verdict::NotKill:
        return "not a kill";
    case Verdict::NoLimb:
        return "no limb struck";
    case Verdict::Unsupported:
        return "enemy not verified for cutting";
    case Verdict::Severed:
        return "already cut";
    case Verdict::Spared:
        return "spared (the roll)";
    }
    return "?";
}

constexpr const char* LimbName(Limb l) {
    switch (l) {
    case Limb::None:
        return "none";
    case Limb::Head:
        return "head";
    case Limb::LeftArm:
        return "left arm";
    case Limb::RightArm:
        return "right arm";
    case Limb::LeftLeg:
        return "left leg";
    case Limb::RightLeg:
        return "right leg";
    case Limb::Torso:
        return "upper body";
    case Limb::Tail:
        return "tail";
    }
    return "?";
}

constexpr const char* BoneName(Bone b) {
    switch (b) {
    case Bone::None:
        return "none";
    case Bone::Neck:
        return "neck";
    case Bone::UpperArm:
        return "upper arm";
    case Bone::Forearm:
        return "forearm";
    case Bone::Thigh:
        return "thigh";
    case Bone::Calf:
        return "calf";
    case Bone::Spine:
        return "waist";
    case Bone::Segment:
        return "limb";
    }
    return "?";
}

// What a cut goes through, for the logs: the bone's kind, a creature's own bone by its key.
inline std::string_view CutName(const Site& s) {
    if (s.bone == Bone::Segment && s.key[0] != 0) {
        std::size_t n = 0;
        while (n < KeyChars && s.key[n] != 0) {
            ++n;
        }
        return {s.key.data(), n};
    }
    return BoneName(s.bone);
}

// One struck body of one model as a word, never 0 (0: no character): FNV-1a over its character
// and what decides its cut (the site's limb, bone, key and key number). The failed-hit table's
// (Cache::FailedHits): two struck names with one site are one body.
constexpr std::uint64_t StruckId(std::int32_t chr, const Site& s) {
    if (chr <= 0) {
        return 0;
    }
    std::uint64_t h = 0xCBF29CE484222325ull;
    const auto add = [&h](std::uint64_t byte) { h = (h ^ (byte & 0xFFu)) * 0x100000001B3ull; };
    for (int i = 0; i < 4; ++i) {
        add(static_cast<std::uint32_t>(chr) >> (8 * i));
    }
    add(static_cast<std::uint8_t>(s.limb));
    add(static_cast<std::uint8_t>(s.bone));
    add(static_cast<std::uint16_t>(s.key_number));
    add(static_cast<std::uint16_t>(s.key_number) >> 8);
    for (const char ch : s.key) {
        if (ch == 0) {
            break;
        }
        add(static_cast<unsigned char>(ch));
    }
    return h == 0 ? 1 : h;
}

// One bone of the enemy's skeleton (the live adapter's: its model's bone names and parents).
struct BoneRef {
    std::string_view name;
    std::int32_t parent{-1};
};
inline constexpr std::size_t MaxBones = 2048; // sever_mesh.h's bone mask (the game's largest: 1,490)

// The cut's two joints in the skeleton: the bone it crosses and the next one down the limb.
struct Chain {
    std::int32_t cut{-1};
    std::int32_t child{-1};
    constexpr bool Valid() const {
        return cut >= 0 && child >= 0;
    }
};

namespace Detail {
constexpr bool Own(std::string_view name) {
    return !Helper(name) && !Has(name, "collidable");
}
constexpr bool IsBone(std::string_view name, Bone b) {
    switch (b) {
    case Bone::Neck:
        return Own(name) && Has(name, "neck") && !Has(name, "necklace"); // (c1110's: an ornament)
    case Bone::UpperArm:
        return Own(name) && Has(name, "upperarm");
    case Bone::Forearm:
        return Own(name) && Has(name, "forearm");
    case Bone::Thigh:
        return Own(name) && Has(name, "thigh");
    case Bone::Calf:
        return Own(name) && Has(name, "calf");
    case Bone::Spine:
        return Own(name) && Has(name, "spine");
    case Bone::Segment:
    case Bone::None:
        break;
    }
    return false;
}
constexpr bool IsChild(std::string_view name, Bone b) {
    switch (b) {
    case Bone::Neck:
        return Own(name) && Has(name, "head");
    case Bone::UpperArm:
        return Own(name) && Has(name, "forearm");
    case Bone::Forearm:
        return Own(name) && Has(name, "hand");
    case Bone::Thigh:
        return Own(name) && Has(name, "calf");
    case Bone::Calf:
        return Own(name) && (Has(name, "foot") || Has(name, "horselink")); // (a dog's hock)
    case Bone::Spine:
        return Own(name) && Has(name, "spine"); // the next segment ("Spine" -> "Spine1")
    case Bone::Segment:
    case Bone::None:
        break;
    }
    return false;
}
// A twist bone skinning the cut segment, wherever it hangs ("LUpArmTwist" off the clavicle,
// "L ForeTwist" off the upper arm, "LCalfTwist" off the thigh, "LThighTwist" off the spine).
constexpr bool IsTwist(std::string_view name, Bone b) {
    if (!Has(name, "twist")) {
        return false;
    }
    switch (b) {
    case Bone::UpperArm:
        return Has(name, "uparm") || Has(name, "upperarm");
    case Bone::Forearm:
        return Has(name, "fore");
    case Bone::Thigh:
        return Has(name, "thigh");
    case Bone::Calf:
        return Has(name, "calf");
    case Bone::Neck:
    case Bone::Spine:
    case Bone::Segment:
    case Bone::None:
        break;
    }
    return false;
}
// Another limb's root below the cut (Bloodborne hangs the clavicles off the neck): left out.
constexpr bool LimbRoot(std::string_view name) {
    return Has(name, "clavicle") || Has(name, "shoulder") ||
           (Own(name) && (Has(name, "upperarm") || Has(name, "thigh")));
}
constexpr int SideOf(Limb l) {
    return l == Limb::LeftArm || l == Limb::LeftLeg     ? -1
           : l == Limb::RightArm || l == Limb::RightLeg ? 1
                                                        : 0;
}
} // namespace Detail

namespace Detail {
// Through bone `b` to its child down the limb: one of `side` (any for a chain with none), no
// helper, the most of its name in common. Invalid: no such child.
inline Chain ChildOf(std::span<const BoneRef> bones, std::int32_t b, int side, bool any_side) {
    const auto n = static_cast<std::int32_t>(bones.size());
    if (b < 0 || b >= n || (!any_side && Side(bones[b].name) != side)) {
        return {};
    }
    std::int32_t child = -1;
    std::size_t best = 0;
    for (std::int32_t i = 0; i < n; ++i) {
        if (bones[i].parent != b || !Own(bones[i].name) ||
            (!any_side && Side(bones[i].name) != side)) {
            continue;
        }
        std::size_t k = 0;
        const std::string_view x = bones[i].name, y = bones[b].name;
        while (k < x.size() && k < y.size() && Lower(x[k]) == Lower(y[k])) {
            ++k;
        }
        if (child < 0 || k > best) {
            child = i;
            best = k;
        }
    }
    return child >= 0 ? Chain{b, child} : Chain{};
}
// How much of its name a bone shares with another of its chain: all of it but the numbers
// ("SpineA_03" and "SpineA_04", "Tail" and "Tail02").
constexpr bool SameChain(std::string_view x, std::string_view y) {
    const auto stem = [](std::string_view s) {
        while (!s.empty() && ((s.back() >= '0' && s.back() <= '9') || s.back() == '_')) {
            s.remove_suffix(1);
        }
        return s;
    };
    x = stem(x);
    y = stem(y);
    if (x.empty() || x.size() != y.size()) {
        return false;
    }
    for (std::size_t i = 0; i < x.size(); ++i) {
        if (Lower(x[i]) != Lower(y[i])) {
            return false;
        }
    }
    return true;
}
} // namespace Detail

// A body that is one long chain (a worm, a leech, a snake: four segments or more, no arm or leg on
// it): struck anywhere, it is cut in two there.
inline bool WormLike(std::span<const BoneRef> bones) {
    std::size_t segments = 0;
    for (const BoneRef& b : bones) {
        if (Detail::LimbRoot(b.name) || Detail::LimbChain(b.name)) {
            return false;
        }
        segments += b.parent >= 0 && Detail::Own(b.name) &&
                    (Detail::Has(b.name, "spine") || Detail::Has(b.name, "neck"));
    }
    return segments >= 4;
}

// More than one head on a neck of its own (a coach's two horses): the one struck is the one cut.
inline bool ManyHeaded(std::span<const BoneRef> bones) {
    std::size_t heads = 0;
    for (const BoneRef& b : bones) {
        heads += b.parent >= 0 && static_cast<std::size_t>(b.parent) < bones.size() &&
                 Detail::IsChild(b.name, Bone::Neck) &&
                 Detail::IsBone(bones[static_cast<std::size_t>(b.parent)].name, Bone::Neck);
    }
    return heads > 1;
}

// Whether where the blow landed decides the bone (NearestChain).
inline bool ByContact(const Site& site, std::span<const BoneRef> bones) {
    return site.limb == Limb::Tail ||
           ((site.limb == Limb::Torso || site.limb == Limb::Head) && WormLike(bones));
}

// The segment nearest `contact` of the chain `start` begins (a tail's, down from the struck name's
// first bone), or of a worm's whole body; `joints` are the bones' posed joints. No known contact,
// or none of it long enough to cut: `start`. A worm's loose end is at most MaxWormPieceM long (half
// of a snake 30 m long would lie there as a stiff log): struck further back, it is cut there.
inline constexpr float MaxWormPieceM = 3.5f;
// `keeps` (0 / 1 a bone, empty: none): the bones it is never cut through (sever_parts.h: a spider's
// back end where it is too thick): the nearest of the others, or none.
inline Chain NearestChain(const Site& site, std::span<const BoneRef> bones, const Chain& start,
                          std::span<const Vec3> joints, Vec3 contact,
                          std::span<const std::uint8_t> keeps = {}) {
    const bool known =
        std::isfinite(contact.x) && std::isfinite(contact.y) && std::isfinite(contact.z);
    if (!ByContact(site, bones)) {
        return start;
    }
    const auto kept = [&](const Chain& c) {
        return static_cast<std::size_t>(c.cut) < keeps.size() &&
               keeps[static_cast<std::size_t>(c.cut)] != 0;
    };
    // Even without a contact point, the worm length limit reads the whole chain.
    if (joints.size() < bones.size()) {
        return {};
    }
    if (!known && !(start.Valid() && kept(start))) {
        return start;
    }
    Chain best = start.Valid() && kept(start) ? Chain{} : start;
    float best_d2 = INFINITY;
    const auto offer = [&](const Chain& c) {
        if (kept(c)) {
            return;
        }
        if (!known) { // (nowhere known: the first that may be cut)
            if (!best.Valid()) {
                best = c;
            }
            return;
        }
        const Vec3 a = joints[static_cast<std::size_t>(c.cut)];
        const Vec3 b = joints[static_cast<std::size_t>(c.child)];
        const Vec3 d{b.x - a.x, b.y - a.y, b.z - a.z};
        const Vec3 p{contact.x - a.x, contact.y - a.y, contact.z - a.z};
        const float len2 = d.x * d.x + d.y * d.y + d.z * d.z;
        if (!(len2 >= MinBoneM * MinBoneM)) {
            return;
        }
        const float t = std::clamp((p.x * d.x + p.y * d.y + p.z * d.z) / len2, 0.0f, 1.0f);
        const Vec3 q{p.x - t * d.x, p.y - t * d.y, p.z - t * d.z};
        const float d2 = q.x * q.x + q.y * q.y + q.z * q.z;
        if (d2 < best_d2) {
            best = c;
            best_d2 = d2;
        }
    };
    if (site.limb == Limb::Tail && !WormLike(bones)) {
        // Down from its first bone, one child at a time (at most once a bone: a loop ends).
        Chain c = start;
        for (std::size_t steps = 0; c.Valid() && steps < bones.size(); ++steps) {
            offer(c);
            c = Detail::ChildOf(bones, c.child, 0, true);
        }
        return best;
    }
    for (std::int32_t i = 0; i < static_cast<std::int32_t>(bones.size()); ++i) {
        if (!Detail::Own(bones[i].name) ||
            !(Detail::Has(bones[i].name, "spine") || Detail::Has(bones[i].name, "neck"))) {
            continue;
        }
        const Chain c = Detail::ChildOf(bones, i, 0, true);
        if (!c.Valid() || !Detail::SameChain(bones[c.cut].name, bones[c.child].name)) {
            continue;
        }
        float length = 0.0f; // from the cut to the end of the chain
        Chain down = c;
        for (std::size_t steps = 0;
             down.Valid() && length <= MaxWormPieceM && steps < bones.size(); ++steps) {
            const Vec3 a = joints[static_cast<std::size_t>(down.cut)];
            const Vec3 b = joints[static_cast<std::size_t>(down.child)];
            length += std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y) +
                                (b.z - a.z) * (b.z - a.z));
            down = Detail::ChildOf(bones, down.child, 0, true);
        }
        if (length <= MaxWormPieceM) {
            offer(c);
        }
    }
    return best;
}

// A creature's cut by the struck body's own bone (Site::key; for a head, else the bone named
// head: a skull hung straight off the body, no neck): through it to its child down the limb
// (its side's, the most of its name in common, no helper), its own subtree detached. A bone at a
// limb's end is cut from its parent when that is a plain segment (its only own child): never
// from a root with every limb on it. Invalid: no such bone, or none of them gives a chain.
inline Chain KeyChain(const Site& site, std::span<const BoneRef> bones) {
    using namespace Detail;
    const auto n = static_cast<std::int32_t>(bones.size());
    const int side = SideOf(site.limb);
    const bool any_side = site.limb == Limb::Tail; // ("Wing_L" is one, "Wing_L02" none)
    // exact: the name alone; loose: a number after it too, whatever the key ("head": "Head1").
    const auto find = [&](const Key& key, bool exact, bool loose = false) {
        std::int32_t best = -1;
        int score = 0;
        for (std::int32_t i = 0; i < n && score < 2; ++i) {
            const int s = Own(bones[i].name) ? KeyMatch(bones[i].name, key, loose) : 0;
            if (s > score && (s == 2 || !exact)) {
                best = i;
                score = s;
            }
        }
        return best;
    };
    const auto chain_at = [&](std::int32_t b) -> Chain {
        if (b < 0 || (!any_side && Side(bones[b].name) != side)) {
            return {};
        }
        if (const Chain c = ChildOf(bones, b, side, any_side); c.Valid()) {
            return c;
        }
        const std::int32_t p = bones[b].parent;
        if (p < 0 || p >= n || !Own(bones[p].name) ||
            (!any_side && Side(bones[p].name) != side)) {
            return {};
        }
        for (std::int32_t i = 0; i < n; ++i) {
            if (i != b && bones[i].parent == p && Own(bones[i].name)) {
                return {}; // (a joint of several: not a plain segment)
            }
        }
        return {p, b};
    };
    if (site.key[0] != 0) {
        const std::int32_t named = find(site.key, false);
        if (const Chain c = chain_at(named); c.Valid()) {
            return c;
        }
        // No bone of its name: its glued number as the segment's, exactly (never a prefix:
        // "l_leg1" is not "L_Leg10"), as written, then zero-padded to two and three digits ("neck"
        // 3: "Neck3"; "l_leg" 4: "L_Leg04"). Never another bone when its own is there and gives
        // no cut (the review, 2026-11-16: "L_Leg" struck, "L_Leg1" cut).
        if (named < 0 && site.key_number >= 0) {
            std::size_t k = 0;
            while (k < KeyChars && site.key[k] != 0) {
                ++k;
            }
            char digits[6]{};
            std::size_t d = 0;
            std::int32_t v = site.key_number;
            do {
                digits[d++] = static_cast<char>('0' + v % 10);
                v /= 10;
            } while (v > 0 && d < 5);
            for (std::size_t width = d; width <= 3; ++width) {
                if (width < d || k + width >= KeyChars || (width > d && width < 2)) {
                    continue;
                }
                Key numbered = site.key;
                for (std::size_t i = 0; i < width; ++i) {
                    numbered[k + i] = i < width - d ? '0' : digits[width - 1 - i];
                }
                if (const Chain c = chain_at(find(numbered, true)); c.Valid()) {
                    return c;
                }
            }
        }
    }
    if (site.limb == Limb::Head) {
        return chain_at(find(KeyOf("head"), false, true));
    }
    return {};
}

// The site's bone in this skeleton (its side's; the neck has none) and its next joint, a child
// of it. Every bone of the kind is tried, so a chain of them ("Neck", "Neck1" -> "Head") is cut
// on the one the next joint hangs from. None: the struck body's own bone (KeyChain). Invalid
// when there is neither: that enemy is not cut there.
inline Chain FindChain(const Site& site, std::span<const BoneRef> bones) {
    if (site.bone == Bone::None || bones.size() > MaxBones) {
        return {};
    }
    const int side = Detail::SideOf(site.limb);
    // A foot struck where a hock lies between it and the shin (a dog's): off at the hock's bone.
    if (site.bone == Bone::Calf && site.end) {
        for (std::size_t i = 0; i < bones.size(); ++i) {
            const std::int32_t p = bones[i].parent;
            if (p >= 0 && static_cast<std::size_t>(p) < bones.size() &&
                Detail::Own(bones[i].name) && Detail::Has(bones[i].name, "foot") &&
                Detail::Side(bones[i].name) == side && Detail::Own(bones[p].name) &&
                Detail::Has(bones[p].name, "horselink") && Detail::Side(bones[p].name) == side) {
                return {p, static_cast<std::int32_t>(i)};
            }
        }
    }
    if (site.limb == Limb::Head && ManyHeaded(bones)) {
        if (const Chain c = KeyChain(site, bones); c.Valid()) {
            return c;
        }
    }
    bool named = false; // a bone of the kind in this skeleton, joined to it: a broken chain, no cut
    for (std::size_t c = 0; c < bones.size(); ++c) {
        if (!Detail::IsBone(bones[c].name, site.bone) || Detail::Side(bones[c].name) != side) {
            continue;
        }
        named = named || bones[c].parent >= 0;
        for (std::size_t i = 0; i < bones.size(); ++i) {
            if (bones[i].parent == static_cast<std::int32_t>(c)) {
                named = true;
                if (Detail::IsChild(bones[i].name, site.bone)) {
                    return {static_cast<std::int32_t>(c), static_cast<std::int32_t>(i)};
                }
            }
        }
    }
    // None of its kind (a creature's skeleton; a stray unjoined one, c1300's "neck", counts as
    // none): the struck body's own bone. A head always may (c5510's neck of five, no head bone
    // joined to it: the struck neck's own bone); a limb with a broken chain is not cut. Never in
    // half by a key: a creature's pelvis is its root, the whole of it (the review, 2026-11-16).
    if (site.limb != Limb::Torso && (!named || site.limb == Limb::Head)) {
        if (const Chain c = KeyChain(site, bones); c.Valid()) {
            return c;
        }
    }
    // A worm's body by any name (c5033's ragdoll says "Neck_B_003", its bones "SpineA_07"): its
    // first segment; where the blow landed then decides (NearestChain).
    if (ByContact(site, bones) && WormLike(bones)) {
        for (std::size_t i = 0; i < bones.size(); ++i) {
            if (!Detail::Own(bones[i].name) ||
                !(Detail::Has(bones[i].name, "spine") || Detail::Has(bones[i].name, "neck"))) {
                continue;
            }
            const Chain c = Detail::ChildOf(bones, static_cast<std::int32_t>(i), 0, true);
            if (c.Valid() && Detail::SameChain(bones[c.cut].name, bones[c.child].name)) {
                return c;
            }
        }
    }
    return {};
}

// Whether the struck body's own bone (Site::key) decides this site's cut in this skeleton: then
// another body of the same limb and kind (another leg's segment, another neck) may cut where this
// one did not, and a failure says nothing of the model's other hits there (the uncuttable table
// keeps one bit a limb and kind: it is not marked; the review, 2026-11-16).
inline bool KeyDecides(const Site& site, std::span<const BoneRef> bones) {
    if (site.bone == Bone::Segment || site.limb == Limb::Head || ByContact(site, bones)) {
        return true;
    }
    if (site.limb == Limb::Torso || bones.size() > MaxBones) {
        return false;
    }
    const int side = Detail::SideOf(site.limb);
    for (std::size_t c = 0; c < bones.size(); ++c) {
        if (!Detail::IsBone(bones[c].name, site.bone) || Detail::Side(bones[c].name) != side) {
            continue;
        }
        if (bones[c].parent >= 0) {
            return false;
        }
        for (std::size_t i = 0; i < bones.size(); ++i) {
            if (bones[i].parent == static_cast<std::int32_t>(c)) {
                return false;
            }
        }
    }
    return true;
}

// Whether every head hit on this skeleton cuts where this one did (`got`; invalid: no cut): the
// plain head's, and each bone's a hit could name (by its key; a struck name that names no bone
// ends at the plain head's). Only then is a head failure the model's and not the struck bone's:
// the uncuttable table keeps one bit for every head hit (c1190's heads cut at "HeadK001", never at
// "HeadK001_autoTerminal"; numbered necks, one named by no bone; a code review, 2026-11-17).
inline bool EveryHeadHitCutsAs(const Chain& got, std::span<const BoneRef> bones) {
    const auto same = [&](const Chain& c) {
        return c.Valid() ? got.Valid() && c.cut == got.cut && c.child == got.child : !got.Valid();
    };
    if (!same(FindChain(SiteOf("Head"), bones))) {
        return false;
    }
    for (const BoneRef& b : bones) {
        Site s = SiteOf(b.name);
        if (s.limb != Limb::Head) {
            continue;
        }
        if (!same(FindChain(s, bones))) {
            return false;
        }
        // ... and by its whole name: a struck "Head001001" is bone "Head001", which SiteOf reads
        // as "Head" and its counter (the review, 2026-11-17).
        s.key = Detail::ExactKey(b.name);
        s.key_number = -1;
        if (s.key[0] != 0 && !same(FindChain(s, bones))) {
            return false;
        }
    }
    return true;
}

// What a failure every kill here would repeat (no bones to cut through; no mesh blending into them
// in any look) says, for the kill hook's tables (no bite where no cut can come): Model, the
// model's at this limb and kind (Cache::Uncuttable: every hit there ends alike); Body, this struck
// body's alone (Cache::FailedHits: its own bone decided, another of the limb may cut).
enum class FailScope : std::uint8_t { None, Model, Body };
inline FailScope FailureScope(const Site& site, bool heavy, const Chain& got,
                              std::span<const BoneRef> bones) {
    // Neither cache distinguishes wrist from forearm or ankle from shin. A heavy blow's
    // replacement site and a contact-selected segment can also change on the next kill.
    if (heavy || site.bone == Bone::Forearm || site.bone == Bone::Calf || ByContact(site, bones)) {
        return FailScope::None;
    }
    // CutChain can reject a real chain because the allowed joint is too far from this blow.
    // Only recheck on failure, so a genuinely missing chain can still be remembered.
    if (!got.Valid() && FindChain(site, bones).Valid()) {
        return FailScope::None;
    }
    if (!KeyDecides(site, bones)) {
        return FailScope::Model;
    }
    return site.limb == Limb::Head && EveryHeadHitCutsAs(got, bones) ? FailScope::Model
                                                                     : FailScope::Body;
}

// A wrist's or an ankle's cut only where the chain is the forearm's or the shin's own (a dog's foot
// comes off at its hock: that segment, whole).
inline Site Settle(const Site& site, std::span<const BoneRef> bones, const Chain& chain) {
    return site.end && chain.Valid() &&
                   !Detail::IsBone(bones[static_cast<std::size_t>(chain.cut)].name, site.bone)
               ? WholeBone(site)
               : site;
}
// The first bone that comes off: the cut bone, or the hand (the foot) below it (Site::end).
constexpr std::int32_t PieceRoot(const Site& site, const Chain& chain) {
    return site.end ? chain.child : chain.cut;
}

// The detached piece's bones (sever_mesh.h Split's mask, 0 / 1 per bone): PieceRoot and
// everything below it, except another limb hanging from it (the arms off the neck: a head comes
// off alone; cut in half, the arms go with the upper body and only a leg's bones stay), and the
// segment's own twist bones of its side wherever they hang. Every bone is
// walked up at most once per bone count: a broken (looping) skeleton ends. False, the mask all 0,
// without a valid chain or room.
inline bool DetachedMask(const Site& site, std::span<const BoneRef> bones, const Chain& chain,
                         std::span<std::uint8_t> mask) {
    std::fill(mask.begin(), mask.end(), std::uint8_t{0});
    const auto n = static_cast<std::int32_t>(bones.size());
    if (!chain.Valid() || chain.cut >= n || chain.child >= n || bones.size() > MaxBones ||
        mask.size() < bones.size()) {
        return false;
    }
    const int side = Detail::SideOf(site.limb);
    // A head cut through a neck leaves another limb hung off it on the body; one through the head's
    // own bone (a creature's, by its key) takes everything on the head (ears, mandibles).
    const bool neck_cut = site.limb == Limb::Head && Detail::IsBone(bones[chain.cut].name, Bone::Neck);
    const std::int32_t root = PieceRoot(site, chain);
    // The segment's own twist bones: not a hock's, which keeps the shin's; not a wrist's.
    const bool twists = !site.end && Detail::IsBone(bones[chain.cut].name, site.bone);
    // (Bit 2: the bone has a child, for the head's rule below; cleared at the end.)
    for (std::int32_t i = 0; i < n; ++i) {
        if (bones[i].parent >= 0 && bones[i].parent < n) {
            mask[static_cast<std::size_t>(bones[i].parent)] |= 2;
        }
    }
    for (std::int32_t i = 0; i < n; ++i) {
        const std::string_view name = bones[i].name;
        bool in = twists && Detail::IsTwist(name, site.bone) && Detail::Side(name) == side;
        std::int32_t at = i;
        for (std::int32_t steps = 0; !in && at >= 0 && at < n && steps <= n; ++steps) {
            if (at == root) {
                in = true;
            } else if (site.limb == Limb::Torso ? Detail::Has(bones[at].name, "thigh")
                                                : Detail::LimbRoot(bones[at].name)) {
                break;
            } else if (neck_cut && bones[at].parent == chain.cut &&
                       Detail::Side(bones[at].name) != 0 && (mask[at] & 2) != 0 &&
                       Detail::LimbChain(bones[at].name)) {
                break; // another limb hung off the neck (c1400's arms): not the head's
            } else {
                at = bones[at].parent;
            }
        }
        mask[i] = static_cast<std::uint8_t>((mask[i] & 2) | (in ? 1 : 0));
    }
    for (std::int32_t i = 0; i < n; ++i) {
        mask[i] &= 1;
    }
    return true;
}

// The claw's slash at the hit: its edge (base -> tip) and its motion (the tip's velocity).
struct Slash {
    bool known{false};
    Vec3 edge{}, motion{};
};

struct Plane {
    bool ok{false};
    Vec3 origin{}, normal{}; // the normal points to the detached side (sever_mesh.h Cut)
    float t{0.0f};           // where along the bone
    float tilt_deg{0.0f};    // how far the slash turned it off square
};

namespace Detail {
inline Vec3 Sub(Vec3 a, Vec3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
inline Vec3 Add(Vec3 a, Vec3 b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
inline Vec3 Mul(Vec3 a, float s) {
    return {a.x * s, a.y * s, a.z * s};
}
inline float Dot(Vec3 a, Vec3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
inline Vec3 Cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline bool Finite(Vec3 a) {
    return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z);
}
// Unit `a`, or false when it is too short or not finite.
inline bool Unit(Vec3 a, float min_len, Vec3& out) {
    const float len = std::sqrt(Dot(a, a));
    if (!Finite(a) || !std::isfinite(len) || len < min_len) {
        return false;
    }
    out = Mul(a, 1.0f / len);
    return true;
}
} // namespace Detail

// The native corpse shrinks the limb onto a joint. Translate a wound only far enough along
// its own bone for its depth range to reach that joint. Its lateral skin outline stays put.
struct StumpSection {
    Vec3 joint{NAN, NAN, NAN};
    Vec3 axis{};
    float low{INFINITY}, high{-INFINITY};

    void Include(Vec3 vertex) {
        const float depth = Detail::Dot(Detail::Sub(vertex, joint), axis);
        low = std::min(low, depth);
        high = std::max(high, depth);
    }

    Vec3 Place(Vec3 middle) const {
        if (!Detail::Finite(joint)) return middle;
        if (low > high) return joint; // unrelated fallback root: no known cut axis
        return Detail::Sub(middle, Detail::Mul(axis, std::clamp(0.0f, low, high)));
    }
};

// The tilt a cut at `t` along a bone of `length` may take on a limb `radius_m` thick (both m):
// at the limb's surface the tilted plane may reach JointClearance of the way to the nearer
// joint, never past it. No radius known (0): the site's tilt alone.
inline float TiltRoom(float t, float length, float radius_m, float site_deg) {
    if (!(radius_m > 0.0f) || !std::isfinite(radius_m)) {
        return site_deg;
    }
    const float room = std::min(t, 1.0f - t) * length * JointClearance;
    const float deg = std::atan(std::max(room, 0.0f) / radius_m) * 57.29578f;
    return std::min(site_deg, deg);
}

// Whether what a cut takes off is too big for one blow: `thick_m` across where it is cut (0: not
// known), `long_m` from there to its far end.
constexpr bool TooBig(Limb limb, bool worm, float thick_m, float long_m) {
    if (!worm && (limb == Limb::Head || limb == Limb::Torso)) {
        return false;
    }
    if (!(thick_m > 0.0f)) {
        return long_m > MaxUnknownLongM;
    }
    return thick_m > MaxCutThickM || 0.7853982f * thick_m * thick_m * long_m > MaxPieceM3;
}

// Prefer the first surviving mapped ancestor, then the nearest surviving joint. The offline
// model tool has no live skeleton and omits both spans. -1 means no safe attachment.
inline std::int32_t BodyBone(std::span<const BoneRef> bones, std::span<const Vec3> joints,
                             std::span<const std::uint8_t> mask, std::int32_t root,
                             std::span<const std::int16_t> map = {},
                             std::span<const std::uint8_t> hidden = {}) {
    const auto n = static_cast<std::int32_t>(std::min({bones.size(), joints.size(), mask.size()}));
    if (root < 0 || root >= n) {
        return -1;
    }
    const auto available = [&](std::size_t b) {
        if (map.empty() && hidden.empty()) {
            return true;
        }
        if (b >= map.size() || map[b] < 0) {
            return false;
        }
        const auto h = static_cast<std::size_t>(map[b]);
        return h < hidden.size() && !hidden[h];
    };
    std::int32_t parent = bones[static_cast<std::size_t>(root)].parent;
    for (std::int32_t steps = 0; parent >= 0 && parent < n && steps < n; ++steps) {
        const auto b = static_cast<std::size_t>(parent);
        if (mask[b] != 0) {
            break;
        }
        if (available(b)) {
            return parent;
        }
        parent = bones[b].parent;
    }
    std::int32_t best = -1;
    float best_d2 = INFINITY;
    for (std::int32_t i = 0; i < n; ++i) {
        const auto b = static_cast<std::size_t>(i);
        if (mask[b] != 0 || !available(b) || !Detail::Own(bones[b].name)) {
            continue;
        }
        const Vec3 d = Detail::Sub(joints[b], joints[static_cast<std::size_t>(root)]);
        const float d2 = Detail::Dot(d, d);
        if (d2 < best_d2) {
            best = i;
            best_d2 = d2;
        }
    }
    return best;
}

// How far the bones that come off reach from `joint` (m): how long the piece is.
inline float ReachM(std::span<const BoneRef> bones, std::span<const Vec3> joints,
                    std::span<const std::uint8_t> mask, Vec3 joint) {
    float far2 = 0.0f;
    for (std::size_t i = 0; i < bones.size() && i < joints.size() && i < mask.size(); ++i) {
        if (mask[i] == 0 || !Detail::Own(bones[i].name) || Detail::Has(bones[i].name, "weapon")) {
            continue;
        }
        const Vec3 d = Detail::Sub(joints[i], joint);
        if (Detail::Finite(d)) {
            far2 = std::max(far2, Detail::Dot(d, d));
        }
    }
    return std::sqrt(far2);
}

// The cut across a bone from `joint0` (its parent end) to `joint1` (toward the detached side),
// at `contact` projected onto it (kept within the site's span), square to the bone and turned
// toward the slash's plane (the edge swept along its motion) by up to the site's tilt, less on a
// limb too thick for it (`radius_m`, the live adapter's measure of the mesh round the bone; 0
// unknown). All in one frame (the live adapter's: the frozen pose's model space, metres). Not ok
// for a missing or degenerate bone; a degenerate slash just leaves it square.
inline Plane CutPlane(Vec3 joint0, Vec3 joint1, Vec3 contact, const Site& site, const Slash& slash,
                      float radius_m = 0.0f) {
    using namespace Detail;
    Plane out;
    Vec3 axis{};
    const Vec3 bone = Sub(joint1, joint0);
    if (site.bone == Bone::None || !Finite(joint0) || !Unit(bone, MinBoneM, axis) ||
        !(site.t_min >= 0.0f && site.t_min <= site.t_max && site.t_max <= 1.0f)) {
        return out;
    }
    const float length = std::sqrt(Dot(bone, bone));
    float t = Finite(contact) ? Dot(Sub(contact, joint0), axis) / length : 0.5f;
    t = std::clamp(std::isfinite(t) ? t : 0.5f, site.t_min, site.t_max);
    out.ok = true;
    out.t = t;
    out.origin = Add(joint0, Mul(bone, t));
    out.normal = axis;
    // The slash's plane holds the edge and its motion; its normal, onto the detached side.
    Vec3 edge{}, motion{}, slash_n{};
    if (!slash.known || !Unit(slash.edge, 1e-3f, edge) || !Unit(slash.motion, 1e-3f, motion) ||
        !Unit(Cross(edge, motion), 0.05f, slash_n)) {
        return out; // parallel edge and motion (a stab), or no slash: square
    }
    if (Dot(slash_n, axis) < 0.0f) {
        slash_n = Mul(slash_n, -1.0f);
    }
    const float cos_tilt = std::clamp(Dot(slash_n, axis), -1.0f, 1.0f);
    const float tilt = std::acos(cos_tilt) * 57.29578f;
    const float limit =
        std::clamp(TiltRoom(t, length, radius_m, site.max_tilt_deg), 0.0f, 89.0f);
    if (tilt <= limit) {
        out.normal = slash_n;
        out.tilt_deg = tilt;
        return out;
    }
    // Turned only `limit` from square, toward the slash.
    Vec3 toward{};
    if (!Unit(Sub(slash_n, Mul(axis, cos_tilt)), 1e-4f, toward)) {
        return out;
    }
    const float r = limit / 57.29578f;
    out.normal = Add(Mul(axis, std::cos(r)), Mul(toward, std::sin(r)));
    out.tilt_deg = limit;
    return out;
}

} // namespace VR::Sever
