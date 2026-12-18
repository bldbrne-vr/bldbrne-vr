// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR
// (https://github.com/bldbrne-vr/bldbrne-vr). Licensed, at your option, under the GNU Affero
// General Public License v3.0 or later (LICENSES/AGPL-3.0-or-later.txt) or under the General
// Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep
// every copyright notice, credit Bldbrne-VR, and meet the conditions of the licence you choose.

#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include "core/vr/s1_dynamic_resolution.h"
#include "core/vr/vr_session.h"

namespace VR::NativeTurn {

// Developer overrides are fixed for the session. Both user settings can change live.
struct Options {
    Options(const char* warp, const char* turn, const char* motion)
        : allowed((!turn || *turn != '0') && (!motion || std::atoi(motion) > 0) &&
                  (!warp || *warp != '0')),
          force_warp(warp != nullptr), force_motion(motion != nullptr) {}

    bool Requested(const Settings& settings) const {
        // Snap mode wins even over a developer override. Lock-on can still
        // change yaw gradually while the stick is configured for snaps.
        return allowed && settings.snap_turn_deg.Load() == 0.0f &&
               (force_warp || settings.native_turn_warp.Load());
    }
    bool Enabled(const Settings& settings) const {
        return Requested(settings) && (force_motion || settings.late_warp_motion.Load());
    }

    bool allowed;
    bool force_warp;
    bool force_motion;
};

inline const Options& SessionOptions() {
    static const Options options{std::getenv("VR_NATIVE_WARP"), std::getenv("VR_NATIVE_TURN"),
                                 std::getenv("VR_LATE_MOTION")};
    return options;
}

// Published by the presenter even before the first on-demand pipeline creation.
inline std::atomic_bool live_available{false};

// At the composite the camera has its final perspective and render position.
// Earlier draws can see a record before those fields have been published.
inline bool CanCapture(const CameraRecord& r) {
    return r.driven && r.dibr && !r.menu && r.first_person && r.has_render_position &&
           r.world_scale > 0.0f;
}

struct DepthSpan {
    u32 offset, size;
};

// Keep absolute depth coordinates. A canted debug sample at UV 1 can read
// exactly the far edge of the active region, so convert that texel too.
inline DepthSpan DepthDispatch(u32 depth, u32 drop) {
    if (!depth || drop >= 100)
        return {};
    const u32 margin = S1Drs::Margin(depth, drop);
    return {margin, depth - 2 * margin + (margin != 0)};
}

// Colour has already been expanded from the central DRS region, and may also
// have been upscaled. Map the eye crop back to this capture's raw depth once.
inline DepthSpan DepthCrop(u32 depth, u32 colour, u32 offset, u32 size, u32 drop) {
    if (!depth || !colour || !size || offset >= colour || size > colour - offset || drop >= 100)
        return {};
    const u32 margin = S1Drs::Margin(depth, drop);
    const u32 active = depth - 2 * margin;
    const auto edge = [&](u32 x) { return u32((u64(x) * active + colour / 2) / colour); };
    const u32 first = edge(offset);
    return {margin + first, edge(offset + size) - first};
}

// Read the ring in place under its owner's lock. Only use fields that are already
// final when a camera record is published. Projection and bones can arrive later.
template <size_t N>
bool RecentTurn(const std::array<CameraRecord, N>& records, u64 id) {
    static_assert(N > 2);
    const auto& current = records[id % N];
    if (id < 2 || current.id != id || !current.driven || !current.dibr || current.menu)
        return false;
    // Include the extra update used by the presenter's fitted motion path.
    for (u32 i = 1; i <= 2 && id > i; ++i) {
        const auto& previous = records[(id - i) % N];
        if (previous.id != id - i || previous.space_serial != current.space_serial ||
            previous.turn_serial != current.turn_serial || !previous.driven ||
            !previous.dibr || previous.menu)
            break;
        if (std::abs(previous.base_yaw - current.base_yaw) >= 1e-5f)
            return true;
    }
    return false;
}

} // namespace VR::NativeTurn
