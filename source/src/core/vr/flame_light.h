// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>

#include "core/vr/live_tune.h"
#include "core/vr/seqlock.h"

// The Flamesprayer's flame as a light (the user, 2026-12-30: "the flame from the flamesprayer
// should lit up the environment and cast shadows if those are activated", then "we need to be
// careful to not be spawning tons of lights. We can only use 1 and up its intensity/distance as
// the flame expands (or move it slightly forward)"). One light for the whole spray, in the flame:
// as the stream reaches out it moves forward with it, brighter and further reaching, and holds
// there. The game's own lights of the spray are taken out of its effects (flame_spray.h).
// Until then every tenth of a second of the spray lit the guns' muzzle flash (muzzle_flash.h), a
// white-yellow light at the gun that reached 33 m, with shadows whatever the player's setting, and
// the game's own pulsing light beside it.
// The game thread publishes it every update (bloodborne_gun.cpp FlameLightTick), the renderer
// draws it in the carried lights' place (vk_rasterizer.cpp VrFogUpload): none of the 128 lights of
// the game's lists, none of the lamps' 16 shadow slots; its shadows are the carried lights' march,
// while the lamp shadows are on.
namespace VR::FlameLight {

using Ns = std::int64_t;
using Vec = std::array<float, 3>;

inline constexpr std::int32_t Variation = 1810; // the Flamesprayer (the Rosmarinus: 1800)

// Its colour, and its brightness and reach with the whole stream burning (the longer one under Bone
// Marrow Ash is a little more of both: Flame::full): fog_light.h's falloff,
// 1 / (d^2 + SoftM2) - 1 / reach^2.
inline constexpr Vec Colour{1.0f, 0.50f, 0.19f};
inline constexpr float Intensity = 12.6f; // (14 until the user, 12-30: "make them 10% weaker")
inline constexpr float ReachFromM = 9.0f, ReachFullM = 15.0f;
inline constexpr float AshFull = 1.25f;
inline constexpr float SoftM2 = 3.0f;
// What of it the mist round it takes (fog_grid.h Lamps).
inline constexpr float MistShare = 0.5f;
// The stream is a jet for the first metre and a cloud from there (flame_spray.h): the light is
// whole once the first flame has come WholeM and stands in the cloud's near half, this far along
// (m; a stronger stream's a little farther); never nearer than WallM to a wall it blows against.
inline constexpr float WholeM = 3.2f;
inline constexpr float AlongM = 2.4f;
inline constexpr float WallM = 0.35f;
// Stone right beside it would lose its face to white: with a wall nearer than CalmM (AheadCalmM
// where the flame blows against it) its core softens (SoftM2 grows by what is missing), so that no
// wall is ever lit more than from that far; what is farther off hardly changes. One side is looked
// at an update, in turn; the ground is always near and does not count.
inline constexpr float CalmM = 1.5f, AheadCalmM = 2.2f, NozzleCalmM = 1.2f;
inline constexpr float CalmS = 0.12f;
// It slides along the stream and never jumps: at most StepM an update (a lamp's shadow slot bears
// 15 cm a frame, light_shadow.h; the march needs none, a moving shadow looks the better for it).
inline constexpr float StepM = 0.12f;

// The game launches the spray's flames 0.1 s apart (0.115 at 60 fps): still burning HoldNs after
// the last.
inline constexpr Ns HoldNs = 160'000'000;
// Then (the user, 2026-12-30: "once we stop spraying the light can travel a tiny bit forward
// before fading (and the small light to fade!)") it drifts on along the line it was on, DriftM and
// slowing, as the last flames burn out in the air, whatever way the gun turns meanwhile, and is
// out after FadeS. (Filmed: their brightness holds first and then falls, half gone 0.75 s after
// the last one left, dark after 1.1: FadeCurve, 1 a plain ease. Both a tenth shorter than at
// first: "a tiny tiny bit faster ... 10% not 15%"; and another tenth on 12-31, as the flames'
// LastShare, flame_spray.h.)
inline constexpr float DriftM = 0.9f;
inline constexpr float FadeS = 0.73f;
inline constexpr float FadeCurve = 2.5f;
inline constexpr float NozzleFadeS = 0.32f;
inline constexpr float RiseS = 0.10f; // the nozzle's light, up
inline constexpr float BackS = 0.08f; // sprayed again while it fades: its way back, eased

// A weaker, smaller light stays at the nozzle, for the gun, the hands and the ground near him that
// the stream's own leaves dark once it has moved on (the user, 2026-12-30: "We could also do 2
// lights. 1 casting shadow ... and a weaker one that stays near the nozzle and casts nothing").
// The two share one strength: NozzleShare of it at the nozzle (the user, of the films with 0 and
// with 0.25: "B two lights!").
inline constexpr float NozzleShare = 0.25f;
// It ends before his coat and the ground: without shadows it would shine through him.
inline constexpr float NozzleReachM = 1.4f;
inline constexpr float NozzleSoftM2 = 0.9f;
// He sees the gun and his hand from behind, a light at its very mouth only their far side: it
// stands this much nearer his eye.
inline constexpr float NozzleToEyeM = 0.35f;
inline Vec TowardEye(const Vec& at, const Vec& eye, float by) {
    const Vec to{eye[0] - at[0], eye[1] - at[1], eye[2] - at[2]};
    const float apart = std::sqrt(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
    const float move = std::min(by, 0.6f * apart) / std::max(apart, 1e-3f);
    return {at[0] + to[0] * move, at[1] + to[1] * move, at[2] + to[2] * move};
}

// The look, live (VR_TUNE_FILE, tests): flame.strength, .reach (times the values here), .along (m),
// .grow (times the flames' own speed), .drift (m), .fade (s), .red .green .blue, .flicker (times),
// .nozzle (its share), .nozzle_reach, .nozzle_soft, .nozzle_eye (m), .nozzle_fade (s).
struct Look {
    float strength{1.0f}, reach{1.0f}, along{AlongM}, grow{1.0f}, drift{DriftM}, fade{FadeS};
    Vec colour{Colour};
    float flicker{1.0f};
    float nozzle{NozzleShare}, nozzle_reach{NozzleReachM}, nozzle_soft{NozzleSoftM2};
    float nozzle_eye{NozzleToEyeM}, nozzle_fade{NozzleFadeS};
};
inline Look Tuned() {
    Look look{};
    if (!Tune::Active()) {
        return look;
    }
    const auto get = [](const char* key, float& value) { value = Tune::Get(key, value); };
    get("flame.strength", look.strength);
    get("flame.reach", look.reach);
    get("flame.along", look.along);
    get("flame.grow", look.grow);
    get("flame.drift", look.drift);
    get("flame.fade", look.fade);
    get("flame.red", look.colour[0]);
    get("flame.green", look.colour[1]);
    get("flame.blue", look.colour[2]);
    get("flame.flicker", look.flicker);
    get("flame.nozzle", look.nozzle);
    get("flame.nozzle_reach", look.nozzle_reach);
    get("flame.nozzle_soft", look.nozzle_soft);
    get("flame.nozzle_eye", look.nozzle_eye);
    get("flame.nozzle_fade", look.nozzle_fade);
    look.nozzle = std::clamp(look.nozzle, 0.0f, 0.9f);
    return look;
}

// The last flame launched (0: none), and how its kind flies: its first speed (m/s), what it gathers
// (m/s^2) and how far it gets (m); and how strongly the whole stream burns (1: the usual spray).
struct Flame {
    Ns ns{};
    float speed{}, accel{}, whole{}, full{1.0f};
    bool forward{true}; // his barrel is turned forward to spray (FlameLightTick)
};

struct Light {
    Ns ns{};
    Vec world{};             // the stream's light
    Vec nozzle{};            // the nozzle's
    float strength{};        // times the colour
    float reach{};           // m
    float nozzle_strength{}; // 0: none
    float soft{SoftM2}, nozzle_soft{NozzleSoftM2}; // their cores (m^2)
};

// The spray's lights from the pull to the dark.
class Stream {
public:
    // One update: the nozzle now and the way it points (unit). `free(from, to)`: the share of the
    // way free of the map (1: all of it).
    template <typename FreeFn>
    void Step(Ns now, const Flame& flame, const Vec& nozzle, const Vec& along, FreeFn&& free,
              const Look& look = {}) {
        const float dt = Lit() && now > last_
                             ? std::min(static_cast<float>(now - last_) * 1e-9f, 0.1f)
                             : 0.0f; // (the first update only places it)
        last_ = now;
        nozzle_ = nozzle;
        const bool anew = !Lit();
        // (His barrel folds down as soon as he lets go, before HoldNs is over: the light does not
        // go down with it, it fades from where it was.)
        was_forward_ = was_forward_ && !anew;
        const Ns hold = flame.ns != 0 && now >= flame.ns ? HoldNs - (now - flame.ns) : 0;
        if (hold > 0 && (flame.forward || !was_forward_)) {
            was_forward_ = flame.forward;
            Burn(dt, flame, along, free, look);
        } else if (Lit()) {
            Fade(dt, static_cast<float>(std::max<Ns>(hold, 0)) * 1e-9f, free, look);
        }
        if (Lit()) {
            LookRound(dt, free, anew);
        }
    }

    bool Lit() const { return burning_ || bright_ > 0.0f; }
    // The share of the whole stream it shines for (the longer one of the Bone Marrow Ash: over 1).
    float Bright() const { return bright_; }
    const Vec& World() const { return world_; }

    Light At(Ns now, float flicker, const Look& look = {}) const {
        const float whole = look.strength * Intensity * (1.0f + look.flicker * (flicker - 1.0f));
        return {now,
                world_,
                nozzle_,
                whole * bright_ * (1.0f - look.nozzle),
                std::max(look.reach * (ReachFromM + (ReachFullM - ReachFromM) * size_), 0.5f),
                whole * mouth_ * mouth_ * (3.0f - 2.0f * mouth_) * look.nozzle,
                SoftM2 + held_back_,
                look.nozzle_soft + nozzle_held_back_};
    }

private:
    static Vec Plus(const Vec& a, const Vec& way, float by) {
        return {a[0] + way[0] * by, a[1] + way[1] * by, a[2] + way[2] * by};
    }

    static float Missing(float apart, float calm) {
        return std::max(calm * calm - apart * apart, 0.0f);
    }

    // How near the map comes to the light (ahead, right, left, up) and to the nozzle's.
    template <typename FreeFn>
    void LookRound(float dt, FreeFn& free, bool anew) {
        const float level = std::sqrt(line_[0] * line_[0] + line_[2] * line_[2]);
        const Vec right = level > 1e-3f ? Vec{line_[2] / level, 0.0f, -line_[0] / level}
                                        : Vec{1.0f, 0.0f, 0.0f};
        const std::array<Vec, 4> ways{line_, right, Vec{-right[0], 0.0f, -right[2]},
                                      Vec{0.0f, 1.0f, 0.0f}};
        for (std::size_t looks = anew ? ways.size() : 1; looks > 0; --looks) {
            side_ = (side_ + 1) % ways.size();
            const float calm = side_ == 0 ? AheadCalmM : CalmM;
            missing_[side_] = Missing(free(world_, Plus(world_, ways[side_], calm)) * calm, calm);
        }
        const float ease = anew ? 1.0f : 1.0f - std::exp(-dt / CalmS);
        held_back_ += (*std::max_element(missing_.begin(), missing_.end()) - held_back_) * ease;
        nozzle_held_back_ += (Missing(open_, NozzleCalmM) - nozzle_held_back_) * ease;
    }

    template <typename FreeFn>
    void Burn(float dt, const Flame& flame, const Vec& along, FreeFn& free, const Look& look) {
        if (!burning_) {
            // Anew; or while it fades: from where it is, back into the stream.
            back_ = bright_ > 0.0f ? Vec{world_[0] - nozzle_[0], world_[1] - nozzle_[1],
                                         world_[2] - nozzle_[2]}
                                   : Vec{};
            size_ = bright_ > 0.0f ? size_ : 0.0f;
            length_ = along_ = 0.0f;
            front_ = flame.speed;
            burning_ = true;
        }
        // (The first flame's own flight: the stream is as long as it has come.)
        length_ = std::min(length_ + (front_ + 0.5f * flame.accel * dt) * look.grow * dt, flame.whole);
        front_ = std::max(front_ + flame.accel * dt, 0.3f * flame.speed); // (never back)
        // How much of the stream there is, eased as it comes to its full length: the light's place,
        // brightness and reach all follow this.
        const float x = flame.whole > 0.0f ? length_ / flame.whole : 1.0f;
        const float there = x * (2.0f - x);
        open_ = free(nozzle_, Plus(nozzle_, along, flame.whole)) * flame.whole;
        const float want = std::clamp(std::min(look.along * flame.full * there, open_ - WallM),
                                      0.0f, flame.whole);
        const float slide = std::clamp(want - along_, -StepM, StepM);
        along_ += slide;
        const float off = std::sqrt(back_[0] * back_[0] + back_[1] * back_[1] + back_[2] * back_[2]);
        if (off > 1e-4f) {
            const float home = std::min({off, std::max(off * (1.0f - std::exp(-dt / BackS)), 0.002f),
                                         std::max(StepM - std::abs(slide), 0.02f)});
            back_ = Plus({}, back_, 1.0f - home / off);
        }
        line_ = along;
        world_ = Plus(Plus(nozzle_, along, along_), back_, 1.0f);
        const float grown = flame.full * there;
        bright_ = std::max(bright_, grown);
        size_ = std::max(size_, grown);
        mouth_ = std::min(mouth_ + dt / RiseS, 1.0f);
    }

    // (`hold_s`: what is left of HoldNs; the flames burn on that long.)
    template <typename FreeFn>
    void Fade(float dt, float hold_s, FreeFn& free, const Look& look) {
        if (burning_) {
            burning_ = false;
            faded_s_ = -hold_s;
            let_go_ = world_;
            held_ = bright_;
            const float way = std::max(look.drift, 0.0f) + WallM;
            drift_ = std::max(free(let_go_, Plus(let_go_, line_, way)) * way - WallM, 0.0f);
        }
        faded_s_ += dt;
        const float t = std::clamp(faded_s_ / std::max(look.fade, 0.01f), 0.0f, 1.0f);
        world_ = Plus(let_go_, line_, drift_ * (1.0f - (1.0f - t) * (1.0f - t)));
        const float gone = std::pow(t, FadeCurve);
        bright_ = held_ * (1.0f - gone * gone * (3.0f - 2.0f * gone));
        mouth_ = std::max(mouth_ - dt / std::max(look.nozzle_fade, 0.01f), 0.0f);
        if (t >= 1.0f) {
            bright_ = mouth_ = 0.0f;
        }
    }

    Ns last_{0};
    bool burning_{false}, was_forward_{false};
    Vec nozzle_{}, world_{}, line_{};
    float length_{0.0f}, along_{0.0f}; // how far the stream has come, and the light along it
    float front_{0.0f};                // the speed of its front
    Vec back_{};                       // what is left of its way back into the stream
    float bright_{0.0f}, size_{0.0f}, mouth_{0.0f};
    Vec let_go_{};
    float faded_s_{0.0f}, held_{0.0f}, drift_{0.0f};
    std::array<float, 4> missing_{}; // LookRound's
    std::size_t side_{0};
    float open_{0.0f}, held_back_{0.0f}, nozzle_held_back_{0.0f};
};

// A flame's unrest: its brightness swings a little round 1 (at most 0.15), smoothly at any frame
// rate.
inline float Flicker(double s) {
    const auto wave = [s](double hz, double phase) {
        return static_cast<float>(std::sin(6.283185307179586 * hz * s + phase));
    };
    return 1.0f + 0.06f * wave(5.3, 0.0) + 0.05f * wave(9.7, 1.3) + 0.04f * wave(16.1, 4.1);
}

// The hunter's: written at a flame's launch, read by the game's own update.
inline SeqLock<Flame> last_flame;
// The game thread writes the light, the renderer reads it while it is fresh: a spray that stops
// being published goes dark by itself. `lit` alone is read while nobody sprays.
inline SeqLock<Light> light;
inline std::atomic<bool> sprayed{false}, lit{false};
inline constexpr Ns FreshNs = 150'000'000;

inline Ns NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
inline bool Latest(Light& out) {
    if (!lit.load(std::memory_order_acquire)) {
        return false;
    }
    const Ns now = NowNs();
    return light.Load(out, 3) && now - out.ns < FreshNs &&
           (out.strength > 0.0f || out.nozzle_strength > 0.0f);
}

// Whether the renderer draws it now (its composite does with `fog_light` on). Without it the
// stream has the game's small flickering light instead (the Boom Hammer's, boom_light.h): one
// light in all either way.
inline std::atomic<bool> drawn{true};
// The game's own light at the nozzle is gone, served without (bloodborne_flame_spray.cpp).
inline std::atomic<bool> ours{false};

} // namespace VR::FlameLight
