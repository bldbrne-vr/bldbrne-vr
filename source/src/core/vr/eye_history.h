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

namespace VR::EyeHistory {
// DIBR's eye history when dibr_eye_taa is unset (-1): lighter than native's 0.85, the value the
// performance scan applies (Auto and a manual DIBR choice now get it too, 2026-10-21). Each DIBR
// eye is already a resampled crop of one centre frame, re-warped every refresh, so a heavy
// history smears it further. Never above the inherited weight (eye_taa=0 keeps it off).
inline constexpr float DibrDefault = 0.25f;
// Negative/non-finite values: unset (native inherits eye_taa / taa_eye_taa, DIBR DibrDefault).
inline float Override(float value) {
    return !std::isfinite(value) || value < 0.0f ? -1.0f : std::clamp(value, 0.0f, 0.9f);
}
// `upscaled`: DLSS / FSR reconstructed the DIBR centre (renderer_vulkan/vr_dibr_upscale.h). It
// is already anti-aliased over time, so unset dibr_eye_taa gives no eye history: a second history
// only softens the reconstruction and costs a pass per refresh (~0.1 ms on an RTX 5080).
inline float Weight(bool native_stereo, bool render_taa, float eye_taa,
                    float taa_eye_taa, float dibr_eye_taa, bool upscaled = false) {
    const float inherited = render_taa && taa_eye_taa >= 0.0f ? taa_eye_taa : eye_taa;
    if (native_stereo)
        return inherited;
    if (dibr_eye_taa >= 0.0f)
        return dibr_eye_taa;
    return upscaled ? 0.0f : std::min(DibrDefault, inherited);
}
} // namespace VR::EyeHistory
