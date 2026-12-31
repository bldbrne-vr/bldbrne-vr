// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <atomic>

namespace VR {

// The in-headset pages can change these while the camera, draw and XR
// threads read them. Copy the value when taking a settings snapshot.
template <typename T>
struct LiveValue {
    constexpr explicit LiveValue(T initial) : value(initial) {}
    LiveValue(const LiveValue& other) : value(other.Load()) {}
    LiveValue& operator=(const LiveValue& other) {
        Store(other.Load());
        return *this;
    }
    T Load() const {
        return value.load(std::memory_order_relaxed);
    }
    void Store(T next) {
        value.store(next, std::memory_order_relaxed);
    }

private:
    std::atomic<T> value;
};

} // namespace VR
