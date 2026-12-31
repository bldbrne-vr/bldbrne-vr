// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <memory>

#include "core/vr/watch_lid.h"

// The watch for what the hunter wears now (core/vr/wrist_watch.h), as a runtime model for the
// in-frame renderer. Built off the game's threads when the outfit changes; the last one stays
// until the next is ready.
namespace VR::Bloodborne::WatchModel {

struct Ready {
    int glove{-1}; // requested outfit, even for an unknown glove using a fallback watch
    int model{0}; // VR::Assets::GetModel's id
    WristWatch::V3 x, t, n; // the arm's frame, mm
    WristWatch::V3 face;    // the middle of the case's back
    std::array<WristWatch::V3, 2> number;
    WristWatch::Cover cover{};
    std::int16_t lid_indices{};
    float gauge_part{3.0f};
    float radius_m{}; // distance from the forearm axis after fitting
    float scale{1.0f};
    float number_scale{1.0f};
    WristWatch::V3 linen{1.0f, 1.0f, 1.0f};
    std::array<WristWatch::Tube, 2> tube{}; // health, stamina
};

// Any thread, every frame. nullptr: not built yet, or the data is damaged (Failed).
[[nodiscard]] std::shared_ptr<const Ready> For(int glove, int coat, bool male);
[[nodiscard]] bool Failed();

} // namespace VR::Bloodborne::WatchModel
