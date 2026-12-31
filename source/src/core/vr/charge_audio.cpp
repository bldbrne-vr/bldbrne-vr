// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#include "core/vr/charge_audio.h"
#include "core/vr/seqlock.h"

namespace VR::ChargeAudio {
namespace {
SeqLock<ClipAudio::Frame> ready;
} // namespace

void Play(std::int64_t now, Cue cue) {
    static ClipAudio::Frame frame{}; // the presenter's frame thread is the only writer
    ++frame.id;
    frame.ns = now;
    frame.state = ClipAudio::PlayOut;
    // A shorter, higher chime for the claw's much earlier heavy threshold.
    frame.pitch = cue == Cue::ClawHeavy ? 1.45f : 1.0f;
    frame.volume = cue == Cue::ClawHeavy ? 0.425f : 1.0f;
    ready.Store(frame);
}

ClipAudio::Frame Latest() {
    // A bounded seqlock read can overlap a publication: keep this thread's last good frame (a
    // reset id would replay the last start).
    thread_local ClipAudio::Frame frame{};
    ready.Load(frame, 4);
    return frame;
}

} // namespace VR::ChargeAudio
