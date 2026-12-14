// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>

#include "core/vr/keyboard_view.h"

// The game's text box and the headset keyboard (keyboard_view.h): the box (ime_dialog.cpp, the
// game's thread) offers itself, the VR page runtime (the presenter's frame thread) takes the offer
// and shows the keys, and answers with the text (Done) or nothing (Cancel); the box finishes with
// that answer when the game next asks how it is. No pointers cross: only the text.
namespace VR::Keyboard {

struct Offer {
    std::uint64_t serial{};
    Purpose purpose{Purpose::Glyph};
    std::string text; // the box's text as it opened
    int max_len{GlyphLength};
};

struct Answer {
    bool ok{false};
    std::string text;
};

class Channel {
    std::mutex mutex;
    std::optional<Offer> offered;
    std::optional<Answer> answered;
    std::uint64_t active{};
    std::uint64_t next{1};
    bool taken{};

public:
    // The box opened (the game's thread): a new serial; any earlier box is over.
    std::uint64_t Publish(Purpose purpose, std::string text, int max_len) {
        std::scoped_lock lock{mutex};
        active = next++;
        offered = Offer{active, purpose, std::move(text), max_len};
        answered.reset();
        taken = false;
        return active;
    }
    // The runtime (frame thread): a box waiting to be shown, once.
    std::optional<Offer> TakeOffer() {
        std::scoped_lock lock{mutex};
        if (!active || taken || !offered) {
            return {};
        }
        taken = true;
        return offered;
    }
    // The box is still open and unanswered.
    bool Active(std::uint64_t serial) {
        std::scoped_lock lock{mutex};
        return serial != 0 && serial == active && !answered;
    }
    // Some box is open (the presenter keeps the menu controls while it is).
    bool Busy() {
        std::scoped_lock lock{mutex};
        return active != 0 && !answered;
    }
    // The runtime's answer (Done: ok and the text; Cancel or the page gone: not ok).
    void Reply(std::uint64_t serial, bool ok, std::string text) {
        std::scoped_lock lock{mutex};
        if (serial == 0 || serial != active || answered) {
            return;
        }
        answered = Answer{ok, std::move(text)};
    }
    // The box (the game's thread): its answer, once; the box is then over.
    std::optional<Answer> TakeAnswer(std::uint64_t serial) {
        std::scoped_lock lock{mutex};
        if (serial == 0 || serial != active || !answered) {
            return {};
        }
        auto out = std::move(answered);
        answered.reset();
        offered.reset();
        active = 0;
        return out;
    }
    // The box closed by the game (or finished on the desktop keyboard): the keys go away.
    void Cancel(std::uint64_t serial) {
        std::scoped_lock lock{mutex};
        if (serial == 0 || serial != active) {
            return;
        }
        active = 0;
        offered.reset();
        answered.reset();
    }
};

inline Channel& Mailbox() {
    static Channel channel;
    return channel;
}

} // namespace VR::Keyboard
