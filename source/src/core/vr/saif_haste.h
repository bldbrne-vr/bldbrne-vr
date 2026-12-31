// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

#include "core/vr/anim_classes.h"

namespace VR::SaifHaste {

using Time = std::int64_t;
inline constexpr std::int32_t Variation = 2300;
inline constexpr Time HitNs = 1'600'000'000;
inline constexpr Time KillNs = 4'500'000'000;
inline constexpr Time RiseNs = 100'000'000;
inline constexpr Time FadeNs = 250'000'000;

// Game:Main records final damage. The movement hook reads the timers without
// touching attack records or taking locks.
class Haste {
public:
    void Record(Time now, Time swing, std::int32_t hp, float damage) {
        // Only whole HP dealt to a living character qualifies.
        if (swing <= 0 || swing > now || hp <= 0 || !std::isfinite(damage) || damage < 1.0f)
            return;

        // A sweep can hit multiple targets. Advance and refresh only on the first
        // damaging contact of a new stroke, never on a late hit from an older one.
        const bool hit = swing > last_swing_;
        const bool kill = damage >= static_cast<double>(hp) && swing > last_kill_swing_;
        if (!hit && !kill) return;

        const auto prior = momentum_.load(std::memory_order_relaxed);
        const Time age = Age(now, Start(prior));
        const unsigned tier = age < HitNs ? Level(prior) : 0;
        const Time last_kill = kill_.load(std::memory_order_relaxed);
        const bool boosted = Age(now, last_kill) < KillNs;
        // Score before awarding this kill so a first-hit kill cannot promote itself.
        unsigned next = tier;
        if (hit) next = tier >= 2 ? 3 : (tier || boosted ? 2 : 1);
        const float target = Peak(next, kill || boosted);
        // Refreshing an unchanged tier must not restart a rise already in progress.
        if (target > Peak(tier, boosted)) {
            const float current = Scale(now);
            if (target > current) {
                rise_from_.store(current, std::memory_order_relaxed);
                rise_start_.store(now, std::memory_order_relaxed);
            }
        }
        // A new hit or delayed kill can arrive during an old fade. Finish
        // that fade against its original floor without extending the chain.
        if (age >= HitNs && age < HitNs + FadeNs && next < Level(prior) &&
            tail_.load(std::memory_order_relaxed) != prior) {
            tail_kill_.store(last_kill, std::memory_order_relaxed);
            tail_.store(prior, std::memory_order_relaxed);
        }
        if (hit) {
            last_swing_ = swing;
            momentum_.store((static_cast<std::uint64_t>(now) << 2) | next,
                            std::memory_order_release);
        }
        // A later target in the same sweep may be the kill.
        if (kill) {
            last_kill_swing_ = swing;
            kill_.store(now, std::memory_order_release);
        }
    }

    // The player update only needs to know whether to arm the movement hook.
    bool Active(Time now) const {
        return Age(now, Start(momentum_.load(std::memory_order_relaxed))) < HitNs + FadeNs ||
               Age(now, kill_.load(std::memory_order_relaxed)) < KillNs + FadeNs;
    }

    float Scale(Time now) const {
        const auto state = momentum_.load(std::memory_order_acquire);
        const Time age = Age(now, Start(state));
        const unsigned tier = Level(state);
        if (tier == 3 && age >= RiseNs && age < HitNs) return 1.18f;
        if (tier == 2 && age >= FadeNs && age < HitNs) return 1.15f;

        const Time kill_age = Age(now, kill_.load(std::memory_order_acquire));
        if (age < RiseNs || kill_age < RiseNs) {
            const Time elapsed = Age(now, rise_start_.load(std::memory_order_relaxed));
            if (elapsed < RiseNs) {
                const float target = Peak(age < HitNs ? tier : 0, kill_age < KillNs);
                return Smooth(rise_from_.load(std::memory_order_relaxed), target,
                              elapsed, RiseNs);
            }
        }
        const float floor = Fade(1.13f, 1.0f, kill_age, KillNs);
        if (age >= HitNs + FadeNs) return floor;
        if (age < FadeNs || (age >= HitNs && kill_age < FadeNs)) {
            const auto tail = tail_.load(std::memory_order_relaxed);
            const Time elapsed = Age(now, Start(tail));
            if (elapsed < HitNs + FadeNs) {
                const Time old_kill = tail_kill_.load(std::memory_order_relaxed);
                const float old_floor = Fade(1.13f, 1.0f, Age(now, old_kill), KillNs);
                const float previous = Fade(Speed(Level(tail)), old_floor, elapsed, HitNs);
                const float active = age < HitNs ? std::max(Speed(tier), floor) : floor;
                return std::max(previous, active);
            }
        }
        return Fade(std::max(Speed(tier), floor), floor, age, HitNs);
    }

    // Only the hunter's own planar stride, before collision and external pushes.
    static bool ApplyStride(float scale, int anim, float& x, float& z) {
        if (Body::ClassifyAnim(anim) != Body::AnimClass::Locomotion ||
            !(x * x + z * z <= 1.0f)) return false;
        if (!(scale > 1.0f && scale <= 1.18f)) return false;
        x *= scale;
        z *= scale;
        return true;
    }

private:
    // Publish the tier and its start together so a reader cannot pair the old
    // tier with a refreshed timer. Two low bits hold the tier, 62 hold steady ns.
    static Time Start(std::uint64_t state) { return static_cast<Time>(state >> 2); }
    static unsigned Level(std::uint64_t state) { return static_cast<unsigned>(state & 3); }
    static float Speed(unsigned tier) {
        return tier == 3 ? 1.18f : tier == 2 ? 1.15f : 1.11f;
    }

    static float Peak(unsigned tier, bool boosted) {
        if (tier >= 2) return Speed(tier);
        if (boosted) return 1.13f;
        return tier ? 1.11f : 1.0f;
    }

    static Time Age(Time now, Time start) {
        return start > 0 && now >= start ? now - start : KillNs + FadeNs;
    }

    static float Smooth(float from, float to, Time elapsed, Time duration) {
        const float t = static_cast<float>(elapsed) / static_cast<float>(duration);
        return from + (to - from) * (t * t * (3.0f - 2.0f * t));
    }

    static float Fade(float from, float to, Time age, Time duration) {
        if (age <= duration) return from;
        if (age >= duration + FadeNs) return to;
        return Smooth(from, to, age - duration, FadeNs);
    }

    Time last_swing_{}, last_kill_swing_{}; // Game:Main only
    std::atomic<std::uint64_t> momentum_{0}, tail_{0};
    std::atomic<Time> kill_{0}, tail_kill_{0};
    std::atomic<Time> rise_start_{0};
    std::atomic<float> rise_from_{1.0f};
};

} // namespace VR::SaifHaste
