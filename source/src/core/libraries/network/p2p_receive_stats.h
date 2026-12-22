// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <array>
#include <atomic>
#include <string>

#include "common/types.h"

namespace Libraries::Net::Receive {

// Receives have one writer. Sends can originate on several threads.
// Fixed slots avoid allocation and unbounded logging on socket errors.
struct Family {
    struct Error {
        std::atomic<int> code{};
        std::atomic<u64> count{};
    };
    std::array<Error, 8> errors{};
    std::atomic<u64> datagrams{}, overflow{};

    bool RecordError(int code) {
        for (auto& error : errors) {
            int existing = 0;
            if (error.code.compare_exchange_strong(existing, code, std::memory_order_relaxed) ||
                existing == code)
                return error.count.fetch_add(1, std::memory_order_release) == 0;
        }
        overflow.fetch_add(1, std::memory_order_relaxed);
        return false;
    }

    struct Sample {
        u64 datagrams{}, overflow{};
        std::array<u64, 8> counts{};
        std::array<int, 8> codes{};

        std::string ErrorsSince(const Sample& start) const {
            std::string text;
            const auto append = [&](const std::string& label, u64 delta) {
                if (delta) {
                    if (!text.empty())
                        text += ", ";
                    text += label + " x" + std::to_string(delta);
                }
            };
            for (size_t i = 0; i < counts.size(); ++i)
                append(codes[i] == -1 ? "short send" : codes[i] == -2 ? "no socket" :
                       std::to_string(codes[i]), counts[i] - start.counts[i]);
            append("other", overflow - start.overflow);
            return text.empty() ? "none" : text;
        }
    };

    Sample Snapshot() const {
        Sample sample{datagrams.load(), overflow.load()};
        for (size_t i = 0; i < errors.size(); ++i) {
            sample.counts[i] = errors[i].count.load();
            sample.codes[i] = errors[i].code.load();
        }
        return sample;
    }
};

// Only applied to raw discovery traffic. Exclude ordinary server STUN,
// firewall primers and framed game traffic.
struct Sends {
    Family probes, challenges, replies;

    Family* Classify(const u8* bytes, size_t length) {
        if (!bytes)
            return nullptr;
        if (length == 32 && bytes[20] == 0xc0 && bytes[21] == 0xbb)
            return &probes;
        if (length == 44 && bytes[20] == 0xc0 && bytes[21] == 0xbc)
            return bytes[24] ? &replies : &challenges;
        return nullptr;
    }

    struct Sample {
        Family::Sample probes, challenges, replies;
    };
    Sample Snapshot() const {
        return {probes.Snapshot(), challenges.Snapshot(), replies.Snapshot()};
    }
};

inline Sends direct_sends;

struct Stats {
    Family ipv4, ipv6;
    std::atomic<u64> malformed{}, unbound{}, stalled{}, stalled_ms{};

    // Time between poll iterations includes OS scheduling and packet handlers.
    // The normal idle wait is at most 8 ms before OS scheduling delays.
    void Gap(s64 ms) {
        if (ms >= 50) {
            ++stalled;
            stalled_ms += static_cast<u64>(ms);
        }
    }

    struct Sample {
        Family::Sample ipv4, ipv6;
        u64 malformed, unbound, stalled, stalled_ms;
    };

    Sample Snapshot() const {
        return {ipv4.Snapshot(), ipv6.Snapshot(), malformed.load(), unbound.load(),
                stalled.load(), stalled_ms.load()};
    }

    // Read the OS error before polling the other socket. On success leave
    // 'six' set to the family that actually supplied the datagram.
    template <class Read, class LastError, class Retryable, class Warn>
    auto Poll(bool dual, bool& six, Read read, LastError last_error, Retryable retryable,
              Warn warn) {
        const auto once = [&] {
            const auto n = read(six);
            if (n < 0) {
                const int code = last_error();
                if (!retryable(code) && (six ? ipv6 : ipv4).RecordError(code))
                    warn(six, code);
            } else {
                (six ? ipv6 : ipv4).datagrams.fetch_add(1, std::memory_order_relaxed);
            }
            return n;
        };
        auto n = once();
        if (n < 0 && dual) {
            six = !six;
            n = once();
        }
        return n;
    }
};

inline Stats socket_stats;

} // namespace Libraries::Net::Receive
