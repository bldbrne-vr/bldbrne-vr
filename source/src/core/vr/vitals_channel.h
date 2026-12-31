// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "core/vr/vitals.h"

// Immersive vitals across threads (single-writer seqlocks, core/vr/seqlock.h):
//  - the hunter's HP, stamina and bullets, read by site A every main-player update
//    (bloodborne_vitals.cpp VitalsSiteA);
//  - the Blood Gauge's state from the render-camera hook (VitalsRenderTick): whether it found
//    the hunter's left forearm, and what it shows;
//  - the last HP lost (the heartbeat's mute timer).
namespace VR::Vitals {

// Site A only.
void PublishStatus(const Status& status);
// Any thread. False before the first status.
bool LatestStatus(Status& out);

// A hunter tool refused for want of bullets (the presenter, VR::Quick::Output::no_bullets) at
// `steady_ns`: the wrist's counter flashes red (VitalsRenderTick). Any thread; 0: never.
void NoteBulletsShort(std::int64_t steady_ns);
std::int64_t BulletsShortNs();

// A short-lived hint from the camera. The pose hook never waits for a gauge snapshot.
inline constexpr std::int64_t WatchTipMaxAgeNs = 65'000'000;
void RequestWatchTip(std::int64_t now);
bool WatchTipRequested(std::int64_t now);

// From the pose hook, only when an empty right hand approaches a pocket watch.
struct WatchTip {
    std::int64_t ns{};
    std::int64_t since{}; // first sample since losing tracking or using the hand
    std::uint32_t space{};
    float x{}, y{}, z{}; // world position of the index pad
};
void PublishWatchTip(const WatchTip& tip);
bool LatestWatchTip(WatchTip& tip);

struct GaugeState {
    std::int64_t tick_ns{0};   // the render tick's last run for a driven first-person frame
    std::int64_t anchor_ns{0}; // ... and the last one that found the forearm's dummies
    std::int64_t drawn_ns{0};  // ... and the last one that submitted the gauge (on the frame)
    float radius_m{0.0f};      // the fitted radius (the plate's apex from the forearm's axis)
    float ear_level{0.0f};     // signed proximity of the watch face to the nearer ear
    std::int64_t lid_event_ns{}; // positive closed, negative opened, zero untouched
    std::uint64_t fits{0};     // depth measurements taken
};

// Render-camera hook only.
void PublishGauge(const GaugeState& state);
// Any thread. False before the first one.
bool LatestGauge(GaugeState& out);

// The presenter drives the haptic clock. The watch brightens over one beat and
// dims over the next, even when the heart rate changes between beats.
struct Beat {
    std::int64_t beat_ns{0}; // the last beat (0: not beating)
    float bpm{0.0f};
    bool rising{false};

    static Beat FromHeartbeat(const Heartbeat& heart, std::int64_t now_ns) {
        if (!heart.beating) {
            return {};
        }
        const auto elapsed_ns = static_cast<std::int64_t>(heart.since_beat_s * 1e9f);
        return {now_ns - elapsed_ns, heart.bpm, (heart.beats & 1u) != 0};
    }

    [[nodiscard]] float WatchPulse(std::int64_t now_ns) const {
        if (beat_ns == 0) {
            return 0.0f;
        }
        // A camera sample can slightly predate the latest beat. Clamp it to the
        // start of this half-cycle. If updates stop, the pulse still fades out.
        const float elapsed = std::max(0.0f, static_cast<float>(now_ns - beat_ns));
        const float phase = elapsed * (bpm * (1e-9f / 60.0f));
        const float peak = rising ? 1.0f : 0.0f;
        const float t = std::max(0.0f, 1.0f - std::abs(phase - peak));
        return t * t * (3.0f - 2.0f * t);
    }
};
void PublishBeat(const Beat& beat);
bool LatestBeat(Beat& out);

// The validated status can also drive the heartbeat and colour effects this frame.
// Audio requires a fresh watch pose, even for an off-screen wrist.
struct WristReading {
    Status status{};
    float ear_level{};
    std::int64_t lid_event_ns{};
};

// Whether the wrist mode works now (else the presenter shows the game's HP cluster as in the
// classic mode): the status read and fresh (1 s) and the gauge anchored within 1 s of the render
// tick's last run. `why` names the first thing missing (a static string), nullptr when it works.
// On success, returns the status checked here and the current ear level in `reading`.
bool WristWorks(std::int64_t now_ns, const char** why = nullptr, WristReading* reading = nullptr);

} // namespace VR::Vitals
