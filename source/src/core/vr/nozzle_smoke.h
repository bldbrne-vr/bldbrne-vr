// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "core/vr/live_tune.h"

// The Flamesprayer's hot nozzle smokes for a moment when the trigger is let go (the user,
// 2026-12-30: "I would have it smoke from the nozzle once the flame is stopped instead ;)"): one
// thin curling wisp (vr_inframe.frag, uv.x -9001; as light or dark as the place is).
// The mouth gives it off wherever the hand takes it; what is in the air stays there, curls and
// rises. A fixed number of puffs, no allocation. Pure; tests/test_nozzle_smoke.cpp. The game's side:
// bloodborne_quickitems.cpp FlameStop, FlameSprayTick, AddNozzleSmoke.
namespace VR::NozzleSmoke {

using Ns = std::int64_t;
using Vec = std::array<float, 3>;

// It begins StartS after the flame has left the mouth, once the barrel has folded, and goes on the
// longer he sprayed: a hint after a tap, all of it after FullS.
inline constexpr float StartS = 0.3f;
inline constexpr float TapS = 0.5f, FullS = 3.0f;
inline constexpr float LeastS = 0.2f, MostS = 1.3f;  // how long the mouth gives it off
inline constexpr float LeastShare = 0.35f;            // how thick it is after a tap
inline constexpr float PuffS = 1.6f;                  // how long a puff is seen
inline constexpr float EveryS = 0.05f;
inline constexpr float StopS = 0.25f;                 // sprayed again: gone after this
inline constexpr std::size_t MostPuffs = 36;          // (seen at once: PuffS / EveryS, 32)
inline constexpr float RiseMs = 0.3f;                 // how fast it goes up, about

// Live (VR_TUNE_FILE, tests): smoke.amount, .length, .rise (times).
struct Look {
    float amount{1.0f}, length{1.0f}, rise{1.0f};
};
inline Look Tuned() {
    Look look{};
    if (Tune::Active()) {
        look.amount = std::clamp(Tune::Get("smoke.amount", 1.0f), 0.0f, 5.0f);
        look.length = std::clamp(Tune::Get("smoke.length", 1.0f), 0.1f, 1.2f);
        look.rise = std::clamp(Tune::Get("smoke.rise", 1.0f), 0.0f, 5.0f);
    }
    return look;
}

struct Puff {
    Vec at{};
    float size{}, alpha{}; // m, 0..1
};

class Wisp {
public:
    // The flame has stopped after `sprayed_s` of it.
    void Start(Ns now, float sprayed_s) {
        const float x = std::clamp((sprayed_s - TapS) / (FullS - TapS), 0.0f, 1.0f);
        share_ = LeastShare + (1.0f - LeastShare) * x;
        from_ = now + S(StartS);
        until_ = from_ + S(LeastS + (MostS - LeastS) * x);
        next_ = from_;
        stopped_ = 0;
    }
    // He sprays again: no more of it, and what is in the air goes quickly.
    void Stop(Ns now) {
        if (until_ != 0 && stopped_ == 0) {
            stopped_ = now;
        }
    }
    // One update, the mouth now.
    void Tick(Ns now, const Vec& mouth, const Look& look = {}) {
        if (until_ == 0) {
            return;
        }
        const Ns until = from_ + static_cast<Ns>(static_cast<float>(until_ - from_) * look.length);
        if (stopped_ == 0 && now >= next_ && next_ < until) {
            // (One an update at the most: none is made up for after a stall.)
            if (made_ == 0) {
                first_ = mouth;
            }
            born_[made_ % MostPuffs] = {now, mouth};
            ++made_;
            next_ = std::max(next_ + S(EveryS), now);
        }
        if (now > std::max(until, from_) + S(PuffS) || (stopped_ != 0 && now > stopped_ + S(StopS))) {
            *this = {};
        }
    }
    bool Any() const { return until_ != 0; }
    // The air it is drawn in: one pattern for the whole wisp, which goes up with it.
    const Vec& From() const { return first_; }
    float RisenM(Ns now, const Look& look = {}) const {
        return look.rise * RiseMs * static_cast<float>(now - from_) * 1e-9f;
    }

    // The puffs seen now.
    template <typename Fn>
    void Each(Ns now, Fn&& fn, const Look& look = {}) const {
        const float going =
            stopped_ == 0 ? 1.0f
                          : std::clamp(1.0f - static_cast<float>(now - stopped_) * 1e-9f / StopS,
                                       0.0f, 1.0f);
        for (const Born& b : born_) {
            const float age = static_cast<float>(now - b.ns) * 1e-9f;
            if (b.ns == 0 || age < 0.0f || age >= PuffS) {
                continue;
            }
            // Neighbours are born in nearly the same turn: the wisp curls, more the higher it is,
            // and leans one way and then the other.
            const float at = static_cast<float>(b.ns - from_) * 1e-9f;
            const float curl = 0.04f * age * (0.3f + 0.7f * age) * (0.6f + 0.4f * std::sin(3.1f * at));
            const float lean = 0.04f * age * (0.4f + age);
            const float left = 1.0f - age / PuffS;
            fn(Puff{{b.at[0] + curl * std::sin(10.0f * at - 1.2f * age) +
                         lean * std::sin(2.6f * at + 2.1f * age),
                     b.at[1] + look.rise * 0.34f * age * (1.0f - 0.18f * age),
                     b.at[2] + curl * std::cos(8.6f * at - 1.1f * age) +
                         lean * std::cos(2.1f * at + 1.7f * age)},
                    0.014f + 0.06f * age,
                    look.amount * share_ * going * 0.62f * std::min(age / 0.08f, 1.0f) * left});
        }
    }

private:
    static constexpr Ns S(float seconds) { return static_cast<Ns>(seconds * 1e9f); }
    struct Born {
        Ns ns{0};
        Vec at{};
    };
    std::array<Born, MostPuffs> born_{};
    Vec first_{};
    std::size_t made_{0};
    Ns from_{0}, until_{0}, next_{0}, stopped_{0};
    float share_{0.0f};
};

} // namespace VR::NozzleSmoke
