// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <utility>

namespace Input::FlatMouse {

// A count of the mouse turns either view by this much (radians), at flat_mouse_speed 1.
inline constexpr float RadPerCount = 0.055f * 0.017453292f;

// The SDL thread supplies relative counts. Only one consumer owns a movement: the first-person
// camera, the third-person one (Orbit), or the game's right stick (locked on, the Monocular).
enum class Route { Off, First, Orbit, Target };
enum class FirstPoll { Ready, WaitingForCamera, Blocked };
struct Delta {
    float x{}, y{};
};

class Motion {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;

    void Reset() {
        std::scoped_lock lock{mutex};
        Clear();
    }

    // Tab can route new events to first person before its first camera tick.
    // Only that handoff may keep a swipe while the camera is taking control.
    void BeginFirst(Time now) {
        std::scoped_lock lock{mutex};
        Clear();
        route = Route::First;
        handoff_until = now + Expiry;
    }

    void Add(Route to, float x, float y, Time now) {
        if (to == Route::Off || !std::isfinite(x) || !std::isfinite(y)) return;
        std::scoped_lock lock{mutex};
        if (route != to) Clear();
        ExpireHandoff(now);
        if (now - last_move > Expiry) pending = {};
        route = to;
        last_move = now;
        pending.x = std::clamp(pending.x + x, -4096.f, 4096.f);
        pending.y = std::clamp(pending.y + y, -4096.f, 4096.f);
    }

    // Relative displacement already includes elapsed time. Scaling by dt here would
    // make the same swipe turn twice as far at 60 Hz as at 120 Hz.
    Delta First(float sensitivity, bool invert, Time now, FirstPoll poll = FirstPoll::Ready) {
        std::scoped_lock lock{mutex};
        if (route != Route::First) return {};
        ExpireHandoff(now);
        if (poll == FirstPoll::WaitingForCamera && handoff_until != Time{}) return {};
        handoff_until = {};
        const auto d = std::exchange(pending, {});
        if (poll != FirstPoll::Ready || now - last_move > Expiry) return {};
        return {d.x * sensitivity, (invert ? d.y : -d.y) * sensitivity};
    }

    // The same for the game's third-person camera (its pitch: + = down).
    Delta Third(float sensitivity, bool invert, Time now) {
        std::scoped_lock lock{mutex};
        if (route != Route::Orbit) return {};
        // Lock-on can return to the stick in the same game step. Its first
        // poll must sample fresh counts, never replay a pre-orbit stick value.
        last_read = {};
        const auto d = std::exchange(pending, {});
        if (now - last_move > Expiry) return {};
        return {d.x * sensitivity, (invert ? -d.y : d.y) * sensitivity};
    }

    // Bloodborne owns camera collision, target selection and orbit speed here.
    // Only the first poll of an update consumes counts. Later motion belongs to
    // the next update. Check the live menu only if we would move the stick.
    template <typename Gameplay>
    Delta Stick(Route to, float sensitivity, bool invert, Time now, std::uint64_t frame,
                Gameplay gameplay) {
        std::scoped_lock lock{mutex};
        if (to != Route::Orbit && to != Route::Target) return {};
        // Tab resets the mouse before switching views. An orbit poll that started
        // before the switch must leave a new first-person swipe for the camera.
        if (route == Route::First && to == Route::Orbit) return {};
        if (route != to) {
            Clear();
            route = to;
        }
        if (frame != sampled_frame || last_read == Time{} || now - last_read > Expiry) {
            sampled_frame = frame;
            sample = Sample(sensitivity, invert, now);
        }
        if ((sample.x != 0 || sample.y != 0) && !gameplay()) {
            Clear();
            return {};
        }
        return sample;
    }

private:
    // A continuous stream of mouse events must not extend an expired handoff.
    void ExpireHandoff(Time now) {
        if (handoff_until != Time{} && now >= handoff_until) {
            handoff_until = {};
            pending = {};
        }
    }

    void Clear() {
        route = Route::Off;
        pending = sample = {};
        last_read = last_move = handoff_until = {};
    }

    Delta Sample(float sensitivity, bool invert, Time now) {
        const float dt = last_read == Time{} ? 1.f / 60
                                             : std::chrono::duration<float>(now - last_read).count();
        last_read = now;
        const auto d = std::exchange(pending, {});
        if (now - last_move > Expiry) return {};
        // Compensate for the stick's dead zone once along the swipe. Offsetting
        // each axis separately made a single stray count kick the camera sideways.
        // Counts are finite and bounded in Add. Idle polls need no square root.
        const float length_sq = d.x * d.x + d.y * d.y;
        if (!(length_sq > 0.f)) return {};
        const float length = std::sqrt(length_sq);
        const float full = 2400.f * std::clamp(dt, 1.f / 480, 1.f / 30);
        const float amount = std::min(1.f, length * sensitivity / full);
        const float scale = (0.20f + 0.80f * amount) / length;
        return {d.x * scale, (invert ? -d.y : d.y) * scale};
    }

    static constexpr auto Expiry = std::chrono::milliseconds(80);
    std::mutex mutex;
    Route route{};
    Delta pending{}, sample{};
    std::uint64_t sampled_frame{};
    Time last_read{}, last_move{}, handoff_until{};
};

inline Motion motion;

// The game's third-person camera turned by the mouse itself: the same angle a count at any speed
// and frame rate, and it stays where it was left. The game's own camera follows its angles on a
// spring and reads them back from where the spring is: a slow movement was lost and a flick came
// 60 ms late, so the caller also turns the camera's place by each step (Step::turn).
// With a controller used last it is the game's camera as ever: the stick, and its own slow turns
// after the hunter. Only the camera thread changes the orbit. The pad reads
// just the atomic timestamp through OwnsMouse().
class Orbit {
public:
    struct Angles {
        float yaw{}, pitch{}; // radians; + = right, + = down
    };
    struct Step {
        bool drive{};    // `angles` are the camera's from now on
        Angles angles{}; // ... and
        Angles turn{};   // what the mouse turned it by in this step
    };
    // The game moved it further than this by itself (a lamp, a death, a scene): from there on.
    static constexpr float JumpRad = 0.35f;

    // The camera is back after Tab. Start at the game's current angles, even
    // for a turn below JumpRad, without settling for time spent in first person.
    float BeginFrame(std::int64_t now_ns, bool handoff) {
        const auto previous = last_update_ns.load(std::memory_order_relaxed);
        last_update_ns.store(now_ns, std::memory_order_relaxed);
        if (handoff || previous == 0) {
            held = false;
            return 0.f;
        }
        return static_cast<float>(now_ns - previous) * 1e-9f;
    }

    void Release() {
        held = false;
        last_update_ns.store(0, std::memory_order_relaxed);
    }

    // Lock-on and aim hand the mouse back immediately. The timeout covers
    // a camera that stops updating without an explicit handoff.
    [[nodiscard]] bool OwnsMouse(std::int64_t now_ns) const {
        const auto last = last_update_ns.load(std::memory_order_relaxed);
        return last != 0 && now_ns - last < 100'000'000;
    }

    // `game`: its angles in this update. `game_turns`: it is turning behind the hunter (a lock-on
    // press with nobody there). `highest` (up, negative) and `lowest`: the game's own limits.
    Step Update(Angles game, Delta mouse, bool desktop, bool game_turns, float highest,
                float lowest) {
        if (!desktop || !std::isfinite(game.yaw) || !std::isfinite(game.pitch)) {
            held = false;
            return {};
        }
        if (!held || game_turns || std::abs(Wrap(game.yaw - now.yaw)) > JumpRad ||
            std::abs(game.pitch - now.pitch) > JumpRad) {
            now = game;
        }
        held = true;
        const float pitch = mouse.y == 0.f ? now.pitch : std::clamp(now.pitch + mouse.y, highest, lowest);
        const Angles turn{mouse.x, pitch - now.pitch};
        now = {Wrap(now.yaw + mouse.x), pitch};
        return {true, now, turn};
    }

    // How far round `pivot` the camera's `place` still has to go to be right behind the hunter at
    // `yaw`, taken in this update. The game's spring stops 10 degrees short: left alone, each
    // run to the side left the view turned by itself.
    static constexpr float SettleS = 0.05f;
    static float Settle(const std::array<float, 3>& place, const std::array<float, 3>& pivot,
                        float yaw, float dt) {
        const float x = pivot[0] - place[0], z = pivot[2] - place[2];
        if (!(x * x + z * z > 0.0025f) || !(dt > 0.f)) return 0.f;
        return Wrap(yaw - std::atan2(x, z)) * (1.f - std::exp(-std::min(dt, 0.1f) / SettleS));
    }

    // The camera's `place` taken round, up and over `pivot` (the hunter) with its angles.
    static void TurnAbout(std::array<float, 3>& place, const std::array<float, 3>& pivot, Angles by) {
        const float x = place[0] - pivot[0], y = place[1] - pivot[1], z = place[2] - pivot[2];
        const float flat = std::hypot(x, z);
        if (!(flat > 0.05f && flat < 50.f) || !std::isfinite(y)) return; // not behind him
        const float sy = std::sin(by.yaw), cy = std::cos(by.yaw);
        const float sp = std::sin(by.pitch), cp = std::cos(by.pitch);
        const float out = (flat * cp - y * sp) / flat;
        place = {pivot[0] + (x * cy + z * sy) * out, pivot[1] + y * cp + flat * sp,
                 pivot[2] + (z * cy - x * sy) * out};
    }

private:
    static float Wrap(float a) { return std::remainder(a, 6.2831853f); }
    std::atomic<std::int64_t> last_update_ns{0};
    bool held{};
    Angles now{};
};

// Which hands play: the keyboard and mouse, or a controller (the one used last).
inline std::atomic<bool> desktop_last{false};
inline Orbit third_person_orbit;
inline std::atomic<std::int64_t> recentre_ns{0}; // R3 last pressed, steady clock ns
inline std::int64_t NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// A disconnect clears the pad's physical state, but leaves emulator hotkeys
// and modifiers alone. Only republish pad buttons, touch contacts and axes.
inline void InvalidatePadOutputs(auto& outputs, std::uint32_t last_pad_button) {
    for (auto& out : outputs) {
        if (out.IsAxis() || out.button <= last_pad_button) {
            out.old_button_state = false;
            out.old_param = 0;
        }
    }
}

// The wheel cannot be held, so each click is one press of its button, long enough for the game's
// next pad read, with a pause after it. Clicks that come faster wait their turn: two within one
// press were a single one before.
class Wheel {
public:
    static constexpr int StepMs = 33, Most = 6; // of clicks waiting: a hard spin ends in 0.4 s
    enum class Do { Nothing, Press, Release };

    // Whole clicks, + away from you. Press: start one now, Step() after StepMs.
    Do Turn(int clicks) {
        if (clicks == 0) return Do::Nothing;
        if ((clicks > 0) != (waiting > 0)) waiting = 0; // turned back: the rest is dropped
        waiting = std::clamp(waiting + clicks, -Most, Most);
        return phase == Phase::Idle ? Next() : Do::Nothing;
    }
    // The timer of the press or pause with this serial ran out.
    Do Step(int of) {
        if (of != serial || phase == Phase::Idle) return Do::Nothing;
        ++serial;
        if (phase == Phase::Down) {
            phase = Phase::Pause;
            return Do::Release;
        }
        return Next();
    }
    void Reset() {
        waiting = 0;
        phase = Phase::Idle;
        ++serial; // a timer still running is not ours any more
    }
    [[nodiscard]] bool Up() const { return up; } // the press being made or let go
    [[nodiscard]] int Serial() const { return serial; }

private:
    enum class Phase { Idle, Down, Pause };
    Do Next() {
        if (waiting == 0) {
            phase = Phase::Idle;
            return Do::Nothing;
        }
        up = waiting > 0;
        waiting -= up ? 1 : -1;
        phase = Phase::Down;
        return Do::Press;
    }
    int waiting{}, serial{};
    Phase phase{};
    bool up{};
};

// Latch the modifier on mouse-down. Releasing Shift during a charge must not
// release R2 and start an R1 swing.
class Attack {
public:
    bool Heavy(bool down, bool shift) {
        if (down) heavy = shift;
        return down ? heavy : std::exchange(heavy, false);
    }
private:
    bool heavy{};
};

} // namespace Input::FlatMouse
