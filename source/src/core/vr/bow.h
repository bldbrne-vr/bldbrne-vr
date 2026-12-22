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
#include <ostream>
#include <stdexcept>
#include <string>

// Simon's Bowblade as a physical bow: carry the game's native arrow by its nock,
// squeeze at the bow to latch, pull to draw, and release to shoot. Charge is local:
// no game attack is held while drawing, including the animation fallback. Tracking
// loss preserves the nocked arrow; only releasing the trigger may loose it. Letting
// the string down below min_draw cancels the charge and puts the arrow back.
// The native held arrow is positioned by bow_pose.h; the game fires its projectile.
//
// Pure (no emulator dependencies; tests/test_bow.cpp). OpenXR LOCAL space (+x right, +y up, +z
// back, metres).
namespace VR::Bow {

struct Settings {
    bool enabled{true};
    float draw_m{0.58f};    // the hands this far apart: full draw
    float rest_m{0.12f};    // ... this close: no draw (the string at rest)
    // the string hand this close to the arrow rest (bow_pose.h ArrowRestOfGrip) as it squeezes:
    // nocked. A braced string sits about 20 cm off the grip, so 27 cm leaves room round it.
    float nock_m{0.27f};
    float min_draw{0.15f};  // a release below this draw puts the arrow back (no shot)
    float full_draw{0.85f}; // begin charging while at or above this draw
    float charge_s{0.6f};   // ... held this long at it: the charged shot
    // bow_arrow_pitch_deg: the arrow carried in the string hand points this far below the grip's
    // blade axis (a sword's line, 45 degrees above where a Touch controller points): forward.
    float arrow_pitch_deg{45.0f};
    bool quiver{true};      // bow_quiver: arrows from over the shoulder (else at the bow)
    bool haptics{true};
    // The arrow leaves at the release, fired by the game's update with no shot clip
    // (core/vr/bloodborne_gun.cpp BladeShotTick), with the sound the game's shot clips play;
    // 0: the game's R1 / R2 shot clips (the arrow at their fire event).
    bool direct{true};
    // bow_assist_deg: an arrow turns onto the target the game picked (locked on or not) only when
    // that target is within this many degrees of the drawn line, ahead and in reach, so the turn
    // makes it hit; otherwise it flies as drawn (0: never). bow_damage_pct: the bow's arrows deal
    // this much of their native damage.
    float assist_deg{10.0f};
    float damage_pct{108.0f};
    bool damage_108_seen{false};
    // Piercing shots and volleys share a single overdraw cue. Aim at release decides which.
    // The normal charge runs during the stretch. Native shot clips only support charged shots.
    bool over{true};
    float over_m{0.02f};
    float over_s{1.5f};
    bool over_1500_seen{false};
    bool draw_58_seen{false};
    // A clear sky shot calls down three bursts ahead of the hunter. Each arrow
    // deals volley_damage_pct of a quick shot. The whole volley costs volley_bullets.
    bool volley{true};
    float volley_pitch_deg{60.0f};
    int volley_arrows{14};
    int volley_bullets{3};
    float volley_damage_pct{100.0f};
    bool volley_1220_seen{false};
    bool volley_14_seen{false};
    float volley_delay_s{0.7f}; // (0.8 until the lane volley was seen: "start falling 100ms sooner")
    // ... over volley_spread_s, each at its own uneven moment (bow_volley.h VolleyTime; the user's
    // "not a huge timing gap between them, but not at the same exact beat either").
    float volley_spread_s{0.25f};
};

// Upgrade the two previous default pairs once. Leave custom reach settings together.
inline bool MigrateDraw(Settings& s) {
    if (s.draw_58_seen) return false;
    s.draw_58_seen = true;
    if (std::abs(s.over_m - 0.10f) > 1e-6f ||
        (std::abs(s.draw_m - 0.60f) > 1e-6f && std::abs(s.draw_m - 0.54f) > 1e-6f))
        return false;
    s.over_m = Settings{}.over_m;
    s.draw_m = Settings{}.draw_m;
    return true;
}

// Upgrade previous default holds once, preserving other custom timings.
// Apply after parsing all keys so subsequent edits work in either file order.
inline bool MigrateOverdraw(Settings& s) {
    if (s.over_1500_seen) return false;
    s.over_1500_seen = true;
    if (std::abs(s.over_s - 2.1f) > 1e-6f && std::abs(s.over_s - 1.6f) > 1e-6f) return false;
    s.over_s = Settings{}.over_s;
    return true;
}

// Older generated files pin the defaults. Update each independently, once.
// 45% is a custom choice if the earlier 45 -> 63 migration already ran.
inline void MigrateVolleyDefaults(Settings& s) {
    if (s.volley_14_seen) {
        return;
    }
    if (s.volley_arrows == 12) {
        s.volley_arrows = Settings{}.volley_arrows;
    }
    if (s.volley_damage_pct == 63.0f || (!s.volley_1220_seen && s.volley_damage_pct == 45.0f)) {
        s.volley_damage_pct = Settings{}.volley_damage_pct;
    }
    s.volley_1220_seen = true;
    s.volley_14_seen = true;
}

inline Settings& GetBowSettings() {
    static Settings settings;
    return settings;
}

inline bool ParseBowSetting(const std::string& key, const std::string& value) {
    auto& s = GetBowSettings();
    const auto on = [&value] { return value == "1" || value == "true"; };
    if (key == "bow") {
        s.enabled = on();
    } else if (key == "bow_draw_cm") {
        s.draw_m = std::clamp(std::stof(value), 30.0f, 90.0f) * 0.01f;
    } else if (key == "bow_draw_58_seen") {
        s.draw_58_seen = on();
    } else if (key == "bow_nock_cm") {
        s.nock_m = std::clamp(std::stof(value), 5.0f, 40.0f) * 0.01f;
    } else if (key == "bow_min_draw") {
        s.min_draw = std::clamp(std::stof(value), 0.0f, 0.8f);
    } else if (key == "bow_full_draw") {
        s.full_draw = std::clamp(std::stof(value), 0.5f, 1.0f);
    } else if (key == "bow_arrow_pitch_deg") {
        s.arrow_pitch_deg = std::clamp(std::stof(value), 0.0f, 80.0f);
    } else if (key == "bow_charge_ms") {
        s.charge_s = std::clamp(std::stof(value), 0.0f, 3000.0f) * 0.001f;
    } else if (key == "bow_quiver") {
        s.quiver = on();
    } else if (key == "bow_haptics") {
        s.haptics = on();
    } else if (key == "bow_direct") {
        s.direct = on();
    } else if (key == "bow_assist_deg") {
        s.assist_deg = std::clamp(std::stof(value), 0.0f, 20.0f);
    } else if (key == "bow_damage_pct") {
        s.damage_pct = std::clamp(std::stof(value), 50.0f, 200.0f);
    } else if (key == "bow_damage_108_seen") {
        s.damage_108_seen = on();
    } else if (key == "bow_overdraw") {
        s.over = on();
    } else if (key == "bow_over_cm") {
        s.over_m = std::clamp(std::stof(value), 2.0f, 40.0f) * 0.01f;
    } else if (key == "bow_over_ms") {
        s.over_s = std::clamp(std::stof(value), 0.0f, 3000.0f) * 0.001f;
    } else if (key == "bow_over_1500_seen") {
        s.over_1500_seen = on();
    } else if (key == "bow_volley") {
        s.volley = on();
    } else if (key == "bow_volley_pitch_deg") {
        s.volley_pitch_deg = std::clamp(std::stof(value), 45.0f, 85.0f);
    } else if (key == "bow_volley_arrows") {
        s.volley_arrows = std::clamp(std::stoi(value), 1, 24);
    } else if (key == "bow_volley_bullets") {
        s.volley_bullets = std::clamp(std::stoi(value), 0, 10);
    } else if (key == "bow_volley_spread_ms") {
        s.volley_spread_s = std::clamp(std::stof(value), 0.0f, 2000.0f) * 0.001f;
    } else if (key == "bow_volley_delay_ms") {
        s.volley_delay_s = std::clamp(std::stof(value), 0.0f, 3000.0f) * 0.001f;
    } else if (key == "bow_volley_damage_pct") {
        s.volley_damage_pct = std::clamp(std::stof(value), 10.0f, 200.0f);
    } else if (key == "bow_volley_1220_seen") {
        s.volley_1220_seen = on();
    } else if (key == "bow_volley_14_seen") {
        s.volley_14_seen = on();
    } else if (key == "bow_twang") {
        // Retired: the release sound was learned from the sounds round a launch and could keep an
        // enemy's groan. The bow now plays its shot clips' own (bloodborne_gun.cpp BowRelease).
    } else {
        return false;
    }
    return true;
}

inline void WriteBowDefaults(std::ostream& out) {
    const Settings d{};
    out << "# ---- Simon's Bowblade's bow (its bow form) ----\n"
        << "# 1 = a real bow: squeeze the string hand's trigger at the bow to nock, pull the hands "
           "apart to draw,\n# let go to shoot (a full draw: the charged shot); 0 = the game's R1 / "
           "R2 shots as before\n"
        << "bow=" << (d.enabled ? 1 : 0) << "\n"
        << "# the hands this far apart (cm): full draw\n"
        << "bow_draw_cm=" << d.draw_m * 100.0f << "\nbow_draw_58_seen=1\n"
        << "# the string hand this close to the arrow rest on the bow hand (cm) as it squeezes: "
           "nocked\n"
        << "bow_nock_cm=" << d.nock_m * 100.0f << "\n"
        << "# a release below this draw (0..1) puts the arrow back; full draw begins charging\n"
        << "bow_min_draw=" << d.min_draw << "\n"
        << "bow_full_draw=" << d.full_draw << "\n"
        << "# the full draw held this long (ms) charges the shot (the triple buzz)\n"
        << "bow_charge_ms=" << d.charge_s * 1000.0f << "\n"
        << "# the arrow in the string hand points this far (deg) below the grip's sword line "
           "(forward)\n"
        << "bow_arrow_pitch_deg=" << d.arrow_pitch_deg << "\n"
        << "# 1 = the bow comes out with an arrow in the string hand; the next ones from over "
           "your shoulder\n# (squeeze the string hand's trigger there), then bring it to the "
           "bow; 0 = squeeze the\n# trigger at the bow\n"
        << "bow_quiver=" << (d.quiver ? 1 : 0) << "\n"
        << "# the nock click, the string's tension, the ticks of the draw, the release's snap\n"
        << "bow_haptics=" << (d.haptics ? 1 : 0) << "\n"
        << "# 1 = the arrow leaves the moment you let go (no shot animation); 0 = the game's own "
           "shots\n"
        << "bow_direct=" << (d.direct ? 1 : 0) << "\n"
        << "# an arrow turns onto the target the game picked only when it is within this many "
           "degrees of\n# your aim, so the turn makes it hit (0: never)\n"
        << "bow_assist_deg=" << d.assist_deg << "\n"
        << "# the bow's arrows deal this much (%) of their damage\n"
        << "bow_damage_pct=" << d.damage_pct << "\nbow_damage_108_seen=1\n"
        << "# 1 = the over-drawn arrow: pull the string hand this far (cm) past the full draw and "
           "hold it there\n# that long (ms): a ring and a creak in both hands, and the arrow goes "
           "through enemies (each one\n# after the first takes less)\n"
        << "bow_overdraw=" << (d.over ? 1 : 0) << "\n"
        << "bow_over_cm=" << d.over_m * 100.0f << "\n"
        << "bow_over_ms=" << d.over_s * 1000.0f << "\n"
        << "bow_over_1500_seen=1\n"
        << "# 1 = an over-drawn arrow shot this steeply (deg) up into open sky brings that many "
           "arrows down\n# ahead of you, for that many Quicksilver Bullets, each at that much (%) of "
           "a quick arrow's damage\n"
        << "bow_volley=" << (d.volley ? 1 : 0) << "\n"
        << "bow_volley_pitch_deg=" << d.volley_pitch_deg << "\n"
        << "bow_volley_arrows=" << d.volley_arrows << "\n"
        << "bow_volley_bullets=" << d.volley_bullets << "\n"
        << "bow_volley_damage_pct=" << d.volley_damage_pct << "\n"
        << "bow_volley_1220_seen=1\nbow_volley_14_seen=1\n"
        << "# the volley starts to fall this long (ms) after its arrow was seen flying clear\n"
        << "bow_volley_delay_ms=" << d.volley_delay_s * 1000.0f << "\n"
        << "# the volley's arrows leave over about this long (ms), close together but never on a "
           "beat\n"
        << "bow_volley_spread_ms=" << d.volley_spread_s * 1000.0f << "\n";
}

// The quiver (bow_quiver): the string hand over a shoulder, from just behind the ears (head-
// relative, m: `back` behind the eyes along the body's forward, `up` above them, `side` to the
// right), so a cheek anchor at full draw (in front of the ears) never takes the next arrow. Made
// roomier and nearer for an easy reach (2026-10-13: from 7 cm behind the eyes, was 12; down to
// 40 cm below them, was 30; 50 cm to either side, was 45; 2026-10-14, the tester's "+2 cm": 42 cm
// below and 52 to either side; not nearer than 7 cm behind the eyes, the cheek anchor's 5).
constexpr bool AtQuiver(float back, float up, float side) {
    return back <= -0.07f && up >= -0.42f && side >= -0.52f && side <= 0.52f;
}

struct V3 {
    float x{0.0f}, y{0.0f}, z{0.0f};
};

inline V3 Sub(V3 a, V3 b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
inline float Length(V3 a) {
    return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
}

// The soft assist (Settings::assist_deg): `dir` the drawn line (unit), `origin` where the arrow
// starts, `target` the game's chosen target's lock-on point (`have_target`: it chose one). The
// arrow turns straight at that point only when it lies within assist_deg of the line, at least
// AssistMinM and at most AssistRangeM away: aimed at it, the arrow hits it. Otherwise the line
// stays as drawn.
constexpr float AssistMinM = 1.0f;
constexpr float AssistRangeM = 30.0f;
struct Assist {
    V3 dir{0.0f, 0.0f, -1.0f};
    bool assisted{false};
    float off_deg{0.0f}; // how far the target was from the drawn line
};
inline Assist AssistedLine(V3 dir, V3 origin, V3 target, bool have_target, float assist_deg) {
    Assist out{dir, false, 0.0f};
    const float len = Length(dir);
    if (!have_target || !(assist_deg > 0.0f) || !(len > 0.5f) || !std::isfinite(len)) {
        return out;
    }
    const V3 to = Sub(target, origin);
    const float dist = Length(to);
    if (!std::isfinite(dist) || dist < AssistMinM || dist > AssistRangeM) {
        return out;
    }
    const float cosine = (dir.x * to.x + dir.y * to.y + dir.z * to.z) / (len * dist);
    out.off_deg = std::acos(std::clamp(cosine, -1.0f, 1.0f)) * 57.2957795f;
    if (out.off_deg > assist_deg) {
        return out;
    }
    out.dir = {to.x / dist, to.y / dist, to.z / dist};
    out.assisted = true;
    return out;
}

// A hit's damage scale (Settings::damage_pct): the Bowblade's arrows (a bullet of its behaviour
// rows, 1032xxxxx, the hunter's own, at another character) while the physical bow is on.
constexpr std::int32_t BowbladeVariation = 3200;
constexpr bool IsBowbladeBehavior(std::int32_t behavior) {
    return behavior >= 100000000 && behavior < 200000000 &&
           (behavior - 100000000) / 1000 == BowbladeVariation;
}
// The 1.09 bow's five arrow Bullet rows. Their native speed is 30 m/s and lifetime is 0.60 s.
constexpr bool IsArrowProjectile(std::int32_t bullet) {
    return bullet >= 940 && bullet <= 944;
}
inline float ArrowFlightLife(float life) {
    // Non-positive lives include infinite and missing rows. Preserve those and invalid values.
    return life > 0.0f && std::isfinite(life) ? life + 0.10f : life;
}
inline float ArrowDamageScale(std::int32_t behavior, bool bullet, bool his, bool other,
                              const Settings& s) {
    const bool arrow = s.enabled && bullet && his && other && IsBowbladeBehavior(behavior);
    return arrow ? std::clamp(s.damage_pct, 50.0f, 200.0f) * 0.01f : 1.0f;
}

struct Input {
    float dt{0.0f};
    bool valid{false}; // both hands tracked
    V3 bow{};          // the bow hand's grip
    V3 string{};       // the string hand's grip
    bool pinch{false}; // the string hand's trigger
    bool at_quiver{false}; // the string hand over a shoulder (the presenter's: the quiver)
    bool pinch_valid{true}; // an inactive action is not a trigger release
};

// Holding: an arrow in the string hand (bow_quiver), not on the string yet: the one ready as the
// bow comes out, or one from the quiver. It stays there until it is shot.
enum class Phase : std::uint8_t { Idle, Holding, Nocked };

enum class Event : std::uint8_t {
    None,
    Take,    // an arrow from the quiver (bow_quiver)
    Empty,   // a squeeze at the bow with no arrow in hand (bow_quiver)
    Nock,    // an arrow on the string
    Full,    // the draw is charged locally; nothing fires until release
    Quick,   // released: the quick shot (R1)
    Charged, // trigger released after the full draw was held: the charged shot
    PutBack, // released without enough draw: no shot
    Over,    // the charged draw stretched past full and held: the over-drawn arrow is ready
    Pierce,  // ... released: the over-drawn arrow (bow_volley.h)
};

inline const char* EventName(Event e) {
    switch (e) {
    case Event::None:
        return "none";
    case Event::Take:
        return "an arrow from the quiver";
    case Event::Empty:
        return "no arrow in hand";
    case Event::Nock:
        return "nock";
    case Event::Full:
        return "full draw";
    case Event::Quick:
        return "quick shot";
    case Event::Charged:
        return "charged shot";
    case Event::PutBack:
        return "put back";
    case Event::Over:
        return "over-drawn";
    case Event::Pierce:
        return "over-drawn shot";
    }
    return "?";
}

struct Output {
    Phase phase{Phase::Idle};
    Event event{Event::None};
    float draw{0.0f};      // 0 .. 1
    bool charged{false};   // local charge only; never a held game attack
    bool over{false};      // ... over-drawn too (Event::Over came)
    float over_k{0.0f};    // 0 .. 1: the stretch's hold so far (1 once over-drawn)
    bool detent{false};    // the draw passed a new third this frame
    bool wall{false};      // ... reached full draw this frame (the string can go no further)
    V3 aim{0.0f, 0.0f, -1.0f}; // a shot's line (string -> bow, unit), before the release
    float aim_draw{0.0f};      // ... and its draw
};

class Bow {
public:
    Phase State() const {
        return phase;
    }

    static constexpr float NockGraceS = 0.3f; // a squeeze this recent nocks as the hand arrives

    // Back to the start, the string hand's trigger as it is now: a trigger already held is no
    // squeeze (the bow coming up with it held, a menu closed over it). `arrow`: one in the string
    // hand, ready (the bow coming out, bow_quiver).
    void Arm(bool pinch_now, bool arrow = false) {
        Reset();
        if (arrow) {
            phase = Phase::Holding;
        }
        prev_pinch = pinch_now;
        squeeze_s = NoSqueezeS;
    }

    // The string at rest (m): where the arrow was nocked, or rest_m (NockPoint's, the draw's).
    float RestM(const Settings& s) const {
        return std::max(s.rest_m, nock_rest);
    }

    void Reset() {
        phase = Phase::Idle;
        nock_rest = 0.0f;
        charged = false;
        over = false;
        over_s = 0.0f;
        last_draw = 0.0f;
        full_s = 0.0f;
        third = 0;
        head = 0;
        count = 0;
    }

    Output Update(const Input& in, const Settings& s) {
        Output out{};
        if (!in.pinch_valid) {
            out.phase = phase;
            out.draw = last_draw;
            out.charged = charged;
            out.over = over;
            out.over_k = over ? 1.0f : 0.0f;
            return out;
        }
        // How long the trigger has been squeezed (none: let go, or held from before Arm).
        squeeze_s = !in.pinch                ? NoSqueezeS
                    : !prev_pinch            ? 0.0f
                    : squeeze_s < NoSqueezeS ? squeeze_s + in.dt
                                             : squeeze_s;
        prev_pinch = in.pinch;
        const bool at_bow = in.valid && Length(Sub(in.bow, in.string)) <= s.nock_m;
        if (phase == Phase::Idle) {
            const bool squeeze = in.pinch && squeeze_s <= NockGraceS;
            if (squeeze && s.quiver && in.at_quiver) {
                phase = Phase::Holding;
                out.event = Event::Take;
            } else if (squeeze && at_bow && squeeze_s == 0.0f && s.quiver) {
                out.event = Event::Empty;
            } else if (squeeze && at_bow && !s.quiver) {
                Reset();
                phase = Phase::Nocked;
                nock_rest = Length(Sub(in.bow, in.string));
                out.event = Event::Nock;
            }
            out.phase = phase;
            return out;
        }
        if (phase == Phase::Holding) {
            // In the fingers until it is shot: nocked at the bow with the trigger squeezed (still
            // held from the quiver, or squeezed there; one held since before Arm is none).
            if (at_bow && in.pinch && squeeze_s < NoSqueezeS) {
                Reset();
                phase = Phase::Nocked;
                nock_rest = Length(Sub(in.bow, in.string));
                out.event = Event::Nock;
            }
            out.phase = phase;
            return out;
        }
        if (!in.valid) {
            // A missing hand never fires by timeout. A deliberate trigger release
            // uses the last tracked draw and direction.
            if (!in.pinch) {
                const Sample shot = Newest();
                out.aim = shot.dir;
                out.aim_draw = shot.draw;
                out.event = over                          ? Event::Pierce
                            : charged                 ? Event::Charged
                            : shot.draw >= s.min_draw ? Event::Quick
                                                      : Event::PutBack;
                Reset();
                KeepPutBack(out, s);
            } else {
                out.draw = last_draw;
                out.charged = charged;
                out.over = over;
                out.over_k = over ? 1.0f : 0.0f;
            }
            out.phase = phase;
            return out;
        }
        const V3 d = Sub(in.bow, in.string);
        const float len = Length(d);
        // The string at rest where it was nocked (an arrow nocked at bow_nock_cm, let go there,
        // goes back), or rest_m.
        const float rest = std::max(s.rest_m, nock_rest);
        const float span = std::max(s.draw_m - rest, 0.05f);
        const float draw = std::clamp((len - rest) / span, 0.0f, 1.0f);
        last_draw = draw;
        if (in.pinch && len > 0.03f) {
            recent[head] = {{d.x / len, d.y / len, d.z / len}, draw};
            head = (head + 1) % recent.size();
            count = std::min<std::size_t>(count + 1, recent.size());
        }
        out.draw = draw;
        const int now_third = static_cast<int>(draw * 3.0f + 1e-4f);
        if (now_third > third) {
            out.detent = true;
            out.wall = now_third >= 3;
            third = now_third;
        }
        // Charge is ours even when the fire hook is unavailable. The fallback
        // presses its attack only after release, never at full draw.
        const bool was_charged = charged;
        const bool was_over = over;
        if (in.pinch && draw < s.min_draw) {
            // Discard older high-energy samples when deliberately letting down.
            count = 0;
            head = 0;
            charged = false;
            full_s = 0.0f;
            over = false;
            over_s = 0.0f;
        }
        if (in.pinch && !charged) {
            const float threshold = s.full_draw - (full_s > 0.0f ? 0.04f : 0.0f);
            full_s = draw >= threshold ? full_s + in.dt : 0.0f;
            if (full_s >= s.charge_s && draw >= threshold) {
                charged = true;
                out.event = Event::Full;
            }
        }
        // The stretch (bow_overdraw): the hands over_m further apart than the full draw (the
        // controller goes on, the string cannot: NockPoint), held there over_s, the charge's hold
        // counted with it (the stretch is a full draw too); limited give once it counts. It stays
        // until the shot or a let-down, as the charge.
        // (was_charged: never in the frame the charge itself comes, whose buzz is its own.)
        if (s.over && in.pinch && !over) {
            // A small tremor is fine, but returning to full draw must stop the timer.
            const float give = over_s > 0.0f ? std::min(0.03f, s.over_m * 0.5f) : 0.0f;
            const float need = s.draw_m + s.over_m - give - 1e-6f;
            over_s = len >= need ? over_s + in.dt : 0.0f;
            if (was_charged && charged && over_s >= s.over_s && len >= need) {
                over = true;
                out.event = Event::Over;
            }
        }
        out.charged = charged;
        out.over = over;
        out.over_k = over ? 1.0f
                     : s.over_s > 0.0f ? std::clamp(over_s / s.over_s, 0.0f, 1.0f) : 0.0f;
        if (!in.pinch) {
            // The release: the line and the draw a few frames back (the release's flinch moves
            // the string hand; at 90 Hz the oldest of four is 44 ms before this frame).
            const Sample shot = count > 0 ? recent[count < recent.size() ? 0 : head]
                                          : Sample{{0.0f, 0.0f, -1.0f}, 0.0f};
            out.aim = shot.dir;
            out.aim_draw = shot.draw;
            out.event = out.aim_draw < s.min_draw ? Event::PutBack
                        : was_over    ? Event::Pierce
                        : was_charged ? Event::Charged : Event::Quick;
            out.charged = false;
            out.over = false;
            out.over_k = 0.0f;
            Reset();
            KeepPutBack(out, s);
        }
        out.phase = phase;
        return out;
    }

private:
    // An arrow put back stays in the fingers (bow_quiver; without it, it came from nowhere).
    void KeepPutBack(Output& out, const Settings& s) {
        if (out.event == Event::PutBack && s.quiver) {
            phase = Phase::Holding;
        }
    }

    struct Sample {
        V3 dir{0.0f, 0.0f, -1.0f};
        float draw{0.0f};
    };
    Sample Newest() const {
        return count > 0 ? recent[(head + recent.size() - 1) % recent.size()]
                         : Sample{{0.0f, 0.0f, -1.0f}, last_draw};
    }
    static constexpr float NoSqueezeS = 1e6f;
    Phase phase{Phase::Idle};
    bool prev_pinch{false};
    float squeeze_s{NoSqueezeS};
    bool charged{false};
    bool over{false};
    float over_s{0.0f}; // the stretch held so far (s)
    float full_s{0.0f};
    float last_draw{0.0f};
    float nock_rest{0.0f}; // the hands' distance at the nock (m)
    int third{0};
    std::array<Sample, 4> recent{};
    std::size_t head{0};
    std::size_t count{0};
};

// The hand on the string while an arrow is nocked: on the line from the bow hand back toward the
// string hand, as far from the bow as the draw lets it (from `rest_m` to full draw, where
// Bow::Update's draw reaches 1): the controller may go past full draw or in toward the bow, the
// string (and the hand on it) cannot.
inline V3 NockPoint(V3 bow, V3 string, float rest_m, float draw_m) {
    const V3 d = Sub(string, bow);
    const float len = Length(d);
    if (!(len > 1e-4f)) {
        return string;
    }
    const float full = rest_m + std::max(draw_m - rest_m, 0.05f); // (Update's span)
    const float k = std::clamp(len, rest_m, full) / len;
    return {bow.x + d.x * k, bow.y + d.y * k, bow.z + d.z * k};
}

} // namespace VR::Bow
