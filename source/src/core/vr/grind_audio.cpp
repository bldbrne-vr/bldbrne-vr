// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#include "core/vr/game_sounds.h"
#include "core/vr/grind_audio.h"
#include "core/vr/seqlock.h"

namespace VR::Grind {
namespace {
SeqLock<GrindFrame> channel;
} // namespace

void PublishGrind(const GrindFrame& frame) {
    channel.Store(frame);
}

GrindFrame LatestGrind() {
    GrindFrame frame{};
    channel.Load(frame, 4);
    return frame;
}

std::span<const char> GrindPcm() {
    return GameSounds::GrindLoop();
}

bool GrindReady() {
    return !GameSounds::GrindLoop().empty();
}

} // namespace VR::Grind
