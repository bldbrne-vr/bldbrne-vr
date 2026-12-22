// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <cstdint>

#include "core/vr/melee_moves.h"
#include "core/vr/transform_clips.h"

// The Saw Cleaver's unfold is an attack (the user, 2026-12-20: "when it opens as the blade extends
// that's an attack"). A weapon-only transform A->B (core/vr/transform.h) that no swing joined (a
// swing that joins it is a flick: core/vr/melee_window.h FlickJoins, whose stroke already becomes
// the transform attack) opens one of the game's own Saw Cleaver transform attacks while the clip
// swings the blade out: from where the weapon leaves its rest (the clip's flick start, 0.23 s) to
// the form switch (0.467 s). Once per transform, no stamina (a transform costs none), the row's
// own damage (no swing-speed scaling). Folding back (B->A) never hits.
//
// Which row: the blade the clip swings out is the form-A part's (dummies 10100 -> 10110: its tip
// from 8 cm behind the grip to 1.21 m out in 0.24 s, VR_TRANSFORM_LOG's trace of a000_19000). The
// A->B trick attack (judge 390) hits with the form-B part (12100 -> 12120), shown only from the
// switch, and the game makes no attack of it in form A (InvokeAttack returns 0: the mock,
// 2026-12-20). The weapon's other trick attack (judge 790, B->A) hits with the form-A part, with
// the same motion value (130) and radius (0.40 m): that one serves the unfold, and its capsule
// follows the blade as it opens. The attack ends as the switch is handed to the game (before that
// part is hidden).
namespace VR::Melee::SawUnfold {

inline constexpr std::int32_t Variation = 700;          // the Saw Cleaver
inline constexpr std::uint32_t SerialBit = 0x20000000u; // its attacks' serials (no window's)

// The unfold's row: the weapon's transform attack that hits with the form-A part (the B->A trick
// attack, judge 790); nullptr: not the Saw Cleaver, or none.
inline const MoveRow* Row(std::int32_t variation) {
    const MoveRow* r = variation == Variation ? FindTransformMove(variation, false) : nullptr;
    return r != nullptr && r->Group() == 10 ? r : nullptr;
}

// The unfolding part's row: form A's light (its capsule, 10100 -> 10110, and the blade's size
// round it for the radius fit); nullptr: none.
inline const MoveRow* PartRow(std::int32_t variation) {
    const WeaponMoves* m = variation == Variation ? FindMoves(variation) : nullptr;
    return m != nullptr && m->rows[0].Valid() && m->rows[0].dmy2 >= 0 ? &m->rows[0] : nullptr;
}

// Clip time (s) from which the blade moves: the A->B clip's flick start, at least its still
// lead-in; < 0: no clip.
inline float OpenAt(std::int32_t variation) {
    for (const VR::Transform::Clip& c : VR::Transform::Clips) {
        if (c.family == variation / 10 && c.to_b) {
            return std::max(c.still, c.flick);
        }
    }
    return -1.0f;
}

struct Input {
    bool enabled{false};        // physical melee, transform_attack on
    std::int32_t variation{-1}; // the right weapon's behaviour variation
    std::uint32_t run{0};       // the newest transform run (0: none)
    bool active{false};         // ... running
    bool to_b{false};           // ... A->B
    bool joined{false};         // a swing joined it (the flick's transform attack serves it)
    bool switch_asked{false};   // its switch is handed to the game (the form-A part goes)
    float t{0.0f};              // its clip time (s)
    bool free{false};           // the right hand may attack (no gate, no swing's attack live)
};

enum class Step : std::uint8_t {
    None, // nothing to do
    Open, // make the attack now
    Keep, // refresh it
    End,  // end it (this transform is served)
};

// One attack per transform: opened when the blade starts to move, kept while the unfold lasts,
// never again for the same run once it ended (or could not be made: Lost).
struct Tracker {
    std::uint32_t run{0}; // the run served (opened, or given up)
    bool live{false};

    Step Update(const Input& in) {
        const float open_at = OpenAt(in.variation);
        const bool want = in.enabled && in.variation == Variation && in.run != 0 && in.active &&
                          in.to_b && !in.joined && !in.switch_asked && in.free && open_at >= 0.0f &&
                          in.t >= open_at;
        if (live) {
            if (want && in.run == run) {
                return Step::Keep;
            }
            live = false;
            return Step::End;
        }
        if (!want || in.run == run) {
            return Step::None;
        }
        run = in.run;
        live = true;
        return Step::Open;
    }

    // The attack could not be made, or the game retired it: this run is served.
    void Lost() {
        live = false;
    }
};

} // namespace VR::Melee::SawUnfold
