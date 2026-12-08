// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <cstdlib>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "core/vr/arm_ik.h"

namespace VR::Sparks {

using Body::Vec3;

struct Spark {
    Vec3 p{};
    Vec3 v{};
    float age{0.0f};
    float life{0.0f};
    float size{1.0f}; // its streak's thickness (x StreakM)
};

constexpr std::size_t MaxSparks = 512;
constexpr float Gravity = 9.8f;      // m/s^2, down (-y)
constexpr float Drag = 1.5f;         // 1/s: a tiny ember slows in the air
constexpr float MinSlide = 0.1f;
constexpr float FullSlide = 2.0f;
constexpr float MaxRate = 240.0f;
constexpr float StreakS = 0.012f;    // a streak is its last 12 ms of flight (the eye's blur) ...
constexpr float StreakM = 0.0007f;   // ... 0.7 mm thick

// 0 .. 1: how hard a scrape at `slide` m/s throws.
constexpr float SlideLevel(float slide) {
    const float k = (slide - MinSlide) / (FullSlide - MinSlide);
    return k < 0.0f ? 0.0f : k > 1.0f ? 1.0f : k;
}

// A spark's colour and glow at `heat` (1 new .. 0 dead): white-yellow, then orange, then dull red,
// fading out over its last fifth.
struct Color {
    float r{0.0f}, g{0.0f}, b{0.0f}, a{0.0f};
};
inline Color Heat(float heat) {
    const float h = std::clamp(heat, 0.0f, 1.0f);
    const float r = 1.0f;
    const float g = std::clamp(0.25f + 0.85f * h, 0.0f, 1.0f);
    const float b = std::clamp(1.6f * h - 0.8f, 0.0f, 1.0f);
    const float a = std::clamp(h * 5.0f, 0.0f, 1.0f) * (0.55f + 0.45f * h);
    return {r, g, b, a};
}

class Field {
public:
    // A scrape this update: at `point` (on the surface), `normal` out of it, `slide` the contact's
    // motion along it (m/s), over `dt`. `carry`: the sparks owed to this scrape (each contact its
    // own, kept by the caller: one scraping slowly never holds back another's).
    void Scrape(float& carry, Vec3 point, Vec3 normal, Vec3 slide, float dt) {
        const float speed = Body::Length(slide);
        const float level = SlideLevel(speed);
        if (level <= 0.0f || !(dt > 0.0f)) {
            carry = 0.0f;
            return;
        }
        carry += MaxRate * level * dt;
        const Vec3 along = Body::Normalize(slide, Body::AnyPerpendicular(normal));
        while (carry >= 1.0f) {
            carry -= 1.0f;
            Spawn(point, normal, along, 0.8f + 1.6f * level, 0.6f, 1.5f);
        }
    }

    // A strike at `speed` m/s into the surface: a little spray, out of it.
    void Strike(Vec3 point, Vec3 normal, Vec3 slide, float speed) {
        const int count = std::clamp(static_cast<int>(2.0f + 1.5f * speed), 2, 8);
        const Vec3 along = Body::Normalize(slide, Body::AnyPerpendicular(normal));
        for (int i = 0; i < count; ++i) {
            Spawn(point, normal, along, 1.2f + 0.4f * std::min(speed, 4.0f), 0.25f);
        }
    }

    void Step(float dt) {
        if (n_ == 0 || !(dt > 0.0f)) {
            return;
        }
        const float slow = std::exp(-Drag * dt);
        for (std::size_t i = 0; i < n_;) {
            Spark& s = s_[i];
            s.age += dt;
            if (s.age >= s.life) {
                s_[i] = s_[--n_]; // gone: the last one takes its place
                continue;
            }
            s.v.y -= Gravity * dt;
            s.v = s.v * slow;
            s.p = s.p + s.v * dt;
            ++i;
        }
    }

    void Clear() {
        n_ = 0;
    }
    std::size_t Count() const {
        return n_;
    }
    const Spark& operator[](std::size_t i) const {
        return s_[i];
    }

private:
    // One spark from `point`: along the scrape (`along_share`, the rest out of the surface), in a
    // cone, at about `speed`.
    void Spawn(Vec3 point, Vec3 normal, Vec3 along, float speed, float out_share,
               float life_scale = 1.0f) {
        const Vec3 side =
            Body::Normalize(Body::Cross(normal, along), Body::AnyPerpendicular(normal));
        const Vec3 dir =
            Body::Normalize(along * (1.0f - out_share) + normal * (out_share + 0.25f) +
                                side * (Rand() - 0.5f) * 0.9f + along * (Rand() - 0.5f) * 0.5f +
                                normal * Rand() * 0.4f,
                            normal);
        Spark s{};
        s.p = point + normal * 0.004f;
        s.v = dir * (speed * (0.6f + 0.8f * Rand()));
        s.life = (0.15f + 0.3f * Rand()) * life_scale;
        s.size = 0.6f + 0.4f * Rand();
        if (n_ < s_.size()) {
            s_[n_++] = s;
            return;
        }
        // Full: the oldest one goes.
        std::size_t oldest = 0;
        for (std::size_t i = 1; i < n_; ++i) {
            if (s_[i].age / s_[i].life > s_[oldest].age / s_[oldest].life) {
                oldest = i;
            }
        }
        s_[oldest] = s;
    }

    float Rand() { // xorshift32: 0 .. 1
        seed_ ^= seed_ << 13;
        seed_ ^= seed_ >> 17;
        seed_ ^= seed_ << 5;
        return static_cast<float>(seed_ >> 8) * (1.0f / 16777216.0f);
    }

    std::array<Spark, MaxSparks> s_{};
    std::size_t n_{0};
    std::uint32_t seed_{0x9E3779B9u};
};

// ---- The sparks in the game's own frame (bloodborne_quickitems.cpp AddSparks) -----------------
// The same sparks with nothing simulated (the user, 2026-12-03: "The sparks would be nice too" in
// the desktop window, "clean and safe"): a strike is one burst, a scrape a burst every
// BurstWindowS, each one in-frame draw whose sparks the vertex shader flies (vr_inframe.vert
// SparkVertex: this file's throw, drag and gravity in closed form, each spark's own numbers from
// a hash). Kept in the WORLD (game units), so they stay where they were thrown while he walks.
struct Burst {
    Vec3 origin{};  // world: where the contact was as the burst opened
    Vec3 normal{};  // unit, world: out of the surface
    Vec3 along{};   // unit, world: the scrape's way
    float path_m{}; // the contact's travel over the window (metres; 0: a strike)
    float speed{};  // m/s: Spawn's
    float out_share{};
    float life_scale{1.0f};
    float window_s{}; // its sparks are born over this long (0: all at once)
    float count{};    // sparks owed to it so far (the shader draws about this many)
    std::uint32_t seed{};
    std::int64_t ns{0}; // steady clock: when it opened (0: free)
};
constexpr std::size_t MaxBursts = 24;
constexpr float BurstWindowS = 0.05f;
constexpr float BurstQuads = 108.0f; // the burst mesh's particles (core/vr/augur.h DropCount)
constexpr float SparkMaxLifeS = 0.45f; // (Spawn: 0.15 + 0.3)
// A burst's whole time on screen: its window, then its longest spark.
constexpr float BurstSeconds(const Burst& b) {
    return b.window_s + SparkMaxLifeS * b.life_scale;
}
// Seconds into it at `now_ns`; < 0: free, over, or a time before it.
constexpr float BurstAge(const Burst& b, std::int64_t now_ns) {
    if (b.ns == 0 || now_ns < b.ns) {
        return -1.0f;
    }
    const float age = static_cast<float>(now_ns - b.ns) * 1e-9f;
    return age < BurstSeconds(b) ? age : -1.0f;
}

// The game thread's bursts: a fixed ring, nothing allocated, the oldest gives way.
class Bursts {
public:
    // A strike at `speed` m/s into the surface (Field::Strike's count and throw).
    void Strike(std::int64_t now_ns, Vec3 point, Vec3 normal, Vec3 slide, float speed) {
        if (!Body::IsFinite(point) || !Body::IsFinite(normal) || !Body::IsFinite(slide) ||
            !std::isfinite(speed)) {
            return;
        }
        Burst& b = Open(now_ns, point, normal, slide);
        b.count = static_cast<float>(std::clamp(static_cast<int>(2.0f + 1.5f * speed), 2, 8));
        b.speed = 1.2f + 0.4f * std::clamp(speed, 0.0f, 4.0f);
        b.out_share = 0.25f;
        b.life_scale = 1.0f;
    }
    // A scrape this update (Field::Scrape's rate): the sparks it owes join the contact's open
    // burst, or open one when that is BurstWindowS old. `carry` and `open`: the contact's own
    // (kept by the caller; open < 0: none; `token`: the open burst's seed, so a slot freed and
    // taken by another contact is never joined).
    void Scrape(std::int64_t now_ns, float& carry, int& open, std::uint32_t& token, Vec3 point,
                Vec3 normal, Vec3 slide, float dt) {
        const float speed = Body::IsFinite(slide) ? Body::Length(slide) : 0.0f;
        const float level = SlideLevel(speed);
        if (level <= 0.0f || !(dt > 0.0f) || !Body::IsFinite(point) || !Body::IsFinite(normal)) {
            carry = 0.0f;
            open = -1;
            return;
        }
        carry += MaxRate * level * std::min(dt, 1.0f / 30.0f);
        const float owed = std::floor(carry);
        if (owed < 1.0f) {
            return;
        }
        carry -= owed;
        const bool usable = open >= 0 && open < static_cast<int>(b_.size()) &&
                            b_[static_cast<std::size_t>(open)].ns != 0 &&
                            b_[static_cast<std::size_t>(open)].seed == token &&
                            b_[static_cast<std::size_t>(open)].window_s > 0.0f &&
                            now_ns >= b_[static_cast<std::size_t>(open)].ns &&
                            now_ns - b_[static_cast<std::size_t>(open)].ns <
                                static_cast<std::int64_t>(BurstWindowS * 1e9f);
        if (!usable) {
            Burst& b = Open(now_ns, point, normal, slide);
            b.window_s = BurstWindowS;
            b.path_m = speed * BurstWindowS;
            b.speed = 0.8f + 1.6f * level;
            b.out_share = 0.6f;
            b.life_scale = 1.5f;
            open = static_cast<int>(&b - b_.data());
            token = b.seed;
        }
        Burst& b = b_[static_cast<std::size_t>(open)];
        b.count = std::min(b.count + owed, BurstQuads);
    }
    void Clear() {
        b_ = {};
    }
    // Any still on screen at `now_ns` (frees the ones that are over).
    bool Any(std::int64_t now_ns) {
        bool any = false;
        for (Burst& b : b_) {
            if (b.ns != 0 && BurstAge(b, now_ns) < 0.0f) {
                b.ns = 0;
            }
            any = any || b.ns != 0;
        }
        return any;
    }
    const std::array<Burst, MaxBursts>& All() const {
        return b_;
    }

private:
    Burst& Open(std::int64_t now_ns, Vec3 point, Vec3 normal, Vec3 slide) {
        std::size_t slot = 0;
        for (std::size_t i = 0; i < b_.size(); ++i) {
            if (b_[i].ns == 0) {
                slot = i;
                break;
            }
            if (b_[i].ns < b_[slot].ns) {
                slot = i; // (full: the oldest goes)
            }
        }
        Burst& b = b_[slot];
        b = {};
        b.ns = now_ns != 0 ? now_ns : 1;
        b.normal = Body::Normalize(normal, {0.0f, 1.0f, 0.0f});
        b.along = Body::Normalize(slide, Body::AnyPerpendicular(b.normal));
        b.origin = point;
        seed_ = seed_ * 1664525u + 1013904223u;
        b.seed = seed_ >> 8;
        return b;
    }

    std::array<Burst, MaxBursts> b_{};
    std::uint32_t seed_{0x9E3779B9u};
};

// The game's frame draws the sparks (stamped by its builder each update it handles them): the
// overlay throws none of its own meanwhile (never both, never neither).
inline std::atomic<std::int64_t> inframe_ns{0};
constexpr std::int64_t InFrameFreshNs = 250'000'000;
// TEST (VR_SPARK_OVERLAY_TEST=<m/s>, timing runs): the overlay throws a test scrape of its own
// and the game's frame draws no sparks.
inline float OverlayTestSpeed() {
    static const float speed = [] {
        const char* value = std::getenv("VR_SPARK_OVERLAY_TEST");
        const float v = value != nullptr ? std::strtof(value, nullptr) : 0.0f;
        return v > 0.0f ? std::clamp(v, 0.2f, 6.0f) : 0.0f;
    }();
    return speed;
}
inline bool InFrameTakes(std::int64_t now_ns) {
    const std::int64_t at = inframe_ns.load(std::memory_order_relaxed);
    // (A stamp newer than `now_ns`, taken a moment earlier on another thread, counts.)
    return at != 0 && now_ns - at <= InFrameFreshNs;
}

} // namespace VR::Sparks
