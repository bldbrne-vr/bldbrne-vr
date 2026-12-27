// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

// frame_cap=auto with one view for both eyes (Simplified Rendering, DIBR): how many headset
// refreshes each game frame stays up. The game runs at the headset's full rate while the PC holds
// it and at half of it (a third at 120 Hz, if need be) while it does not. Always an even beat:
// between those rates a frame would stay up for one refresh, then two, and stutter.
//
// Until 2026-12-25 it was half the rate at once (45 at 90 Hz, 60 at 120): the game's own ceiling
// was 60 then, and the frame rate hooks (bloodborne_frame_rate.h) have lifted it since. Your head
// is not in this: the late warp follows it at every refresh whatever the game does.
//
// Pure: openxr_presenter.cpp UpdatePacing drives it from the frame thread, once a refresh.
namespace VR::AutoRate {

/// Refreshes per game frame, the fewest to the most tried; 0: this headset's rate is left alone.
struct Levels {
    std::uint32_t best{}, worst{};
};

/// `most_fps`: the most the game runs at (its own frame rate cap; 60 without the hooks).
inline Levels LevelsFor(double hz, double most_fps) {
    if (!(hz > 77.0)) {
        return {}; // 72 Hz: the game at the refresh, as ever; its half is no playable rate
    }
    const std::uint32_t worst = hz > 110.0 ? 3 : 2;
    std::uint32_t best = 1;
    while (best < worst && hz / best > most_fps + 0.5) {
        ++best;
    }
    return {best, worst};
}

enum class Change { None, Down, Up, Back };

class Governor {
public:
    // A rate is given up on SlowShare of its frames late within a second (never under Fewest),
    // and tried again after FirstWaitS. A trial lasts TrialS, ends at once on TrialShare late, and
    // each one that does not last SettledS doubles the wait, up to MostWaitS.
    static constexpr double SlowShare = 0.12, TrialShare = 0.06;
    static constexpr std::uint32_t Fewest = 3, TrialFewest = 2;
    static constexpr double FirstWaitS = 8.0, MostWaitS = 60.0, TrialS = 2.0, SettledS = 30.0;
    // The frames under way at a change were paced for the old rate, and the first ones in the
    // world still build shaders and fill it: not counted.
    static constexpr double GraceS = 0.25, ArrivalS = 1.5;
    static constexpr std::int64_t OneHitchNs = 6'000'000;

    /// A game frame came late at the rate in use (or the headset loop missed a refresh).
    void Late(std::int64_t now) {
        // (Both at once are one hitch: a late frame is a refresh or more after the last.)
        if (now >= grace_until && now - last_late >= OneHitchNs) {
            late[next++ % late.size()] = last_late = now;
        }
    }

    /// Once a refresh. `playing`: the rate is only judged in the world (a load, a menu or a scene
    /// says nothing about it).
    Change Step(std::int64_t now, double hz, Levels levels, bool playing) {
        if (levels.best == 0) {
            level = 0;
            return Change::None;
        }
        // (A better rate newly there, the game's own cap raised: taken at once, as at the start.)
        if (level < levels.best || level > levels.worst || levels.best < best_was) {
            level = levels.best;
            Restart(now, GraceS);
            trial_from = 0;
        }
        best_was = levels.best;
        if (!playing) {
            was_playing = false;
            return Change::None;
        }
        if (!was_playing) {
            was_playing = true;
            Restart(now, ArrivalS);
            trial_from = trial_from != 0 ? grace_until : 0; // a trial goes on from here
        }
        if (trial_from != 0) {
            if (LateSince(trial_from) >= Limit(hz, TrialShare, TrialFewest)) {
                return StepDown(now, Change::Back);
            }
            if (Seconds(now - trial_from) < TrialS) { // (still ahead, too)
                return Change::None;
            }
            trial_from = 0;
        }
        if (level < levels.worst &&
            LateSince(now - static_cast<std::int64_t>(1e9)) >= Limit(hz, SlowShare, Fewest)) {
            return StepDown(now, Change::Down);
        }
        if (level > levels.best && now >= hold_until) {
            --level;
            Restart(now, GraceS);
            trial_from = raised_at = now;
            return Change::Up;
        }
        return Change::None;
    }

    /// Refreshes per game frame now (0: not capping).
    std::uint32_t Level() const {
        return level;
    }
    /// Seconds until the better rate is tried again, as of the last step down.
    double WaitS() const {
        return wait_s;
    }

private:
    static double Seconds(std::int64_t ns) {
        return static_cast<double>(ns) * 1e-9;
    }
    std::uint32_t Limit(double hz, double share, std::uint32_t fewest) const {
        // (At half the rate and below the count is the fewest: a late frame shows there.)
        const double of = level == 1 ? std::round(hz * share) : 0.0;
        return std::max(static_cast<std::uint32_t>(of), fewest);
    }
    std::uint32_t LateSince(std::int64_t from) const {
        return static_cast<std::uint32_t>(
            std::ranges::count_if(late, [from](std::int64_t at) { return at != 0 && at >= from; }));
    }
    void Restart(std::int64_t now, double grace_s) {
        late = {};
        grace_until = now + static_cast<std::int64_t>(grace_s * 1e9);
    }
    Change StepDown(std::int64_t now, Change change) {
        const bool settled = raised_at == 0 || Seconds(now - raised_at) >= SettledS;
        wait_s = settled ? FirstWaitS : std::min(wait_s * 2.0, MostWaitS);
        ++level;
        Restart(now, GraceS);
        trial_from = 0;
        hold_until = now + static_cast<std::int64_t>(wait_s * 1e9);
        return change;
    }

    std::uint32_t level{}, best_was{};
    bool was_playing{};
    std::array<std::int64_t, 32> late{}; // the last late frames' times
    std::uint32_t next{};
    std::int64_t last_late{}, grace_until{}, hold_until{};
    std::int64_t trial_from{}, raised_at{}; // the better rate being tried since; last tried at
    double wait_s{FirstWaitS};
};

} // namespace VR::AutoRate
