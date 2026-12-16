// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once
#include <atomic>
#include <fmt/format.h>
#include <string>
#include <string_view>

namespace Common::RenderDiagnostic {
// Called on the render thread only. Observe the first immersive entry, then
// sample five immersive flips within a 120-immersive-flip window. Never rearm on menu re-entry.
struct FirstStereoTransition {
    unsigned flips = 0;
    bool saw_flat = false;
    unsigned Observe(bool immersive) noexcept {
        if (flips >= 120) return 0;
        if (!immersive) { if (!flips) saw_flat = true; return 0; }
        ++flips;
        return flips == 1 || flips == 2 || flips == 8 || flips == 30 || flips == 120
            ? flips : 0;
    }
};
// Render-thread only. Sample cheaply, then format only the initial value or a change
// observed on two consecutive polls. Flat/menu frames do not reset or consume it.
// Eight records total leave room under Write's process-wide 64-record budget.
template <typename T>
struct SettingsSnapshot {
    bool Poll(bool immersive) noexcept {
        if (!immersive || records >= 8) return false;
        if (countdown) { --countdown; return false; }
        countdown = 119;
        return true;
    }
    bool Observe(const T& value) noexcept {
        if (records >= 8) return false;
        if (!records) {
            last = pending = value;
            ++records;
            return true;
        }
        if (value == last) { pending = value; return false; }
        if (value != pending) { pending = value; return false; }
        last = value;
        ++records;
        return true;
    }
private:
    T last{}, pending{};
    unsigned countdown{}, records{};
};
// Independent of NO_LOGS. Bounded local records, no pixel readbacks or telemetry.
void Write(std::string_view message) noexcept;
// The game being run, as one line (its id, version, add-on, folder): written once to
// render-diagnostics.txt by SetGame, and kept for the crash reports (Game: "Game: unknown" before).
void SetGame(std::string line) noexcept;
std::string Game();
// log/coop.txt: what co-op with friends did this launch (the relays, the addresses STUN saw,
// friends seen, summons, joins, the direct link between the games), kept in releases so a player
// can send it when two PCs do not connect (the user, 2026-12-13). A new file each launch, the
// last one's kept as coop.previous.txt; never the password. Independent of NO_LOGS.
void WriteCoop(std::string_view message) noexcept;
// Internet (IPv4) addresses in `text` masked for logs players share (the user, 2026-12-14:
// "we should obfuscate the IPs in the logs"): "73.x.x.x~5c1e", the tag a hash of the whole address
// with a salt picked fresh each run (one log can still tell two addresses apart or match them;
// the address cannot be read back and two runs cannot be linked). Home-network, loopback, link-local
// and the providers' shared 100.64/10 addresses stay as they are (nothing personal; they show a
// second router or a shared address in front).
std::string MaskAddresses(std::string_view text);
// log/headset.json: the size each eye's image the headset asks for, written at every start (the
// launcher warns when it is too large to render). Replaces the previous launch's file.
void WriteHeadset(std::string_view system, unsigned width0, unsigned height0, unsigned width1,
                  unsigned height1, unsigned max_width, unsigned max_height) noexcept;
}

// Evaluate/format arguments only on the first occurrence at this call site.
#define RENDER_DIAGNOSTIC_ONCE(...) do { \
    static std::atomic<bool> recorded{false}; \
    if (!recorded.load(std::memory_order_relaxed) && \
        !recorded.exchange(true, std::memory_order_relaxed)) { \
        try { Common::RenderDiagnostic::Write(fmt::format(__VA_ARGS__)); } catch (...) {} \
    } \
} while (false)
