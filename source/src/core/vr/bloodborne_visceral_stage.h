// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include "common/types.h"
#include "core/vr/grab_camera.h"

namespace VR::Bloodborne {
void InstallVisceralStage(VAddr base, u64 size);
bool VisceralStageEnabled();
// Called on either side of the native TryThrowAll call, before it can move the pair.
u64 BeginVisceralStage(u8* player);
void ConfirmVisceralStage(u64 token, bool accepted);
void UpdateVisceralStage(u8* player, u8* victim, bool owns_camera, bool cancelled, s64 now);
bool VisceralStagePlacement(s64 now, float scale, GrabCamera::ThrowPlacement& out);
void TraceVisceralCamera(u64 record, const float* position, const float* tracked_offset);
void TraceVisceralDraw(u64 record, const float* expected, const float* actual, const float* scene);
void TraceVisceralView(const char* kind, u64 record, const float* expected, const float* actual);
// VR_VISCERAL_STAGE_TRACE: callers skip building trace-only data when it is off.
bool VisceralTraceOn();
} // namespace VR::Bloodborne
