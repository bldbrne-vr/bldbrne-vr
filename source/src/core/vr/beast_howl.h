// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <atomic>
#include <cstdint>

namespace VR::BeastClaw {

// The presenter owns the gesture. The pad reader only acknowledges the
// matching L2 report. A late read cannot acknowledge a subsequent squeeze.
// Positive = requested, negative = delivered, zero = idle.
class HowlReceipt {
public:
    using Time = std::int64_t;
    void Begin(Time start) { ticket_.store(start, std::memory_order_relaxed); }
    Time Pending() const {
        const auto ticket = ticket_.load(std::memory_order_relaxed);
        return ticket > 0 ? ticket : 0;
    }
    void Delivered(Time ticket) {
        if (ticket > 0) ticket_.compare_exchange_strong(ticket, -ticket, std::memory_order_relaxed);
    }
    bool Close(Time start) {
        return ticket_.exchange(0, std::memory_order_relaxed) == -start;
    }

private:
    std::atomic<Time> ticket_{};
};
inline HowlReceipt howl_receipt;

} // namespace VR::BeastClaw
