// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <atomic>
#include "common/types.h"
#include "core/vr/dual_blades.h"
#include "core/vr/iframe_extend.h"
#include "core/vr/lean_dodge.h"

namespace VR::DualBlades {

struct LeanHit {
    s64 swing_ns{}; // creation of the matched physical attack; survives window serial resets
    s32 variation{};
    bool left{};
};

constexpr bool IsBladeFamily(s32 family) {
    return family == 40 || family == 270;
}

constexpr bool SwingBlocksLean(bool blade_equipped, bool follow_through, bool busy,
                              float seconds_since_attack) {
    if (blade_equipped) return busy && !follow_through;
    return busy || seconds_since_attack < 0.20f;
}

constexpr u32 LeanWindowMs = 900;
// An earned full lean takes 0.701 m/s at the default setting and scales with custom speeds.
constexpr float LeanSpeedScale = 0.701f / Lean::DefaultSpeed;
constexpr float LeanDistanceScale = 0.85f;
// The transformed Blade of Mercy and Rakuyo lengthen leans. A landed hit earns a longer
// lean. Durations in ms with lean_iframes_ms set to its default of 280.
//              early  full  long
//   any other     95   280   370   (125 early for a lean back; 360 until 2026-12-21)
//   split        120   320   374   (364 until 2026-12-21)
//   earned       135   370   405
constexpr u32 SplitEarlyMs = 120;
constexpr u32 SplitLeanMs = 40;
// 44 until 2026-12-21: the ordinary long lean's 10 ms more (Lean::ExtraMs), the split's as well,
// so the split blades' long lean stays longer than another weapon's.
constexpr u32 SplitLongBonusMs = 54;
constexpr u32 EarnedEarlyMs = 135;
constexpr u32 LeanExtraMs = 90;
constexpr u32 LeanLongBonusMs = 35;
// Split, even without a hit, a little easier and kept longer when repeated (the user, 2026-12-21:
// "can we strengthen it a bit for rakuyo/blade of mercy to make them more useful?", then "make it
// somewhere in between from before and now": 0.80 m/s, 92% and 3/4 for a few minutes): the full
// lean at 0.84 m/s and 96% of the travel (0.875 m/s and 9.5 cm by default, the earned one 0.701
// and 85%), and a lean within Lean::RepeatS of the last keeps 62% (any other weapon half).
constexpr float SplitSpeedScale = 0.84f / Lean::DefaultSpeed;
constexpr float SplitDistanceScale = 0.96f;
constexpr int SplitRepeatPct = 62;
constexpr int RepeatPct(bool split) {
    return split ? SplitRepeatPct : 50;
}
// What an earned lean's request loses when its hit is not claimed (it stays a split lean).
constexpr u32 LeanOverSplitMs = LeanExtraMs - SplitLeanMs;

// A full lean's length: lean_iframes_ms, plus the split blades' or the earned lean's own.
constexpr s32 FullLeanMs(s32 base_ms, bool split, bool earned) {
    return base_ms + static_cast<s32>(earned ? LeanExtraMs : split ? SplitLeanMs : 0u);
}

// The hit may expire before the game claims it. Apply the repeat rule to the whole
// split lean before subtracting time already spent in its early stage.
constexpr u32 SplitFallbackMs(u32 request_ms, s32 base_ms, bool repeat) {
    if (request_ms <= LeanOverSplitMs) return 0;
    const u32 remaining = request_ms - LeanOverSplitMs;
    if (!repeat) return remaining;
    const int full = FullLeanMs(base_ms, true, false);
    const int elapsed = full - static_cast<int>(remaining);
    if (elapsed <= 0) return Lean::RepeatMs(full, 0, SplitRepeatPct); // direct, no early grant
    return Lean::RepeatRestMs(full, std::min<int>(base_ms, EarnedEarlyMs), elapsed, SplitRepeatPct);
}

constexpr u32 SplitFallbackBonusMs(bool repeat) {
    return repeat ? SplitLongBonusMs * SplitRepeatPct / 100 : SplitLongBonusMs;
}
// The long lean's bonus for a repeat (`repeat`) of a split lean or another weapon's.
constexpr u32 RepeatBonusMs(u32 bonus_ms, bool repeat, bool split) {
    return repeat ? bonus_ms * static_cast<u32>(RepeatPct(split)) / 100u : bonus_ms;
}

constexpr u32 EarlyGrantMs(u32 configured_ms, bool split, bool earned, bool back = false) {
    const u32 duration = earned ? EarnedEarlyMs : split ? SplitEarlyMs : Lean::EarlyMs;
    return std::min(configured_ms, back ? std::max(duration, u32{Lean::BackEarlyMs}) : duration);
}

inline void EaseSplitLean(Lean::Config& config) {
    config.speed *= SplitSpeedScale;
    config.dist_m *= SplitDistanceScale;
}

inline void EaseFullLean(Lean::Config& config) {
    config.speed *= LeanSpeedScale;
    config.dist_m *= LeanDistanceScale;
}

// What the long lean adds to a full lean of `full_ms`. Any other weapon: Lean::ExtraMs, 380 ms in
// all at the most (as before the split blades' own lengths).
constexpr u32 OrdinaryMaxMs = 380;
constexpr u32 LongBonusMs(u32 full_ms, bool split, bool earned) {
    const u32 cap = split || earned ? Iframes::LeanGrant::MaxMs : OrdinaryMaxMs;
    const u32 want = earned ? LeanLongBonusMs : split ? SplitLongBonusMs : Lean::ExtraMs;
    return std::min(want, cap - std::min(full_ms, cap));
}

constexpr float RimFadeS = 0.060f;
// The sample's top bit: this update's protection is an earned full lean's (LeanOutput::blade_hit).
// The expiry under it has 55 bits of microseconds: a thousand years.
constexpr u64 RimEarnedBit = u64{1} << 63;

// Only the game writes this sample. The presenter checks the setting and the equipped weapon.
// The headset can present between game updates. Only advertise the interval the game
// actually confirmed, even if the last update stalls just before the grant expires.
inline u64 RimSample(u64 now_us, float dt, float remaining, bool earned = false) {
    const float window = std::max(remaining + dt, 0.f);
    const u64 duration_us = static_cast<u64>(std::min(dt, window) * 1'000'000.f);
    if (!duration_us) return 0;
    const auto intensity = static_cast<u64>(255 * std::min(window / RimFadeS, 1.f));
    const u64 expiry = now_us + duration_us;
    return (((expiry << 8) | intensity) & ~RimEarnedBit) | (earned ? RimEarnedBit : 0);
}

constexpr float RimStrength(u64 sample, u64 now_us) {
    return now_us < ((sample & ~RimEarnedBit) >> 8)
               ? static_cast<float>(sample & 255) / 255.f : 0.f;
}

// The sample is an earned lean's (only meaningful while RimStrength is above zero).
constexpr bool RimEarned(u64 sample) {
    return (sample & RimEarnedBit) != 0;
}

// A single charge shared by the hands. Refresh its deadline without changing its identity:
// an offhand hit can land between the headset's lean request and the game's protected update.
// Keep the last identity after spending/clearing so a delayed request cannot take a new charge.
class LeanCharge {
public:
    void Hit(LeanHit hit, u64 now_ms) {
        if (hit.swing_ns <= 0 || !IsDualBlades(hit.variation)) return;
        auto& last = swings[hit.left];
        s64 previous = last.load(std::memory_order_relaxed);
        do {
            if (hit.swing_ns <= previous) return;
        } while (!last.compare_exchange_weak(previous, hit.swing_ns, std::memory_order_relaxed));
        u64 state = latest.load(std::memory_order_relaxed);
        for (;;) {
            const u64 time = state >> TokenBits;
            const u64 token = state & TokenMask;
            const u64 hit_time = now_ms + 1;
            if (time > hit_time) return;
            u64 id = token;
            if (!time || hit_time - time >= LeanWindowMs || Weapon(token) != hit.variation) {
                const u64 sequence = ((token >> 2) + 1) & (TokenMask >> 2);
                id = ((sequence ? sequence : 1) << 2) | (hit.variation == 2700 ? 2u : 0u);
            }
            if (latest.compare_exchange_weak(state, (hit_time << TokenBits) | id,
                                             std::memory_order_relaxed)) return;
        }
    }

    u64 Available(s32 equipped, u64 now_ms) {
        u64 state = latest.load(std::memory_order_relaxed);
        if (!(state >> TokenBits)) return 0;
        const u64 token = state & TokenMask;
        if (Weapon(token) == equipped) {
            // The damage thread can publish just after this reader sampled its clock.
            if (now_ms + 1 < (state >> TokenBits)) return 0;
            if (Fresh(state, now_ms)) return token;
        }
        latest.compare_exchange_strong(state, token, std::memory_order_relaxed);
        return 0;
    }

    bool Claim(u64 token, u64 now_ms) {
        u64 state = latest.load(std::memory_order_relaxed);
        while (token && (state & TokenMask) == token && Fresh(state, now_ms)) {
            if (latest.compare_exchange_weak(state, token, std::memory_order_relaxed)) return true;
        }
        return false;
    }
    void Clear() { latest.fetch_and(TokenMask, std::memory_order_relaxed); }
    u64 Latest() const {
        const u64 state = latest.load(std::memory_order_relaxed);
        return (state >> TokenBits) ? state & TokenMask : 0;
    }

private:
    static constexpr unsigned TokenBits = 24;
    static constexpr u64 TokenMask = (u64{1} << TokenBits) - 1;
    static s32 Weapon(u64 token) { return (token & 2) ? 2700 : 400; }
    static bool Fresh(u64 state, u64 now_ms) {
        const u64 time = state >> TokenBits;
        // A concurrent refresh can be newer than the hook's sampled clock.
        return time && (now_ms + 1 < time || now_ms + 1 - time < LeanWindowMs);
    }
    std::atomic<s64> swings[2]{};
    std::atomic<u64> latest{};
};

inline LeanCharge lean_charge;

} // namespace VR::DualBlades
