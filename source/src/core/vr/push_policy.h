// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "core/vr/wheel_rev.h"

// The rules of a hit's push on a LIVE enemy (core/vr/bloodborne_push.h moves it): which hits push,
// how far for the enemy's size, and which way. Pure: no game access.
//
// The user, 2026-11-29: Logarius' Wheel grinding while it revs ("push them back a bit", no
// stagger); "make the stake driver's charged transformed attack also push an enemy back IF the hit
// is not going to kill them (do 1m push back for that one), depending on enemy size"; "same for
// the kirkhammer transformed (a strong swing should push them depending the direction of the swing
// etc), only if it doesn't kill them".
namespace VR::Push {

// ---- Which hit ----------------------------------------------------------------------------------

enum class Hit : std::uint8_t {
    None,
    WheelGrind,    // Logarius' Wheel's grinding hit while it spins
    StakeBlast,    // the Stake Driver's charged transformed attack
    HammerHeavy,   // the Kirkhammer's hammer, a heavy swing
    HammerCharged, // ... a charged one
    ShieldBash,        // a bash with a shield in the left hand (core/vr/shield_bash.h)
    ShieldBashCharged, // ... charged by three taps of the right weapon on it
};

// The stake's and the hammer's pushes are ON (the user, 2026-11-29: "if you built it don't switch
// it off", "keep the pushes if you built them that's fine"). Tests: VR_HIT_PUSH_STRONG=0 leaves
// only the wheel's grind (core/vr/bloodborne_push.cpp).
inline constexpr bool StrongHitsPush = true;

constexpr bool StrongHit(Hit h) {
    return h == Hit::StakeBlast || h == Hit::HammerHeavy || h == Hit::HammerCharged;
}

constexpr const char* HitName(Hit h) {
    return h == Hit::WheelGrind      ? "the wheel's grind"
           : h == Hit::StakeBlast    ? "the stake's blast"
           : h == Hit::HammerHeavy   ? "a heavy hammer swing"
           : h == Hit::HammerCharged ? "a charged hammer swing"
           : h == Hit::ShieldBash    ? "a shield bash"
           : h == Hit::ShieldBashCharged ? "a charged shield bash"
                                     : "nothing";
}

// The game's own knock-back of a hit (the damage result's metres) `scale` times as far. A hit that
// holds its enemy in place (0) and a value that is none stay as they are.
inline float KnockbackAt(float metres, float scale) {
    return std::isfinite(metres) && metres > 0.0f ? metres * scale : metres;
}

struct Shove {
    float metres{0.0f};  // on a person-sized enemy
    float seconds{0.0f}; // eased out over this
    float max_off_deg{0.0f}; // its direction at most this far off "away from the hunter"
    bool swing_dir{false};   // along the blade's motion (else straight away)
    bool yields{false};      // to the game's own knock-back (ReactHoldS, ReactionClip below)
};

inline constexpr int KirkhammerVariation = 800;

// The three physical hammer rows in melee_moves.h. The damage result identifies
// the weapon even when a second part (head/shaft) carries another attack handle.
constexpr bool HammerAttackRow(int behavior) {
    constexpr int base = 100000000 + KirkhammerVariation * 1000;
    return behavior == base + 400 || behavior == base + 910 || behavior == base + 930;
}

// Ordinary mob families for the playtest. A small capsule alone cannot distinguish
// a huntsman from Gascoigne. Unverified families use the normal hit reaction.
constexpr bool HammerMob(int model) {
    switch (model) {
    case 1000: case 2000: case 2010: case 2600: case 2610:
    case 2630: case 2631: case 2632: case 2640:
        return true;
    default:
        return false;
    }
}

// The slower or narrower part of a stroke limits its chance. The previous
// strong-stroke odds are the middle anchor; extra follow-through has a ceiling.
inline float HammerKnockdownChance(float peak_mps, float arc_deg, bool charged, bool heavy,
                                   bool judged_light, float streak_scale = 1.f) {
    if (!std::isfinite(peak_mps) || !std::isfinite(arc_deg) || peak_mps <= 2.8f || arc_deg <= 40.f)
        return 0.f;
    const bool charged_hit = charged && !judged_light;
    const bool heavy_hit = heavy && !judged_light;
    // Scale the one roll before the weight check. Keep a successful launch intact.
    const float scale = charged_hit ? 1.f : std::clamp(streak_scale, 0.f, 1.f);
    if (!(scale > 0.f)) return 0.f;
    const float strong = charged_hit ? .65f : heavy_hit ? .20f : .05f;
    if (peak_mps <= 4.f || arc_deg <= 70.f) {
        return scale * strong * std::min((peak_mps - 2.8f) / (4.f - 2.8f), (arc_deg - 40.f) / 30.f);
    }
    const float full = charged_hit ? .75f : heavy_hit ? .24f : .06f;
    const float follow = std::min({(peak_mps - 4.f) / (4.8f - 4.f), (arc_deg - 70.f) / 15.f, 1.f});
    return scale * std::lerp(strong, full, follow);
}

// One roll per swing and victim, including repeat damage callbacks from the shaft and head.
inline float HammerRoll(std::uint32_t swing, std::uint32_t target) {
    std::uint32_t x = swing * 0x9e3779b9u + target;
    x ^= x >> 16;
    x *= 0x85ebca6bu;
    x ^= x >> 13;
    x *= 0xc2b2ae35u;
    x ^= x >> 16;
    return static_cast<float>(x >> 8) * (1.f / 16777216.f);
}

// The knockdown chance's share for an enemy of `kg`: whole up to HammerFullKg, then falling off
// as (HammerFullKg / kg)^HammerWeightFalloff (the user, 2026-12-03: "make it scale a bit more
// slowly"; 1 until then: a 155 kg Scourge Beast 0.48 -> 0.58, 300 kg 0.25 -> 0.35).
inline constexpr float HammerFullKg = 75.f;
inline constexpr float HammerWeightFalloff = .75f;
inline float HammerWeightShare(float kg) {
    return kg > 0.f && std::isfinite(kg)
               ? std::min(1.f, std::pow(HammerFullKg / kg, HammerWeightFalloff))
               : 0.f;
}

// A killing blow of the hammer and its knockdowns (bloodborne_ragdoll.cpp). The kill throws the
// body as any other weapon's does (the kill ragdoll, with its heavy two-hand and charged push;
// with the knockdowns every hammer row kept the game's own death for one build, then the user,
// 2026-11-30: "Yes, restore it"). Only an enemy that already lies limp in a hammer knockdown keeps
// the game's own death: the knockdown hands that body back. A knockdown asked for and not begun
// (the same swing's other part, the shaft before the head) is dropped: the kill takes the body.
enum class HammerKill : std::uint8_t { Throw, DropKnockdownThenThrow, OwnDeath };

constexpr HammerKill HammerKillOf(bool hammer_row, bool in_hammer_knockdown, bool limp) {
    if (!hammer_row || !in_hammer_knockdown) {
        return HammerKill::Throw;
    }
    return limp ? HammerKill::OwnDeath : HammerKill::DropKnockdownThenThrow;
}

// The Kirkhammer's hammer (form B, both hands or one), a swing the classifier let through as a
// heavy or a charged one; never its transform attack (that one may still strike as the sword).
constexpr Hit HammerHit(int variation, bool form_b, bool transform, bool heavy, bool charged,
                        bool judged_light) {
    if (variation != KirkhammerVariation || !form_b || transform || judged_light) {
        return Hit::None;
    }
    return charged ? Hit::HammerCharged : heavy ? Hit::HammerHeavy : Hit::None;
}

constexpr Shove ShoveOf(Hit h) {
    switch (h) {
    case Hit::WheelGrind:
        // (Its own flinch and knock-back are switched off in the damage record: nothing to
        // yield to.)
        return {VR::WheelRev::GrindPushM, VR::WheelRev::GrindPushS, 0.0f, false, false};
    case Hit::StakeBlast:
        return {1.0f, 0.30f, 30.0f, true, true}; // along the stake, nearly straight back
    case Hit::HammerHeavy:
        return {0.5f, 0.28f, 75.0f, true, true}; // where the hammer was going: sideways too
    case Hit::HammerCharged:
        return {0.8f, 0.30f, 75.0f, true, true};
    case Hit::ShieldBash:
        // Straight away from the hunter (a shield has no blade's line), ON TOP of the game's own
        // flinch: a bash's flinch alone throws a person-sized enemy back about 0.3 m (measured in
        // the mock, 2026-12-02: 0.30 m, the charged one's large stagger 0.34 m). The whole of it:
        // a very fast bash's or a very strong hunter's (shield_bash.h Force gives the share).
        return {0.25f, 0.25f, 0.0f, false, false};
    case Hit::ShieldBashCharged:
        return {0.7f, 0.30f, 0.0f, false, false};
    case Hit::None:
        break;
    }
    return {};
}

// ---- Only a hit it lives through ------------------------------------------------------------------

// The hit leaves HP (the game truncates the final damage into the HP store, as
// core/vr/ragdoll_kill.h HitDamage): a kill is the ragdoll's, never a push. A hit that takes
// nothing (immune, a part that takes no damage) pushes nothing either.
inline bool Survives(std::int32_t hp, float damage) {
    if (hp <= 0 || !std::isfinite(damage) || !(damage > 0.0f)) {
        return false;
    }
    return damage < 2.0e9f && static_cast<std::int64_t>(damage) < hp;
}

// ---- How far for its size -------------------------------------------------------------------------

// The enemy's bulk is its hit capsule's radius x height (NpcParam hitRadius, hitHeight): a Yharnam
// huntsman 0.30..0.35 x 1.8, Father Gascoigne 0.30 x 2.0, a dog 0.5 x 1.5, a church giant
// 0.5 x 2.5, a brick troll 0.7 x 2.1, a Scourge Beast 0.9 x 2.0 (96 of its 100 rows; a few are
// 0.5 or 0.6 wide), Vicar Amelia 1.1 x 4.0, the Cleric Beast 2.2 x 6.0. A person or smaller gets
// the whole push; a bigger one the share its bulk leaves (a troll 0.41, a Scourge Beast 0.33);
// one whose share is under NoPushBelow is not moved at all (Amelia 0.14, the Cleric Beast 0.05).
inline constexpr float PersonBulk = 0.6f;
inline constexpr float NoPushBelow = 0.2f;
// Its size not known (the table not read, a row with no capsule): a careful half.
inline constexpr float UnknownShare = 0.5f;

inline float SizeShare(float radius, float height) {
    if (!std::isfinite(radius) || !std::isfinite(height) || !(radius > 0.0f) || !(height > 0.0f)) {
        return UnknownShare;
    }
    const float share = std::min(PersonBulk / (radius * height), 1.0f);
    return share < NoPushBelow ? 0.0f : share;
}

// ---- Which way ------------------------------------------------------------------------------------

struct Dir {
    float x{0.0f}, z{0.0f}; // horizontal, unit; both 0: no direction (no push)
    constexpr bool Valid() const {
        return x != 0.0f || z != 0.0f;
    }
};

inline constexpr float DriveMinSpeed = 0.5f; // m/s: a blade slower than this gives no direction

// The push's direction on the ground. `away_*`: from the hunter to the enemy (any length; none
// when they stand on one spot). `drive_*`: where the blow was going, in the world (the blade's
// velocity at the hit, or the stake's line; its length a speed in m/s), used when `drive_ok`.
//  - A level blow pushes along itself; the more it goes down or up (a chop), the more the push
//    turns to straight away: a pure chop pushes straight back.
//  - Never toward the hunter: at most `max_off_deg` off "away" (a swing across the enemy pushes
//    it sideways, a backhand coming back at the hunter still mostly sideways).
inline Dir Direction(float away_x, float away_z, bool drive_ok, float drive_x, float drive_y,
                     float drive_z, float max_off_deg) {
    Dir a{};
    if (const float len = std::hypot(away_x, away_z); std::isfinite(len) && len > 1e-4f) {
        a = {away_x / len, away_z / len};
    }
    const float speed = std::sqrt(drive_x * drive_x + drive_y * drive_y + drive_z * drive_z);
    if (!drive_ok || !std::isfinite(speed) || speed < DriveMinSpeed) {
        return a;
    }
    const float hx = drive_x / speed, hz = drive_z / speed; // (length 0..1: how level it is)
    const float level = std::min(std::hypot(hx, hz), 1.0f);
    float dx = hx + a.x * (1.0f - level), dz = hz + a.z * (1.0f - level);
    const float len = std::hypot(dx, dz);
    if (!(len > 1e-4f)) {
        return a;
    }
    dx /= len;
    dz /= len;
    if (!a.Valid()) {
        return {dx, dz};
    }
    const float max_off = std::clamp(max_off_deg, 0.0f, 180.0f) * 3.14159265f / 180.0f;
    const float along = dx * a.x + dz * a.z;
    if (along >= std::cos(max_off)) {
        return {dx, dz};
    }
    // Past the limit: "away" turned by the limit to the blow's side.
    const float px = -a.z, pz = a.x; // "away" turned a quarter
    const float lateral = dx * px + dz * pz;
    // A straight pull toward the hunter has no side. Match the kill ragdoll
    // instead of arbitrarily launching a living enemy to one side.
    if (std::abs(lateral) < 1e-4f) return a;
    const float side = lateral > 0.0f ? 1.0f : -1.0f;
    const float c = std::cos(max_off), s = std::sin(max_off) * side;
    return {a.x * c + px * s, a.z * c + pz * s};
}

// The blast can hit anywhere around the hunter. Ease out its steering over the last
// 15 degrees before the stake points across the enemy. Direction handles pitch separately.
inline float StakeSteeringLimit(float away_x, float away_z, float line_x, float line_z) {
    const float along = away_x * line_x + away_z * line_z;
    if (!(along > 0.0f) || !std::isfinite(along)) {
        return 0.0f;
    }
    constexpr float fade_start_cos = 0.25881905f; // cos(75 degrees)
    const float away_len = std::hypot(away_x, away_z);
    const float fade_start = fade_start_cos * away_len * std::hypot(line_x, line_z);
    if (!(away_len > 1e-4f) || !(fade_start > 0.0f) || !std::isfinite(fade_start)) {
        return 0.0f;
    }
    const float t = std::min(along / fade_start, 1.0f);
    return ShoveOf(Hit::StakeBlast).max_off_deg * t * t * (3.0f - 2.0f * t);
}

// ---- Not on top of the game's own knock-back --------------------------------------------------------

// A strong hit that staggers an enemy already throws it back: its hit reaction's animation
// carries the throw (in the mock a Yharnam huntsman that lives through the stake's blast went
// 3.8 m back with no push of ours, about 2 m of it in the first quarter second; under a heavy
// hammer swing 1.25 m. The user, 2026-11-29: "shouldn't push too much ... so it doesn't break
// the gameplay, enough to be noticeable and make the weapons feel powerful"). So the stake's
// and the hammer's push first looks at what the enemy does (YieldOf):
//  - ReactHoldS after the hit (about the hit stop) it plays no hit reaction: it shrugged the blow
//    off (one mid-attack with its poise, a boss): the whole push, at once;
//  - it plays a hit reaction: ThrownHoldS after the hit, how far has the game moved it away?
//      * ThrownM or more: the game is throwing it back itself. Only the part of our push ACROSS
//        that is left (a hammer swung sideways still carries it sideways), nothing along it;
//      * less: it flinched where it stood (a big one). The push, less what it did move.
// Each wait is also a number of the enemy's own updates: its clip and its knock-back advance with
// the game's frames, so after a stall (a shader built at the hit) time alone would decide before
// either shows.
inline constexpr float ReactHoldS = 0.10f;
inline constexpr int ReactMinUpdates = 3;
inline constexpr float ThrownHoldS = 0.25f;
inline constexpr int ThrownMinUpdates = 6;
inline constexpr float ThrownM = 0.20f;

// A hit reaction's clip, by FromSoftware's numbering: the last six digits of its TimeAct id are
// 2000..2999 (c2630: flinches 2002030.., knocked down 2002020; its idle 2000000, attacks 3000..).
constexpr bool ReactionClip(std::int32_t anim) {
    return anim > 0 && anim % 1000000 >= 2000 && anim % 1000000 <= 2999;
}

enum class Yield : std::uint8_t {
    Wait,     // not known yet
    Whole,    // it shrugged the blow off: the whole push
    Sideways, // the game throws it back: the sideways part only
    Rest,     // it flinched where it stood: the push less what it moved
};

// `since_s` and `updates`: the time and the enemy's own updates since the hit; `reaction_clip`:
// what it plays now; `moved_away_m`: how far it has moved away from the hunter since the hit.
inline Yield YieldOf(float since_s, int updates, bool reaction_clip, float moved_away_m) {
    if (!(since_s >= ReactHoldS) || updates < ReactMinUpdates) {
        return Yield::Wait;
    }
    if (!reaction_clip) {
        return Yield::Whole;
    }
    if (since_s < ThrownHoldS || updates < ThrownMinUpdates) {
        return Yield::Wait;
    }
    return moved_away_m >= ThrownM ? Yield::Sideways : Yield::Rest;
}

// The push less what the enemy already moved away (never more than the push, never under 0).
inline float RestMetres(float metres, float moved_away_m) {
    const float moved = std::isfinite(moved_away_m) ? std::max(moved_away_m, 0.0f) : 0.0f;
    return std::max(metres - moved, 0.0f);
}

struct Part {
    Dir dir{};
    float metres{0.0f};
};
inline constexpr float AcrossMinM = 0.08f; // a sideways part under this: nothing

// The part of a push (`dir`, `metres`) across "away from the hunter".
inline Part AcrossPart(Dir dir, float away_x, float away_z, float metres) {
    const float len = std::hypot(away_x, away_z);
    if (!dir.Valid() || !std::isfinite(len) || !(len > 1e-4f) || !std::isfinite(metres)) {
        return {};
    }
    const float ax = away_x / len, az = away_z / len;
    const float along = dir.x * ax + dir.z * az;
    const float cx = dir.x - ax * along, cz = dir.z - az * along;
    const float across = std::hypot(cx, cz); // (the sine of its angle off "away")
    const float m = metres * across;
    if (!(m >= AcrossMinM)) {
        return {};
    }
    return {{cx / across, cz / across}, m};
}

// The whole of it: what a hit of this kind does to an enemy of this size.
struct Plan {
    bool push{false};
    float metres{0.0f};
    float seconds{0.0f};
    Dir dir{};
    // It yields to the game's own knock-back (YieldOf): `sideways` is what is left of it when the
    // game throws the enemy back (0 m: nothing); `away` the unit direction from the hunter to the
    // enemy (none: they stand on one spot).
    bool yields{false};
    Part sideways{};
    Dir away{};
};

// `away_*`: from the hunter to the enemy (as Direction's).
inline Plan PlanOf(Hit hit, std::int32_t hp, float damage, float size_share, Dir dir,
                   float away_x, float away_z) {
    Plan p{};
    const Shove s = ShoveOf(hit);
    if (hit == Hit::None || !Survives(hp, damage) || !dir.Valid() || !std::isfinite(size_share)) {
        return p;
    }
    p.metres = s.metres * std::clamp(size_share, 0.0f, 1.0f);
    p.seconds = s.seconds;
    p.dir = dir;
    p.push = p.metres >= 0.02f; // (under 2 cm: not worth a detour's frame)
    if (p.push && s.yields) {
        p.yields = true;
        p.sideways = AcrossPart(dir, away_x, away_z, p.metres);
        // A stagger leaves only the lateral shove. Ease it in above the existing 8 cm
        // dead zone so the stake's fading aim cannot pop between zero and 8 cm.
        constexpr float side_fade_m = 0.04f;
        if (hit == Hit::StakeBlast && p.sideways.metres > 0.0f &&
            p.sideways.metres < AcrossMinM + side_fade_m) {
            const float t = (p.sideways.metres - AcrossMinM) / side_fade_m;
            p.sideways.metres *= t * t * (3.0f - 2.0f * t);
        }
        if (const float len = std::hypot(away_x, away_z); std::isfinite(len) && len > 1e-4f) {
            p.away = {away_x / len, away_z / len};
        }
    }
    return p;
}

} // namespace VR::Push
