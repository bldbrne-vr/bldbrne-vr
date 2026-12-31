// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>

#include "core/libraries/np/np_matching2/room_authority.h"
#include "core/vr/seqlock.h"

namespace VR::Moonlight {

using Time = std::int64_t;
inline constexpr int Family = 260;
inline constexpr int Variation = 2600;
inline constexpr Time FreshNs = 150'000'000;
inline constexpr float Radius = 4.0f;
inline constexpr float Core = 1.5f;
inline constexpr std::array<float, 3> Colour{0.14f, 1.0f, 0.78f};

inline bool Fresh(Time now, Time stamp) {
    return stamp > 0 && now >= stamp && now - stamp < FreshNs;
}

inline float Ease(float t) {
    t = std::clamp(t, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

// Render and audio tick timestamps may precede a concurrent publication by
// part of a frame. Avoid a one-frame flicker without relaxing input gaps.
inline bool Recent(Time now, Time stamp) {
    return Fresh(now, stamp) || (now > 0 && stamp > now && stamp - now < 2'000'000);
}

// The fitted model can arrive after the player has already started charging.
// Bring in its sheen progressively instead of popping it onto a fully lit sword.
inline float Sheen(Time now, Time ready) {
    if (ready <= 0 || now <= ready) return 0.f;
    return Ease(float(now - ready) / 180'000'000.f);
}

struct Charge {
    Time ns{};
    float level{};
    bool held{};
    bool full{};
    float flare{}; // the light over its level: the rise's own swell
    Time since{};  // the pull that lit it
};

// Presenter only. Reversing the envelope on a fresh pull keeps the light
// continuous. `allowed` is only the sword still being transformed: once lit, a hit, a dodge,
// a lost controller or a stutter never puts it out while the trigger is held. A menu or
// another weapon ends it, and an ended hold never grants a new press on its own.
struct Trigger {
    Time last{};
    static constexpr Time FullNs = 350'000'000;
    // Five units per ns charging, seven draining: exact at 350/250 ms,
    // independent of frame duration and integer division.
    static constexpr Time FullUnits = FullNs * 5;
    // The light comes up a touch past its level and settles on it (the user: "like a cubic bezier
    // curve that scales from 0->1.1->1.0"). A tenth as the eye sees it is a fifth of the light.
    static constexpr Time SettleNs = 340'000'000;
    static constexpr float Swell = .22f;
    Time units{};
    Time settled{}; // since it was full, at most SettleNs
    Time since{};
    bool spent{}; // burst: it goes out slower than a let go one, and only a new pull lights it
    float progress{};
    bool held{};

    bool Step(Time now, bool allowed, bool down, bool press) {
        if (!allowed) {
            *this = {};
            return false;
        }
        const bool was_held = held;
        const bool start = down && press && !held;
        held = down && (held || start);
        if (start) {
            since = now;
            spent = false;
        }
        // Integrate the previous input up to this edge, never the gap before a pull.
        const Time dt = last && now > last ? std::min(now - last, FreshNs) : 0;
        last = now;
        // (From full on, let go or not: a release never jumps back up. Dark again: a new rise.)
        if (settled || units == FullUnits)
            settled = std::min(settled + dt, SettleNs);
        else if (was_held && units + dt * 5 > FullUnits)
            settled = std::min(dt - (FullUnits - units) / 5, SettleNs);
        units = std::clamp<Time>(units + dt * (was_held ? 5 : spent ? -4 : -7), 0, FullUnits);
        if (!units) settled = 0;
        progress = float(units) / float(FullUnits);
        return start;
    }

    void Burst() {
        held = false;
        spent = true;
    }

    // 0..1: up with the second half of the rise, gone SettleNs after it.
    float Crest() const {
        return Ease(2.f * progress - 1.f) * (1.f - Ease(float(settled) / float(SettleNs)));
    }

    Charge Sample() const {
        return {last, Ease(progress), held, units == FullUnits, Swell * Crest(), since};
    }
};

// Shared with older co-op clients, independent of how strongly the runes are drawn.
inline constexpr float StackUnit = .08f;

struct Light {
    Time ns{};
    std::array<float, 3> world{};
    float level{}; // unswelled, for the hum and the travelling highlight
    float strength{}; // original envelope drives the light radius and hum
    float hum_dip{}; // 0..1 during a lost stack's fade
    float intensity{strength}; // light cast onto nearby surfaces and fog
    float rune_gain{.7f}; // coefficient of the travelling highlight in vr_inframe.frag

    // The first three stacks each add .10 to rune_gain. Give only the steel
    // another 3% per stack, capped at +10% throughout the fourth pulse.
    // Both terms follow the trigger fade and exclude swing and impact flashes.
    float BladeIntensity() const {
        return intensity + std::min(.30f * (rune_gain - .7f), .10f * level);
    }

    // The existing 0..0.32 signal includes partial fades and the fourth hit's pulse.
    // Remap once per pose, before either eye draws. Never interpret a swing or kill flash
    // as a charge, or extend the radius of the light/shadow pass.
    void ApplyStackLight(float glow) {
        if (!(glow > 0.f)) return;
        const float stacks = std::min(glow * (1.f / StackUnit), 4.f);
        // +15%, +30%, +45%, then pulse up to +85% on nearby surfaces and fog.
        const float fourth = std::max(stacks - 3.f, 0.f);
        const float target = .15f * stacks + .25f * fourth;
        intensity = strength + level * (target - glow);
        rune_gain = .7f + level * (.10f * stacks + .20f * fourth);
    }
};

// Single writers: OpenXR for the trigger, game pose for the blade. No guest
// pointers cross threads. A stale input or missed pose cannot leave a lamp on.
inline SeqLock<Charge> trigger;
inline SeqLock<Light> blade;
inline std::atomic<bool> lit{false};
inline std::atomic<Time> last_kill{0};

// The trigger gates light and damage. Stacks belong to the equipped blade,
// so releasing it neither clears nor pauses the countdown.
inline std::atomic<Time> equipped_since{0}; // game pose writes on entering the transformed form
inline std::atomic<Time> last_damage{0};

// Use the final, unblocked damage before the game truncates it to integer HP.
// This also applies with L2 up. Only the outgoing swing writes the hit history.
inline void HunterHit(Time now, float damage) {
    if (damage >= 1.f && std::isfinite(damage)) last_damage.store(now, std::memory_order_relaxed);
}

inline constexpr int BurstHits = 5;
inline constexpr int ReadyHits = BurstHits - 1;
inline constexpr Time KeepNs = 9'000'000'000;
inline constexpr Time BossKeepNs = 7'700'000'000;
inline constexpr Time GlowFadeNs = 600'000'000;
inline constexpr Time RestNs = 2'000'000'000;

inline Time LastRoomExit() {
    return Libraries::Np::NpMatching2::last_local_exit_ns.load(std::memory_order_relaxed);
}

struct Hits {
    Time ns{}; // newest hit
    int count{}; // live stacks at that hit, zero on a burst
    Time burst{};
    std::array<float, 3> at{}; // where the burst's hit landed
    std::uint32_t map{}; // full map id at impact, including the Chalice block
    bool boss_bar{}; // the last counted hit sets the interval for the entire chain

    // The damage step remains the only writer. A confirmed local exit cuts
    // off both stacks and queued effects without racing a concurrent strike.
    bool InSession() const {
        return ns > LastRoomExit();
    }

    // Damage breaks the chain, but cannot undo a burst that already landed.
    bool Current(Time start) const {
        return ns && ns >= start && InSession() &&
               (!count || ns > last_damage.load(std::memory_order_relaxed));
    }

    struct Decay {
        int count{};
        Time left{}; // time until just the top stack falls off
    };

    // Derive decay from the last hit. No ticking writer or accumulated frame error.
    // The exact deadline still counts, even when resuming after a long pause.
    Decay Remaining(Time now) const {
        if (count <= 0 || count > ReadyHits) return {};
        const Time step = boss_bar ? BossKeepNs : KeepNs;
        Time age = now - ns;
        if (age > step * count) return {};
        int n = count;
        while (age > step) { // at most three steps
            age -= step;
            --n;
        }
        return {n, step - age};
    }

    int Live(Time now) const { return Remaining(now).count; }
};
inline constexpr float BurstDamage = 1.4f; // the burst's own hit
inline constexpr float BurstReachM = 2.2f; // who is thrown back round it: BurstPushM, a person's share
inline constexpr float BurstPushM = .9f;
// The burst's own effects on the sword (our sword's, bloodborne_melee.cpp MoonBurstTick, and another
// player's): asked every update from its start to `to_ms`.
struct BurstPart {
    int slot, ffx, dummy, to_ms;
};
inline constexpr std::array<BurstPart, 4> BurstParts{{{40, 7117, 12120, 90},
                                                      {41, 7118, 12120, 900},
                                                      {42, 7118, 12110, 900},
                                                      {43, 7118, 12100, 900}}};
inline constexpr int BurstPartsMs = 900;
inline constexpr int BurstSound = 12390;
inline SeqLock<Hits> hits; // the damage step alone writes it
inline std::atomic<Time> burst_ask{0}; // for the game's tick: its light, its sound, its push

// The pose tick may resume after a load. Only the exact fifth hit that queued the
// request can start a burst, in the same world and while the hit is still fresh.
inline bool CurrentBurst(const Hits& h, Time request, Time now, Time arrival, std::uint32_t map) {
    return Fresh(now, request) && request >= arrival && request == h.burst && h.ns == request &&
           h.InSession() && map != 0 && h.map == map && std::isfinite(h.at[0]) && std::isfinite(h.at[1]) &&
           std::isfinite(h.at[2]);
}

inline bool Resting(const Hits& h, Time now) {
    return h.burst && now < h.burst + RestNs;
}

class Counter {
    Hits h{};
    std::uint32_t swing{};
    Time equipped{};

public:
    // The count with this hit; 0: not counted (the same swing's next enemy, or resting).
    int Hit(Time now, std::uint32_t serial, Time start, const std::array<float, 3>& at,
            std::uint32_t map, bool boss_bar = false) {
        // (Not the map: its number changes at an area's border on foot, with the sword still aglow.
        // After a load the hunter is a new one, and `start` with him.)
        const bool same = h.ns && start == equipped;
        if (Resting(h, now) || (same && serial == swing)) return 0;
        const int live = same && h.Current(start) ? h.Live(now) : 0;
        swing = serial;
        equipped = start;
        h.map = map;
        if (live < ReadyHits) {
            // Only a new damaging swing refreshes the shared countdown.
            h.boss_bar = boss_bar;
            h.ns = now;
            h.count = live + 1;
            hits.Store(h);
            return h.count;
        }
        h.ns = now;
        h.count = 0;
        h.burst = now;
        h.at = at;
        hits.Store(h);
        burst_ask.store(now, std::memory_order_release);
        return BurstHits;
    }
};

inline float Pulse(Time age, float rise, float life) {
    const float t = float(age) * 1e-9f;
    return age < 0 ? 0.f : Ease(t / rise) * Ease((life - t) / (life - rise));
}

struct HitEffects {
    float glow{}; // persistent stacks only, also used by the co-op wire format
    float hum_dip{};
    float flash{};
    int live{}; // includes a fading stack until its deadline

    float TotalGlow() const { return glow + flash; }
};

// Warn during the last 600 ms. Only the top stack fades.
inline HitEffects StackEffects(const Hits& h, Time now) {
    HitEffects effect{};
    const auto [live, left] = h.Remaining(now);
    if (!live) return effect;
    effect.live = live;
    if (left < GlowFadeNs) {
        const float weight = Ease(float(left) / float(GlowFadeNs));
        effect.glow = StackUnit * (live - 1 + weight);
        effect.hum_dip = 4.f * weight * (1.f - weight);
        return effect;
    }
    effect.glow = StackUnit * live;
    // Settle the ready pulse before the first warning so the two never compete.
    constexpr Time start = 600'000'000;
    constexpr Time cycle = 1'500'000'000;
    const Time age = now - h.ns;
    if (live == ReadyHits && age > start) {
        const float t = float((age - start) % cycle) / float(cycle);
        const float dip = 4.f * t * (1.f - t);
        const Time until_fade = left - GlowFadeNs;
        // Trough at .25, above three full stacks (.24) even on the co-op wire.
        effect.glow -= .07f * dip * dip * Ease(float(until_fade) / float(GlowFadeNs));
    }
    return effect;
}

inline float ImpactGlow(const Hits& h, Time now) {
    float flash = 0.f;
    if (h.count && now - h.ns < 600'000'000)
        flash = (.30f + .12f * h.count) * Pulse(now - h.ns, .045f, .6f);
    if (h.burst && now - h.burst < 500'000'000)
        flash += 1.1f * Pulse(now - h.burst, .03f, .5f);
    return flash;
}

inline HitEffects Feedback(const Hits& h, Time since, Time now) {
    if (!h.Current(since)) return {};
    auto effect = StackEffects(h, now);
    effect.flash = ImpactGlow(h, now);
    return effect;
}

// How soft the upscaler's seam should be now, 0..1 (vr_dlss_focus_pass.cpp): DLSS follows a sudden
// light some frames late and the rim round its rectangle at once, so a burst drew that rectangle.
inline float Seam(const Hits& h, Time now) {
    return std::max(Pulse(now - h.burst, .05f, 1.6f), .6f * Pulse(now - h.ns, .05f, .8f));
}
inline float Seam(Time now) {
    Hits h{};
    return hits.Load(h, 3) && h.InSession() ? Seam(h, now) : 0.f;
}

inline bool Latest(Time now, Light& out) {
    return lit.load(std::memory_order_acquire) && blade.Load(out, 3) && Recent(now, out.ns) &&
           out.strength > 0.f;
}

inline bool ReadCharge(Time now, Charge& c) {
    return trigger.Load(c, 3) && c.level > 0.f && Recent(now, c.ns);
}

// Check the current pull even when earlier hits are still stored.
inline bool ReadAwakened(Time now, Charge& c) {
    Light light{};
    return ReadCharge(now, c) && c.held && c.full && Latest(now, light);
}

inline bool Awakened(Time now) {
    Charge c{};
    return ReadAwakened(now, c);
}

inline void Extinguish() {
    if (lit.load(std::memory_order_relaxed)) lit.store(false, std::memory_order_release);
}

// Relative tip speed ignores walking. A short afterglow follows a lethal
// blade contact, never a projectile. Cap overlapping pulses near the face.
inline float Strength(float level, float speed, Time now, Time kill, float flare = 0.f) {
    const float slash = std::isfinite(speed) ? Ease((speed - 2.f) / 6.f) : 0.f;
    float pulse = 0.f;
    if (kill > 0 && now >= kill && now - kill < 450'000'000) {
        const float age = float(now - kill) * 1e-9f;
        pulse = Ease(age / .06f) * Ease((.45f - age) / .39f);
    }
    return level * (1.f + .22f * slash + .40f * pulse + flare);
}

inline void Publish(Time now, const Charge& c, const std::array<float, 3>& world, float speed) {
    if (!std::isfinite(world[0]) || !std::isfinite(world[1]) || !std::isfinite(world[2])) {
        Extinguish();
        return;
    }
    Hits h{};
    const auto effect = hits.Load(h, 3) ? Feedback(h, equipped_since.load(std::memory_order_relaxed), now)
                                       : HitEffects{};
    const float strength = Strength(c.level, speed, now, last_kill.load(std::memory_order_relaxed),
                                    c.flare + effect.TotalGlow());
    // Either source going stale must extinguish the light, even if the
    // other thread continues publishing.
    Light light{std::min(now, c.ns), world, c.level, strength, c.held ? effect.hum_dip : 0.f};
    light.ApplyStackLight(effect.glow);
    blade.Store(light);
    lit.store(true, std::memory_order_release);
}

} // namespace VR::Moonlight
