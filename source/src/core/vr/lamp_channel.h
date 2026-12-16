// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include <atomic>
#include <chrono>
#include <mutex>
#include "core/vr/lamp_travel.h"

namespace VR::Lamps {
inline std::atomic<bool> enabled{true}; // On by default (2026-10-13); vr.ini lamp_travel=0 turns it off.
// A gamepad play style sets our lamp page off for the headset (third person: the user,
// 2026-11-09), over the player's own lamp_travel and never saved. The flat screen (no headset)
// follows the player's own setting alone: on by default, off for the game's original lamp box
// (the user, 2026-12-16: "I don't see the new lamp menu in flat"; "if people want to have the
// original, they can have it"). flat_screen is set once at boot.
inline std::atomic<bool> style_off{false};
inline std::atomic<bool> flat_screen{false};
inline bool Enabled() {
    return enabled.load(std::memory_order_acquire) &&
           (flat_screen.load(std::memory_order_acquire) ||
            !style_off.load(std::memory_order_acquire));
}
inline void SetStyleOff(bool value) { style_off.store(value, std::memory_order_release); }
inline void SetFlatScreen() { flat_screen.store(true, std::memory_order_release); }
inline void SetEnabled(bool value) { enabled.store(value, std::memory_order_release); }
inline std::int64_t NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
// Site A owns the native state; the presenter owns the page. This mailbox never contains pointers.
class Channel {
    std::mutex mutex;
    std::optional<Offer> offered;
    std::optional<Request> requested;
    std::uint64_t active{};
    bool taken{}, submitted{}, presented{};
    Pad pad{Pad::Neutral};
    std::int64_t heartbeat{};
    std::optional<PadReceipt> receipt;
    bool own{}; // the live offer is our own lamp (Offer::own): on whatever lamp_travel says
    bool Allowed() const { return Enabled() || own; }

  public:
    void Publish(Offer value) {
        std::scoped_lock lock{mutex};
        own = value.own;
        active = value.serial;
        offered = std::move(value);
        requested.reset();
        taken = submitted = presented = false;
        pad = Pad::Neutral;
        heartbeat = NowNs();
        receipt.reset();
    }
    std::optional<Offer> TakeOffer() {
        std::scoped_lock lock{mutex};
        if (!active || taken || NowNs() - heartbeat > 1'000'000'000)
            return {};
        taken = true;
        return offered;
    }
    void Present(std::uint64_t serial) {
        std::scoped_lock lock{mutex};
        if (serial == active && taken)
            presented = true;
    }
    bool Presented(std::uint64_t serial) {
        std::scoped_lock lock{mutex};
        return serial == active && presented;
    }
    bool Submit(Request request) {
        std::scoped_lock lock{mutex};
        if (!Allowed() || !offered || !presented || submitted || active != request.serial ||
            !ValidRequest(*offered, request) || NowNs() - heartbeat > 1'000'000'000)
            return false;
        submitted = true;
        requested = request;
        return true;
    }
    std::optional<Request> TakeRequest() {
        std::scoped_lock lock{mutex};
        auto result = requested;
        requested.reset();
        return result;
    }
    void Cancel(std::uint64_t serial = 0) {
        std::scoped_lock lock{mutex};
        if (serial && serial != active)
            return;
        receipt.reset();
        active = 0;
        own = false;
        offered.reset();
        requested.reset();
        pad = Pad::Neutral;
    }
    bool Active(std::uint64_t serial) {
        std::scoped_lock lock{mutex};
        return serial && serial == active && Allowed() && NowNs() - heartbeat < 1'000'000'000;
    }
    void Output(Pad value, bool new_command = false) {
        std::scoped_lock lock{mutex};
        if (pad != value || new_command)
            receipt.reset();
        pad = value;
        heartbeat = NowNs();
    }
    std::optional<PadReceipt> Delivery() {
        std::scoped_lock lock{mutex};
        return receipt;
    }
    // Application and acknowledgement are one operation: Cancel/Output cannot race a stale
    // button onto the controller. The callback only applies a pad; it must not call this mailbox.
    template <class Apply> bool ApplyInput(Apply&& apply) {
        std::scoped_lock lock{mutex};
        if (!active || !Allowed() || NowNs() - heartbeat > 1'000'000'000)
            return false;
        apply(pad);
        if (!receipt)
            receipt = PadReceipt{pad, NowNs()};
        return true;
    }
    // No heartbeat (load, lost player, crash): input automatically returns to normal.
    std::optional<Pad> Input() {
        std::scoped_lock lock{mutex};
        if (!active || !Allowed() || NowNs() - heartbeat > 1'000'000'000)
            return {};
        return pad;
    }
};
inline Channel& Mailbox() {
    static Channel channel;
    return channel;
}
// The flat screen's lamp page is up and reads the gamepad itself (vk_flat_lamp.cpp): the game's
// pad reads get none of it (core/libraries/pad/pad.cpp), as the VR page's gate does.
inline std::atomic<bool> g_flat_page_pad{false};
inline bool FlatPageHasPad() {
    return g_flat_page_pad.load(std::memory_order_acquire);
}
// Cross presses the game was given (pad.cpp, the press edges of what it reads, VR or gamepad):
// the co-op host's own lamp opens on one at a lit lamp (bloodborne_lamps.cpp), where the game
// shows no lamp prompt of its own with a partner in the world.
inline std::atomic<std::uint32_t> g_interact_presses{0};
inline void CountInteract() {
    g_interact_presses.fetch_add(1, std::memory_order_acq_rel);
}
inline std::uint32_t InteractPresses() {
    return g_interact_presses.load(std::memory_order_acquire);
}
// The co-op host stands at a lit lamp the game gives no prompt for: the flat screen shows its own.
// (When it was last so: the lamp code says it every tick, and the prompt goes by itself within
// half a second once nothing does, a load or the title.)
inline std::atomic<std::int64_t> g_coop_lamp_near_ns{0};
inline void SetCoopLampNear(bool is_near) {
    g_coop_lamp_near_ns.store(is_near ? NowNs() : 0, std::memory_order_release);
}
inline bool CoopLampNear() {
    const std::int64_t at = g_coop_lamp_near_ns.load(std::memory_order_acquire);
    return at != 0 && NowNs() - at < 500'000'000;
}
} // namespace VR::Lamps
