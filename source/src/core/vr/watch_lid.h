// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include "core/vr/wrist_watch.h"

namespace VR::WristWatch {

// Dial space in mm: X towards the hand, Y across the hinge, Z out of the glass.
struct Cover {
    float angle{};
    float height{}, seat{};
    float cosine{}, sine{};

    static Cover Fitted(s32 glove, int turn) {
        const float radians = (BakedOpening(glove) + turn) * (3.14159265f / 180.0f);
        // Doll and Old Hunter have a slightly deeper lip on the engraved cover.
        return {radians, LidHeight(glove),
                (glove == 222000 || glove == 352000 ? 5.55f : 5.25f) * CaseRatio,
                std::cos(radians), std::sin(radians)};
    }

    // The hinge pin sits below the raised glass. As the catch seats, bring
    // the cap over the centre of the bezel and above both tubes.
    static constexpr float Pin = LidPin;
    static constexpr float Centre = 24.8f * CaseRatio;
    static constexpr float Surface = 2.5f * CaseRatio;

    V3 Contact(V3 p, bool closed) const {
        if (closed) return {p.x, p.y, p.z - (height + seat + Surface)};
        const float x = p.x - Pin, z = p.z - height;
        return {cosine * x + sine * z - Centre, p.y, sine * x - cosine * z};
    }

    // Rigid transform of the already fitted lid, not the case or chain.
    struct Motion {
        float c{}, s{};
        V3 translation{};
        V3 Rotate(V3 v, V3 x_axis, V3 normal) const {
            const float x = Dot(v, x_axis), z = Dot(v, normal);
            return v + x_axis * ((c - 1) * x + s * z) + normal * (-s * x + (c - 1) * z);
        }
    };
    Motion Close(float amount, V3 face, V3 x_axis, V3 normal) const {
        const float c = amount == 1 ? cosine : std::cos(angle * amount);
        const float s = amount == 1 ? sine : std::sin(angle * amount);
        Motion m{c, s, {}};
        const V3 pin = face + x_axis * Pin + normal * height;
        // Bow the hinge-side edge out by up to 2 mm while it passes the
        // bezel. The offset vanishes at both stops, keeping the tap planes fixed.
        const float slide = amount * (-Pin - Centre - 8.0f * (1.0f - amount));
        m.translation = pin + m.Rotate(pin, x_axis, normal) * -1.0f +
                        x_axis * slide + normal * (seat * amount);
        return m;
    }
};

// One sample per distinct hand pose. A fresh approach must cross the outer
// face of the cover. Sweep through it so quick taps work even at 45 Hz.
struct LidTap {
    std::int64_t last{};
    V3 previous{};
    bool armed{};

    bool Step(std::int64_t ns, V3 p, std::int64_t since = 0) {
        if (ns <= 0 || ns < last || since > ns ||
            !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            *this = {};
            return false;
        }
        if (last == ns) return false;
        const V3 a = previous;
        const auto dt = ns - last;
        // A tracking gap can start and end between two rendered frames.
        const bool continuous = last && since <= last && dt <= 65'000'000;
        last = ns;
        previous = p;
        if (!continuous) armed = false;
        if (p.z >= 27.0f) armed = true;
        constexpr float contact = 11.0f; // 9 mm finger pad and 2 mm tracking tolerance
        if (!continuous || !armed || !(a.z > contact && p.z <= contact)) return false;
        armed = false;
        const V3 d = a + p * -1.0f;
        const float ms = static_cast<float>(dt) * 1e-6f;
        // mm/ms = m/s. Reject resting tremor, jumps and grazing passes.
        const float travel_sq = Dot(d, d);
        if (!(d.z >= 0.12f * ms && travel_sq <= 3.2f * 3.2f * ms * ms &&
              d.z * d.z >= 0.36f * travel_sq)) return false;
        const V3 hit = a + d * ((contact - a.z) / d.z);
        return hit.x * hit.x + hit.y * hit.y <= 27.0f * 27.0f;
    }
};

struct LidState {
    s32 model{};
    std::int64_t event_ns{};
    float amount{};
    LidTap tap{};

    bool Closed() const { return event_ns > 0; }

    // Evaluate the animation once per stereo pair. Store the direction in
    // the sign of the tap time so the presenter can acknowledge it once.
    bool Begin(s32 id, bool second_eye, std::int64_t now) {
        if (model != id) {
            *this = {};
            model = id;
        }
        if (second_eye) return false;
        if (!event_ns) return true;
        const auto age = now - std::abs(event_ns);
        if (age >= 180'000'000) {
            amount = Closed() ? 1.0f : 0.0f;
            return true;
        }
        // Short spring travel, with a small rebound inside the end stops.
        const float t = std::clamp(static_cast<float>(age) / 140'000'000.0f, 0.0f, 1.0f);
        const float settle =
            std::max(0.0f, static_cast<float>(age - 140'000'000) / 40'000'000.0f);
        const float travel = t * t * (3 - 2 * t) - 0.04f * settle * (1 - settle);
        amount = Closed() ? travel : 1 - travel;
        return false;
    }

    // A weapon in the right hand: only a bare one could open the lid again, so it springs
    // open by itself and the health under it is in sight for the fight.
    void Open(std::int64_t now) {
        if (Closed()) {
            event_ns = -now;
            tap = {};
        }
    }

    void Sample(const Cover& cover, std::int64_t ns, V3 p, std::int64_t now,
                std::int64_t since = 0) {
        if (tap.Step(ns, cover.Contact(p, Closed()), since)) {
            event_ns = Closed() ? -now : now;
            tap = {};
        }
    }
};

} // namespace VR::WristWatch
