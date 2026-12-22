// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace VR::MenuInput {

// Back owns its press. Other controls held while backing out must be released
// before another context can interpret them (menu grips are Square/Triangle).
// The short menu-context tail is neutral: the game has already resumed gameplay.
template <std::size_t N>
void GuardExit(const std::array<bool, N>& raw, std::array<bool, N>& input,
               std::array<bool, N>& blocked, bool menu_live,
               std::size_t back_right, std::size_t back_left) {
    const bool back = raw[back_right] || raw[back_left];
    if (menu_live && !back) return;
    for (std::size_t i = 0; i < N; ++i) {
        if (menu_live && (i == back_right || i == back_left)) continue;
        blocked[i] = blocked[i] || raw[i];
        input[i] = false;
    }
}

// Menu state is sampled on the guest update thread. A quick Back release can
// precede its closed sample; a grip squeezed in that interval must not become
// Triangle (a blood vial once gameplay resumes). Keep the same ownership briefly
// after release, and retain the ordinary release-before-reuse rule for each key.
class ExitGuard {
public:
    static constexpr float SettleSeconds = 0.15f;
    // The grips (the menu's Square / Triangle: an item, a blood vial once gameplay resumes) stay
    // held back after Back while the menu is still up, at most this long: a quick Back's settle
    // can end before the game's closing fade does (2026-11-06: "sometimes when I close
    // the menu by pressing B quickly, it still uses an item (blood vial)").
    static constexpr float GripHoldSeconds = 0.6f;

    void Reset() { settle_left = 0.0f; blocked_hold_was = false; grip_hold_left = 0.0f; }
    // A custom VR page closes without sending the game's Back button. Give that
    // hand-over the same protection as backing out of a game menu.
    void BeginClose() { settle_left = SettleSeconds; blocked_hold_was = false; }
    [[nodiscard]] bool Settling() const { return settle_left > 0.0f; }
    // A grip squeezed in GripHoldSeconds was held back since the last call (logs).
    bool TakeGripCaught() { const bool c = grip_caught; grip_caught = false; return c; }

    template <std::size_t N>
    void Update(const std::array<bool, N>& raw, std::array<bool, N>& input,
                std::array<bool, N>& blocked, bool menu_live,
                std::size_t back_right, std::size_t back_left, float dt,
                std::size_t grip_r = N, std::size_t grip_l = N) {
        const bool back = raw[back_right] || raw[back_left];
        // A blocked squeeze can outlast Back. Do not let another squeeze become
        // a fresh menu action while the hands are still finishing that hand-over.
        bool blocked_hold = false;
        if (Settling()) {
            for (std::size_t i = 0; i < N; ++i) {
                if (i != back_right && i != back_left) blocked_hold |= raw[i] && blocked[i];
            }
        }
        // Once every blocked control is released, a fresh deliberate press can work
        // immediately; there is no extra dead time after finishing the hand-over.
        const bool released = blocked_hold_was && !blocked_hold && !back;
        settle_left = released ? 0.0f : back || blocked_hold ? SettleSeconds
                                                           : std::max(0.0f, settle_left - dt);
        blocked_hold_was = blocked_hold;
        if (!menu_live || back) {
            GuardExit(raw, input, blocked, menu_live, back_right, back_left);
        } else if (settle_left > 0.0f) {
            for (std::size_t i = 0; i < N; ++i) {
                if (i == back_right || i == back_left) continue;
                blocked[i] = blocked[i] || raw[i];
                input[i] = false;
            }
        }
        // GripHoldSeconds: from Back, in a live menu; gone the moment the menu is (a squeeze it
        // held stays blocked until let go, as any other).
        grip_hold_left = !menu_live ? 0.0f
                         : back     ? GripHoldSeconds
                                    : std::max(0.0f, grip_hold_left - dt);
        if (grip_hold_left > 0.0f) {
            for (const std::size_t g : {grip_r, grip_l}) {
                if (g < N && raw[g]) {
                    grip_caught = grip_caught || !blocked[g];
                    blocked[g] = true;
                    input[g] = false;
                }
            }
        }
    }

private:
    float settle_left{};
    bool blocked_hold_was{};
    float grip_hold_left{};
    bool grip_caught{};
};

// The game acts on a button that is down as its menu closes: at once, as a gameplay press, and
// from a pad sample it read while the menu was still open. Measured 2026-12-01 with the guard
// above off: Triangle (the menus' right grip) down as the Options grid closed was a Blood Vial,
// Square (the left grip) the quick item, whether pressed before the Back that closed it or
// after; keeping the button from the game only once the menu had closed changed nothing. The
// presenter learns of the close afterwards, so its GripHoldSeconds is a guess at how long a
// close takes, in seconds, after Back only: the game saves as that menu closes and can take
// longer (the user, 2026-12-01: "Sometimes closing menus with B triggers a blood vial to be
// used ... usually it happens when we close the vr game menu, then the main menu by tapping B
// quickly"), and a menu also closes by Confirm or by Menu.
//
// So where the game reads the pad (scePadRead), against its own menu state at that read: from
// the read that shows the game a new press of a button that can close a menu (Back, Confirm,
// Options), the menus' item buttons are not shown to it for QuietReads of its reads, or until
// the menu has closed. Counted in the game's own reads, a close that stalls (the save, a
// hitch) does not outrun it. One hidden in that time stays hidden until let go, and after a
// close nothing the presenter held in the menu is shown until let go either.
//
// Nor is a new press of an item button or the D-pad in the AfterCloseReads after a close (the
// user, 2026-12-03: "I closed the equipment menu pressing B and a vial was used"; the log: HP
// 1745 -> 1118 and five Blood Bullets, the game's blood bullets clip 100141, right after the
// close, nothing held through it). The presenter learns of a close after the game: in a menu the
// left stick is the D-pad, so a push to walk off as B is pressed goes on stepping the menu's
// cursor up a few frames after it closed, and the game takes that D-pad up as a gameplay press:
// blood bullets (down: the next quick item; left / right: a weapon). Gameplay's own D-pad presses
// come later than that.
struct PadHold {
    static constexpr std::uint32_t Options = 0x8, Triangle = 0x1000, Circle = 0x2000,
                                   Cross = 0x4000, Square = 0x8000;
    static constexpr std::uint32_t Closers = Circle | Cross | Options;
    static constexpr std::uint32_t Items = Triangle | Square;
    static constexpr std::uint32_t DPad = 0x10 | 0x20 | 0x40 | 0x80; // up, right, down, left
    // About half a second at 60 reads a second.
    static constexpr int AfterCloseReads = 30;
    // About 1.5 s at 60 reads a second: the Options grid closes 6 to 10 reads after its Back in
    // the mock. An item button is only late by this in a menu that stayed open.
    static constexpr int QuietReads = 90;

    std::uint32_t held{};  // the presenter's buttons at the last read with the menu open
    std::uint32_t muted{}; // an item button down in the quiet reads: hidden until let go
    std::uint32_t cursor{}; // suppressed menu D-pad pulse still held across reads
    std::uint32_t prev{};  // the presenter's buttons at the last read
    int quiet{};           // quiet reads left
    int since{-1};         // reads since the last closing press in this menu (-1: none)
    int after{};           // reads left after a close in which a new item or D-pad press is hidden
    bool open_was{};

    // One live Step per read, even when the game drains a batch. An older report
    // can contain a menu press already released by the presenter. Never replay it
    // in gameplay or hide the physical pad's own press from that same report.
    struct Reports {
        std::uint32_t drop{};
        std::uint32_t stale{};

        constexpr std::uint32_t Filter(std::uint32_t menu, std::uint32_t physical) const {
            return (drop | (menu & stale)) & ~physical;
        }
    };

    // A quick Back may have been released before the game read the batch.
    // Protect that batch without advancing the timers once per queued sample.
    template <typename Samples>
    constexpr Reports BeginRead(bool open, std::uint32_t injected, std::uint32_t physical,
                                const Samples& samples, int count) {
        bool closing = false;
        const auto tail = cursor;
        if (open) {
            auto previous = prev;
            for (int i = 0; i < count; ++i) {
                const auto buttons = samples[i].sources.menu;
                cursor &= buttons;
                if ((buttons & ~previous & Closers) != 0) {
                    closing = true;
                    break;
                }
                previous = buttons;
            }
        }
        const auto drop = Step(open, injected) & ~physical;
        // A cursor pulse can outlast the closing read. Follow the queued
        // menu reports, not the live physical pad, until that pulse ends.
        if (!open) {
            cursor = 0;
        } else if (closing) {
            cursor = samples[count - 1].sources.menu & DPad;
        } else if (count == 0) {
            cursor &= injected;
        }
        const auto stale = !open || closing ? Items | DPad : quiet ? Items : 0u;
        return {drop, stale | tail};
    }

    // `menu_open`: the game's menu state at this read. `injected`: the buttons the presenter
    // holds now. Returns the buttons to keep from the game on this read.
    constexpr std::uint32_t Step(bool menu_open, std::uint32_t injected) {
        const std::uint32_t pressed = injected & ~prev;
        prev = injected;
        muted &= injected;
        if (!menu_open) {
            if (open_was) {
                after = AfterCloseReads;
            }
            open_was = false;
            quiet = 0;
            if (after > 0) {
                --after;
                muted |= pressed & (Items | DPad);
            }
            held &= injected;
            return held | muted;
        }
        if (!open_was) {
            open_was = true;
            after = 0;
            since = -1; // the press that opened it is none of this menu's
        }
        if ((pressed & Closers) != 0) {
            quiet = QuietReads;
            since = 0;
        } else {
            quiet = quiet > 0 ? quiet - 1 : 0;
            since = since >= 0 && since < 100000 ? since + 1 : since;
        }
        if (quiet > 0) {
            muted |= injected & Items;
        }
        held = injected;
        return muted;
    }
};

} // namespace VR::MenuInput
