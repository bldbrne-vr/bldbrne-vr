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
#include <initializer_list>
#include <ostream>
#include <sstream>
#include <string>

#include "core/vr/arm_ik.h"

// Blade sounds (vr.ini blade_sounds; the tester's 2026-10-13 "when we clang our weapons together ...
// a sword sharpening sound"): your two weapons against each other ring like steel on steel: the
// blade and the gun, or the two blades of the Blade of Mercy / Rakuyo. Torches use the tap only.
// The Wooden Shield has recorded impacts. A bare hand is silent. The weapons need not be
// solid (weapon_wall): with it off they pass through each other and the body's pose copy still
// hears them meet (bloodborne_body.cpp BladeSounds). How a meeting sounds:
//  - a touch that comes in (into the other blade, no slide): a tap (a clink of steel);
//  - a blade drawn along the other: a scrape (a sharpening stroke), once it has slid StrokeStartM
//    (no sound for a blade resting or jiggling on the other); a hit that glances off along the
//    blade is a scrape at once;
//  - back and forth (a whetstone's rhythm): each reversal is a new stroke; so is a draw again after
//    a pause; one draw on and on is one stroke.
// Two kinds only, told apart by the motion the body already has (a few dot products an update).
// Each sound is one of its kind's pool, avoiding repeats when the pool has multiple entries.
// The sounds are the game's own
// (SoundType 1 events in sprj_main), played where the blades meet: the mix turns with your head
// and goes through audio_binaural.
//
// Pure (tests/test_blade_sounds.cpp). Metres, seconds.
namespace VR::BladeSound {

using Body::Vec3;

// m/s into the other blade as they meet: a tap (0.35 until 2026-10-15: a brush rang "CLAAANG").
constexpr float TapSpeed = 0.6f;
// A tap comes in head-on: at least this much into the blade for each m/s along it (1: 45 degrees
// or steeper). A blade brushing along the other at an angle is a slide (the grind, a scrape).
constexpr float TapIntoPerAlong = 1.0f;
constexpr float SlideSpeed = 0.2f;   // m/s along it: sliding
constexpr float StrokeStartM = 0.025f; // slid this far one way: a stroke sounds
constexpr float GlanceSpeed = 1.2f;  // m/s along it as they meet (faster than into): a scrape
constexpr float GapS = 0.08f;        // contact lost this briefly: the same contact
constexpr float PauseS = 0.15f;      // a slide stopped this long: the stroke ended
constexpr float MinGapS = 0.12f;     // never two sounds closer than this
constexpr float StrokeRepeatS = 0.25f; // a new stroke no sooner after the last one's sound
constexpr float ReverseDot = -0.3f;  // the slide turned this far back: a new stroke
// One draw on and on rings again (the strokes' rings are ~0.4 s loud: a long scrape heard as "just
// a little", 2026-10-13): this often, once it slid this much more.
constexpr float ScrapeRepeatS = 0.35f;
constexpr float ScrapeRepeatM = 0.10f;
// Touching still (solid weapons rest against each other after a tap), a new blow tapping in: it
// came in this fast after hardly moving in (2026-10-13: a second tap was silent "for a while").
constexpr float RestrikeFromSpeed = 0.15f;
constexpr float GlitchSpeed = 40.0f; // a blade "moving" faster: a jump (a recenter), nothing
// A clink in the middle of a grind (the user, 2026-12-16: "I like the clinks I just don't want
// them to fire so often"). Rubbing one blade on the other with some force, the hands wobble in and
// out (2 cm in 30 ms is TapSpeed already) and a light rub loses the other blade for a moment and
// meets it again: each of those was a tap. In a rub, and for GrindClinkHoldS after it, a tap takes
// a real knock (GrindClinkSpeed into the blade, twice TapSpeed) and comes no sooner than
// GrindClinkGapS after the last one.
// A rub is a slide that lasts: GrindClinkRubS of sliding lately (the count goes up with the time
// slid and down at GrindClinkRubFade of the time not). One update of sideways motion is none: a
// blow that leaves the blade at an angle, a glance, two blades resting on each other in shaking
// hands, blows struck fast one after the other (each touches for 3 or 4 updates): those clink
// exactly as before, as do two blades that meet after being apart or still.
constexpr float GrindClinkRubS = 0.10f;
constexpr float GrindClinkRubFade = 0.5f;
constexpr float GrindClinkHoldS = 0.33f;
constexpr float GrindClinkSpeed = 1.2f;
constexpr float GrindClinkGapS = 0.5f;
// The grind (vr.ini blade_grind, core/vr/grind_audio.h): a blade sliding along the other grinds on
// at this level, silent from GrindFromSpeed, full at GrindFullSpeed (the auditions' curve, the
// user's 2026-10-14 pick). With it the strokes ring once each (no ScrapeRepeatS re-ring).
constexpr float GrindFromSpeed = 0.12f;
constexpr float GrindFullSpeed = 1.32f;

// The force of a grind (the user, 2026-12-16: "less loud when it's a weak slow grind, and faster
// if they are rubbed with force (pressed against each other a lot, or fast grind)"):
//  - how fast it slides, 0..1 over GrindFromSpeed..GrindFullSpeed (as before);
//  - how hard the two are pressed, 0..1: how far the hands push them into each other past the
//    first GrindPressFromM (a touch), full at GrindPressFullM (solid weapons: how far Separate
//    moved the two apart; the lines alone: how far inside each other's thickness).
// Loudness: the slide's own, now much softer when slow (u^1.6; u^0.8 until then: a lazy rub at
// 0.4 m/s played at 31%, now 10%) and unchanged at full speed, lifted by a firm press (up to
// x1.9), never louder than the grind was at that speed before (the user, after the demo: "it
// shouldn't be louder than before at max loudness"). Rate: how fast the loop plays, 0.90 for a
// lazy rub to 1.12 for a hard or fast one (1.0 until then), never outside those ("the max pitch
// change should be capped").
constexpr float GrindPressFromM = 0.01f;
constexpr float GrindPressFullM = 0.08f;
constexpr float GrindSlowPower = 1.6f;
constexpr float GrindPressLift = 0.9f;
constexpr float GrindRateLazy = 0.90f;
constexpr float GrindRateHard = 1.12f;
constexpr float GrindWasPower = 0.8f; // the loudness curve until 2026-12-16: today's ceiling

inline float GrindSlide(float along) {
    return std::clamp((along - GrindFromSpeed) / (GrindFullSpeed - GrindFromSpeed), 0.0f, 1.0f);
}
inline float GrindPress(float press_m) {
    return std::isfinite(press_m)
               ? std::clamp((press_m - GrindPressFromM) / (GrindPressFullM - GrindPressFromM),
                            0.0f, 1.0f)
               : 0.0f;
}
inline float GrindLevel(float along, float press_m = 0.0f) {
    const float u = GrindSlide(along);
    return u > 0.0f ? std::min(std::pow(u, GrindWasPower),
                               std::pow(u, GrindSlowPower) *
                                   (1.0f + GrindPressLift * GrindPress(press_m)))
                    : 0.0f;
}
// The loop's rate for that force (silent: the lazy one).
inline float GrindRate(float along, float press_m = 0.0f) {
    const float u = GrindSlide(along);
    const float force = u > 0.0f ? std::clamp(0.65f * u + 0.5f * GrindPress(press_m), 0.0f, 1.0f)
                                 : 0.0f;
    return std::clamp(GrindRateLazy + (GrindRateHard - GrindRateLazy) * force, GrindRateLazy,
                      GrindRateHard);
}

// A pool of the game's SoundType 1 ids (at most Max; vr.ini: comma separated).
struct Pool {
    static constexpr int Max = 6;
    std::array<std::int32_t, Max> id{};
    int n{0};

    static Pool Of(std::initializer_list<std::int32_t> ids) {
        Pool p{};
        for (const std::int32_t i : ids) {
            if (p.n < Max) {
                p.id[static_cast<size_t>(p.n++)] = i;
            }
        }
        return p;
    }
};

// "935, 9044441" -> the pool; false (the pool unchanged) when nothing in it is an id.
inline bool ParsePool(const std::string& value, Pool& out) {
    Pool p{};
    std::stringstream in(value);
    std::string item;
    while (std::getline(in, item, ',') && p.n < Pool::Max) {
        const size_t a = item.find_first_not_of(" \tc");
        if (a == std::string::npos) {
            continue;
        }
        try {
            size_t used = 0;
            const long long v = std::stoll(item.substr(a), &used);
            if (v >= 0 && v <= 999'999'999) {
                p.id[static_cast<size_t>(p.n++)] = static_cast<std::int32_t>(v);
            }
        } catch (...) {
        }
    }
    if (p.n == 0) {
        return false;
    }
    out = p;
    return true;
}

inline std::string PoolText(const Pool& p) {
    std::string s;
    for (int i = 0; i < p.n; ++i) {
        s += (i ? "," : "") + std::to_string(p.id[static_cast<size_t>(i)]);
    }
    return s;
}

struct Settings {
    bool on{true};
    // Verified against CUSA03173 sprj_main.fev sound-definition references, not event labels.
    Pool tap{Pool::Of({9000})}; // sword-x-sword
    Pool scrape{Pool::Of({114426200, 114426000, 773})}; // katana_iai1, katana_iai0, souken_tenkai
    int grind{1};             // 0 off, 1 the sparks loop as it is ("A"), 2 lower, heavier ("B")
    float grind_volume{1.0f}; // 0..2
};

inline Settings& GetSettings() {
    static Settings settings;
    return settings;
}

// Repair the previously shipped misidentified events when loading existing vr.ini files.
// 9044441 is a damage voice; 935 is a saw change, and the old scrapes are bowgun/knee sounds.
// Keep unrelated custom selections. This runs only at settings load, never per frame.
inline void RepairLegacyPool(Pool& pool, bool tap) {
    Pool repaired{};
    for (int i = 0; i < pool.n; ++i) {
        auto id = pool.id[static_cast<size_t>(i)];
        if (id == 9044441) {
            id = 9000;
        } else if (tap && id == 935) {
            id = 9000;
        } else if (!tap) {
            if (id == 10601) {
                id = 114426200;
            } else if (id == 10600) {
                id = 114426000;
            } else if (id == 6103) {
                id = 773;
            }
        }
        const auto end = repaired.id.begin() + repaired.n;
        if (std::find(repaired.id.begin(), end, id) == end) {
            repaired.id[static_cast<size_t>(repaired.n++)] = id;
        }
    }
    pool = repaired;
}

inline bool ParseBladeSoundSetting(const std::string& key, const std::string& value) {
    auto& s = GetSettings();
    if (key == "blade_sounds") {
        s.on = value == "1" || value == "true";
    } else if (key == "blade_sound_tap") {
        ParsePool(value, s.tap);
        RepairLegacyPool(s.tap, true);
    } else if (key == "blade_sound_scrape") {
        ParsePool(value, s.scrape);
        RepairLegacyPool(s.scrape, false);
    } else if (key == "blade_grind") {
        if (value == "0" || value == "1" || value == "2") {
            s.grind = value[0] - '0';
        }
    } else if (key == "blade_grind_volume") {
        try {
            const float v = std::stof(value);
            if (std::isfinite(v)) {
                s.grind_volume = std::clamp(v, 0.0f, 2.0f);
            }
        } catch (...) {
        }
    } else {
        return false;
    }
    return true;
}

inline void WriteBladeSoundDefaults(std::ostream& out) {
    const Settings d{};
    out << "# 1 = your two weapons ring against each other (the blade and the gun, the two blades "
           "of the\n# Blade of Mercy / Rakuyo; solid or not): a touch taps, a blade drawn along the "
           "other\n# scrapes like a sharpening stroke, back and forth a stroke each way\n"
        << "blade_sounds=" << (d.on ? 1 : 0) << "\n"
        << "# the game's sounds for each (SoundType 1 ids, comma separated, at most 6; avoids "
           "repeats\n# with multiple entries): a touch, a blade drawn along the other\n"
        << "blade_sound_tap=" << PoolText(d.tap) << "\n"
        << "blade_sound_scrape=" << PoolText(d.scrape) << "\n"
        << "# a blade drawn along the other grinds on while it slides (louder and brighter the "
           "faster):\n# 0 = off (the stroke sounds ring on instead), 1 = the game's sparks, 2 = "
           "lower and heavier\n"
        << "blade_grind=" << d.grind << "\n"
        << "# the grind's volume (0..2)\n"
        << "blade_grind_volume=" << d.grind_volume << "\n";
}

enum class Kind : std::uint8_t { None, Tap, Scrape, ShieldSplit, ShieldCrush };
enum class Surface : std::uint8_t { Steel, Torch, WoodenShield };

// Use only the family of the item actually touching the other weapon.
constexpr Surface ImpactSurface(int family) {
    if (family == 190) {
        return Surface::WoodenShield;
    }
    if (family == 200 || family == 201) {
        return Surface::Torch;
    }
    return Surface::Steel; // includes the Loch Shield, family 191
}
constexpr float ShieldStrikeSpeed = 1.2f; // m/s into the shield
constexpr float ShieldCrushSpeed = 3.0f;
constexpr float ShieldRepeatS = 0.25f;

constexpr const char* KindName(Kind k) {
    switch (k) {
    case Kind::Tap: return "tap";
    case Kind::Scrape: return "scrape";
    case Kind::ShieldSplit: return "split grain";
    case Kind::ShieldCrush: return "shield crush";
    default: return "none";
    }
}

// One update of the two weapons: whether they touch (or passed through each other since the last
// update), the normal between them (from the left weapon toward the right, unit) and the right
// weapon's velocity at that point relative to the left's (m/s).
struct Sample {
    float dt{0.0f};
    bool contact{false};
    Vec3 normal{};
    Vec3 v{};
    Surface surface{Surface::Steel};
    float press{0.0f}; // m the two are pushed into each other (0: not known, a bare touch)
};

struct Out {
    Kind kind{Kind::None};
    std::int32_t id{-1}; // the sound to play now (-1: none)
    float speed{0.0f};   // m/s: into the blade (tap), along it (scrape)
    float grind{0.0f};   // 0..1: the grind's level now (GrindLevel; 0: not sliding)
    float grind_rate{1.0f}; // the loop's rate for its force (GrindRate)
};

// Each kind's pool in turn, never the one just played (unless it is the only one).
class Picker {
public:
    std::int32_t Pick(const Pool& p, Kind k) {
        if (p.n <= 0 || (k != Kind::Tap && k != Kind::Scrape)) {
            return -1;
        }
        const size_t slot = static_cast<size_t>(k);
        int i = static_cast<int>(Next() % static_cast<std::uint32_t>(p.n));
        if (p.n > 1 && p.id[static_cast<size_t>(i)] == last[slot]) {
            i = (i + 1 + static_cast<int>(Next() % static_cast<std::uint32_t>(p.n - 1))) % p.n;
        }
        last[slot] = p.id[static_cast<size_t>(i)];
        return last[slot];
    }

private:
    std::uint32_t Next() { // xorshift32
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }
    std::uint32_t state{0x9E3779B9u};
    std::array<std::int32_t, 3> last{-1, -1, -1};
};

class Director {
public:
    // `grinding`: the grind loop plays (on and ready): the strokes ring once each.
    Out Step(const Sample& s, const Settings& set, bool grinding = false) {
        Out out = Decide(s, set, grinding);
        out.grind = grind;
        out.grind_rate = grind_rate;
        return out;
    }
    float Grind() const { return grind; }
    float GrindRate() const { return grind_rate; }

private:
    Out Decide(const Sample& s, const Settings& set, bool grinding) {
        Out out{};
        since_sound += s.dt;
        since_stroke += s.dt;
        since_rub += s.dt;
        since_tap += s.dt;
        rub = std::max(0.0f, rub - GrindClinkRubFade * s.dt);
        if (s.surface != Surface::Steel) {
            grind = 0.0f;
        }
        if (!s.contact || !(Body::Length(s.v) <= GlitchSpeed)) {
            gap += s.dt;
            if (gap > GapS) {
                touching = false;
                grind = 0.0f;
                EndStroke();
            } // (lost this briefly: the same contact, grinding on)
            return out;
        }
        gap = 0.0f;
        const bool fresh = !touching;
        touching = true;
        const float into = -Body::Dot(s.v, s.normal);
        if (s.surface != Surface::Steel) {
            EndStroke();
            const float previous = prev_into;
            prev_into = into;
            if (!fresh && previous >= RestrikeFromSpeed) {
                return out;
            }
            if (s.surface == Surface::WoodenShield) {
                if (into >= ShieldStrikeSpeed && since_sound >= ShieldRepeatS) {
                    since_sound = 0.0f;
                    out.kind = into >= ShieldCrushSpeed ? Kind::ShieldCrush : Kind::ShieldSplit;
                    out.speed = into;
                }
                return out;
            }
            if (into >= TapSpeed && into >= TapIntoPerAlong * Body::Length(s.v + s.normal * into)) {
                return Play(Kind::Tap, set.tap, into, false);
            }
            return out;
        }
        const Vec3 slide = s.v + s.normal * into;
        const float along = Body::Length(slide);
        const Vec3 dir = along > 1e-6f ? slide * (1.0f / along) : Vec3{};
        const float came_in = prev_into;
        prev_into = into;
        // Sliding along it (not struck into it): it grinds.
        const bool sliding = along >= SlideSpeed && along >= into;
        grind = sliding ? GrindLevel(along, s.press) : 0.0f;
        // In the middle of a rub (GrindClinkRubS): a clink is a real knock, and not one right
        // after the last (GrindClinkSpeed, GrindClinkGapS).
        const bool rubbing = since_rub <= GrindClinkHoldS;
        if (sliding) {
            grind_rate = BladeSound::GrindRate(along, s.press); // (held through a brief gap)
            rub = std::min(rub + (1.0f + GrindClinkRubFade) * s.dt, GrindClinkRubS);
            if (rub >= GrindClinkRubS) {
                since_rub = 0.0f;
            }
        }
        const bool tap = into >= TapSpeed && into >= TapIntoPerAlong * along &&
                         (!rubbing || (into >= GrindClinkSpeed && since_tap >= GrindClinkGapS));
        if (fresh) {
            EndStroke();
            if (along >= GlanceSpeed && along > into) {
                // A hit that glances off along the blade: a scrape at once.
                return Stroke(set, along, dir);
            }
            if (tap) {
                return Play(Kind::Tap, set.tap, into, false);
            }
        } else if (tap && came_in < RestrikeFromSpeed) {
            // Still touching, struck again: a tap (not a slide's jitter: into the blade).
            return Play(Kind::Tap, set.tap, into, false);
        }
        if (along < SlideSpeed) {
            still += s.dt;
            if (still >= PauseS) {
                EndStroke();
            }
            return out;
        }
        still = 0.0f;
        if (stroking) {
            if (Body::Dot(dir, stroke_dir) >= ReverseDot) {
                stroke_dir = dir; // one draw on and on (the blade turns as it goes) ...
                stroke_slid += along * s.dt;
                if (!grinding && since_stroke >= ScrapeRepeatS &&
                    stroke_slid >= ScrapeRepeatM) {
                    return Stroke(set, along, dir); // ... ringing on while it slides
                }
                return out;
            }
            EndStroke(); // turned back: the next stroke
        }
        if (slid > 0.0f && Body::Dot(dir, slid_dir) < ReverseDot) {
            slid = 0.0f;
        }
        slid += along * s.dt;
        slid_dir = dir;
        if (slid < StrokeStartM || since_stroke < StrokeRepeatS) {
            return out;
        }
        return Stroke(set, along, dir);
    }

    // A stroke starts with its sound (one held back by MinGapS starts on a later update).
    Out Stroke(const Settings& set, float along, Vec3 dir) {
        const Out out = Play(Kind::Scrape, set.scrape, along, true);
        if (out.id >= 0) {
            stroking = true;
            stroke_dir = dir;
            stroke_slid = 0.0f;
        }
        return out;
    }
    Out Play(Kind k, const Pool& p, float speed, bool stroke) {
        Out out{};
        if (since_sound < MinGapS) {
            return out;
        }
        out.id = picker.Pick(p, k);
        if (out.id < 0) {
            return out;
        }
        out.kind = k;
        out.speed = speed;
        since_sound = 0.0f;
        if (stroke) {
            since_stroke = 0.0f;
        }
        if (k == Kind::Tap) {
            since_tap = 0.0f;
        }
        return out;
    }
    void EndStroke() {
        stroking = false;
        slid = 0.0f;
        still = 0.0f;
    }

    Picker picker{};
    bool touching{false};
    bool stroking{false};
    Vec3 stroke_dir{};
    Vec3 slid_dir{};
    float slid{0.0f};      // m slid one way toward the next stroke
    float stroke_slid{0.0f}; // m slid since the stroke's last ring
    float prev_into{0.0f};   // m/s into the blade last update (a restrike while touching)
    float still{0.0f};     // s the slide has stopped
    float gap{0.0f};
    float since_sound{10.0f};
    float since_stroke{10.0f};
    float rub{0.0f};         // s of sliding lately (GrindClinkRubS: a rub)
    float since_rub{10.0f};  // s since the two were last in a rub (GrindClinkHoldS)
    float since_tap{10.0f};   // s since the last tap (GrindClinkGapS)
    float grind{0.0f}; // the grind's level (held through a brief gap)
    float grind_rate{1.0f}; // ... and its loop's rate
};

} // namespace VR::BladeSound
