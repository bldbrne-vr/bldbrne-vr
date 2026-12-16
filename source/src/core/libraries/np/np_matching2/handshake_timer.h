// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <chrono>

namespace Libraries::Np::NpMatching2 {

// A pending handshake has one budget, independent of sends and duplicate offers.
struct HandshakeTimer {
    using Time = std::chrono::steady_clock::time_point;
    Time deadline{};
    Time last_send{};

    void Start(Time now) {
        if (deadline == Time{})
            deadline = now + std::chrono::seconds(10);
    }
    bool Expired(Time now) const {
        return deadline != Time{} && now >= deadline;
    }
    bool RetryDue(Time now) const {
        return last_send == Time{} || now - last_send >= std::chrono::milliseconds(350);
    }
};

} // namespace Libraries::Np::NpMatching2
