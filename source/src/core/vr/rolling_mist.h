// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <atomic>

// vr.ini rolling_mist (1): the rolling ground mist of the Forbidden Woods and the Hunter's Dream
// and Hemwick's low ribbons; 0: the still mist from before 2026-11-29. Put here once at start
// (core/vr/vr_session.cpp PublishFrameSettings, before any shader is built) and read by the fog
// passes (shader_recompiler/ir/passes/air_light.h Mist::RollingFog), which know nothing of the
// settings. The fog grid's shader is built with it, so a change takes the next start.
namespace VR {
inline std::atomic<bool>& RollingMistSetting() {
    static std::atomic<bool> on{true};
    return on;
}
} // namespace VR
