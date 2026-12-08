// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#include "core/vr/lever_audio.h"
#include "core/vr/seqlock.h"

namespace VR::LeverAudio {
namespace {
SeqLock<Frame> channel;
}

void PublishPull(std::int64_t now) {
    static Frame frame{}; // the game thread is the only writer
    ++frame.id;
    frame.ns = now;
    channel.Store(frame);
}

Frame Latest() {
    // A bounded seqlock read can overlap a publication: keep this thread's last good frame (a
    // reset id would replay the last pull).
    thread_local Frame frame{};
    channel.Load(frame, 4);
    return frame;
}

} // namespace VR::LeverAudio
