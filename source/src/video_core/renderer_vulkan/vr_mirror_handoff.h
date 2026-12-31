// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>

namespace Vulkan {

// Only the draw submission can read the two scene layers. A later present,
// redraw or turn capture needs its own eyes, even when the mirror is throttled.
struct NativeEyeHandoff {
    bool ui_free;
    bool process;
    bool hold;
    bool spatial_probe;
    bool turn_capture;
    bool canted;
    bool flipped;
    bool screenshot;

    template <class Extent, class Crop>
    [[nodiscard]] constexpr bool CanUseScene(Extent scene, Extent limit,
                                             const std::array<Crop, 2>& crops) const {
        if (!ui_free || process || hold || spatial_probe || turn_capture || canted || flipped ||
            screenshot || !scene.width || !scene.height || scene.width > limit.width ||
            scene.height > limit.height) {
            return false;
        }
        for (const auto& eye : crops) {
            if (eye.rect.offset.x || eye.rect.offset.y || eye.rect.extent != scene) {
                return false;
            }
        }
        return true;
    }
};

// Only VideoOut's flip thread reads or writes this. On a shared graphics queue we
// cannot release the submit lock during present. Limit future optional attempts
// instead, before acquiring an image that would have to be presented.
class SharedPresentBackoff {
public:
    using Clock = std::chrono::steady_clock;

    [[nodiscard]] bool Ready(Clock::time_point now) const {
        return delay.count() == 0 || now >= retry_at;
    }

    void Observe(Clock::time_point start, Clock::time_point end) {
        using namespace std::chrono_literals;
        if (end - start < 8ms) {
            return; // Normal cadence resumes as soon as the delay expires.
        }
        // A second stall within half a second of resuming also counts if some
        // presents were fast in between. Forget the penalty after a quiet period.
        if (retry_at != Clock::time_point{} && start - retry_at <= 500ms) {
            delay = delay == 0ms ? 125ms : std::min(delay * 2, 2000ms);
        } else {
            delay = 0ms;
        }
        retry_at = end + delay;
    }

private:
    Clock::time_point retry_at{};
    std::chrono::milliseconds delay{};
};

// Single producer (VideoOut's flip thread), single consumer (desktop present queue).
// One outstanding job and no backlog: present the acquired image and/or fetch the next one.
// An image drawn for the window must be presented: discard later mirror frames BEFORE
// acquiring an image or signalling a semaphore.
class MirrorHandoff {
public:
    [[nodiscard]] bool Busy() const {
        return state.load(std::memory_order_acquire) == State::Present;
    }

    // Only with Busy() false: after submitting the acquired desktop image, or for a new one.
    void Request() {
        state.store(State::Present, std::memory_order_release);
        state.notify_one();
    }

    // Mandatory desktop work and teardown only. Never wait with a Vulkan queue locked.
    void Drain() const {
        state.wait(State::Present, std::memory_order_acquire);
    }

    // The producer has stopped. Finish the last present before telling the worker to exit.
    void Stop() {
        Drain();
        state.store(State::Stop, std::memory_order_release);
        state.notify_one();
    }

    template <class Present>
    void Run(Present present) {
        for (;;) {
            state.wait(State::Idle, std::memory_order_acquire);
            if (state.load(std::memory_order_relaxed) == State::Stop) {
                // A new worker may start after this one has been joined.
                state.store(State::Idle, std::memory_order_relaxed);
                return;
            }
            present();
            // Publish the advanced semaphore index and any pending swapchain rebuild.
            state.store(State::Idle, std::memory_order_release);
            state.notify_one();
        }
    }

private:
    enum class State : std::uint32_t { Idle, Present, Stop };
    std::atomic<State> state{State::Idle};
};

} // namespace Vulkan
