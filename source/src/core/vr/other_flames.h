// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>

#include "core/vr/flame_light.h"
#include "core/vr/seqlock.h"

// The flames that are not the hunter's own (flame_light.h): another hunter's Flamesprayer. Each who
// sprays has one light in his stream, which goes out and grows with it as the hunter's does
// (flame_light.h Stream). Pure; tests/test_other_flames.cpp. The game's side: the flames are
// counted at their launch (bloodborne_quickitems.cpp FlameLaunch) by who launched them; nothing of
// the character is kept, only his handle and where his last flames left: when he stops, dies or is
// gone, no flame leaves and his light fades.
// The servants sweep: their nozzle turns half round in a spray and points at the ground at its end.
// So the light is not where the nozzle points now but with the flame that has come as far as the
// light stands; and as they sit, half a metre over the ground, where a light only grazes it, it
// stands OverM high in the cloud that rises from there, on a line that goes down LevelDown at most.
namespace VR::OtherFlames {

using FlameLight::Ns;
using FlameLight::Vec;

// A stream's front: its first speed (m/s), what it gathers (m/s^2), how far it gets (m); how
// strongly it burns (flame_light.h Flame); and how long it fades (times the hunter's FadeS).
struct Front {
    float speed, accel, whole, full;
    float fade{1.0f};
};

// The nearest ShadowSprays cast shadows, up to MostLights are lit at all.
inline constexpr std::size_t MostSprays = 8;
inline constexpr std::size_t MostLights = 4;
inline constexpr std::size_t ShadowSprays = 2;
inline constexpr float OverM = 1.3f, LevelDown = 0.05f;

struct Shown {
    FlameLight::Light light{};
    float distance2{}; // from the hunter
};
struct Frame {
    Ns ns{};
    std::uint32_t count{};
    std::array<Shown, MostLights> lights{}; // the nearest first
};

class Sprays {
public:
    // A flame of `owner` left from `from`, flying `velocity`.
    void Note(std::uint32_t owner, Ns now, const Vec& from, const Vec& velocity,
              const Front& front) {
        const float speed = LaunchSpeed(velocity);
        if (owner == 0 || !(speed > 0.1f) || !std::isfinite(speed) ||
            !std::isfinite(from[0] + from[1] + from[2])) {
            return;
        }
        Spray* s = Find(owner);
        if (s == nullptr) {
            s = &*std::ranges::min_element(sprays_, {}, &Spray::last); // the longest silent
            if (s->stream.Lit() && now - s->last < FlameLight::HoldNs) {
                return; // eight at once: the ninth keeps dark
            }
            *s = {};
            s->owner = owner;
            end_ = std::max(end_, static_cast<std::size_t>(s - sprays_.data()) + 1);
        }
        const bool first = !s->stream.Lit();
        s->last = now;
        s->front = front;
        if (first) {
            s->left = s->sample = 0;
            s->placed = false;
        }
        Vec along{velocity[0] / speed, std::max(velocity[1] / speed, -LevelDown), velocity[2] / speed};
        const float length = std::max(Length(along), 0.1f);
        for (float& c : along) {
            c /= length;
        }
        s->flames[s->left++ % s->flames.size()] = {now, from, along};
    }

    bool Any() const { return end_ != 0; }

    // One update. `free(from, to)`: the share of the way free of the map (1: all of it).
    template <typename FreeFn>
    Frame Step(Ns now, const Vec& hunter, FreeFn&& free, const FlameLight::Look& look = {}) {
        Frame out{now};
        // Advance every stream, including its response to walls. Select by the
        // resulting position before computing flicker and building the lights.
        std::array<const Spray*, MostLights> nearest{};
        const float dt = last_ != 0 && now > last_
                             ? std::min(static_cast<float>(now - last_) * 1e-9f, 0.1f)
                             : 0.0f;
        last_ = now;
        // (The flames leave 25 to 33 times a second: in between, the light eases after them.)
        const float ease = 1.0f - std::exp(-dt / EaseS);
        for (std::size_t slot = 0; slot < end_; ++slot) {
            Spray& s = sprays_[slot];
            if (s.owner == 0) {
                continue;
            }
            const auto previous = s.sample;
            const Flame& flame = s.At(now);
            const Vec& mouth = s.flames[(s.left - 1) % s.flames.size()].from;
            const Vec& at = flame.from;
            // The same historical flame often spans several headset frames.
            // Reuse only its vertical landscape check, briefly, never the moving
            // stream's forward clearance or the checks around the light.
            if (!s.placed || previous != s.sample || now < s.floor_time ||
                now - s.floor_time >= 33'000'000) {
                s.over = OverM * (1.0f - free(at, Vec{at[0], at[1] - OverM, at[2]}));
                s.floor_time = now;
            }
            const float by = s.placed ? ease : 1.0f;
            s.placed = true;
            for (std::size_t c = 0; c < 3; ++c) {
                s.from[c] += (at[c] + (c == 1 ? s.over : 0.0f) - s.from[c]) * by;
                s.along[c] += (flame.along[c] - s.along[c]) * by;
                s.mouth[c] += (mouth[c] - s.mouth[c]) * by;
            }
            const float length = Length(s.along);
            const Vec along = length > 1e-3f ? Vec{s.along[0] / length, s.along[1] / length,
                                                   s.along[2] / length}
                                             : flame.along;
            FlameLight::Look own = look;
            own.fade *= s.front.fade;
            own.nozzle_fade *= s.front.fade;
            s.stream.Step(now,
                          {s.last, s.front.speed, s.front.accel, s.front.whole, s.front.full},
                          s.from, along, free, own);
            if (!s.stream.Lit()) {
                s = {};
                continue;
            }
            float distance2 = 0.0f;
            for (std::size_t c = 0; c < 3; ++c) {
                const float d = s.stream.World()[c] - hunter[c];
                distance2 += d * d;
            }
            std::size_t pos = out.count;
            while (pos && out.lights[pos - 1].distance2 > distance2) {
                --pos;
            }
            if (pos == MostLights) {
                continue;
            }
            out.count = std::min<std::uint32_t>(out.count + 1, MostLights);
            for (std::size_t i = out.count - 1; i > pos; --i) {
                nearest[i] = nearest[i - 1];
                out.lights[i].distance2 = out.lights[i - 1].distance2;
            }
            nearest[pos] = &s;
            out.lights[pos].distance2 = distance2;
        }
        // Trim only the empty tail. Moving a survivor would change tie order.
        while (end_ && sprays_[end_ - 1].owner == 0) {
            --end_;
        }
        for (std::size_t i = 0; i < out.count; ++i) {
            const Spray& s = *nearest[i];
            const auto flicker = FlameLight::Flicker(static_cast<double>(now) * 1e-9 +
                                                      static_cast<double>(s.owner % 97));
            auto& light = out.lights[i].light;
            light = s.stream.At(now, flicker, look);
            light.nozzle = s.mouth;
        }
        return out;
    }

private:
    // Directions are bounded and every caller treats tiny lengths as zero
    // or applies a minimum divisor, so they don't need hypot's scaling.
    static float Length(const Vec& v) {
        return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    }

    static float LaunchSpeed(const Vec& v) {
        // Raw game velocities are untrusted. Keep the scaled path for values
        // outside a range where three squared components fit in a float.
        constexpr float limit = 1e18f;
        if (std::abs(v[0]) < limit && std::abs(v[1]) < limit && std::abs(v[2]) < limit) {
            return Length(v);
        }
        return std::hypot(v[0], v[1], v[2]);
    }

    static constexpr float EaseS = 0.05f;
    struct Flame { // as it left
        Ns ns{};
        Vec from{}, along{};
    };
    struct Spray {
        std::uint32_t owner{};
        Ns last{};
        Front front{};
        std::array<Flame, 32> flames{}; // his last ones (58 a second: half a second)
        std::size_t left{0};
        bool placed{false};
        Vec from{}, along{}, mouth{};
        std::size_t sample{};
        Ns floor_time{};
        float over{};
        FlameLight::Stream stream{};
        // The flame that is as far now as the light stands; the first one, until it is.
        const Flame& At(Ns now) {
            const float stands = std::min(FlameLight::AlongM * front.full,
                                          front.whole - FlameLight::WallM);
            const Ns ago = now - static_cast<Ns>(1e9f * stands / std::max(front.speed, 1.0f));
            // Usually the same sample or the next. Keep an absolute index so
            // wrapping the ring invalidates its ground probe. A change of jet
            // speed or reach can also move the sample back in time.
            const auto first = left - std::min(left, flames.size());
            sample = std::max(first, sample);
            while (sample > first && flames[sample % flames.size()].ns > ago) {
                --sample;
            }
            while (sample + 1 < left && flames[(sample + 1) % flames.size()].ns <= ago) {
                ++sample;
            }
            return flames[sample % flames.size()];
        }
    };

    Spray* Find(std::uint32_t owner) {
        const auto it = std::ranges::find(sprays_, owner, &Spray::owner);
        return it != sprays_.end() ? &*it : nullptr;
    }

    std::array<Spray, MostSprays> sprays_{};
    std::size_t end_{}; // One past the last occupied slot. There may be gaps.
    Ns last_{0};
};

// Launches can run on a different game thread, or even during a map query.
// Normally record the launch directly. Only buffer launches that overlap a
// simulation, so the projectile thread never waits for a landscape query.
class Tracker {
public:
    void Note(std::uint32_t owner, Ns now, const Vec& from, const Vec& way, const Front& front) {
        std::scoped_lock lock{mutex_};
        // Two launch threads may have sampled the clock in the opposite order.
        last_time_ = std::max(last_time_, now);
        if (!pending_ && !updating_.load(std::memory_order_acquire)) {
            sprays_.Note(owner, last_time_, from, way, front);
        } else {
            events_[next_] = {last_time_, owner, from, way, front};
            next_ = (next_ + 1) % Capacity;
            pending_ = std::min(pending_ + 1, Capacity);
        }
        active_.store(true, std::memory_order_release);
    }

    bool Active() const { return active_.load(std::memory_order_acquire); }

    template <typename FreeFn>
    void Update(Ns now, const Vec& hunter, FreeFn&& free, const FlameLight::Look& look = {}) {
        {
            std::scoped_lock lock{mutex_};
            // Pose and fallback ticks can overlap. Only one updates history
            // and publishes to the renderer. New launches wait in the ring.
            if (updating_.load(std::memory_order_acquire)) {
                return;
            }
            if (pending_) {
                const auto start = pending_ == Capacity ? next_ : 0;
                for (std::size_t i = 0; i < pending_; ++i) {
                    const auto& e = events_[(start + i) % Capacity];
                    sprays_.Note(e.owner, e.ns, e.from, e.way, e.front);
                }
                next_ = pending_ = 0;
            }
            if (!sprays_.Any()) {
                active_.store(false, std::memory_order_release);
                return;
            }
            // The fallback tick may have sampled its time before a newer pose.
            now = std::max(now, last_time_);
            last_time_ = now;
            updating_.store(true, std::memory_order_relaxed);
        }
        struct Release {
            std::atomic<bool>& flag;
            ~Release() { flag.store(false, std::memory_order_release); }
        } release{updating_};
        frame_.Store(sprays_.Step(now, hunter, free, look));
    }

    bool Latest(Frame& out, Ns now) const {
        return frame_.Load(out, 3) && now - out.ns < FlameLight::FreshNs &&
               out.count > 0 && out.count <= MostLights;
    }

private:
    // More than a hold interval at eight simultaneous 58 Hz sprays. After a
    // stall keep the newest launches, never an unbounded catch-up list.
    static constexpr std::size_t Capacity = 128;
    struct Event {
        Ns ns;
        std::uint32_t owner;
        Vec from, way;
        Front front;
    };
    // Only the updater may touch sprays_ while updating_ is set. It sets
    // the flag under mutex_ and releases ownership after publication.
    std::mutex mutex_;
    std::atomic<bool> updating_{false}, active_{false};
    Ns last_time_{};
    std::size_t next_{}, pending_{};
    Sprays sprays_;
    SeqLock<Frame> frame_;
    std::array<Event, Capacity> events_;
};

inline Tracker tracker;
inline bool Latest(Frame& out) {
    return tracker.Active() && tracker.Latest(out, FlameLight::NowNs());
}

} // namespace VR::OtherFlames
