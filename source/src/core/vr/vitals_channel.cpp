// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#include <atomic>

#include "core/vr/inframe.h"
#include "core/vr/seqlock.h"
#include "core/vr/vitals_channel.h"

namespace VR::Vitals {

namespace {

SeqLock<Status> g_status;
std::atomic<std::int64_t> g_bullets_short_ns{0};
SeqLock<GaugeState> g_gauge;
std::atomic<std::int64_t> g_tip_requested_ns{0};
SeqLock<WatchTip> g_tip;
SeqLock<Beat> g_beat;

constexpr std::int64_t StaleNs = 1'000'000'000;

} // Anonymous namespace

void PublishStatus(const Status& status) {
    g_status.Store(status);
}

bool LatestStatus(Status& out) {
    return g_status.Load(out);
}

void NoteBulletsShort(std::int64_t steady_ns) {
    g_bullets_short_ns.store(steady_ns, std::memory_order_relaxed);
}

std::int64_t BulletsShortNs() {
    return g_bullets_short_ns.load(std::memory_order_relaxed);
}

void RequestWatchTip(std::int64_t now) {
    g_tip_requested_ns.store(now, std::memory_order_relaxed);
}

bool WatchTipRequested(std::int64_t now) {
    const auto request = g_tip_requested_ns.load(std::memory_order_relaxed);
    return request > 0 && now - request < WatchTipMaxAgeNs;
}

void PublishWatchTip(const WatchTip& tip) {
    g_tip.Store(tip);
}

bool LatestWatchTip(WatchTip& tip) {
    return g_tip.Load(tip, 2);
}

void PublishGauge(const GaugeState& state) {
    g_gauge.Store(state);
}

bool LatestGauge(GaugeState& out) {
    return g_gauge.Load(out);
}

void PublishBeat(const Beat& beat) {
    g_beat.Store(beat);
}

bool LatestBeat(Beat& out) {
    return g_beat.Load(out);
}

bool WristWorks(std::int64_t now_ns, const char** why, WristReading* reading) {
    const auto fail = [&](const char* reason) {
        if (why != nullptr) {
            *why = reason;
        }
        return false;
    };
    Status s{};
    if (!LatestStatus(s)) {
        return fail("no HP read yet");
    }
    if (!s.ok) {
        return fail("the HP / stamina / bullets read failed");
    }
    if (now_ns - s.steady_ns > StaleNs) {
        return fail("the HP read is stale (no player update for 1 s)");
    }
    if (!VR::InFrame::Available()) {
        return fail("the in-frame renderer cannot draw into the game's frame");
    }
    float ear_level = 0;
    std::int64_t lid_event_ns = 0;
    GaugeState g{};
    if (LatestGauge(g)) {
        const auto age = now_ns - g.tick_ns;
        if (age <= StaleNs && g.tick_ns - g.anchor_ns > StaleNs) {
            return fail("the hunter's left forearm (dummies 3, 153, 344) is not found");
        }
        // The camera hook can publish just after the presenter sampled its clock.
        if (reading && age >= -1'000'000 && age < 100'000'000 && g.tick_ns == g.anchor_ns) {
            ear_level = g.ear_level;
            lid_event_ns = g.lid_event_ns;
        }
    }
    if (reading) {
        reading->status = s;
        reading->ear_level = ear_level;
        reading->lid_event_ns = lid_event_ns;
    }
    if (why != nullptr) {
        *why = nullptr;
    }
    return true;
}

} // namespace VR::Vitals
