// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

namespace Vulkan {

class Instance;
class Scheduler;

// VR_GPU_TIMING=1 (profiling): the GPU time of the game's frames. Every command buffer of the
// scheduler that presents (the draw scheduler) gets a timestamp at its start and its end; the
// buffers submitted between two flips are one game frame, whose GPU busy time (the union of the
// buffers' spans) and span (first start -> last end) are logged every 300 frames as the
// `VR gpu frame:` line. Off (the default): nothing is recorded.
//
// Called by Presenter::PrepareFrame after the flip's submission: the first call picks the
// scheduler and creates the query pool, each later one ends a game frame and reads the finished
// timestamps (never waits for the GPU).
void GpuFrameTimerMark(Scheduler& scheduler, const Instance& instance);

// The last game frame read back: its GPU busy time (ms; -1 before the first), and how many frames
// have been read so far (`frames`, when given). The lamp shadows' trace dial (light_shadow.h
// SceneMaps::Dial, with the shadow mask) turns the timer on without VR_GPU_TIMING; the `VR gpu
// frame:` lines stay VR_GPU_TIMING's.
float LastGpuFrameMs(unsigned* frames = nullptr);

} // namespace Vulkan
