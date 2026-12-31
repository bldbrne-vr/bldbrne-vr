// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

// A co-op player who is down, and for how long (the user, 2026-12-14: "They should see a counter on
// their screen for the 12 seconds. This is only for multiplayer"; 15 s, then 16 s since). Written by the seamless death
// code on the game thread (bloodborne_seamless.cpp DeathTick), read by the VR page (a text-only
// page, vr_page_runtime.cpp) and the flat screen's window (vk_presenter.cpp). Steady clock, ns.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <fmt/format.h>

#include "common/types.h"
#include "core/vr/coop_vial.h"
#include "core/vr/coop_difficulty.h"

namespace VR::CoopDown {

// Game thread, one timer per death. The script may arrive after the repeat-death
// watchdog. It can delay safe revival, but must never undo a Blood Vial.
struct ReviveTimer {
    static constexpr s64 Second = 1'000'000'000;
    s64 until{}; // shown to both the flat and VR player
    s64 blocked_until{}; // script safety, boss recovery or a failed attempt

    // Snapshot both values together. A party change or late script must not
    // change the price of a vial halfway through a countdown.
    s64 vial_cut{10 * Second};
    bool bell_used{};
    void Start(s64 down_at, Coop::DifficultyPolicy policy = Coop::CurrentDifficulty()) {
        if (until)
            return;
        until = down_at + policy.revive_seconds * Second;
        vial_cut = policy.vial_seconds * Second;
    }
    void BeginWipe() {
        // A host trip replaces the countdown, never the script safety barrier.
        until = 0;
    }
    void Defer(s64 earliest) {
        blocked_until = std::max(blocked_until, earliest);
    }
    [[nodiscard]] bool Ready(s64 now) const {
        return now >= until && now >= blocked_until;
    }
    [[nodiscard]] s64 Cut(s64 now) {
        return Shorten(now, vial_cut);
    }
    // One benefit per fallen hunter, shared by every caster. Ordinary vials
    // keep their own value and can still be given before or after a bell.
    [[nodiscard]] s64 CutForBell(s64 now) {
        if (bell_used || !until)
            return 0;
        const s64 removed = Shorten(now, 10 * Second);
        bell_used = removed > 0;
        return removed;
    }

private:
    s64 Shorten(s64 now, s64 amount) {
        const s64 available = until - std::max(now, blocked_until);
        if (available <= 0)
            return 0;
        const s64 removed = std::min(available, amount);
        until -= removed;
        return removed;
    }
};

// The game's healing pulse (Choir Bell, goods 2050). Measure at launch,
// even if the hunter's death script hasn't started the countdown yet.
struct ChoirBell {
    static constexpr s32 Bullet = 360;
    std::array<float, 3> center{};
    float radius{};

    [[nodiscard]] bool Reaches(const std::array<float, 4>& body) const {
        // Reject corrupt rows rather than turning a local pulse into an area-wide revive.
        if (!(radius > 0 && radius <= 30.f))
            return false;
        const float dx = center[0] - body[0], dy = center[1] - body[1], dz = center[2] - body[2];
        return dx * dx + dy * dy + dz * dz <= radius * radius;
    }
};

// Game thread. A death step may take several seconds. Keep each caster's
// identity until then so a departing teammate can't cancel another's cast.
class PendingBells {
public:
    void Add(const CoopVial::Heal& hit) {
        for (size_t i = 0; i < count; ++i) {
            if (hits[i].from.member == hit.from.member) {
                hits[i] = hit;
                return;
            }
        }
        if (count < hits.size())
            hits[count++] = hit;
    }

    [[nodiscard]] bool Pending() const { return count != 0; }
    void Clear() { count = 0; }

    template <typename Lookup>
    [[nodiscard]] bool Take(const u8* player, u32 handle, Lookup lookup) {
        const auto n = count;
        Clear();
        for (size_t i = 0; i < n; ++i) {
            const auto& hit = hits[i];
            if (hit.BelongsTo(lookup(hit.from.endpoint, hit.at), player, handle))
                return true;
        }
        return false;
    }

private:
    std::array<CoopVial::Heal, Coop::MaxGuests> hits{};
    size_t count{};
};

enum class Kind : int {
    None = 0,
    Up = 1,   // up again where he died (or beside the partner after a fall) at `until`
    Boss = 2, // down until the boss falls
    Wipe = 3, // everyone is down: all back at the host's lamp, together
    Rejoin,   // display only, never a death state
    Following, // same input policy as Rejoin
    Nightfall, BloodMoon, Nightmare, TravelFailed, TravelFailedFlat,
};

inline std::atomic<Kind> g_kind{Kind::None};
inline std::atomic<s64> g_until{0};
// A rejoin under way (the user, 2026-12-15: "Can we make it feel seamless?"): our bell rings by
// itself to bring the partner back (after the Hunter's Dream, or a drop). Alive: the line alone, the
// VR page passive (never the controllers). A death's line comes first.
inline std::atomic<Kind> g_travel{Kind::None};
inline constexpr bool TravelFailure(Kind kind) {
    return kind == Kind::TravelFailed || kind == Kind::TravelFailedFlat;
}
inline constexpr bool WorldNotice(Kind kind) {
    return kind == Kind::Nightfall || kind == Kind::BloodMoon || kind == Kind::Nightmare ||
           TravelFailure(kind);
}
// Game thread only. Let a load finish before starting the short display interval.
struct Transition {
    Kind kind{};
    s64 expires{};
    bool shown{};
    void Queue(Kind event, s64 now) {
        *this = {event, now + 45'000'000'000LL};
    }
    Kind Tick(s64 now, bool ready) {
        if (now >= expires || (shown && !ready))
            *this = {};
        if (!ready || kind == Kind::None)
            return Kind::None;
        if (!shown) {
            shown = true;
            expires = now + (TravelFailure(kind) ? 6'000'000'000LL : 2'400'000'000LL);
        }
        return kind;
    }
};
inline constexpr bool Passive(Kind kind) {
    return kind == Kind::Rejoin || kind == Kind::Following || WorldNotice(kind);
}
inline void SetTravel(bool following, bool rejoining, Kind notice = Kind::None) {
    // A follow can still be pending when the host drops mid-load.
    const Kind next = rejoining ? Kind::Rejoin : following ? Kind::Following : notice;
    if (g_travel.load(std::memory_order_relaxed) != next)
        g_travel.store(next, std::memory_order_release);
}

inline void Set(Kind kind, s64 until_ns) {
    g_until.store(until_ns, std::memory_order_relaxed);
    g_kind.store(kind, std::memory_order_release);
}
inline void Clear() {
    g_kind.store(Kind::None, std::memory_order_release);
}
// Snapshot the displayed kind once so the page and its input policy agree even if
// the game changes state between taking an offer and drawing its first frame.
[[nodiscard]] inline Kind Current() {
    const auto kind = g_kind.load(std::memory_order_acquire);
    if (kind != Kind::None)
        return kind;
    return g_travel.load(std::memory_order_acquire);
}
[[nodiscard]] inline bool Active() {
    return Current() != Kind::None;
}

// The frame thread publishes one mode. Pad readers never inspect the page's
// mutable view, and a passive line can always give way to a lamp.
enum class PageMode : u8 { Closed, Interactive, Countdown, Passive };
[[nodiscard]] constexpr bool TakesInput(PageMode mode) {
    return mode == PageMode::Interactive || mode == PageMode::Countdown;
}
[[nodiscard]] constexpr bool Compact(PageMode mode) {
    return mode == PageMode::Countdown || mode == PageMode::Passive;
}
[[nodiscard]] constexpr PageMode SelectPage(Kind status, bool menu_requested, bool has_offer) {
    if (has_offer)
        return PageMode::Interactive;
    if (status != Kind::None && !Passive(status))
        return PageMode::Countdown;
    if (menu_requested)
        return PageMode::Interactive;
    return Passive(status) ? PageMode::Passive : PageMode::Closed;
}

[[nodiscard]] inline s64 Now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
inline constexpr char Waiting[] = "Waiting to revive...";
// Whole seconds, rounded up (the wait .. 1). A blocked revive stays at zero.
[[nodiscard]] inline std::string Text(s64 now, Kind kind = Current()) {
    if (kind == Kind::Boss) {
        return "You are down until the boss falls";
    }
    if (kind == Kind::Up) {
        const s64 left = g_until.load(std::memory_order_relaxed) - now;
        if (left <= 0)
            return Waiting;
        const s64 seconds = (left + 999'999'999) / 1'000'000'000;
        return fmt::format("Back up in {}", seconds);
    }
    if (kind == Kind::Wipe) {
        return "Everyone is down: back to the lamp";
    }
    if (kind == Kind::Following) return "Following your host...";
    if (kind == Kind::TravelFailed) return "Travel failed. Use Regroup with host to retry.";
    if (kind == Kind::TravelFailedFlat) return "Travel failed. Ask your host to rest at a lamp.";
    if (kind == Kind::Nightfall) return "Night has fallen over Yharnam.";
    if (kind == Kind::BloodMoon) return "The Blood Moon rises.";
    if (kind == Kind::Nightmare) return "Drawn into the Hunter's Nightmare.";
    if (kind == Kind::Rejoin) {
        return "Rejoining your partner...";
    }
    return {};
}
// The notice card's title and its big line (the countdown's seconds), from Text's line.
[[nodiscard]] inline std::string Title(Kind kind, const std::string& text) {
    return kind == Kind::Up && text != Waiting ? std::string{"You are down"}
           : kind == Kind::Wipe ? std::string{"Everyone is down"}
                                : text;
}
[[nodiscard]] inline std::string Big(Kind kind, const std::string& text) {
    const auto digits = text.find_last_not_of("0123456789");
    return kind == Kind::Up && digits != std::string::npos && digits + 1 < text.size()
               ? text.substr(digits + 1)
               : std::string{};
}
// The smaller line under it.
[[nodiscard]] inline const char* Help(Kind kind) {
    if (WorldNotice(kind)) return "";
    if (kind == Kind::Wipe)
        return "Back to the host's lamp together. The enemies and the boss are back.";
    if (kind == Kind::Following) return "Stay connected. You will travel together.";
    if (kind == Kind::Rejoin)
        return "Your bell rings by itself. No item is used.";
    // (The user, 2026-12-18: on voice, the fallen player can tell a friend what helps.)
    if (kind == Kind::Up)
        return "Ask your partner for a Blood Vial: each one gets you up sooner.";
    return "Your partner is still in the fight.";
}

// ---- A Blood Vial for the partner (the user, 2026-12-14: "allow one partner to heal another with
// blood vials (injections), and to shorten the [15] seconds by -5 seconds if they inject their
// corpse") ----
// His body for the vial's stab (bloodborne_seamless.cpp writes it on the game thread, in VR, while
// together; the vial's contact sample reads it): his live collision capsules, world metres.
struct PartnerBody {
    bool valid{};
    bool down{}; // at 0 HP (the vial shortens the countdown)
    bool full{}; // at full HP (no vial is given: it would only be lost)
    bool boss{}; // down in a boss fight (down until the boss falls: no vial is given)
    bool fallback{}; // no live collision shapes available
    CoopVial::Peer peer{};
    u32 hunter{};
    s64 route_since{};
    u64 token{}; // contact generation, unchanged only while tracking the same hunter
    s64 ns{};    // steady clock
    int count{};
    std::array<std::array<float, 6>, 15> caps{}; // a xyz, b xyz. VialContact sets the touch radius.
};
inline std::mutex g_partner_mutex;
inline PartnerBody g_partner{};
inline u64 SetPartner(const PartnerBody& body) {
    std::lock_guard lock(g_partner_mutex);
    static u64 next = 0;
    u64 token = 0;
    if (body.valid) {
        const bool same = g_partner.valid && g_partner.peer == body.peer &&
                          g_partner.route_since == body.route_since &&
                          g_partner.hunter == body.hunter && g_partner.down == body.down &&
                          body.ns >= g_partner.ns && body.ns - g_partner.ns <= 250'000'000;
        token = same ? g_partner.token : ++next;
    }
    g_partner = body;
    g_partner.token = token;
    return token;
}
// His body if written in the last 250 ms.
[[nodiscard]] inline bool LatestPartner(PartnerBody& out, s64 now) {
    std::lock_guard lock(g_partner_mutex);
    if (!g_partner.valid || now < g_partner.ns || now - g_partner.ns > 250'000'000) {
        return false;
    }
    out = g_partner;
    return true;
}
// The vial's contact reads his body only while a vial is in the hand: it asks (steady ns), and the
// game thread reads his body only for a second after (no cost in co-op otherwise).
inline std::atomic<s64> g_partner_wanted{0};
inline void WantPartner(s64 now) {
    g_partner_wanted.store(now, std::memory_order_relaxed);
}

} // namespace VR::CoopDown
