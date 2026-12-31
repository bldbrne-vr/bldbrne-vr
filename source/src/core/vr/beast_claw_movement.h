// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

#include "core/vr/anim_classes.h"
#include "core/vr/beast_claw.h"
#include "core/vr/beast_howl.h"

namespace VR::BeastClaw {

constexpr float StrideScale = 1.05f;
constexpr float EmbraceStrideScale = 1.07f;
constexpr int JumpWindow = 390; // the game's 0.2 s window for Arm_Rolling -> W_Jump

// An equipped weapon and its active moveset can update a frame apart.
// Reserve the hand for healing through the transition. Require both for a howl.
enum class Hands { Free, VialsOnly, Embrace };
constexpr Hands HandUse(int transformed_family, int transformed_variation, bool ready) {
    if (IsFamily(transformed_family)) {
        return ready && transformed_variation == Embrace ? Hands::Embrace : Hands::VialsOnly;
    }
    return IsVariation(transformed_variation) ? Hands::VialsOnly : Hands::Free;
}

constexpr bool WalkingOrRunning(int anim) {
    return Body::ClassifyAnim(anim) == Body::AnimClass::Locomotion;
}

constexpr bool CanLeap(int anim, int hp, int stamina) {
    return hp > 0 && stamina > 0 &&
           (Body::ClassifyAnim(anim) == Body::AnimClass::Idle || WalkingOrRunning(anim));
}

// The controller's own planar step before collision. Never scale gravity, external pushes,
// animation time or a discontinuity on loading.
inline bool BoostStride(int anim, float& x, float& z, float scale = StrideScale) {
    if (!WalkingOrRunning(anim) || !(x * x + z * z <= 1.0f)) return false;
    x *= scale;
    z *= scale;
    return true;
}

// A fresh squeeze outside the healing zones makes one native L2 tap. Lost
// tracking, a late vial pickup or a menu consumes the squeeze until release.
// Never queue a howl at the end of cooldown, even if the player keeps holding.
class Howl {
public:
    using Time = std::int64_t;
    static constexpr Time Hold = 240'000'000;
    static constexpr Time Pulse = 100'000'000;
    static constexpr Time Cooldown = 3'400'000'000;
    static constexpr Time MaxGap = 100'000'000;
    enum class Action { None, Press, Deny };

    explicit Howl(HowlReceipt& receipt) : receipt_(receipt) {}
    ~Howl() { Finish(); }
    Howl(const Howl&) = delete;
    Howl& operator=(const Howl&) = delete;

    bool Active() const { return last_ != 0; }
    bool Pressing() const { return sent_ != 0; }
    bool Down(Time now) const { return Pressing() && now >= sent_ && now - sent_ < Pulse; }

    void Cancel() {
        Finish();
        ready_ = false;
        start_ = last_ = 0;
    }

    Action Step(Time now, float grip, bool allowed) {
        if (now <= 0 || !(grip >= 0.0f && grip <= 1.0f) || !allowed) {
            Cancel();
            return Action::None;
        }
        if (last_ && (now < last_ || now - last_ > MaxGap)) Cancel();
        if (sent_ && !Down(now)) Finish();
        last_ = now;
        if (grip <= 0.35f) {
            start_ = 0;
            ready_ = true;
        } else if (ready_ && grip >= 0.75f) {
            ready_ = false;
            start_ = now;
        } else if (start_ && now - start_ >= Hold) {
            start_ = 0;
            if (now < next_) return Action::Deny;
            // Hold across several game polls, never queue a pad pulse across a weapon swap.
            sent_ = now;
            receipt_.Begin(sent_);
            return Action::Press;
        }
        return Action::None;
    }

private:
    // Spend cooldown only if a pad poll saw L2, even if a menu or
    // tracking loss cut the press short. Time it from the original L2 press.
    void Finish() {
        if (!sent_) return;
        if (receipt_.Close(sent_)) next_ = sent_ + Cooldown;
        sent_ = 0;
    }

    HowlReceipt& receipt_;
    Time start_{}, last_{}, next_{}, sent_{};
    bool ready_{};
};

// The presenter owns the pending press. Game:Main alone can open the native jump window.
// A match is required before sending Circle: a rejected or late press must never become a roll.
class Leap {
public:
    using Time = std::int64_t;
    static constexpr Time MaxAge = 75'000'000;
    static constexpr Time Cooldown = 2'000'000'000;

    void Request(Time now) {
        // Reject early pulls before they can open a native jump window. Never queue one.
        if (pending_ || now <= 0 || (accepted_ && now - accepted_ < Cooldown)) return;
        pending_ = now;
        request_.store(now, std::memory_order_release);
    }

    void Cancel() {
        if (pending_) {
            pending_ = 0;
            request_.store(0, std::memory_order_release);
        }
    }

    // Game:Main, once per player update. Avoid a read-modify-write on idle frames.
    template <typename OpenWindow>
    void Service(Time now, OpenWindow open) {
        Time press = request_.load(std::memory_order_acquire);
        if (!press || now < press || !request_.compare_exchange_strong(press, 0)) return;
        if (now - press <= MaxAge && open()) {
            accepted_ns_.store(now, std::memory_order_relaxed);
            ready_.store(press, std::memory_order_release);
        }
    }

    bool Pending() const { return pending_ != 0; }

    // The game jumps on Circle release. Match the start of that jump, not
    // the current time, so the extra lift cannot expire halfway up the arc.
    void MarkLaunch(Time now) { launch_.store(now, std::memory_order_relaxed); }

    float JumpLift(Time started, float lift, float scale) const {
        const Time launch = launch_.load(std::memory_order_relaxed);
        if (launch <= 0 || started < launch || started - launch > 300'000'000 ||
            !(lift > 0.f && scale > 0.f)) return lift;
        return lift + std::min(lift * 0.12f, scale * 0.06f);
    }

    // The game samples movement just before servicing the press. Its preceding
    // "no window" reading is expected. A newer one means the jump was lost.
    bool Take(Time now, Time closed_ns = 0) {
        if (!Pending()) return false;
        if (now < pending_ || now - pending_ > MaxAge) {
            Cancel();
            return false;
        }
        if (ready_.load(std::memory_order_acquire) != pending_) return false;
        pending_ = 0;
        const Time accepted = accepted_ns_.load(std::memory_order_relaxed);
        if (closed_ns > accepted) return false;
        accepted_ = accepted;
        return true;
    }

    // Use the confirmation only until the next actual reading. During a sprint
    // wait for 391 to become 390, as for a normal sprint leap.
    int Window(int dash, int window, Time sample_ns) const {
        if (dash == 1 || sample_ns > accepted_) return window;
        return 1;
    }

private:
    std::atomic<Time> launch_{};
    Time accepted_{}; // presenter only
    Time pending_{}; // presenter only
    std::atomic<Time> request_{};
    std::atomic<Time> accepted_ns_{};
    std::atomic<Time> ready_{};
};

inline Leap leap;

} // namespace VR::BeastClaw
