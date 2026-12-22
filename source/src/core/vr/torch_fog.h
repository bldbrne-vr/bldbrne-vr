// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

// The torch held up thins the fog near it (the user, 2026-12-20: "the torch when it's held up (and
// it brightens) I want it to clear nearby fog a bit, so using the torch makes it a bit easier to
// see"). The signal is the glow's own (torch_glow.h: the flame's place and how high it is held,
// published by the torch update while it is raised). Nothing is cut round the camera or carried
// with the torch: the flame is one more thing that moves through the fog, written into the stir
// field (fog_grid.h Stir, the world-fixed field the hunter's body and his swings already push),
// so the fog thins where the flame is and where it has just been, and closes back over a couple of
// seconds where it has gone (SettleS) or once it is lowered. Never all of it: at most a share
// (RaisedShare / HighShare) at the flame, half of that RadiusM from it, the same soft heart as the
// body's wake (1 / (1 + x^2), x = d^2 / r^2). The torch's light on the fog is the glow's, as it was.
//
// The flame's way is kept as a short trail of places (the flame now, and where it was every
// StepM, at most every StepMinS): the field takes the most any stretch between two neighbours
// (under LinkM apart) gives,
// so the thinning follows the flame's path without steps, and each place fades from when the flame
// left it. Pure (no emulator dependencies; tests/test_torch_fog.cpp). VR_FOG_TORCH=0: off (tests);
// VR_FOG_TORCH="raised,high,radius_m": other strengths and reach (tests).
namespace VR::TorchFog {

inline constexpr float RaisedShare = 0.33f; // fog thinned this much at the flame, raised to the shoulder
inline constexpr float HighShare = 0.44f;   // ... held at or over the eyes
inline constexpr float RadiusM = 1.8f;      // half of it this far from the flame
inline constexpr float RiseS = 0.5f;        // it thins over this once raised (and between the two)
inline constexpr float SettleS = 2.0f;      // where the flame has left, the fog is back after this
inline constexpr float StepM = 0.4f;        // a place of its trail this far along the flame's way
inline constexpr float StepMinS = 0.25f;    // ... at most this often (Laid holds SettleS of them)
inline constexpr float ChurnShare = 0.5f;   // the field's churn by it (the wisps curl a little)
inline constexpr float JumpM = 3.0f;        // a step further than this in one update: a warp
inline constexpr float LinkM = 2.0f;        // two places further apart are not one stretch (raised
                                            // again elsewhere: each settles on its own)
inline constexpr float FreshS = 0.25f;      // the glow's place counts this long (fog_light.h TorchFreshS)
inline constexpr std::uint32_t Laid = 8;    // trail places kept (8 x StepMinS = SettleS)
inline constexpr std::uint32_t MaxPoints = 1 + Laid;

struct Tuning {
    bool on{true};
    float raised{RaisedShare}, high{HighShare}, radius_m{RadiusM};
};

inline const Tuning& TuningNow() {
    static const Tuning t = [] {
        Tuning v{};
        if (const char* const env = std::getenv("VR_FOG_TORCH")) {
            if (env[0] == '0' && env[1] == '\0') {
                v.on = false;
            } else {
                float r = v.raised, h = v.high, m = v.radius_m;
                if (std::sscanf(env, "%f,%f,%f", &r, &h, &m) >= 1) {
                    v.raised = std::clamp(r, 0.0f, 0.9f);
                    v.high = std::clamp(h, 0.0f, 0.9f);
                    v.radius_m = std::clamp(m, 0.3f, 6.0f);
                }
            }
        }
        return v;
    }();
    return t;
}

// The share at the flame for a level (1 raised, 2 held high; torch_lift.h Lift).
inline float ShareFor(int level, const Tuning& t) {
    return level >= 2 ? t.high : level >= 1 ? t.raised : 0.0f;
}

// What is left of a place's thinning `age` seconds after the flame left it: all of it, easing
// out to none at SettleS (the way fog closes in: slowly at first, slowly at the end).
inline float Settled(float age) {
    const float u = std::clamp(age / SettleS, 0.0f, 1.0f);
    return 1.0f - u * u * (3.0f - 2.0f * u);
}

struct Point {
    float x{}, z{}, share{};
};

class Trail {
public:
    void Reset() {
        *this = {};
    }

    // An update: `dt` seconds since the last; `raised`: the torch is held up now, its flame at
    // (x, z) (the game's world), `level` high.
    void Step(float dt, bool raised, float x, float z, int level, const Tuning& t) {
        dt = std::clamp(std::isfinite(dt) ? dt : 0.0f, 0.0f, 0.25f);
        raised = raised && std::isfinite(x) && std::isfinite(z);
        for (std::uint32_t i = 0; i < count; ++i) {
            laid[i].age += dt;
        }
        while (count > 0 && laid[count - 1].age >= SettleS) {
            --count; // (the oldest last: what is gone is gone)
        }
        since_lay += dt;
        if (raised && live && std::hypot(x - head.x, z - head.z) > JumpM) {
            Reset(); // (a warp: nothing between the two places)
        }
        if (!raised) {
            if (live && head.share > 0.0f) {
                Lay(head.x, head.z, head.share); // (lowered: where it was settles from now)
            }
            live = false;
            head = {};
            return;
        }
        // Raised: its share eases to the level's (a level's change too), its place is the flame's.
        const float want = ShareFor(level, t);
        const float rate = std::max(t.high, t.raised) / RiseS * dt;
        head.share = want > head.share ? std::min(want, head.share + rate) : std::max(want, head.share - rate);
        head.x = x;
        head.z = z;
        live = true;
        if (head.share > 0.0f && since_lay >= StepMinS &&
            (count == 0 || std::hypot(x - laid[0].x, z - laid[0].z) >= StepM)) {
            Lay(x, z, head.share);
        }
    }

    // The places to thin round, the newest first (the flame now, while raised), each with its
    // share now: the field takes the most of each stretch between two neighbours. How many.
    std::uint32_t Points(std::array<Point, MaxPoints>& out) const {
        std::uint32_t n = 0;
        if (live && head.share > 0.0f) {
            out[n++] = head;
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            out[n++] = {laid[i].x, laid[i].z, laid[i].share * Settled(laid[i].age)};
        }
        return n;
    }

    bool Raised() const {
        return live;
    }

private:
    struct Place {
        float x{}, z{}, share{}, age{};
    };
    void Lay(float x, float z, float share) {
        for (std::uint32_t i = std::min(count, Laid - 1); i > 0; --i) {
            laid[i] = laid[i - 1];
        }
        laid[0] = {x, z, share, 0.0f};
        count = std::min(count + 1, Laid);
        since_lay = 0.0f;
    }

    bool live{};
    Point head{};
    std::array<Place, Laid> laid{};
    std::uint32_t count{};
    float since_lay{StepMinS};
};

} // namespace VR::TorchFog
