// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "core/vr/fog_emitters.h"

// The Great Cold One (goods 9001): a bottle of beer, our own item beside Kos Lights
// (core/vr/cigarette.h). The user, 2026-11-30: "A beer, called \"Great Cold One\" ... It should be
// drinked by brought near the mouth. Only one should be found"; "it should be hidden in one of the
// urns in oedon (if we break them all - should only show up once)"; "like an actual beer bottle".
// Its row and texts are built into the game's data at boot (core/vr/bloodborne_kos_lights.cpp),
// from the player's own files. Never invoke UseGoods for it.
namespace VR::ColdOne {

inline constexpr std::int32_t Goods = 9001;
// Its icon in the game's menus: the Sedative's (goods 1101), a small brown bottle, read from that
// row at boot. The inventory draws only icons the game ships, as they ship (core/vr/cigarette.h),
// so it cannot show our own label; FallbackIcon (the sheet of paper Kos Lights has) when a mod's
// table has no Sedative.
inline constexpr std::int32_t IconFrom = 1101, FallbackIcon = 343;

inline constexpr std::u16string_view Name = u"Great Cold One";
// The inventory list's line: the user's words.
inline constexpr std::u16string_view Info =
    u"After a long hunt kick back and crack open a Great Cold One.";
inline constexpr std::u16string_view Caption =
    u"A bitter Yharnam ale.\n"
    u"Sales ran dry with the new generations, who thought beer unhealthy next to blood.\n"
    u"The distillery is now full of beasts, in delirium tremens of their glory past.\n\n"
    u"\"Best served cold. Allow the eye to settle before pouring.\"";

// Our label art (scripts/make_cold_one_label.py), served from memory at boot as icon files 9001
// and 9002: its left and right halves (an icon file is 400 x 400: two give the label 800 pixels
// across; the user, 2026-11-30: "a little bit higher fidelity"). Only our code reads them (the
// game's menus never show them): the bottle's label and the VR card.
inline constexpr std::int32_t LabelLeftIcon = 9001, LabelRightIcon = 9002;
inline constexpr const char* LabelLeftFile = "src/resources/vr/cold_one_label_l.bin";
inline constexpr const char* LabelRightFile = "src/resources/vr/cold_one_label_r.bin";
// The label's picture is 1500 : 1100, squeezed into the square the icon files are.
inline constexpr float LabelAspect = 1500.0f / 1100.0f;

// ---- The bottle (video_core/renderer_vulkan/vr_goods_meshes.h ColdOneBottleMesh; mesh metres,
// its foot at 0, its mouth up): a brown glass longneck, 229 mm tall and 61 mm across. Its inside
// runs from ChamberBottomM to ChamberTopM, ChamberRadiusM in the body (narrower up the neck: the
// shader's BeerRadius); full, the beer stands FullFill of the way up: to the shoulder (15 cm up),
// where its surface is still 3 cm across and its slosh can be seen (0.74, up in the neck as a
// shop's bottle is filled, left a surface too small to see move: the mock, 2026-11-30).
inline constexpr float ChamberBottomM = 0.008f, ChamberTopM = 0.228f, ChamberRadiusM = 0.0275f;
inline constexpr float FullFill = 0.64f;
inline constexpr float BottleHeightM = 0.2312f; // with its cap on
// Where the fist holds it (mesh y): round the body, under the shoulder.
inline constexpr float HoldM = 0.085f;

// ---- In the hand: shaken it fizzes, at the mouth and tipped it is drunk --------------------------
// (The user, 2026-11-30: "liquid inside that bubbles when shaken. It should be drinked by brought
// near the mouth.")
//
// Shaking: the hand's acceleration (m/s^2, from its tracked velocity, smoothed over ShakeSmoothS)
// above ShakeFromA charges the fizz, all the way at ShakeFullA: ShakeFullS of hard shaking for all
// of it; it settles again over CalmS. (A walk's arm swing stays under 6 m/s^2; shaking a bottle
// 4 or 5 times a second a few cm each way is 20 to 40.)
inline constexpr float ShakeFromA = 8.0f, ShakeFullA = 35.0f, ShakeFullS = 1.2f, CalmS = 5.0f;
inline constexpr float ShakeSmoothS = 0.06f;
// The beer's surface on the glass ripples as high as the beer is stirred (metres): by its slosh
// (`wave`: how far its surface is off level, Held::Liquid::Motion::Wave, 0 .. 0.3) and its fizz;
// still, it is flat.
[[nodiscard]] constexpr float Ripple(float wave, float fizz) {
    const float r = 0.012f * (wave > 0.0f ? wave : 0.0f) + 0.0012f * (fizz > 0.0f ? fizz : 0.0f);
    return r > 0.004f ? 0.004f : r;
}
// Its bubbles rise toward whichever end of the bottle is up, and no faster than it leans: their
// clock (0 .. 1, vr_inframe.frag BeerBubbles' phase) turns once in 4 s while it stands (or hangs)
// straight, stands still while it lies flat, and runs back mouth down. `neck_up`: the up part of
// its neck's direction (1 standing, 0 lying, -1 mouth down); full pace from 39 degrees off flat.
inline constexpr float BubbleTurnS = 4.0f;
[[nodiscard]] constexpr float BubblePace(float neck_up) {
    const float pace = 1.6f * neck_up;
    return pace > 1.0f ? 1.0f : pace < -1.0f ? -1.0f : pace;
}
[[nodiscard]] inline float BubbleClock(float clock, float dt, float neck_up) {
    if (!(dt > 0.0f) || dt > 0.25f || !std::isfinite(neck_up)) {
        return clock; // a stall, or the same frame again: they wait
    }
    clock += dt / BubbleTurnS * BubblePace(neck_up);
    clock -= std::floor(clock);
    return clock >= 0.0f && clock < 1.0f ? clock : 0.0f;
}
// Opened (taken into the hand), it has a little head at once.
inline constexpr float OpenedFizz = 0.06f;
class Shake {
public:
    // One frame: the hand's velocity (m/s) and whether it is tracked. Returns the fizz (0 .. 1).
    float Update(float dt, bool tracked, float vx, float vy, float vz) {
        if (!(dt > 0.0f) || dt > 0.25f) { // a stall: no acceleration can be read across it
            have_ = false;
            return fizz_;
        }
        const bool ok = tracked && std::isfinite(vx) && std::isfinite(vy) && std::isfinite(vz);
        if (ok && have_) {
            const float ax = vx - vx_, ay = vy - vy_, az = vz - vz_;
            const float a = std::sqrt(ax * ax + ay * ay + az * az) / dt;
            accel_ += (a - accel_) * (1.0f - std::exp(-dt / ShakeSmoothS));
            fizz_ += std::clamp((accel_ - ShakeFromA) / (ShakeFullA - ShakeFromA), 0.0f, 1.0f) * dt /
                     ShakeFullS;
        } else if (!ok) {
            accel_ = 0.0f;
        }
        fizz_ = std::min(fizz_ * std::exp(-dt / CalmS), 1.0f);
        vx_ = vx;
        vy_ = vy;
        vz_ = vz;
        have_ = ok;
        return fizz_;
    }
    [[nodiscard]] float Fizz() const {
        return fizz_;
    }
    void Open() {
        *this = {};
        fizz_ = OpenedFizz;
    }

private:
    float fizz_{}, accel_{}, vx_{}, vy_{}, vz_{};
    bool have_{false};
};

// Drinking: the bottle's own mouth within SipZoneM of yours, and tipped far enough for the beer
// to reach it. A fresh drink always takes SipNs to start. Taken out again it is full.
inline constexpr float SipZoneM = 0.09f;
inline constexpr std::int64_t SipNs = 550'000'000;
inline constexpr int BottleSips = 8;
// A few quick swallows, a breath, then a quieter finish. Keep the same 4.4 s per bottle.
// Each beat drives the waterline, haptic and sound together. The recordings rotate
// independently so the first sip doesn't always sound the same after putting it away.
struct Swallow {
    std::int64_t wait_ns;
    float volume, pitch;
};
inline constexpr std::array<Swallow, BottleSips> Swallows{{
    {SipNs,       0.94f, 0.975f},
    {490'000'000, 0.81f, 1.025f},
    {530'000'000, 0.89f, 0.990f},
    {650'000'000, 0.98f, 0.950f},
    {505'000'000, 0.87f, 1.010f},
    {480'000'000, 0.76f, 1.035f},
    {610'000'000, 0.91f, 0.965f},
    {585'000'000, 0.70f, 1.015f},
}};

// How far it must be tipped: the up part of its neck's direction (1 standing, 0 lying flat, -1
// upside down) at or under which the beer reaches the mouth. Full, the beer stands in the neck:
// a little short of flat does; the emptier, the further over.
[[nodiscard]] constexpr float PourTip(float level) {
    return -0.35f + 0.60f * (level < 0.0f ? 0.0f : level > 1.0f ? 1.0f : level);
}
class Sip {
public:
    // One frame. `gap`: the bottle's mouth to yours (m); `tip`: the up part of its neck's
    // direction. Returns true at a swallow.
    bool Update(std::int64_t now, bool valid, float gap, float tip) {
        if (!valid || !std::isfinite(gap) || !std::isfinite(tip) || now <= 0 || now < last_ ||
            (last_ > 0 && now - last_ > 150'000'000)) {
            since_ = 0;
            last_ = now;
            return false;
        }
        last_ = now;
        if (gulps_ >= Swallows.size() || gap > SipZoneM || tip > PourTip(level_)) {
            since_ = 0;
            return false;
        }
        if (since_ == 0) {
            since_ = now;
            continuous_ = false;
        }
        if (now - since_ < (continuous_ ? Swallows[gulps_].wait_ns : SipNs)) {
            return false;
        }
        since_ = now;
        continuous_ = true;
        ++gulps_;
        level_ = gulps_ >= static_cast<std::uint32_t>(BottleSips)
                     ? 0.0f
                     : 1.0f - static_cast<float>(gulps_) / BottleSips;
        return true;
    }
    [[nodiscard]] float Level() const { // 1 full .. 0 empty
        return level_;
    }
    [[nodiscard]] std::uint32_t Gulps() const {
        return gulps_;
    }
    void Refill() {
        *this = {};
    }

private:
    std::int64_t since_{}, last_{};
    float level_{1.0f};
    std::uint32_t gulps_{};
    bool continuous_{};
};

// ---- Where it hides -----------------------------------------------------------------------------
// One urn of Oedon Chapel (Cathedral Ward, the map m24_00): the map file's own object
// "o240035_3029", a tall urn (the model stands 1.56 m, its place at its foot) at the far end of
// the urns from the lamp (56 stand in the chapel: 31 of o240035, 25 of the smaller o240036). Its
// place is read from the player's own map file at boot; nothing of the map is in this code.
inline constexpr std::u16string_view UrnObject = u"o240035_3029";
// The chapel's lamp, the map file's own object (its lamp entity 2401950): the bottle rolls its way.
inline constexpr std::u16string_view LampObject = u"o009900_0000";
inline constexpr std::uint32_t UrnMap = 0x18000000; // m24_00 (core/vr/game_area.h)
inline constexpr const char* UrnMapFile = "/app0/dvdroot_ps4/map/MapStudio/m24_00_00_00.msb.dcx";

struct Place {
    float x{}, y{}, z{};
};

// Where the map file places the object named `name` (the whole name), or nullopt: no such object,
// or not a map file this understands (PARTS_PARAM_ST: the name's offset at +0x08 of an entry, its
// place at +0x28, as core/vr/map_objects.h reads them).
inline std::optional<Place> FindObject(std::span<const std::uint8_t> msb, std::u16string_view name) {
    namespace D = FogEmitters::Detail;
    std::vector<std::uint64_t> parts;
    if (name.empty() || !D::Table(msb, "PARTS_PARAM_ST", parts)) {
        return std::nullopt;
    }
    for (const std::uint64_t entry : parts) {
        std::int64_t at{};
        if (entry > msb.size() || !D::Read(msb, entry + 0x08, at) || at < 0 ||
            static_cast<std::uint64_t>(at) > msb.size() - entry) {
            return std::nullopt;
        }
        bool same = true;
        for (std::size_t c = 0; same && c <= name.size(); ++c) {
            char16_t ch{};
            same = D::Read(msb, entry + static_cast<std::uint64_t>(at) + 2 * c, ch) &&
                   ch == (c < name.size() ? name[c] : u'\0');
        }
        if (!same) {
            continue;
        }
        Place p{};
        if (!D::Read(msb, entry + 0x28, p.x) || !D::Read(msb, entry + 0x2C, p.y) ||
            !D::Read(msb, entry + 0x30, p.z) || !std::isfinite(p.x) || !std::isfinite(p.y) ||
            !std::isfinite(p.z)) {
            return std::nullopt;
        }
        return p;
    }
    return std::nullopt;
}

// Whole or smashed: one sweep of the game's collision world straight down the urn's middle
// (core/vr/bloodborne_evasion.h SweepMapSphere, a ball of SweepRadiusM from SweepTopM above its
// place to SweepBottomM below it). Whole: it meets something at least WholeM up (the urn's own
// body). Smashed: the first thing it meets is under SmashedM (the floor, a shard). Nothing met at
// all (the floor not there: the place not loaded) and anything between the two (a shard in the
// air) tell nothing.
inline constexpr float SweepTopM = 2.2f, SweepBottomM = -0.5f, SweepRadiusM = 0.06f;
inline constexpr float WholeM = 0.8f, SmashedM = 0.5f;
// Watched while the hunter is this near (the chapel is some 25 m across; a shot from its door
// breaks an urn too).
inline constexpr float WatchM = 40.0f;

enum class Seen : std::uint8_t { Nothing, Whole, Smashed };
// One sweep's reading: `met` something on the way down, `height` (m) of the ball then above the
// urn's place.
[[nodiscard]] constexpr Seen Reading(bool met, float height) {
    if (!met || !(height == height)) {
        return Seen::Nothing;
    }
    return height >= WholeM ? Seen::Whole : height <= SmashedM ? Seen::Smashed : Seen::Nothing;
}
// The ball's height above the urn's place where the sweep met something, `fraction` of the way down.
[[nodiscard]] constexpr float SweepHeight(float fraction) {
    return SweepTopM + (SweepBottomM - SweepTopM) * fraction;
}

// The bottle shows once its urn was seen whole and then smashed, in this stay on the map (the map
// puts its urns back whenever it loads: seen whole again, the bottle is inside again), and never
// while the hunter owns it (the user: "should only show up once"): owned, it is not in the urn.
// `owned`: 1 held, 0 not, -1 not known now (a loading screen): nothing shows until it is known.
class Urn {
public:
    static constexpr int Steady = 3; // readings in a row (0.3 s at 10 a second)
    bool Update(bool on_map, int owned, Seen seen) {
        if (!on_map) {
            *this = {};
            return false;
        }
        if (seen == Seen::Whole) {
            smashed_ = 0;
            if (whole_ < Steady && ++whole_ == Steady) {
                was_whole_ = true;
                found_ = false;
            }
        } else if (seen == Seen::Smashed) {
            whole_ = 0;
            if (smashed_ < Steady && ++smashed_ == Steady && was_whole_) {
                found_ = true;
            }
        }
        if (seen == Seen::Nothing) {
            whole_ = smashed_ = 0;
        }
        shown_ = found_ && owned == 0;
        return shown_;
    }
    [[nodiscard]] bool Shown() const {
        return shown_;
    }
    // Its urn is smashed (whether or not the bottle shows).
    [[nodiscard]] bool Found() const {
        return found_;
    }
    // The bottle was thrown away: its urn gives another only once it has stood whole again (a
    // smashed urn is whole again when the area is loaded anew).
    void Lost() {
        *this = {}; // (its counts too: an urn that stood whole all along must be seen whole anew)
    }

private:
    int whole_{}, smashed_{};
    bool was_whole_{}, found_{}, shown_{};
};

// ---- Found --------------------------------------------------------------------------------------
// Its urn smashed, it stands where the urn stood, capped. A hand (either) closed within
// GrabReachM of it takes it (the user, 2026-11-30: "Only one should be found"): generous, so
// nobody has to put a hand on the floor; the squeeze is the grip's, GrabSqueeze of its travel.
inline constexpr float GrabReachM = 0.40f, GrabSqueeze = 0.6f;

// Taken off the floor by the left hand, it goes into that hand (the user, 2026-12-01: "if we pick
// up the beer with our left hand, it should automatically hold it"): from the take, while the
// squeeze that took it is still held, until the game has put it in a quick slot and the hand is
// free for it (HandTakeWaitS at most). Let go of before that, it is in the pouch only, as before.
inline constexpr float HandTakeWaitS = 3.0f;
struct HandTake {
    double until{-1.0}; // (below 0: nothing taken)
    void Begin(double t) {
        until = t + HandTakeWaitS;
    }
    [[nodiscard]] bool Waiting() const {
        return until >= 0.0;
    }
    // One frame. `squeezed`: that squeeze is still held; `slot`: its quick slot (below 0: not
    // there yet); `free`: the item hand holds nothing and the arm is the player's. True once: it
    // goes into the hand now.
    [[nodiscard]] bool Step(double t, bool squeezed, int slot, bool free) {
        if (until < 0.0) {
            return false;
        }
        if (t > until || !squeezed) {
            until = -1.0;
            return false;
        }
        if (slot < 0 || !free) {
            return false;
        }
        until = -1.0;
        return true;
    }
};

// Arm only after observing an open hand. Entering reach or regaining tracking with
// the grip already closed cannot turn an existing hold into a pickup.
struct PickupGrip {
    bool armed{}, consumed{};
    // The analog action can give a real release even when the hand pose isn't tracked.
    // An inactive action's synthetic zero does not release a held squeeze.
    bool MasksInput(float grip, bool action_valid, float release) {
        if (consumed && action_valid && grip <= release) consumed = false;
        return consumed;
    }
    bool Press(float grip, bool tracked, float release) {
        if (consumed || !tracked) {
            armed = false;
        } else if (grip <= release) {
            armed = true;
        } else if (armed && grip >= GrabSqueeze) {
            armed = false;
            return true;
        }
        return false;
    }
};
// The hand `h` to the bottle (its foot `a` to its top `b`), metres.
[[nodiscard]] inline float ReachTo(const Place& h, const Place& a, const Place& b) {
    const float ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z;
    const float wx = h.x - a.x, wy = h.y - a.y, wz = h.z - a.z;
    const float uu = ux * ux + uy * uy + uz * uz;
    const float t = uu > 1e-12f ? std::clamp((wx * ux + wy * uy + wz * uz) / uu, 0.0f, 1.0f) : 0.0f;
    const float dx = wx - ux * t, dy = wy - uy * t, dz = wz - uz * t;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// It does not stay where the urn stood (the urn's own shards, and the bones it held, bury it): it
// tumbles out toward where you stood when the urn broke, over TumbleS, and comes to lie on its
// side clear of the wreck, its label up: three quarters of the way to you and TumbleMoreM, in TumbleNearM ..
// TumbleOutM. From TumbleFromM up in the urn, over a hop of TumbleHopM, to the glass's own radius
// above the floor.
// Later and further since 2026-12-07 (the user, from the headset: "it's hard to see the beer
// because sometimes a pot shard falls on too"; the mock: the urn's large pieces come to lie up to
// 0.9 m from where it stood, and the bottle lay at 0.35 .. 0.60 m, half of the way, among them):
// it waits TumbleDelayS, the pieces falling first, then rolls out past them. And 10 cm more all
// round (the user, on the before and after pictures: "add 10cm more").
inline constexpr float TumbleDelayS = 0.5f;
inline constexpr float TumbleS = 0.8f, TumbleNearM = 0.90f, TumbleOutM = 1.20f;
inline constexpr float TumbleMoreM = 0.10f;
inline constexpr float TumbleFromM = 0.30f, TumbleHopM = 0.14f, RestM = 0.0305f;
[[nodiscard]] constexpr float TumbleOut(float eye_distance_m) {
    const float way = 0.75f * eye_distance_m + TumbleMoreM;
    return way < TumbleNearM ? TumbleNearM : way > TumbleOutM ? TumbleOutM : way;
}
// Which way it rolls (the user, 2026-12-07: "if we break by rolling it can end up in a location
// that's very hard to get to.. we should make it roll towards the lamp... so it's always towards
// the outside"): toward the chapel's lamp (its place read from the map file, as the urn's), not
// toward where you stood. The chapel's other urns stand in the way: the ways tried in turn, each
// the lamp's direction turned by so many degrees and so far out; the first one the game's
// collision finds clear is taken (bloodborne_cold_one.cpp), else the first of them. No lamp in the
// map file (a mod's map): toward you, as before.
struct TumbleWay {
    float turn_deg, out_m;
};
inline constexpr std::array<TumbleWay, 10> TumbleWays{{
    // (10 cm less each since the first try, the user, 2026-12-07: 1.2 and 1.5 before.)
    // (To the side of the lamp's direction first, the user, 2026-12-08: straight toward it the
    // urn's largest piece came down on the bottle, hit from the lamp's side, in the mock.)
    // (40 cm further the same day, the user: "it needs to roll off 25cm more", then "make it roll
    // 10cm more", then "add 5 more cm": 1.1 and 1.4 before.)
    // (50 cm more after the headset, the same day: "still hard to see sometimes it ends up under
    // the rubble, so maybe make it roll 50cm more", then, shown it in the mock, "make the beer
    // bottle roll 5cm less": 1.5 and 1.8 before.)
    {40.0f, 1.95f}, {-40.0f, 1.95f}, {20.0f, 1.95f}, {-20.0f, 1.95f}, {0.0f, 1.95f},
    {40.0f, 2.25f}, {-40.0f, 2.25f}, {20.0f, 2.25f}, {-20.0f, 2.25f}, {0.0f, 2.25f},
}};
// The clear way's test: a ball of TumbleSweepRadiusM, TumbleSweepUpM over the floor, from
// TumbleSweepFromM out (past the urn's own wreck) to TumbleSweepPastM beyond where it would lie.
// (The radius: the bottle lies across the way, half its length to either side, and a little.)
inline constexpr float TumbleSweepRadiusM = 0.5f * BottleHeightM + 0.02f, TumbleSweepUpM = 0.30f;
inline constexpr float TumbleSweepFromM = 0.60f, TumbleSweepPastM = 0.20f;
// No way clear: how far out it lies on a way whose test met something `fraction` (0 .. 1) of the
// way along (from TumbleSweepFromM to `out_m` + TumbleSweepPastM): as far short of what it met as
// it would lie short of the test's end, never nearer than where the test began. (The first way was
// taken at its full length until 2026-12-08: into what blocked it. A longer test along the same
// way meets the same thing, so the far ring finds nothing the near one did not.)
[[nodiscard]] constexpr float TumbleShort(float out_m, float fraction) {
    if (!(fraction >= 0.0f)) {
        fraction = 0.0f;
    }
    fraction = fraction > 1.0f ? 1.0f : fraction;
    const float met = TumbleSweepFromM + (out_m + TumbleSweepPastM - TumbleSweepFromM) * fraction;
    const float lies = met - TumbleSweepPastM;
    return lies < TumbleSweepFromM ? TumbleSweepFromM : lies > out_m ? out_m : lies;
}
// The level unit direction from (`fx`, `fz`) toward (`tx`, `tz`) turned `deg` about the world's
// up; false when the two are the same place or a number is broken.
inline bool TumbleDirection(float fx, float fz, float tx, float tz, float deg, float& x, float& z) {
    const float dx = tx - fx, dz = tz - fz;
    const float length = std::sqrt(dx * dx + dz * dz);
    if (!std::isfinite(length) || !(length > 1e-3f) || !std::isfinite(deg)) {
        return false;
    }
    const float a = deg * 0.017453292f;
    const float c = std::cos(a), s = std::sin(a);
    x = (dx * c - dz * s) / length;
    z = (dx * s + dz * c) / length;
    return true;
}

// How far along it is (0 in the urn .. 1 at rest), `seconds` after it started out (TumbleDelayS
// after the urn broke): eased at both ends.
[[nodiscard]] constexpr float Tumble(float seconds) {
    const float t = seconds <= 0.0f ? 0.0f : seconds >= TumbleS ? 1.0f : seconds / TumbleS;
    return t * t * (3.0f - 2.0f * t);
}

// What the game's thread tells the frame (core/vr/bloodborne_cold_one.cpp): the bottle shows and
// where its urn stood, on the floor (the game's world); what the frame tells the game's thread: `take`, a
// new value when a hand closed on it; and back: `gift`, a new value when it reached the
// inventory (the hands thump, its card shows).
// ---- Its eye --------------------------------------------------------------------------------------
// An eyeball lies sunk in the beer (the user, 2026-11-30: "can we also put an eyeball into the
// bottle? (like a real eyeball). It should be sunk and moving the bottle around should make it
// move as well a bit"). A ball a little smaller than a man's eye and too large for the neck: it
// lies on the bottle's floor, rolls to whichever side is down, is carried a little by a swing or
// a shake (the beer bears most of its weight and holds it back), and once the beer is drunk rolls
// about freely. The glass's own shader draws it (vr_inframe.frag: a sphere the ray may meet
// before the far wall). Its skin is a picture: the game's own painting of an eyeball, the
// Bloodshot Eyeball's menu icon, read from the player's files at run time (nothing of it is
// shipped; without it the bottle has no eye).
inline constexpr float EyeRadiusM = 0.0115f;
inline constexpr std::int32_t EyeIconFrom = 7150; // the Bloodshot Eyeball's goods row
// How much of its weight it keeps in the beer and how the beer holds it back (1/s): it sinks at
// about 10 cm a second and no faster, as through something thick (the user, 2026-11-30: "as if it
// is in viscuous liquid ... slow smoothed movement and a little "flow"-ey"); the same in air;
// how the glass it touches slows it (1/s); how much of a knock it keeps.
inline constexpr float EyeSunkWeight = 0.09f, EyeSunkDrag = 9.0f;
inline constexpr float EyeAirDrag = 0.8f, EyeGrip = 1.5f, EyeBounce = 0.15f;
// The beer's own flow carries it (it is held back toward the beer's speed, not toward the
// bottle's). Faux values, no simulation of the beer:
// - a slosh: the beer's speed is the wave's rate (vial_liquid.h Motion::WaveSpeed, 1/s) times
//   this many metres, against the wave;
// - a quick tilt leaves the beer behind for a moment: this much of -(the tilt's rate) x (its
//   place from the hand that holds the bottle);
// - fizz lifts it: it weighs this much less at full fizz, and the rising bubbles carry it up at
//   this speed (m/s): shaken hard it leaves the floor, and sinks back as the beer settles.
// The flow is smoothed over EyeFlowSmoothS and never more than EyeFlowMost (m/s).
inline constexpr float EyeSloshM = 0.035f, EyeLeftBehind = 0.6f;
inline constexpr float EyeFizzLift = 0.85f, EyeFizzRise = 0.05f;
inline constexpr float EyeFlowSmoothS = 0.08f, EyeFlowMost = 0.20f;
// Of its way along the glass, how much is rolling (the rest it slides: wet glass).
inline constexpr float EyeRoll = 0.8f;
// Under the beer, where it can turn freely, its iris swims slowly round toward whoever looks at
// the bottle (rad/s when it looks a quarter turn away; 0: it never turns by itself): left to its
// rolling alone the iris is turned away more often than not, and a ball of veined white does not
// read as an eye. In the dry bottle it only rolls.
// Not a stare (the user, 2026-11-30: "yes but make it random, like the eyeball slowly turns and if
// we shake it or move it then it slowly turns a little bit off"): where it looks wanders. Every
// EyeGazeFromS .. EyeGazeToS it takes a new place to look at, up to EyeGazeNear to the side of
// you (the tangent of the angle: 0.45 is 24 degrees), and eases to it over EyeGazeEaseS. Stirred
// (the beer's flow past EyeStirred of its most, or as much fizz), it is knocked further off, up
// to EyeGazeKnocked (43 degrees), and comes back with its next looks.
inline constexpr float EyeWatch = 1.0f;
inline constexpr float EyeGazeNear = 0.45f, EyeGazeKnocked = 0.95f;
inline constexpr float EyeGazeFromS = 2.0f, EyeGazeToS = 6.0f, EyeGazeEaseS = 1.2f;
inline constexpr float EyeStirred = 0.35f;

// The bottle's inside radius at mesh height y (vr_inframe.frag BeerRadius: the same numbers).
[[nodiscard]] constexpr float InsideRadius(float y) {
    const auto mix = [](float a, float b, float t) {
        return a + (b - a) * (t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t);
    };
    return y < 0.105f   ? 0.0275f
           : y < 0.129f ? mix(0.0275f, 0.0238f, (y - 0.105f) / 0.024f)
           : y < 0.144f ? mix(0.0238f, 0.0175f, (y - 0.129f) / 0.015f)
           : y < 0.161f ? mix(0.0175f, 0.0130f, (y - 0.144f) / 0.017f)
                        : mix(0.0130f, 0.0095f, (y - 0.161f) / 0.052f);
}
// Its centre's lowest and highest place (mesh y): on the floor; where the neck grows too narrow
// for it (12.3 mm there).
inline constexpr float EyeFloorM = ChamberBottomM + EyeRadiusM;
inline constexpr float EyeTopM = 0.172f;

using EyeV3 = std::array<float, 3>;
using EyeQuat = std::array<float, 4>; // x, y, z, w
[[nodiscard]] constexpr EyeQuat QuatMul(const EyeQuat& a, const EyeQuat& b) { // a after b
    return {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
            a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
            a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
            a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
}
[[nodiscard]] constexpr EyeV3 QuatTurn(const EyeQuat& q, const EyeV3& v) {
    const EyeV3 t{q[1] * v[2] - q[2] * v[1] + q[3] * v[0], q[2] * v[0] - q[0] * v[2] + q[3] * v[1],
                  q[0] * v[1] - q[1] * v[0] + q[3] * v[2]};
    return {v[0] + 2.0f * (q[1] * t[2] - q[2] * t[1]), v[1] + 2.0f * (q[2] * t[0] - q[0] * t[2]),
            v[2] + 2.0f * (q[0] * t[1] - q[1] * t[0])};
}

// Where its iris' middle lies on the ball, in its own axes (+z: its painting's front; the iris is
// down and to the right in the painting; vr_inframe.frag EyeNarrow has the same).
inline constexpr EyeV3 EyeIris{0.546f, -0.409f, 0.731f};
struct EyePose {
    EyeV3 at{0.004f, EyeFloorM, -0.006f}; // its centre (mesh metres)
    // Its turn, from its own axes to the bottle's. At first its iris looks out of the label's
    // side and a little up.
    EyeQuat turn{0.9520f, 0.0237f, -0.3050f, 0.0f};
};
// Lying still against whichever side is down (`up`: the world's up in the bottle's axes): the
// bottle found on the floor.
[[nodiscard]] inline EyePose EyeLying(const EyeV3& up) {
    EyePose pose{};
    const float side = std::hypot(up[0], up[2]);
    const float y = 0.055f;
    const float room = InsideRadius(y) - EyeRadiusM;
    pose.at = side > 0.2f ? EyeV3{-up[0] / side * room, y, -up[2] / side * room}
                          : EyeV3{0.0f, EyeFloorM, 0.0f};
    pose.turn = {0.9526f, -0.2895f, 0.0927f, 0.0f}; // its iris out of the bottle's side, upward
    return pose;
}

class Eye {
public:
    // One frame. `up`: the world's up in the bottle's axes; `accel`: the bottle's own
    // acceleration in its axes (m/s^2); `sunk`: its centre is under the beer; `viewer`: where
    // the one who looks at the bottle is, in its axes (mesh metres), or none; `slosh`: the
    // beer's wave's rate (Motion::WaveSpeed); `fizz`: 0 .. 1.
    const EyePose& Update(float dt, const EyeV3& up, const EyeV3& accel, bool sunk,
                          const EyeV3* viewer = nullptr, const EyeV3& slosh = {},
                          float fizz = 0.0f) {
        const float length = std::sqrt(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
        if (!(dt > 0.0f) || dt > 0.25f || !(length > 1e-4f) || !std::isfinite(length)) {
            have_up_ = false;
            return pose_; // a stall, the same frame again, no direction: it waits
        }
        const EyeV3 u{up[0] / length, up[1] / length, up[2] / length};
        fizz = fizz > 0.0f ? fizz < 1.0f ? fizz : 1.0f : 0.0f;
        // The beer's flow where it lies (the bottle's axes, m/s), smoothed.
        EyeV3 flow{};
        if (sunk) {
            // The tilt's rate: the world's up moves in the bottle's axes as the bottle turns.
            EyeV3 w{};
            if (have_up_) {
                const EyeV3 du{(u[0] - last_up_[0]) / dt, (u[1] - last_up_[1]) / dt,
                               (u[2] - last_up_[2]) / dt};
                w = {-(u[1] * du[2] - u[2] * du[1]), -(u[2] * du[0] - u[0] * du[2]),
                     -(u[0] * du[1] - u[1] * du[0])};
            }
            const EyeV3 r{pose_.at[0], pose_.at[1] - HoldM, pose_.at[2]};
            flow = {-EyeSloshM * slosh[0] - EyeLeftBehind * (w[1] * r[2] - w[2] * r[1]) +
                        EyeFizzRise * fizz * u[0],
                    -EyeSloshM * slosh[1] - EyeLeftBehind * (w[2] * r[0] - w[0] * r[2]) +
                        EyeFizzRise * fizz * u[1],
                    -EyeSloshM * slosh[2] - EyeLeftBehind * (w[0] * r[1] - w[1] * r[0]) +
                        EyeFizzRise * fizz * u[2]};
            const float most = std::sqrt(flow[0] * flow[0] + flow[1] * flow[1] + flow[2] * flow[2]);
            if (!std::isfinite(most)) {
                flow = {};
            } else if (most > EyeFlowMost) {
                for (float& c : flow) c *= EyeFlowMost / most;
            }
        }
        const float blend = dt / (EyeFlowSmoothS + dt);
        for (int i = 0; i < 3; ++i) flow_[i] += (flow[i] - flow_[i]) * blend;
        last_up_ = u;
        have_up_ = true;
        // Where it looks: beside the viewer by `gaze_`, which wanders, and is knocked when stirred.
        if (sunk) {
            const float stir = std::max(
                std::sqrt(flow_[0] * flow_[0] + flow_[1] * flow_[1] + flow_[2] * flow_[2]) / EyeFlowMost,
                fizz);
            gaze_wait_ -= dt;
            if (stir > EyeStirred && !knocked_) {
                knocked_ = true;
                Look(0.65f * EyeGazeKnocked, EyeGazeKnocked, 0.7f * EyeGazeToS, EyeGazeToS);
            } else if (gaze_wait_ <= 0.0f) {
                Look(0.1f * EyeGazeNear, EyeGazeNear, EyeGazeFromS, EyeGazeToS);
            }
            if (stir < 0.3f * EyeStirred) {
                knocked_ = false;
            }
            const float ease = dt / (EyeGazeEaseS + dt);
            for (int i = 0; i < 3; ++i) gaze_[i] += (gaze_goal_[i] - gaze_[i]) * ease;
        }
        const float weight = sunk ? EyeSunkWeight * (1.0f - EyeFizzLift * fizz) : 1.0f;
        const float drag = sunk ? EyeSunkDrag : EyeAirDrag;
        EyeV3 pull{};
        for (int i = 0; i < 3; ++i) {
            // (A tracking jump is no shake: the bottle's acceleration is bounded.)
            const float a = std::isfinite(accel[i]) ? std::clamp(accel[i], -40.0f, 40.0f) : 0.0f;
            pull[i] = (-9.81f * u[i] - a) * weight;
        }
        const int steps = std::clamp(static_cast<int>(std::ceil(dt * 240.0f)), 1, 60);
        const float h = dt / static_cast<float>(steps);
        for (int s = 0; s < steps; ++s) {
            const EyeV3 from = pose_.at;
            for (int i = 0; i < 3; ++i) {
                speed_[i] += (pull[i] - drag * (speed_[i] - flow_[i])) * h;
                pose_.at[i] += speed_[i] * h;
            }
            // The glass: its floor, the narrowing neck, its wall. `n`: off the glass it touches.
            EyeV3 n{};
            bool touch = false;
            if (pose_.at[1] < EyeFloorM) {
                pose_.at[1] = EyeFloorM;
                if (speed_[1] < 0.0f) speed_[1] *= -EyeBounce;
                n[1] += 1.0f;
                touch = true;
            } else if (pose_.at[1] > EyeTopM) {
                pose_.at[1] = EyeTopM;
                if (speed_[1] > 0.0f) speed_[1] *= -EyeBounce;
                n[1] -= 1.0f;
                touch = true;
            }
            const float room = std::max(InsideRadius(pose_.at[1]) - EyeRadiusM, 0.0f);
            const float out = std::hypot(pose_.at[0], pose_.at[2]);
            if (out > room) {
                const float rx = out > 1e-6f ? pose_.at[0] / out : 1.0f;
                const float rz = out > 1e-6f ? pose_.at[2] / out : 0.0f;
                pose_.at[0] = rx * room;
                pose_.at[2] = rz * room;
                const float outward = speed_[0] * rx + speed_[2] * rz;
                if (outward > 0.0f) {
                    speed_[0] -= (1.0f + EyeBounce) * outward * rx;
                    speed_[2] -= (1.0f + EyeBounce) * outward * rz;
                }
                n[0] -= rx;
                n[2] -= rz;
                touch = true;
            }
            if (touch) {
                // It rolls along what it touches: about (n x its way), by its way over its radius.
                const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (nl > 1e-4f) {
                    for (float& c : n) c /= nl;
                    EyeV3 way{};
                    float along = 0.0f;
                    for (int i = 0; i < 3; ++i) {
                        way[i] = pose_.at[i] - from[i];
                        along += way[i] * n[i];
                    }
                    for (int i = 0; i < 3; ++i) way[i] -= along * n[i];
                    const float k = EyeRoll / (EyeRadiusM * h);
                    spin_ = {(n[1] * way[2] - n[2] * way[1]) * k, (n[2] * way[0] - n[0] * way[2]) * k,
                             (n[0] * way[1] - n[1] * way[0]) * k};
                }
                const float grip = std::exp(-EyeGrip * h);
                for (float& c : speed_) c *= grip;
            } else {
                const float keep = std::exp(-(sunk ? 4.0f : 0.5f) * h); // adrift: its turning dies away
                for (float& c : spin_) c *= keep;
            }
            // Its turning: its rolling, and under the beer its iris swimming round to the viewer.
            EyeV3 turning = spin_;
            if (sunk && viewer != nullptr) {
                EyeV3 to{(*viewer)[0] - pose_.at[0], (*viewer)[1] - pose_.at[1],
                         (*viewer)[2] - pose_.at[2]};
                const float away = std::sqrt(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
                if (away > 1e-3f && std::isfinite(away)) {
                    // (beside the viewer by where it looks now)
                    for (int i = 0; i < 3; ++i) to[i] = to[i] / away + gaze_[i];
                    const float aim = std::sqrt(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
                    for (float& c : to) c = aim > 1e-3f ? c / aim : 0.0f;
                    const EyeV3 iris = QuatTurn(pose_.turn, EyeIris);
                    turning[0] += (iris[1] * to[2] - iris[2] * to[1]) * EyeWatch;
                    turning[1] += (iris[2] * to[0] - iris[0] * to[2]) * EyeWatch;
                    turning[2] += (iris[0] * to[1] - iris[1] * to[0]) * EyeWatch;
                }
            }
            const float rate = std::sqrt(turning[0] * turning[0] + turning[1] * turning[1] +
                                         turning[2] * turning[2]);
            if (rate * h > 1e-7f && std::isfinite(rate)) {
                const float half = 0.5f * rate * h, sn = std::sin(half) / rate;
                EyeQuat turn = QuatMul({turning[0] * sn, turning[1] * sn, turning[2] * sn,
                                        std::cos(half)},
                                       pose_.turn);
                const float tl = std::sqrt(turn[0] * turn[0] + turn[1] * turn[1] + turn[2] * turn[2] +
                                           turn[3] * turn[3]);
                if (tl > 1e-6f) {
                    for (float& c : turn) c /= tl;
                    pose_.turn = turn;
                }
            }
        }
        return pose_;
    }
    [[nodiscard]] const EyePose& Pose() const {
        return pose_;
    }

    // Where it looks, beside the viewer (tests).
    [[nodiscard]] const EyeV3& Gaze() const {
        return gaze_;
    }

private:
    // 0 .. 1, the same run of numbers every time (xorshift): no clock, no global state.
    float Dice() {
        dice_ ^= dice_ << 13;
        dice_ ^= dice_ >> 17;
        dice_ ^= dice_ << 5;
        return static_cast<float>(dice_ >> 8) * (1.0f / 16777216.0f);
    }
    // A new place to look at: any way, `from` .. `to` beside the viewer; the next one in
    // `wait_from` .. `wait_to` seconds.
    void Look(float from, float to, float wait_from, float wait_to) {
        EyeV3 way{2.0f * Dice() - 1.0f, 2.0f * Dice() - 1.0f, 2.0f * Dice() - 1.0f};
        const float length = std::sqrt(way[0] * way[0] + way[1] * way[1] + way[2] * way[2]);
        const float size = from + (to - from) * Dice();
        for (int i = 0; i < 3; ++i) {
            gaze_goal_[i] = length > 1e-3f ? way[i] / length * size : 0.0f;
        }
        gaze_wait_ = wait_from + (wait_to - wait_from) * Dice();
    }

    EyePose pose_{};
    EyeV3 speed_{}, spin_{}, flow_{}, last_up_{}, gaze_{}, gaze_goal_{};
    float gaze_wait_{};
    std::uint32_t dice_{0x9E3779B9u};
    bool have_up_{}, knocked_{};
};

// Its place and its turn for the shader, two numbers (0 .. 1, 12 bits each) to a float: the whole
// part and the rest. { y / 0.25 | (x + 0.03) / 0.06, (z + 0.03) / 0.06 | turn x, turn y | turn z,
// turn w | - } with the turn's parts as (v + 1) / 2. The first is 1 or more for any eye (its y is
// never 0): under 1 says "no eye".
[[nodiscard]] inline float Pack12(float a, float b) {
    const auto q = [](float v) { return std::floor((v > 0.0f ? v < 1.0f ? v : 1.0f : 0.0f) * 4095.0f + 0.5f); };
    return q(a) + q(b) / 4096.0f;
}
[[nodiscard]] inline std::array<float, 2> Unpack12(float v) {
    const float a = std::floor(v);
    return {a / 4095.0f, (v - a) * (4096.0f / 4095.0f)};
}
[[nodiscard]] inline std::array<float, 4> PackEye(const EyePose& e) {
    return {Pack12(e.at[1] / 0.25f, (e.at[0] + 0.03f) / 0.06f),
            Pack12((e.at[2] + 0.03f) / 0.06f, 0.5f * (e.turn[0] + 1.0f)),
            Pack12(0.5f * (e.turn[1] + 1.0f), 0.5f * (e.turn[2] + 1.0f)),
            Pack12(0.5f * (e.turn[3] + 1.0f), 0.0f)};
}

// ---- Thrown ---------------------------------------------------------------------------------------
// It can be thrown (the user, 2026-11-30: "I'd like to be able to throw it (no damage, and it gets
// reduced by -1 in the inventory, so it's a single use consumable after thrown)"): let go of with
// a swing, as a Kos Lights cigarette is flicked away (quick_items.h), it flies end over end, lands
// on the floor the hunter stands on and smashes there: its neck, its heel and shards of its wall
// scatter the way it flew, its eye rolls on and lies still (no puddle: "just borken glass and
// the eye is enough"), a crash of glass (cold_one_smash_pcm.h). Only drawn and heard: it hits nothing and hurts
// nothing. The game's own item use then takes the one out of the inventory
// (bloodborne_givekit.cpp ColdOneLose). Its urn can give another once it has stood whole again.
struct Thrown {
    std::int64_t ns{};
    std::array<float, 3> origin{}, velocity{}; // the hand and its speed (tracking space, m, m/s)
    std::uint32_t space{};
    float level{1.0f}; // the beer left in it
};
// What counts as a throw when the hand opens: this fast at least (m/s; putting it away briskly
// peaks near 1.5, and a bottle let go of by mistake is a bottle lost), and not flung at the
// floor (its speed's downward part under half of it: an arm dropped to the side is no throw).
inline constexpr float ThrowMinSpeed = 2.5f;
[[nodiscard]] inline bool IsThrow(float vx, float vy, float vz, float least) {
    const float speed = std::sqrt(vx * vx + vy * vy + vz * vz);
    return std::isfinite(speed) && speed >= (least > ThrowMinSpeed ? least : ThrowMinSpeed) &&
           vy > -0.5f * speed;
}
// How long it is drawn from the throw on (its flight, then its wreck lying), its tumbling
// (rad/s), how long its pieces take to come to rest and its eye to roll out (s).
inline constexpr std::int64_t ThrownNs = 9'000'000'000;
inline constexpr float ThrowSpin = 9.0f, WreckS = 0.45f, EyeRollS = 1.6f;
// When it lands (s after the throw): `rise` its upward speed, `drop` how far the floor is under
// the hand, `g` the fall's rate (all in the same units).
[[nodiscard]] inline float LandS(float rise, float drop, float g) {
    g = g > 1e-3f ? g : 1e-3f;
    drop = drop > 0.0f ? drop : 0.0f;
    const float t = (rise + std::sqrt(rise * rise + 2.0f * g * drop)) / g;
    return std::isfinite(t) && t > 0.0f ? t : 0.0f;
}
// How much of its way a piece has gone `t` s after the landing: fast at first, at rest at `over`.
[[nodiscard]] constexpr float Settle(float t, float over) {
    const float x = !(t > 0.0f) ? 0.0f : t < over ? t / over : 1.0f;
    return 1.0f - (1.0f - x) * (1.0f - x) * (1.0f - x);
}
// How far its eye rolls on from the landing (m), by the throw's speed along the floor (m/s).
[[nodiscard]] constexpr float EyeRollM(float speed) {
    const float m = 0.22f * speed;
    return !(m > 0.25f) ? 0.25f : m > 1.2f ? 1.2f : m;
}
// Its wreck: pieces of the bottle's own mesh (vr_goods_meshes.h ColdOnePieceMesh keeps the
// triangles a piece owns): the neck, the heel and three shards of the wall. `ragged` (0 .. 1, a
// triangle's own number) moves a piece's edge, so it is broken, not cut.
enum class Piece : std::uint8_t { Neck, Heel, ShardA, ShardB, ShardC, Count };
[[nodiscard]] inline bool InPiece(Piece piece, float x, float y, float z, float ragged) {
    const float jag = (ragged - 0.5f) * 0.012f;
    const auto sector = [&](float middle, float width, float low, float high) {
        float a = std::atan2(x, z) - middle;
        a -= 6.2831853f * std::round(a / 6.2831853f);
        return std::abs(a) < 0.5f * width + 8.0f * jag && y > low + jag && y < high + jag &&
               std::hypot(x, z) > 0.0295f; // its outer wall only
    };
    switch (piece) {
    case Piece::Neck: return y > 0.150f + jag;
    case Piece::Heel: return y < 0.022f + jag;
    case Piece::ShardA: return sector(0.0f, 1.2f, 0.030f, 0.100f);
    case Piece::ShardB: return sector(2.2f, 1.5f, 0.058f, 0.118f);
    case Piece::ShardC: return sector(-2.0f, 1.0f, 0.024f, 0.078f);
    default: return false;
    }
}
// A piece's own middle in the bottle's axes (what comes to lie at its place), and the direction
// of the bottle's that points up as it lies (the neck on its side, the heel standing, a shard
// with its hollow down).
struct PieceLie {
    EyeV3 middle, up;
};
[[nodiscard]] constexpr PieceLie LieOf(Piece piece) {
    switch (piece) {
    case Piece::Neck: return {{0.0f, 0.190f, 0.0f}, {0.0f, 0.0f, 1.0f}};
    case Piece::Heel: return {{0.0f, 0.004f, 0.0f}, {0.0f, 1.0f, 0.0f}};
    case Piece::ShardA: return {{0.0f, 0.065f, 0.0305f}, {0.0f, 0.0f, 1.0f}};
    case Piece::ShardB: return {{0.02466f, 0.088f, -0.01795f}, {0.8085f, 0.0f, -0.5885f}};
    case Piece::ShardC: return {{-0.02773f, 0.051f, -0.01269f}, {-0.9093f, 0.0f, -0.4161f}};
    default: return {};
    }
}
// Where each piece of the wreck comes to rest: metres from the landing along the throw's way and
// to its side, how it is turned on the floor (rad), its size (a few shards are small ones).
struct WreckPiece {
    Piece piece;
    float along, aside, turn, size;
};
inline constexpr std::array<WreckPiece, 9> Wreck{{
    {Piece::Neck, 0.30f, 0.07f, 0.6f, 1.0f},    {Piece::Heel, 0.12f, -0.10f, 2.1f, 1.0f},
    {Piece::ShardA, 0.21f, 0.17f, 1.2f, 1.0f},  {Piece::ShardB, 0.36f, -0.15f, 4.0f, 1.0f},
    {Piece::ShardC, 0.08f, 0.10f, 5.2f, 1.0f},  {Piece::ShardA, 0.44f, 0.02f, 2.9f, 0.6f},
    {Piece::ShardC, 0.27f, -0.25f, 0.3f, 0.7f}, {Piece::ShardB, 0.05f, -0.03f, 3.5f, 0.55f},
    {Piece::ShardC, 0.52f, 0.21f, 1.9f, 0.5f},
}};

struct WorldState {
    std::atomic<bool> shown{false};
    std::array<std::atomic<float>, 3> foot{};
    std::atomic<std::uint32_t> take{0}, gift{0};
    // The menu icon of the Bloodshot Eyeball's row (the eye's picture), found at boot; 0: none.
    std::atomic<std::int32_t> eye_icon{0};
    // Counts up with each throw the frame has seen: the game's side takes one out of the inventory.
    std::atomic<std::uint32_t> thrown{0};
    // Counts up with each bottle drunk to its last swallow (the Doll's answer: pose_gestures.h).
    std::atomic<std::uint32_t> emptied{0};
    // Which way it rolls out and how far (TumbleWays; written before `shown`): the level unit
    // direction and the metres. way_m 0: none chosen, toward the eye as before.
    std::array<std::atomic<float>, 2> way{};
    std::atomic<float> way_m{0.0f};
};
inline WorldState& World() {
    static WorldState state;
    return state;
}

} // namespace VR::ColdOne
