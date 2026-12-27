// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>

#include "common/types.h"
#include "core/vr/coop_pose.h"
#include "core/vr/page_pad.h"

namespace VR::FlatAssist {

constexpr float ReachM = 2.0f;
constexpr s64 TapNs = 350'000'000;
constexpr s64 HoldNs = 1'250'000'000;
constexpr s64 FreshNs = 250'000'000;

enum class Input { Unavailable, Cancel, Motion, Released, Held };
enum class Result { None, Sent, Empty, Denied };

// The nearest actor and its bound room member must agree. A different player's death
// or a report left over from the same endpoint's previous admission is insufficient.
inline bool ConfirmedDown(std::span<const Coop::SeamlessSeen> reports, u64 endpoint,
                          s64 admitted, s64 now) {
    return std::any_of(reports.begin(), reports.end(), [&](const auto& s) {
        return s.on && s.dead && !s.boss && ((static_cast<u64>(s.addr) << 16) | s.port) == endpoint &&
               s.at_ns >= admitted && s.at_ns <= now && now - s.at_ns < 3'000'000'000;
    });
}

// The same report, but he says he is up: his last word, a second old at most (they come twice a
// second; an older one may be from before his death). No fresh word of his: neither.
inline bool ConfirmedUp(std::span<const Coop::SeamlessSeen> reports, u64 endpoint, s64 admitted, s64 now) {
    return std::any_of(reports.begin(), reports.end(), [&](const auto& s) {
        return s.on && !s.dead && ((static_cast<u64>(s.addr) << 16) | s.port) == endpoint &&
               s.at_ns >= admitted && s.at_ns <= now && now - s.at_ns < 1'000'000'000;
    });
}

inline s64 Now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

// A roll or left-stick movement disqualifies an assist, but a short tap
// can still heal. Other actions and menus cancel the whole gesture.
constexpr Input ReadPad(bool available, u32 buttons, const std::array<int, 6>& axes) {
    if (!available) {
        return Input::Unavailable;
    }
    if ((buttons & ~(PagePad::Bit::Triangle | PagePad::Bit::Circle)) ||
        axes[4] > 16 || axes[5] > 16)
        return Input::Cancel;
    if ((buttons & PagePad::Bit::Circle) || axes[0] < 104 || axes[0] > 152 ||
        axes[1] < 104 || axes[1] > 152)
        return Input::Motion;
    return buttons ? Input::Held : Input::Released;
}

struct View {
    Result result{};
    float progress{};
    bool release{};
};

// Capture at a physical rising edge, before the controller queues its reports.
// Once captured, the controller hides that press until physical release even
// if the offer disappears. Only a clean short release can create a native tap.
class Channel {
public:
    [[nodiscard]] bool Press(s64 now) {
        std::lock_guard lock(mutex);
        if (!armed || !token || !Fresh(now, offered) || !Fresh(now, sampled)) {
            return false;
        }
        armed = false;
        start = now;
        tap_only = false;
        tap = 0;
        feedback_until = 0;
        return true;
    }

    void Release(s64 now, u64 report_time) {
        std::lock_guard lock(mutex);
        if (start && now >= start && (!token || Fresh(now, offered)) && Fresh(now, sampled)) {
            if (now - start < TapNs) {
                tap = now;
                tap_report_time = report_time;
            } else if (!tap_only && now - start >= HoldNs) {
                // Release between the threshold and the next pose tick.
                completed = now;
            }
        }
        start = 0;
    }

    // Controller events can begin and end between two game reads.
    void Interrupt(Input input) {
        if (input == Input::Motion) {
            std::lock_guard lock(mutex);
            tap_only = true;
        } else if (input == Input::Cancel) {
            Cancel();
        }
    }

    void Cancel() {
        std::lock_guard lock(mutex);
        Reset();
        reading.store(token != 0, std::memory_order_relaxed);
    }

    // Read once per batch from the current physical layer, never replay queued
    // history as new gestures. Keep a tap across empty reads for at most FreshNs.
    [[nodiscard]] bool Sample(Input input, s64 now, bool have_report, u64 newest_report = 0) {
        std::lock_guard lock(mutex);
        // Once the player released a clean tap it belongs to them, even if their
        // ally gets up or they start moving. Never carry it into a menu or a new press.
        if (input == Input::Unavailable || !Fresh(now, sampled) ||
            (tap && (input == Input::Held || !Fresh(now, tap)))) {
            Reset();
        } else if ((token && !Fresh(now, offered)) || input == Input::Cancel) {
            CancelHold();
        } else if (input == Input::Motion) {
            tap_only = true;
            completed = 0;
        }
        if (tap_only && start && now - start >= TapNs)
            CancelHold();
        sampled = now;
        armed = token && Fresh(now, offered) && input == Input::Released && !start && !completed;
        // Single reads don't drain controller history. A later partial batch can
        // contain only reports that predate the release. Wait for its timestamp.
        const bool send = tap && have_report && newest_report >= tap_report_time;
        if (send) {
            tap = 0;
        }
        reading.store(token || start || tap, std::memory_order_relaxed);
        return send;
    }

    [[nodiscard]] bool Offer(u64 target, s64 now) {
        std::lock_guard lock(mutex);
        if (target != token || (token && !Fresh(now, offered))) {
            // Losing the target cancels only the assist. Keep sampling a short
            // press until release, but never transfer its hold to another hunter.
            if (start && now >= start && now - start < TapNs && (!token || Fresh(now, offered))) {
                tap_only = true;
                armed = false;
            } else {
                CancelHold();
            }
            token = target;
            reading.store(token || start || tap, std::memory_order_relaxed);
        }
        offered = now;
        visible_until.store(std::max(feedback_until, token ? now + FreshNs : s64{}));
        if (((start || completed) && now >= sampled && !Fresh(now, sampled)) ||
            (completed && now > completed + FreshNs)) {
            Reset();
        }
        if ((completed && Fresh(now, completed)) ||
            (!tap_only && start && sampled - start >= HoldNs && now >= sampled)) {
            Reset();
            return true;
        }
        return false;
    }

    void Finish(Result result, s64 now) {
        std::lock_guard lock(mutex);
        feedback = result;
        feedback_until = now + 1'500'000'000;
        visible_until.store(feedback_until);
        Reset();
    }

    [[nodiscard]] bool Visible(s64 now) const {
        return now < visible_until.load(std::memory_order_relaxed);
    }

    [[nodiscard]] bool WantsPad() const {
        return reading.load(std::memory_order_relaxed);
    }

    [[nodiscard]] View Display(s64 now) const {
        std::lock_guard lock(mutex);
        if (now < feedback_until) {
            return {feedback};
        }
        return {Result::None, start && !tap_only ? std::clamp(float(now - start) / HoldNs, 0.f, 1.f) : 0.f,
                !armed && !start};
    }

private:
    static bool Fresh(s64 now, s64 at) {
        return now >= at && now - at <= FreshNs;
    }

    void CancelHold() {
        armed = false;
        start = completed = 0;
    }

    void Reset() {
        CancelHold();
        tap = 0;
    }

    mutable std::mutex mutex;
    std::atomic<bool> reading{};
    std::atomic<s64> visible_until{};
    u64 token{};
    u64 tap_report_time{}; // guest process time, as in scePadRead
    s64 offered{}, sampled{}, start{}, tap{}, completed{}, feedback_until{};
    bool armed{}, tap_only{};
    Result feedback{};
};

inline Channel channel;

// The controller owns this latch, separate from the offer. Only release (or
// disconnect) may unmask a captured physical press. Synthetic input passes through.
inline bool PhysicalTriangle(Channel& target, bool& captured, bool pressed, bool was_pressed,
                             bool injected, s64 now, u64 report_time = 0) {
    if (pressed && !was_pressed && !injected) {
        captured = target.Press(now);
    }
    if (!pressed && captured) {
        target.Release(now, report_time);
        captured = false;
    }
    return injected || (pressed && !captured);
}

// No queued report is edited until the read is returned to the game. A tap
// appears on exactly the last sample, regardless of how much history was read.
template <class Report>
void Deliver(Channel& target, Input input, s64 now, Report* reports, int count) {
    if (target.Sample(input, now, count > 0, count > 0 ? reports[count - 1].timestamp : 0)) {
        reports[count - 1].buttons |= static_cast<decltype(Report::buttons)>(PagePad::Bit::Triangle);
    }
}

} // namespace VR::FlatAssist
