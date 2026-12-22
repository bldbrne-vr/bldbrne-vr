// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#include <array>
#include <atomic>
#include "core/vr/item_audio.h"
#include "core/vr/seqlock.h"

namespace VR::ItemAudio {
namespace {
std::array<SeqLock<ClipAudio::Frame>, ClipCount> channels;
}

void Play(Clip clip, std::int64_t now, float volume, float pitch) {
    if (clip >= ClipCount) {
        return;
    }
    // The game and render threads can request the same clip (e.g. a slap and
    // an item splash). Coalesce simultaneous starts without blocking either
    // producer. Each sequence lock still has only one writer at a time.
    static std::array<std::atomic_flag, ClipCount> writing{};
    if (writing[clip].test_and_set(std::memory_order_acquire)) return;
    static std::array<ClipAudio::Frame, ClipCount> frames{};
    auto& frame = frames[clip];
    ++frame.id;
    frame.ns = now;
    frame.state = ClipAudio::PlayOut;
    frame.volume = volume;
    frame.pitch = pitch;
    channels[clip].Store(frame);
    writing[clip].clear(std::memory_order_release);
}

ClipAudio::Frame Latest(Clip clip) {
    // A bounded seqlock read can overlap a publication: keep this thread's last good frame (a
    // reset id would replay the last start).
    thread_local std::array<ClipAudio::Frame, ClipCount> frames{};
    if (clip >= ClipCount) {
        return {};
    }
    channels[clip].Load(frames[clip], 4);
    return frames[clip];
}

} // namespace VR::ItemAudio
