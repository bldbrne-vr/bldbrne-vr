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

#include "core/vr/arm_ik.h"
#include "core/vr/seqlock.h"

// The weapon against the walls (vr.ini weapon_wall; 2026-10-12, not yet tried in the game): how a
// contact feels. The weapons are solid (core/vr/solid_weapon.h, on the body's pose copy): each
// update the contact a weapon makes (with the walls, or the two weapons with each other) and the
// controller's motion there go through Contact: a weapon driven into a surface strikes it (a thud
// by the speed, a little spray of sparks); one sliding along it scrapes (a grainy buzz rising with
// the speed, sparks as it goes, core/vr/sparks.h); one resting against it is silent. The
// presenter plays the feel and draws the sparks from State.
//
// Pure (tests/test_weapon_wall.cpp). Metres.
namespace VR::WeaponWall {

using Body::Vec3;

constexpr float StrikeSpeed = 1.2f;     // m/s into the surface as it touches: a strike
constexpr float ScrapeSpeed = 0.15f;     // m/s along it while touching: a scrape ...
constexpr float ScrapeFullSpeed = 2.5f; // ... its feel full at this
constexpr float GapS = 0.06f;           // a contact lost this briefly is the same contact
constexpr float CinderS = 0.08f;        // a cinder this often while scraping
constexpr float StrikeRepeatS = 0.25f;  // no second strike sooner (a blade rattling on a wall)
constexpr float LandRepeatS = 0.15f;    // no second landing sooner (Out::landed)
constexpr float GlitchSpeed = 40.0f;    // a blade "moving" faster: a jump (a recenter), nothing
                                        // (the hardest swing's tip stays well under it)

// One update of the blade: whether the cast touched the map, the surface's normal there (out of
// it, unit) and the blade's own velocity at that point (m/s).
struct Sample {
    float dt{0.0f};
    bool contact{false};
    Vec3 normal{};
    Vec3 v{};
};

struct Out {
    bool strike{false};       // driven into the surface: the thud and a burst of sparks
    float strike_speed{0.0f}; // m/s into it
    bool scraping{false};     // sliding along it
    float scrape_speed{0.0f}; // m/s along it
    bool cinder{false};       // a cinder now (the first as the scrape starts, then every CinderS)
    bool landed{false};       // the contact begins, however slowly (a bare hand's pat: Skin)
    float land_speed{0.0f};   // m/s into it (0: along it, or easing off)
};

// 0 .. 1: how strong a scrape feels at `speed` (m/s along the surface).
constexpr float ScrapeLevel(float speed) {
    const float k = (speed - ScrapeSpeed) / (ScrapeFullSpeed - ScrapeSpeed);
    return k < 0.0f ? 0.0f : k > 1.0f ? 1.0f : k;
}

class Contact {
public:
    Out Step(const Sample& s) {
        Out out{};
        since_strike += s.dt;
        since_land += s.dt;
        if (!s.contact || !(Body::Length(s.v) <= GlitchSpeed)) {
            // No contact (or a jump): one this brief is the same contact, its scrape going on.
            gap += s.dt;
            if (gap > GapS) {
                touching = false;
                scraping = false;
            }
            out.scraping = scraping;
            out.scrape_speed = scraping ? scrape_speed : 0.0f;
            return out;
        }
        gap = 0.0f;
        const bool fresh = !touching;
        touching = true;
        const float into = -Body::Dot(s.v, s.normal);
        const float along = Body::Length(s.v + s.normal * into);
        if (fresh && since_land >= LandRepeatS) {
            out.landed = true;
            out.land_speed = std::max(into, 0.0f);
            since_land = 0.0f;
        }
        if (fresh && into >= StrikeSpeed && since_strike >= StrikeRepeatS) {
            out.strike = true;
            out.strike_speed = into;
            since_strike = 0.0f;
        }
        if (along >= ScrapeSpeed) {
            out.scraping = true;
            out.scrape_speed = along;
            cinder_s = scraping ? cinder_s + s.dt : CinderS; // its first cinder at once
            if (cinder_s >= CinderS) {
                cinder_s = std::fmod(cinder_s, CinderS);
                out.cinder = true;
            }
        }
        scraping = out.scraping;
        scrape_speed = out.scrape_speed;
        return out;
    }

private:
    bool touching{false};
    bool scraping{false};
    float scrape_speed{0.0f};
    float gap{0.0f};
    float since_strike{10.0f};
    float since_land{10.0f};
    float cinder_s{0.0f};
};

// A bare hand's touch (vr.ini hand_touch; core/vr/finger_touch.h): skin, not steel. Its own feel,
// well under a weapon's (until the 2026-11-29 re-review a palm on a wall played the blade's thud,
// buzz and grit): a pat where a weapon thuds, a pop in both hands for a clap, a tick for a slow
// landing (a weapon's is silent), a faint buzz with no grit for a slide, and from the fingers a
// tick as they land and a fainter buzz as they trail along a wall. Pattern amplitudes 0 .. 1: a
// tick or a pat plays raised to haptic_floor (0.3: 0.12 plays at about 0.38); a buzz is a steady
// level, not raised, so it starts at SteadyLeast, the least a Touch motor renders.
namespace Skin {

constexpr float SteadyLeast = 0.10f;

struct Pat {
    float level{0.0f};   // the pulse ...
    float ms{0.0f};
    float tail{0.0f};    // ... and what it fades from, to nothing
    float tail_ms{0.0f}; // (a weapon's thud: 0.55 .. 0.95 for 30 .. 50 ms, fading 120 .. 200 ms)
};

// A hand driven onto something (a strike; `hard`: 0 .. 1 by its speed). `clap`: palm on palm.
[[nodiscard]] constexpr Pat PatOf(float hard, bool clap) {
    const float k = hard < 0.0f ? 0.0f : hard > 1.0f ? 1.0f : hard;
    return clap ? Pat{0.40f + 0.35f * k, 12.0f, 0.22f + 0.18f * k, 35.0f}
                : Pat{0.22f + 0.23f * k, 14.0f + 8.0f * k, 0.12f + 0.10f * k, 40.0f};
}

// A contact begun under a strike's speed (`speed`: m/s into it): a tick's level (10 ms).
[[nodiscard]] constexpr float LandTick(float speed) {
    const float k = speed / StrikeSpeed;
    return 0.12f + 0.10f * (k < 0.0f ? 0.0f : k > 1.0f ? 1.0f : k);
}

// The palm sliding on something (`speed`: m/s along it): its buzz's level, 0.10 .. 0.17 (a
// weapon's scrape: 0.12 .. 0.32, and a tick of grit every 45 ms).
[[nodiscard]] constexpr float Slide(float speed) {
    return speed >= ScrapeSpeed ? SteadyLeast + 0.07f * ScrapeLevel(speed) : 0.0f;
}

// `fingers` landing on something at once: a tick's level (8 ms).
[[nodiscard]] constexpr float FingerTick(int fingers) {
    const int n = fingers < 1 ? 1 : fingers > 4 ? 4 : fingers;
    return 0.10f + 0.03f * static_cast<float>(n - 1);
}

// The fingers trailing along a wall (`speed`: the hand's, m/s): its buzz's level, 0.10 .. 0.13
// (just felt).
[[nodiscard]] constexpr float FingerDrag(float speed) {
    return speed >= ScrapeSpeed ? SteadyLeast + 0.03f * ScrapeLevel(speed) : 0.0f;
}

} // namespace Skin

// What a hand holds that is wood, by its weapon family (EquipParamWeapon id / 100000): the two
// torches (200 the Hunter's Torch, 201 the Torch; the user, 2026-11-29: "If we rub the torch with a
// weapon it should not have sparks nor the grinding sound (since it's wood)") and the Wooden Shield
// (190; "Yes, shield too"). Where one meets the other hand's weapon, or a wall, there is no steel
// on steel: no sparks or grind. A struck torch still plays the tap. It is still solid and the hands still feel the touch.
[[nodiscard]] constexpr bool WoodenFamily(int family) {
    return family == 190 || family == 200 || family == 201;
}

// What meets where the two hands' things touch each other. Steel on steel throws sparks and rings
// (core/vr/blade_sounds.h: the tap, the scrape, the grind). A bare hand in it (hand_touch) is skin:
// neither, and Skin's softer feel. Wood in it (WoodenFamily): neither, with a weapon's own feel in
// the hands.
enum class Meet : std::uint8_t { Steel, Skin, Wood };

[[nodiscard]] constexpr Meet MeetOf(bool bare_left, bool bare_right, bool wood_left,
                                    bool wood_right) {
    return bare_left || bare_right   ? Meet::Skin
           : wood_left || wood_right ? Meet::Wood
                                     : Meet::Steel;
}

// The sparks and the ring of steel: steel on steel only.
[[nodiscard]] constexpr bool SteelOnSteel(Meet m) {
    return m == Meet::Steel;
}

[[nodiscard]] constexpr const char* MeetText(Meet m) {
    return m == Meet::Steel  ? "steel on steel (sparks, the ring and the grind)"
           : m == Meet::Skin ? "a bare hand in it (no sparks, no sound)"
                             : "wood in it, a torch or the Wooden Shield (no sparks, no grind; "
                               "a blow sounds)";
}

// One weapon against the walls, or the two against each other: its strikes and its scrape, and
// where (tracking space, metres: the sparks).
struct Touching {
    std::uint32_t strike_serial{0}; // strikes so far
    float strike_speed{0.0f};       // the newest one's (m/s into the surface)
    bool scraping{false};           // this update
    float scrape_speed{0.0f};       // m/s along the surface
    bool steel{false};              // the weapon touches (sparks), not the bare hand
    bool touching{false};           // the weapon on the map in the newest update, however gently
                                    // (the Church Pick's anchor: core/vr/pick_hook.h)
    std::uint8_t skin{0};           // the bare hands in it (hand_touch; 2: palm on palm): Skin's feel
    std::uint32_t land_serial{0};   // (skin) contacts begun so far, however slowly
    float land_speed{0.0f};         // ... the newest one's (m/s into the surface)
    float point[3]{};               // where it touches ...
    float normal[3]{};              // ... the surface's normal there (unit, out of it)
    float slide[3]{};               // ... and the contact's motion along it (m/s)
};

// Game -> presenter: the body's pose copy writes it every update with the weapons solid
// (core/vr/solid_weapon.h; bloodborne_body.cpp SolidWeapons).
struct State {
    std::array<Touching, 2> hand{}; // 0 left, 1 right: each weapon against the walls
    Touching clash{};               // the two weapons against each other
    // The mapping the points, normals and slides above were put into tracking space with (the
    // body's own, this update): the game's-frame sparks take them back into the world with the
    // same one (bloodborne_quickitems.cpp AddSparks), never a later camera's.
    float anchor_head[3]{};
    float anchor_eye[3]{};
    float anchor_yaw{0.0f};
    float anchor_scale{0.0f}; // 0: none written
    // hand_touch (core/vr/finger_touch.h; an update late): each bare hand's fingers landed on
    // something so far, how many in the newest landing, and their speed along the wall they trail
    // on (m/s; 0: none).
    std::array<std::uint32_t, 2> finger_serial{};
    std::array<std::uint8_t, 2> finger_count{};
    std::array<float, 2> finger_drag{};
    std::int64_t ns{0};             // written at (steady clock)
};

inline SeqLock<State>& Channel() {
    static SeqLock<State> channel;
    return channel;
}

// VR_SOLID_SHAPES=1 (tests): each hand's solid shape where the solver holds it this update, for
// the in-frame overlay (bloodborne_quickitems.cpp): capsules in the world (game units; a == b is
// a sphere), the weapon-clash shape (`now`: green, =new, authored/fitted when ready) and the
// simple wall shape (`old`: red, =old) on the same pose.
struct ShapeCapsule {
    float a[3]{};
    float b[3]{};
    float r{0.0f};
};
struct DebugShapes {
    struct Hand {
        std::array<ShapeCapsule, 8> now{};
        std::array<ShapeCapsule, 8> old{};
        std::uint8_t now_count{0};
        std::uint8_t old_count{0};
    };
    std::array<Hand, 2> hand{}; // 0 left, 1 right
    std::int64_t ns{0};
};

inline SeqLock<DebugShapes>& DebugChannel() {
    static SeqLock<DebugShapes> channel;
    return channel;
}

} // namespace VR::WeaponWall
