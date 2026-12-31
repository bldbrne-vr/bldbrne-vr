// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "common/types.h"
#include "core/vr/kos_lights_data.h"
#include "core/vr/live_tune.h"

// The Flamesprayer sprays as the enemies' flamethrower does (the user, 2026-12-30: "use the same
// effect the enemies flamethrower weapon does. Which is more intense and impressive"). Pure;
// tests/test_flame_spray.cpp. The game's side: bloodborne_flame_spray.cpp (the files, at boot) and
// bloodborne_quickitems.cpp FlameLaunch / FlameSprayTick (the flames as they fly).
//
// The enemies: the flamethrower servants of the Cathedral Ward (c2620; their bullets 262030 /
// 262031) and the ward's giants with fire (c2700; 270260 / 270270 / 270280). A narrow jet stands at
// the nozzle (effect 626223), and out of it flames fly down one line: 626220, 25 a second, and
// 626221, which only plays 626220, 33 a second. Each is a few puffs over 2 m across that take a
// moment to catch: a metre of jet, then it bursts into a cloud, and after 1.4 m sinks and rolls
// along the floor. All of it is in the archive of late fixes, which the game loads
// everywhere, and draws only with textures of the common archive: no map's own files needed.
//
// The spray (Bullet.param): ten times a second five standing bullets 910, 10 degrees apart, each
// breaking into three bullets 911 (then 912) that fly 4.6 m in a quarter of a second and do the
// damage, with a little fire each (effect 6400). Under Bone Marrow Ash 915, 916, 917: 6.4 m, 6405.
// Most of the fire that is seen comes from the nozzle's own effect though, 6402 / 6403: a stream of
// puffs, sixty a second, beside a pulsing light and the sounds.
//
// What changes:
//  - the game is served the player's own effect archive with these added (ServeFlames), under
//    numbers no archive has: the enemies' flame without light and sound. The nozzle's own
//    effects lose their stream of fire and its sparks, and their light where ours takes its place
//    (flame_light.h); the sounds stay;
//  - the parameters get two bullets of ours that do no damage (AddLookRows): the pilot, which
//    stands at the nozzle and shows nothing (the enemies' 626223 draws a burst of sparks there,
//    not wanted; the few in the flame itself stay), and the flame, copied from the enemies';
//  - while the spray goes on, the pilot sends the flames, by the clock. The damaging bullets fly
//    unseen.
namespace VR::FlameSpray {

using KosLights::PutAt;
using KosLights::ReadAt;
using Bytes = std::vector<u8>;
using View = std::span<const u8>;

// ---- The effect ---------------------------------------------------------------------------------

inline constexpr const char* EffectsPath =
    "/app0/dvdroot_ps4/sfx/frpg_sfxbnd_patcheffects.ffxbnd.dcx";
inline constexpr std::u16string_view EnemyFlame = u"f000626220.fxr";
struct OwnEffect {
    s32 id;
    std::u16string_view file;
    bool sparks{false};
};
// The spray's nozzle effects (the second under Bone Marrow Ash): a stream of fire, sparks, the
// sounds and a pulsing light of the game's.
inline constexpr std::array<OwnEffect, 2> OwnNozzles{{{6402, u"f000006402.fxr", true},
                                                      {6403, u"f000006403.fxr"}}};
inline constexpr s32 EnemyFlameId = 626220;
// The flame's puffs keep KeepsMore times as much of their flight's speed as the enemies': the stream
// is a longer jet before it opens (the user's pick of eight films).
inline constexpr OwnEffect OurFlame{626231, u"f000626231.fxr"};
inline constexpr float KeepsMore = 3.5f;
// The enemies' own bullets fly 626220, or a shell of it (626221: it plays 626220). Several maps
// bring their own copies, which win over this archive's: without its light the flame needs numbers
// of its own too, and the bullets' rows those numbers (QuietOf, bloodborne_quickitems.cpp).
struct Quiet {
    s32 id;
    std::u16string_view file;
    s32 quiet;
    std::u16string_view quiet_file;
};
inline constexpr std::array<Quiet, 2> EnemyEffects{
    {{EnemyFlameId, EnemyFlame, 626229, u"f000626229.fxr"},
     {626221, u"f000626221.fxr", 626228, u"f000626228.fxr"}}};
// An enemy flame's effect (either number) as the one without a light; 0: not one of theirs.
constexpr s32 QuietOf(s32 effect) {
    for (const Quiet& e : EnemyEffects) {
        if (effect == e.id || effect == e.quiet) {
            return e.quiet;
        }
    }
    return 0;
}

// An effect file (FXR, version 2): "FXR\0", its version, 0x10 the pointer table's offset, 0x14 how
// many pointers and 0x18 how many typed nodes it lists after them (8 bytes each: where they are),
// 0x38 the effect's id. A typed node of kind Action: +8 which action, +16 its settings: their
// list, then how many (twice) and 4; an action that does nothing has the number 0 and no settings.
inline constexpr u32 FxrVersion = 0x20000;
inline constexpr std::size_t MostFxr = 0x40000; // (the game's largest: 0.13 MB)
inline constexpr std::size_t FxrIdAt = 0x38;
inline constexpr s32 ActionNode = 38;
inline constexpr s32 LightAction = 24;
inline constexpr s32 SoundAction = 75;
inline constexpr s32 PuffAction = 71; // (a drawn puff)
inline constexpr s32 SparksAction = 27; // (a drawn spark)
inline constexpr s32 DriftAction = 105;

// What an effect loses. A light and a sound become an action that does nothing; what is drawn stays
// and has no size (its kind of node cannot do without it: the game stopped at the title).
struct Without {
    bool lights{false}, sounds{false}, puffs{false}, sparks{false};
    constexpr bool Has(s32 action) const {
        return (lights && action == LightAction) || (sounds && action == SoundAction) ||
               (puffs && action == PuffAction) || (sparks && action == SparksAction);
    }
};
// The settings of an action: the list of its numbers. A puff's 10 and 11 are its width and height, a
// spark's 4 its size, the drift's (105) 6 how much of its flight's speed a puff keeps: each a curve
// over its life (kinds 11 to 13: +16 the values, +24 how many).
inline bool ScaleNumbers(Bytes& fxr, u64 settings, u32 first, u32 last, float by,
                         std::vector<u64>& done) {
    const auto read = [&fxr](u64 at, auto& value) {
        return at <= fxr.size() && ReadAt(fxr, static_cast<std::size_t>(at), value);
    };
    const auto scale = [&](u64 at) {
        float value{};
        if (!read(at, value) || !std::isfinite(value)) {
            return false;
        }
        if (std::ranges::find(done, at) == done.end()) { // (two curves may share their values)
            PutAt<float>(fxr, static_cast<std::size_t>(at), value * by);
            done.push_back(at);
        }
        return true;
    };
    u64 list{};
    s32 numbers{};
    if (!read(settings, list) || !read(settings + 8, numbers) || list > fxr.size() ||
        numbers <= static_cast<s32>(last)) {
        return false;
    }
    for (u32 which = first; which <= last; ++which) {
        u64 number{}, values{};
        s32 kind{}, count{};
        if (!read(list + 8 * u64{which}, number) || number > fxr.size() || !read(number, kind)) {
            return false;
        }
        if (kind < 11 || kind > 13 || !read(number + 16, values) || !read(number + 24, count) ||
            count < 1 || count > 64 || values > fxr.size()) {
            return false;
        }
        for (u64 i = 0; i < static_cast<u64>(count); ++i) {
            if (!scale(values + 4 * i)) {
                return false;
            }
        }
    }
    return true;
}
// `fxr` as effect `id` without those; nothing when it is not a file this understands, or has none
// of one kind it should lose.
inline std::optional<Bytes> Quieted(View fxr, s32 id, const Without& without) {
    u32 version{}, table{}, pointers{}, nodes{};
    if (fxr.size() < 0x60 || fxr.size() > MostFxr || std::memcmp(fxr.data(), "FXR\0", 4) != 0 ||
        !ReadAt(fxr, 4, version) || version != FxrVersion || !ReadAt(fxr, 0x10, table) ||
        !ReadAt(fxr, 0x14, pointers) || !ReadAt(fxr, 0x18, nodes)) {
        return std::nullopt;
    }
    const u64 list = u64{table} + u64{pointers} * 8;
    if (list + u64{nodes} * 8 > fxr.size()) {
        return std::nullopt;
    }
    Bytes out(fxr.begin(), fxr.end());
    int lights = 0, sounds = 0, puffs = 0, sparks = 0;
    for (u32 i = 0; i < nodes; ++i) {
        u64 at{};
        s32 kind{}, action{};
        ReadAt(fxr, static_cast<std::size_t>(list) + 8 * std::size_t{i}, at);
        if (at > fxr.size() || !ReadAt(fxr, static_cast<std::size_t>(at), kind)) {
            return std::nullopt;
        }
        const auto node = static_cast<std::size_t>(at);
        if (kind != ActionNode || !ReadAt(fxr, node + 8, action) || !without.Has(action)) {
            continue;
        }
        u64 settings{};
        if (!ReadAt(fxr, node + 16, settings) || settings > fxr.size() ||
            fxr.size() - settings < 32) {
            return std::nullopt;
        }
        if (action == PuffAction || action == SparksAction) {
            std::vector<u64> done;
            if (!ScaleNumbers(out, settings, action == PuffAction ? 10 : 4,
                              action == PuffAction ? 11 : 4, 0.0f, done)) {
                return std::nullopt;
            }
            ++(action == PuffAction ? puffs : sparks);
            continue;
        }
        // (The settings' pointer stays: the game moves every pointer the table lists.)
        PutAt<s32>(out, node + 8, 0);
        for (const u32 count : {8, 12, 16}) {
            PutAt<s32>(out, static_cast<std::size_t>(settings) + count, 0);
        }
        lights += action == LightAction ? 1 : 0;
        sounds += action == SoundAction ? 1 : 0;
    }
    if ((without.lights && lights == 0) || (without.sounds && sounds == 0) ||
        (without.puffs && puffs == 0) || (without.sparks && sparks == 0)) {
        return std::nullopt;
    }
    PutAt<s32>(out, FxrIdAt, id);
    return out;
}

// The puffs keep `by` times as much of their flight's speed. False: not a file this understands.
inline bool KeepMore(Bytes& fxr, float by) {
    u32 table{}, pointers{}, nodes{};
    if (fxr.size() < 0x60 || fxr.size() > MostFxr || !ReadAt(fxr, 0x10, table) ||
        !ReadAt(fxr, 0x14, pointers) || !ReadAt(fxr, 0x18, nodes)) {
        return false;
    }
    const u64 list = u64{table} + u64{pointers} * 8;
    if (list + u64{nodes} * 8 > fxr.size()) {
        return false;
    }
    std::vector<u64> done;
    int drifts = 0;
    for (u32 i = 0; i < nodes; ++i) {
        u64 at{}, settings{};
        s32 kind{}, action{};
        ReadAt(fxr, static_cast<std::size_t>(list) + 8 * std::size_t{i}, at);
        const auto node = static_cast<std::size_t>(std::min<u64>(at, fxr.size()));
        if (!ReadAt(fxr, node, kind)) {
            return false;
        }
        if (kind != ActionNode || !ReadAt(fxr, node + 8, action) || action != DriftAction) {
            continue;
        }
        if (!ReadAt(fxr, node + 16, settings) || !ScaleNumbers(fxr, settings, 6, 6, by, done)) {
            return false;
        }
        ++drifts;
    }
    return drifts > 0;
}

// The shell as effect `id`, playing `to` where it played `from`; nothing when it is not a file this
// understands or does not play it exactly once.
inline std::optional<Bytes> Reshelled(View fxr, s32 id, s32 from, s32 to) {
    u32 version{};
    if (fxr.size() < 0x60 || fxr.size() > MostFxr || std::memcmp(fxr.data(), "FXR\0", 4) != 0 ||
        !ReadAt(fxr, 4, version) || version != FxrVersion) {
        return std::nullopt;
    }
    std::size_t plays = 0;
    for (std::size_t at = 0x40; at + 4 <= fxr.size(); at += 4) {
        s32 value{};
        ReadAt(fxr, at, value);
        if (value == from) {
            if (plays != 0) {
                return std::nullopt;
            }
            plays = at;
        }
    }
    if (plays == 0) {
        return std::nullopt;
    }
    Bytes out(fxr.begin(), fxr.end());
    PutAt<s32>(out, plays, to);
    PutAt<s32>(out, FxrIdAt, id);
    return out;
}

// Entries appended to an archive: each a copy of `like`'s header with its own name (the end of
// `like`'s replaced), number and data. The names that stood where the longer list of headers now
// ends move to the archive's end. False (nothing changed): not an archive this understands.
struct Added {
    std::u16string_view file;
    Bytes data;
};
inline bool AddEntries(Bytes& bnd, const KosLights::Entry& like, std::u16string_view like_file,
                       std::span<const Added> added) {
    s32 count{}, last{-1};
    s64 step{};
    if (!KosLights::Bnd4Headers(bnd, count, step) || step != 0x24 || bnd[0x30] == 0 ||
        bnd[0x32] != 0 || added.empty() || added.size() > 64 ||
        like.header + 0x24 > bnd.size()) { // (0x32: a table to find names by, none here)
        return false;
    }
    const std::size_t old_end = 0x40 + 0x24 * static_cast<std::size_t>(count);
    const std::size_t new_end = old_end + 0x24 * added.size();
    const auto name_at = [&bnd](std::size_t header) -> std::optional<Bytes> {
        u32 name{};
        if (!ReadAt(bnd, header + 32, name)) {
            return std::nullopt;
        }
        std::size_t end = name;
        u16 ch{};
        while (ReadAt(bnd, end, ch) && ch != 0) {
            end += 2;
        }
        if (ch != 0 || end + 2 > bnd.size() || end - name > 1024) {
            return std::nullopt;
        }
        return Bytes(bnd.begin() + static_cast<std::ptrdiff_t>(name),
                     bnd.begin() + static_cast<std::ptrdiff_t>(end + 2));
    };
    std::vector<std::pair<std::size_t, Bytes>> moved;
    for (s32 k = 0; k < count; ++k) {
        const std::size_t header = 0x40 + 0x24 * static_cast<std::size_t>(k);
        u32 data{}, name{};
        s32 id{};
        ReadAt(bnd, header + 24, data);
        ReadAt(bnd, header + 28, id);
        ReadAt(bnd, header + 32, name);
        last = std::max(last, id);
        if (data < new_end || name < old_end) {
            return false;
        }
        if (name < new_end) {
            auto text = name_at(header);
            if (!text) {
                return false;
            }
            moved.emplace_back(header, std::move(*text));
        }
    }
    const auto model = name_at(like.header);
    if (!model || last >= 0x7FFFFFFF - static_cast<s32>(added.size()) ||
        model->size() < 2 * like_file.size() + 2) {
        return false;
    }
    u64 total = bnd.size() + 16;
    for (const auto& [header, text] : moved) {
        total += text.size();
    }
    for (const Added& a : added) {
        if (a.file.size() != like_file.size()) {
            return false;
        }
        total += model->size() + a.data.size() + 32;
    }
    if (total > 0xFFFFFFFFull) {
        return false; // (its offsets are 32 bits)
    }
    std::array<u8, 0x24> pattern{};
    std::memcpy(pattern.data(), bnd.data() + like.header, pattern.size());
    bnd.reserve(static_cast<std::size_t>(total));
    const auto append = [&bnd](const Bytes& what, std::size_t align) {
        bnd.resize((bnd.size() + align - 1) & ~(align - 1), 0);
        const auto at = static_cast<u32>(bnd.size());
        bnd.insert(bnd.end(), what.begin(), what.end());
        return at;
    };
    for (const auto& [header, text] : moved) {
        PutAt<u32>(bnd, header + 32, append(text, 2));
    }
    for (std::size_t i = 0; i < added.size(); ++i) {
        Bytes name = *model;
        for (std::size_t c = 0; c < added[i].file.size(); ++c) {
            PutAt<u16>(name, name.size() - 2 - 2 * (added[i].file.size() - c), added[i].file[c]);
        }
        const std::size_t header = old_end + 0x24 * i;
        std::memcpy(bnd.data() + header, pattern.data(), pattern.size());
        PutAt<u32>(bnd, header + 32, append(name, 2));
        PutAt<s64>(bnd, header + 8, static_cast<s64>(added[i].data.size()));
        PutAt<s64>(bnd, header + 16, static_cast<s64>(added[i].data.size()));
        PutAt<s32>(bnd, header + 28, last + 1 + static_cast<s32>(i));
        PutAt<u32>(bnd, header + 24, append(added[i].data, 16));
    }
    PutAt<s32>(bnd, 0x0C, count + static_cast<s32>(added.size()));
    return true;
}

// What of it is ours: the spray's flames, always; with `our_light` its nozzle effects without their
// light; with `enemy_light` the enemies' flame and its shell without the light in each
// (enemy_flames.h: one light a sprayer, ours; their sound stays).
struct Serve {
    bool our_light{false};
    bool enemy_light{false};
};
// The copies' room at the archive's end (some 0.2 MB of effects).
inline constexpr std::size_t Room = 0x80000;

// The effect archive with those effects: what of `serve` it could do (the enemies' part alone may
// be missing). Nothing (and nothing changed) without the enemies' effects or the nozzles, or with
// one this does not understand.
inline std::optional<Serve> ServeFlames(Bytes& bnd, Serve serve) {
    const auto flame = KosLights::FindBnd4Named(bnd, EnemyFlame);
    if (!flame) {
        return std::nullopt;
    }
    const auto data = [&bnd](const std::optional<KosLights::Entry>& e) {
        return KosLights::EntryData(bnd, *e);
    };
    std::vector<Added> added;
    const auto add = [&](std::u16string_view file, std::optional<Bytes> made) {
        if (!made || KosLights::FindBnd4Named(bnd, file)) {
            return false;
        }
        added.push_back({file, std::move(*made)});
        return true;
    };
    auto far_reaching = Quieted(data(flame), OurFlame.id, {.lights = true, .sounds = true});
    if (!far_reaching || !KeepMore(*far_reaching, KeepsMore) ||
        !add(OurFlame.file, std::move(far_reaching))) {
        return std::nullopt;
    }
    std::vector<std::pair<KosLights::Entry, Bytes>> nozzles;
    for (const auto& own : OwnNozzles) {
        const auto entry = KosLights::FindBnd4Named(bnd, own.file);
        auto copy = entry ? Quieted(data(entry), own.id, {.lights = serve.our_light, .puffs = true, .sparks = own.sparks})
                          : std::nullopt;
        if (!copy) {
            return std::nullopt;
        }
        nozzles.emplace_back(*entry, std::move(*copy)); // (as long as it was)
    }
    if (serve.enemy_light) {
        const auto& [fire, round] = EnemyEffects;
        const auto shell = KosLights::FindBnd4Named(bnd, round.file);
        const std::size_t before = added.size();
        serve.enemy_light =
            shell && add(fire.quiet_file, Quieted(data(flame), fire.quiet, {.lights = true})) &&
            add(round.quiet_file, Reshelled(data(shell), round.quiet, fire.id, fire.quiet));
        if (!serve.enemy_light) {
            added.resize(before);
        }
    }
    if (!AddEntries(bnd, *flame, EnemyFlame, added)) {
        return std::nullopt;
    }
    for (const auto& [entry, copy] : nozzles) {
        std::memcpy(bnd.data() + entry.offset, copy.data(), copy.size());
    }
    return serve;
}

// ---- The bullets --------------------------------------------------------------------------------

// A Bullet.param row (160 bytes): the fields read or written here.
inline constexpr std::size_t BulletRow = 160;
enum BulletField : u32 {
    Attack = 0,
    FlyEffect = 4,
    HitEffect = 8,
    FlickEffect = 12,
    Life = 16,
    Distance = 20,
    Interval = 24,
    GravityIn = 28,
    GravityOut = 32,
    HomingEnd = 36,
    Speed = 40,
    AccelIn = 44,
    AccelOut = 48,
    SpeedMax = 52,
    SpeedMin = 56,
    AccelAfter = 60,
    Radius = 68,
    RadiusMax = 72,
    RadiusTime = 76,
    Child = 104,
    Count = 128,
    Homing = 130,
    FanStart = 132,
    FanStep = 134,
    Penetrates = 146,
    MapFlags = 155, // bit 0: through the map
};

struct Spray {
    s32 source;                  // the standing bullet the spray is made of
    std::array<s32, 2> damaging; // its children, one after the other
    s32 look;                    // our bullets' first row (Look)
    float reach_m;               // how far the damaging ones get (their speed x their lives)
};
inline constexpr std::array<Spray, 2> Sprays{
    {{910, {911, 912}, 1810900, 4.6f}, {915, {916, 917}, 1810910, 6.4f}}};
constexpr const Spray* SprayFrom(s32 bullet) {
    for (const Spray& s : Sprays) {
        if (s.source == bullet) {
            return &s;
        }
    }
    return nullptr;
}
// Our two rows of a spray: the pilot at the nozzle (unseen, it sends the flames) and the flame.
enum class Look : s32 { Pilot, Flame, Count };
struct LookBullet {
    const Spray* spray{};
    Look look{};
};
constexpr LookBullet LookOf(s32 bullet) {
    for (const Spray& s : Sprays) {
        if (bullet >= s.look && bullet < s.look + static_cast<s32>(Look::Count)) {
            return {&s, static_cast<Look>(bullet - s.look)};
        }
    }
    return {};
}
constexpr s32 RowOf(const Spray& s, Look look) { return s.look + static_cast<s32>(look); }

// How a flame flies (m from the mouth): fast out of it and slowing, as a jet does (the user, of eight
// films, 2026-12-30; the enemies': 8 m/s all the way); straight on for `straight_m`, then it sinks
// as well (m/s^2, both as theirs); as far as `reach_m`, half a metre farther than theirs: "make it
// reach 0.5m further ... so it looks a little longer and nice".
// They set out BackM behind the mouth, in the barrel: a flame takes a moment to catch, and from the
// mouth itself the fire began a little way in front of the gun (the user, 2026-12-31, of the films
// with 20 cm: "Make it 5cm back. 20cm is overkill"). From the mouth on they fly as before.
inline constexpr float BackM = 0.05f;
struct Flight {
    float from_ms{12.0f}, to_ms{6.5f}, straight_m{1.4f + BackM}, reach_m{5.3f + BackM}, sink{10.0f};
};
// The damage stays the game's own: its last hit is at 6.5 to 6.8 m, middle to middle, with the frame
// rate (a bullet ends on the first frame past its life), and the user wants it to end at 6.6.
// How many leave a second (the enemies: 58. The user, 2026-12-30: "Do 45 flames per s for ours, but
// it needs to spread like the enemies").
inline constexpr float FlamesPerS = 45.0f;
// When the spray stops, what is still in the air burns out sooner: this share of its life is left
// ("can we made the fade when we stop shooting a tiny tiny bit faster?", the user, twice). Its puffs
// burn on for their own time after it: 0.74 to 0.3 is a tenth of a second (filmed), and with 0.1
// the last fire is a round blur without wisps.
inline constexpr float LastShare = 0.3f;
// A little unrest round the line (degrees).
inline constexpr float ScatterDeg = 1.5f;

// All of it live (VR_TUNE_FILE, tests): spray.rate, .from, .to, .reach, .straight, .sink,
// .scatter, .last, .back.
struct Shape {
    Flight flight{};
    float per_s{FlamesPerS}, scatter_deg{ScatterDeg}, last{LastShare}, back_m{BackM};
};
inline Shape Tuned() {
    Shape shape{};
    if (Tune::Active()) {
        const auto get = [](const char* key, float& value, float least, float most) {
            value = std::clamp(Tune::Get(key, value), least, most);
        };
        get("spray.rate", shape.per_s, 1.0f, 120.0f);
        get("spray.from", shape.flight.from_ms, 1.0f, 40.0f);
        get("spray.to", shape.flight.to_ms, 1.0f, 40.0f);
        get("spray.reach", shape.flight.reach_m, 0.5f, 20.0f);
        get("spray.straight", shape.flight.straight_m, 0.0f, 20.0f);
        get("spray.sink", shape.flight.sink, 0.0f, 50.0f);
        get("spray.scatter", shape.scatter_deg, 0.0f, 20.0f);
        get("spray.last", shape.last, 0.0f, 1.0f);
        get("spray.back", shape.back_m, 0.0f, 1.0f);
    }
    return shape;
}
constexpr float LifeS(const Flight& f) { return 2.0f * f.reach_m / (f.from_ms + f.to_ms); }
constexpr float Gather(const Flight& f) { return (f.to_ms - f.from_ms) / LifeS(f); }
// The one under Bone Marrow Ash goes this much farther, as its damage does.
inline constexpr float AshMoreM = 1.3f;
constexpr Flight FlightOf(const Spray& s, Flight usual) {
    if (&s != &Sprays[0]) {
        usual.reach_m += AshMoreM;
    }
    return usual;
}
// How long a flame takes to get `metres` far, at most its life.
inline float TimeTo(const Flight& f, float metres) {
    const float gather = Gather(f);
    const float root = std::sqrt(std::max(f.from_ms * f.from_ms + 2.0f * gather * metres, 0.0f));
    return std::min(2.0f * metres / (f.from_ms + root), LifeS(f));
}
// Where a flame launched along `way` (unit) is after `t`, from its start.
inline std::array<float, 3> PlaceAt(const Flight& f, const std::array<float, 3>& way, float t) {
    const float far_m = f.from_ms * t + 0.5f * Gather(f) * t * t;
    const float falling = std::max(t - TimeTo(f, f.straight_m), 0.0f);
    return {way[0] * far_m, way[1] * far_m - 0.5f * f.sink * falling * falling, way[2] * far_m};
}

// Our bullets' rows, from the enemies' (262030): no attack, no hit of their own,
// no homing, through the map (their life ends at the wall instead: bloodborne_quickitems.cpp, no
// wall sound).
inline constexpr s32 LookSource = 262030;
inline constexpr float PilotLifeS = 0.3f; // renewed while the spray goes on
inline void MakeLook(std::span<u8> row, Look look, const Flight& flight) {
    const auto put = [row](u32 at, auto value) { std::memcpy(row.data() + at, &value, sizeof(value)); };
    const bool pilot = look == Look::Pilot;
    put(Attack, s32{-1});
    put(FlyEffect, pilot ? s32{-1} : OurFlame.id);
    put(HitEffect, s32{-1});
    put(FlickEffect, s32{-1});
    put(Life, pilot ? PilotLifeS : LifeS(flight));
    put(Distance, pilot ? 100.0f : flight.straight_m);
    put(Interval, 0.0f);
    put(GravityIn, 0.0f);
    put(GravityOut, pilot ? 0.0f : -flight.sink);
    put(HomingEnd, 0.0f);
    put(Speed, pilot ? 0.0f : flight.from_ms);
    put(AccelIn, pilot ? 0.0f : Gather(flight));
    put(AccelOut, pilot ? 0.0f : Gather(flight));
    put(AccelAfter, 0.0f);
    put(SpeedMax, pilot ? 0.0f : std::max(flight.from_ms, flight.to_ms));
    put(SpeedMin, pilot ? 0.0f : std::min(flight.from_ms, flight.to_ms));
    put(Child, s32{-1});
    put(Count, s16{1});
    put(Homing, s16{0});
    put(FanStart, s16{0});
    put(FanStep, s16{0});
    row[Penetrates] = 1;
    row[MapFlags] = static_cast<u8>(row[MapFlags] | 1u);
}

// Our rows into the parameter archive. False (nothing changed) when a row is missing or not
// the size known, or an id is taken.
inline bool AddLookRows(Bytes& bnd) {
    const auto entry = KosLights::FindBnd4Named(bnd, u"Bullet.param");
    if (!entry) {
        return false;
    }
    const auto original = KosLights::EntryData(bnd, *entry);
    std::string why;
    const auto rows = KosLights::ParamRows(original, why);
    if (!rows) {
        return false;
    }
    // Both sprays share the nozzle archive. Validate the original table once, before
    // appending anything. AppendRow also rejects collisions with our new IDs.
    const auto checked = [&](s32 id) {
        return KosLights::CheckedRow(original, *rows, id, BulletRow);
    };
    const auto source = checked(LookSource);
    if (source.empty()) {
        return false;
    }
    for (const Spray& s : Sprays) {
        if (checked(s.source).empty() || checked(s.damaging[0]).empty() ||
            checked(s.damaging[1]).empty()) {
            return false;
        }
    }
    Bytes param(original.begin(), original.end());
    for (const Spray& s : Sprays) {
        for (const Look look : {Look::Pilot, Look::Flame}) {
            std::array<u8, BulletRow> row;
            std::copy(source.begin(), source.end(), row.begin());
            MakeLook(row, look, FlightOf(s, {}));
            auto added = KosLights::AppendRow(param, RowOf(s, look), row, why);
            if (!added) {
                return false;
            }
            param = std::move(*added);
        }
    }
    auto rebuilt = KosLights::ReplaceBnd4(bnd, *entry, param);
    if (!rebuilt) {
        return false;
    }
    bnd = std::move(*rebuilt);
    return true;
}

// A reload can replace the live table. Resolve both children before writing either.
// Only the first change to a table needs to verify the two replacement bullets.
template <typename Lookup>
bool HideDamagingFlames(const Spray& spray, Lookup lookup) {
    u8* const first = lookup(spray.damaging[0]);
    u8* const second = lookup(spray.damaging[1]);
    if (!first || !second || first == second) {
        return false;
    }
    const auto effect = [](const u8* row) {
        s32 id;
        std::memcpy(&id, row + FlyEffect, sizeof(id));
        return id;
    };
    constexpr s32 none = -1;
    const bool hide_first = effect(first) != none;
    const bool hide_second = effect(second) != none;
    if (!hide_first && !hide_second) {
        return true;
    }
    const auto* pilot = lookup(RowOf(spray, Look::Pilot));
    const auto* flame = lookup(RowOf(spray, Look::Flame));
    if (!pilot || !flame || pilot == first || pilot == second || flame == first ||
        flame == second || effect(pilot) != none || effect(flame) != OurFlame.id) {
        return false;
    }
    if (hide_first) {
        std::memcpy(first + FlyEffect, &none, sizeof(none));
    }
    if (hide_second) {
        std::memcpy(second + FlyEffect, &none, sizeof(none));
    }
    return true;
}

// The nozzle: the gun's dummy 206 (its forward is the bore's, 2 mm off its axis) sits in the
// barrel, this far behind its mouth (measured on the gun's own mesh, nozzle turned forward).
inline constexpr float MouthM = 0.15f;
// The gun's body beside it (dummy 120): turned forward to spray, the barrel points as it does.
inline constexpr s32 BodyDummy = 20120;
inline constexpr float ForwardCos = 0.99f; // (8 degrees)
// Another hunter's, whose gun is not looked up: ahead of his palm, where his bullets start, and
// above it (measured on ours).
inline constexpr float PalmToMouthM = 0.45f, PalmToMouthUpM = 0.19f;
inline constexpr s32 NozzleDummy = 20206; // the left weapon's muzzle dummy (gun_aim.h Sprayer's)

// ---- The clock ----------------------------------------------------------------------------------

// When the flames leave: evenly, `per_s` a second, whatever the updates do.
struct Clock {
    s64 next_ns{0}; // the next flame's

    // One that is due at `now`: how long ago it should have left (s). Nothing: none.
    std::optional<float> Take(s64 now, float per_s) {
        if (now - next_ns > MostBehindNs) {
            next_ns = now; // (a stall: no burst after it)
        }
        if (now < next_ns) {
            return std::nullopt;
        }
        const float ago_s = static_cast<float>(now - next_ns) * 1e-9f;
        next_ns += static_cast<s64>(1e9f / std::max(per_s, 1.0f));
        return ago_s;
    }
    static constexpr s64 MostBehindNs = 60'000'000;
};

// A flame's own way (unit), a little off the line. `n`: the flame's number (an even, patternless
// fill: the R2 sequence).
inline std::array<float, 3> Scattered(const std::array<float, 3>& way, u32 n, float degrees) {
    const auto part = [n](double step) {
        const double x = 0.5 + step * static_cast<double>(n % 4096);
        return static_cast<float>(2.0 * (x - std::floor(x)) - 1.0);
    };
    const float most = std::tan(degrees * 0.0174532925f);
    const float aside = most * part(0.7548776662466927), up = most * part(0.5698402909980532);
    const float level = std::hypot(way[0], way[2]);
    if (!(level > 1e-3f)) {
        return way; // (straight up or down)
    }
    const std::array<float, 3> right{way[2] / level, 0.0f, -way[0] / level};
    const std::array<float, 3> top{-way[0] * way[1] / level, level, -way[2] * way[1] / level};
    std::array<float, 3> out{};
    float length = 0.0f;
    for (std::size_t c = 0; c < 3; ++c) {
        out[c] = way[c] + right[c] * aside + top[c] * up;
        length += out[c] * out[c];
    }
    length = std::sqrt(length);
    return {out[0] / length, out[1] / length, out[2] / length};
}

// Counts a shooter's standing bullets into bursts: the five leave in one update, the next burst
// follows a tenth of a second on. The third flies down the middle.
struct Bursts {
    u32 owner{0};
    s64 last_ns{0};
    u32 index{0};
    static constexpr s64 GapNs = 50'000'000;
    static constexpr u32 Middle = 2;

    void Note(s64 now) {
        index = last_ns == 0 || now - last_ns > GapNs ? 0 : index + 1;
        last_ns = now;
    }
};

// The two boot workers run in parallel. Only the effects worker needs the final
// result of packing the parameters before it can replace the original nozzle.
class RowPack {
public:
    void Begin() {
        state.store(State::Packing, std::memory_order_relaxed);
    }
    bool Planned() const {
        return state.load(std::memory_order_relaxed) != State::Missing;
    }
    void Finish(bool ok) {
        state.store(ok ? State::Packed : State::Missing, std::memory_order_release);
        state.notify_all();
    }
    bool Packed() const {
        state.wait(State::Packing, std::memory_order_acquire);
        return state.load(std::memory_order_acquire) == State::Packed;
    }

private:
    enum class State { Missing, Packing, Packed };
    std::atomic<State> state{State::Missing};
};

inline RowPack row_pack;
inline std::atomic<bool> effects_ready{false};
inline bool Ready() {
    return effects_ready.load(std::memory_order_relaxed);
}

} // namespace VR::FlameSpray
