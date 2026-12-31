// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.

#pragma once

#include <algorithm>
#include <atomic>

namespace VR::Assists {

inline constexpr int DefaultHpBonus = 10;
// Off for a new vr.ini since 0.9.4 (2026-11-08); a written one keeps its own.
inline constexpr int DefaultDodgeFrames = 0;

// Arcade mode (the user, 2026-12-21): the launcher's "Soulslike Experience" unticked, in first person
// with motion controls only. Truthful (the default) is the game as it is; Arcade is easier and meant
// to be more fun in VR. On top of the player's own settings, never written to vr.ini:
inline constexpr int ArcadeHpBonus = 10;       // +10% max HP on top of player_hp_bonus_pct
inline constexpr int ArcadeDodgeFrames = 1;    // +1 dodge i-frame on top of dodge_iframes_extra
// Advance the pause timer faster so it lasts 60% of the usual time.
inline constexpr float ArcadeRegenRate = 1.0f / 0.60f;
inline constexpr int ArcadeBudgetCharges = 1;  // one more swing in every weapon's attack budget
inline constexpr float ArcadePushScale = 1.10f; // pushes and ragdoll launches 10% stronger
// (and an attack never cuts a lean's, a duck's or a dodge's protection short: dodge_attack_iframes)
// In co-op the room's host decides (coop_pose.h ModeHello): HostArcade -1 = none heard (our own).
// Arcade is first person with motion controls only, the host's word too: a gamepad, flat-screen or
// Buttons player plays Truthful whatever the host plays.
constexpr bool ArcadeEligible(bool motion_style, bool first_person, bool classic_controls,
                              bool flat_screen) {
    return motion_style && first_person && !classic_controls && !flat_screen;
}

class LiveSettings {
public:
    void SetHpBonus(int percent) {
        hp_bonus.store(std::clamp(percent, 0, 100), std::memory_order_relaxed);
    }
    int HpBonus() const {
        return hp_bonus.load(std::memory_order_relaxed) + (Arcade() ? ArcadeHpBonus : 0);
    }
    float HpMultiplier() const {
        return 1.0f + static_cast<float>(HpBonus()) / 100.0f;
    }
    void SetDodgeFrames(int frames) {
        dodge_frames.store(std::clamp(frames, 0, 10), std::memory_order_relaxed);
    }
    int DodgeFrames() const {
        return std::min(dodge_frames.load(std::memory_order_relaxed) +
                            (Arcade() ? ArcadeDodgeFrames : 0),
                        10);
    }
    // The player's own choice (truthful_soulslike=0) and whether he can play Arcade at all now
    // (ArcadeEligible: LoadSettings, and the VR page's Control style switched live).
    void SetArcade(bool on, bool can) {
        arcade.store(on, std::memory_order_relaxed);
        eligible.store(can, std::memory_order_relaxed);
    }
    // The mode a host gives his room: his own as the game started (a Control style switched live
    // later never switches his guests' mode).
    void SetSessionArcade(bool on) {
        session_arcade.store(on, std::memory_order_relaxed);
    }
    bool SessionArcade() const {
        return session_arcade.load(std::memory_order_relaxed);
    }
    bool OwnArcade() const {
        return Eligible() && arcade.load(std::memory_order_relaxed);
    }
    bool Eligible() const {
        return eligible.load(std::memory_order_relaxed);
    }
    // Co-op: the host's mode while we are a guest in his room (-1: none, ours applies).
    void SetHostArcade(int mode) {
        host_arcade.store(mode < 0 ? -1 : mode != 0 ? 1 : 0, std::memory_order_relaxed);
    }
    int HostArcade() const {
        return host_arcade.load(std::memory_order_relaxed);
    }
    bool Arcade() const {
        const int host = HostArcade();
        return host >= 0 ? Eligible() && host != 0 : OwnArcade();
    }
    float RegenRate() const {
        return Arcade() ? ArcadeRegenRate : 1.0f;
    }
    int BudgetBonus() const {
        return Arcade() ? ArcadeBudgetCharges : 0;
    }
    float PushScale() const {
        return Arcade() ? ArcadePushScale : 1.0f;
    }

private:
    std::atomic<int> hp_bonus{DefaultHpBonus};
    std::atomic<int> dodge_frames{DefaultDodgeFrames};
    std::atomic<bool> arcade{false};
    std::atomic<bool> eligible{false};
    std::atomic<bool> session_arcade{false};
    std::atomic<int> host_arcade{-1};
};

inline LiveSettings live;

}
