// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <optional>

// Friends messages and UDP relay requests use the same estimate of network time.
// Local leases, retry budgets and timeouts must not move when this estimate changes.
namespace Libraries::Net::RelayClock {

inline constexpr std::int64_t Tolerance = 10; // s (the relay allows 30)

enum class Sample { Open, Keepalive, PublishReply };

// Per relay, reset when its HTTP stream closes. A POST can finish before the
// next stream opens, but cannot establish a clock on its own.
struct Stream {
    std::int64_t requested_ms = 0;

    struct Reading {
        std::int64_t relay_s;
        std::int64_t steady_ms;
        std::optional<std::int64_t> previous_origin_ms;

        std::int64_t Origin() const {
            return relay_s * 1000 - steady_ms;
        }

        bool Confirms(const Reading& earlier, std::int64_t requested_ms) const {
            // Reject duplicates and events buffered together. Allow two seconds
            // for timestamp rounding and jitter. A reconnect can also recover
            // the measured delay of its opening response.
            const auto gain_ms = Origin() - earlier.Origin();
            const auto recovered_ms = previous_origin_ms ? earlier.steady_ms - requested_ms : 0;
            return steady_ms - earlier.steady_ms >= 500 && relay_s > earlier.relay_s &&
                   gain_ms >= -2000 && gain_ms <= std::max<std::int64_t>(2000, recovered_ms + 1000);
        }
    };
    std::optional<Reading> pending;
    bool opened = false;
    std::int64_t reply_ms = 0;
    std::int64_t reply_origin_ms = 0;

    bool NeedsReply() const {
        return !opened || pending.has_value();
    }
};

// Project the best timestamp forward with steady time. A delayed keepalive
// cannot wind it back, even if the PC clock was just set.
class Estimate {
public:
    std::optional<std::int64_t> Observe(Stream& stream, std::int64_t system_s,
                                        std::int64_t steady_ms, std::int64_t relay_s,
                                        Sample sample) {
        // Ignore invalid epochs, including millisecond timestamps in a seconds field.
        if (relay_s < 1'600'000'000 || relay_s > 4'000'000'000)
            return {};
        const Stream::Reading reading{relay_s, steady_ms, origin_ms};
        const auto origin = reading.Origin();
        const bool conflict = origin_ms && std::abs(origin - *origin_ms) >= Tolerance * 1000;
        if (sample == Sample::Open ||
            (stream.pending && stream.pending->previous_origin_ms != origin_ms))
            stream.pending.reset();
        if (sample == Sample::PublishReply) {
            if (!stream.NeedsReply())
                return {};
            stream.reply_ms = steady_ms;
            stream.reply_origin_ms = origin;
            if (!stream.opened)
                return {};
        } else if (sample == Sample::Open) {
            stream.opened = true;
            const auto elapsed_ms = steady_ms - stream.requested_ms;
            const bool slow = elapsed_ms >= Tolerance * 1000;
            // The server generated "open" after the request started. If the
            // difference fits the round trip (plus timestamp rounding), keep
            // the existing clock. Otherwise a slow reply needs confirmation.
            if (slow && (!origin_ms || conflict)) {
                if (!origin_ms || origin > *origin_ms || *origin_ms - origin > elapsed_ms + 1000)
                    stream.pending = reading;
            } else if (conflict && std::abs(relay_s - system_s) >= Tolerance) {
                stream.pending = reading;
            } else if (!origin_ms || conflict || origin > *origin_ms) {
                origin_ms = origin;
            }
        } else if (stream.pending) {
            // Seconds-resolution timestamps must advance in step with steady
            // time. A delayed open can be followed by two fresh keepalives.
            if (reading.Confirms(*stream.pending, stream.requested_ms)) {
                origin_ms = std::max(stream.pending->Origin(), origin);
                stream.pending.reset();
            } else if (!origin_ms) {
                stream.pending = reading;
            } else if (!conflict) {
                stream.pending.reset();
            }
        } else if (origin_ms && !conflict && origin > *origin_ms) {
            origin_ms = origin;
        }
        // Independent requests can arrive in either order. Only a recent reply
        // agreeing with the provisional time can replace the next keepalive.
        if (sample != Sample::Keepalive && stream.pending && stream.reply_ms &&
            std::abs(stream.pending->steady_ms - stream.reply_ms) <= 20'000 &&
            std::abs(stream.pending->Origin() - stream.reply_origin_ms) <= 2000) {
            origin_ms = std::max(stream.pending->Origin(), stream.reply_origin_ms);
            stream.pending.reset();
        } else if (sample == Sample::PublishReply) {
            return {};
        }
        if (!origin_ms)
            return {};
        return (*origin_ms + steady_ms) / 1000 - system_s;
    }

private:
    std::optional<std::int64_t> origin_ms;
};

// What to add to the PC's clock: nothing while it is within `Tolerance`.
inline std::int64_t Correction(std::int64_t best) {
    return best >= Tolerance || best <= -Tolerance ? best : 0;
}

inline std::atomic<std::int64_t> correction_s{0};

// (TEST VR_COOP_TEST_CLOCK_SKEW=<s>: this copy's clock reads so many seconds wrong.)
inline std::int64_t TestSkew() {
    static const std::int64_t skew = [] {
        const char* const v = std::getenv("VR_COOP_TEST_CLOCK_SKEW");
        return v ? std::clamp<std::int64_t>(std::atoll(v), -31536000, 31536000) : 0;
    }();
    return skew;
}

inline std::int64_t SystemSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
               .count() + TestSkew();
}

inline std::int64_t Seconds() {
    return SystemSeconds() + correction_s.load(std::memory_order_relaxed);
}

// Only translate values crossing the wire. The local millisecond clock also drives
// leases and must remain in its original time base.
inline std::int64_t MessageTime(std::int64_t local_ms) {
    return local_ms + (TestSkew() + correction_s.load(std::memory_order_relaxed)) * 1000;
}

constexpr bool Fresh(std::int64_t stamp_ms, std::int64_t now_ms) {
    return stamp_ms >= now_ms - 120'000 && stamp_ms <= now_ms + 120'000;
}

} // namespace Libraries::Net::RelayClock
