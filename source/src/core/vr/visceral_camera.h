// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed, at your option, under the GNU Affero General Public License v3.0 or later
// (LICENSES/AGPL-3.0-or-later.txt) or under the General Purpose Training License 1.0 (GPTL 1.0,
// https://gptl.ai; LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR,
// and meet the conditions of the licence you choose.
#pragma once

#include <cmath>
#include <cstdint>
#include "core/vr/anim_classes.h"

namespace VR::GrabCamera {

// Retail c0000 front/rear visceral variants, validated against the TAE lengths.
// Other weapon attacks in the 33xxx range must not start a camera hold by themselves.
inline float VisceralAnimationLength(std::int32_t clip) {
    if (clip < 100033000 || clip > 100033210) return -1.0f;
    return Body::C0000::AnimLengthSeconds(clip);
}

struct VisceralRecovery {
    bool move_allowed{}; // the native move-cancel window, independent of attack permissions
    bool ripped{}; // damage confirmed for this throw
    int victim_state{-1}; // latched victim: even and positive while paired, zero on exit
};

// Camera lifetime is independent of the interactive pull and victim's throw flag.
// A victim can die/leave the pair at the rip while the hunter still bends forward
// in extraction. Only native hunter entry can start this hold; a known finishing
// clip may extend it after native exit. Real interruptions remain authoritative.
class VisceralCameraLifetime {
public:
    bool Step(bool enabled, int state, std::int32_t clip, float clip_time,
              bool action_window, const char* interrupt, std::int64_t now,
              VisceralRecovery recovery = {}) {
        if (last_ns_ && (now < last_ns_ || now - last_ns_ > 5'000'000'000LL)) Reset();
        last_ns_ = now;
        const bool was_native = native_;
        // A short read gap cannot prove that an outgoing throw ended or a new one began.
        // Keep interruptions authoritative and bound any hold based on missing data.
        if (state < 0 && was_native) {
            motion_clip_ = -1;
            ObserveRecovery(recovery);
            if (!cancelled_ && (!enabled || interrupt || now - last_native_ns_ > 250'000'000)) {
                cancelled_ = true;
                active_ = false;
                reason_ = !enabled ? "disabled" : interrupt ? interrupt : "throw state unavailable";
            }
            return active_;
        }
        native_ = state > 0 && (state & 1) != 0;
        if (!enabled || (state > 0 && !native_) || interrupt) {
            active_ = false;
            cancelled_ = native_;
            reason_ = !enabled ? "disabled" : interrupt ? interrupt : "incoming grab";
            return false;
        }
        if (native_) {
            if (!was_native) {
                cancelled_ = false;
                saw_visceral_ = false;
                recovery_seen_ = false;
                saw_victim_paired_ = false;
                motion_clip_ = -1;
                entry_clip_ = clip;
                motion_time_ = clip_time;
            }
            if (cancelled_) return false;
            last_native_ns_ = now;
            ObserveRecovery(recovery);
            const bool visceral = VisceralAnimationLength(clip) > 0;
            const auto kind = Body::ClassifyAnim(clip);
            using K = Body::AnimClass;
            const bool action = kind == K::Dodge || kind == K::AttackRight || kind == K::AttackBoth ||
                                kind == K::AttackLeft || kind == K::ItemUse || kind == K::Transform ||
                                kind == K::Event || kind == K::Damage || kind == K::Death;
            const bool new_action = saw_visceral_ && !visceral && action_window && action;
            // The newest TimeAct entry can still be the preceding move at throw entry.
            // Only count motion after independent evidence from this throw. A dodge can
            // already be playing with its own cancel window closed.
            const bool valid_time = std::isfinite(clip_time) && clip_time >= 0;
            // An already playing walk/roll can survive a fast rip. It must change or
            // restart before it counts as a new movement, even across a missing sample.
            if (clip >= 0) {
                if (!saw_visceral_ && !recovery_seen_) {
                    // The first readable clip may arrive a few ticks into the throw.
                    entry_clip_ = clip;
                } else if (clip != entry_clip_ || (valid_time && clip_time + 0.02f < motion_time_)) {
                    entry_clip_ = -1;
                }
            }
            const bool motion = (kind == K::Locomotion || kind == K::Dodge) &&
                                (recovery_seen_ || (saw_visceral_ && recovery.move_allowed)) &&
                                clip != entry_clip_ && valid_time;
            const bool moving = motion && clip == motion_clip_ && clip_time > motion_time_;
            motion_clip_ = motion ? clip : -1;
            if (clip >= 0 && valid_time) motion_time_ = clip_time;
            saw_visceral_ |= visceral;
            cancelled_ = new_action || moving;
            active_ = !cancelled_;
            reason_ = moving ? "hunter resumed movement" :
                      new_action ? "new player action" : "native hunter throw";
            tail_ns_ = 0;
            return active_;
        }
        cancelled_ = false;
        const float length = VisceralAnimationLength(clip);
        if (active_ && length > 0 && std::isfinite(clip_time) &&
            clip_time >= 0 && clip_time < length) {
            if (!tail_ns_) tail_ns_ = now;
            // A stale TimeAct entry must not leave a stationary view forever.
            // The longest known finishing clip is 5.5s; native exit unfreezes it.
            if (now - tail_ns_ <= 7'000'000'000LL) {
                reason_ = "visceral finishing animation";
                return true;
            }
            reason_ = "finishing animation stopped updating";
        } else {
            reason_ = length > 0 && std::isfinite(clip_time) && clip_time >= length
                          ? "visceral animation completed" : "native throw and finishing clip ended";
        }
        active_ = false;
        return false;
    }
    bool Active() const { return active_; }
    bool Cancelled() const { return cancelled_; }
    const char* Reason() const { return reason_; }
    void Reset() { *this = {}; }
private:
    void ObserveRecovery(VisceralRecovery recovery) {
        // A missing victim sample between the pairing and its exit is harmless.
        recovery_seen_ |= recovery.ripped || (saw_victim_paired_ && recovery.victim_state == 0);
        if (recovery.victim_state >= 0) {
            saw_victim_paired_ = recovery.victim_state > 0 && (recovery.victim_state & 1) == 0;
        }
    }

    bool active_{};
    bool native_{};
    bool cancelled_{};
    bool saw_visceral_{};
    bool recovery_seen_{};
    bool saw_victim_paired_{};
    std::int32_t entry_clip_{-1};
    std::int32_t motion_clip_{-1};
    float motion_time_{};
    std::int64_t last_ns_{};
    std::int64_t last_native_ns_{};
    std::int64_t tail_ns_{};
    const char* reason_{"idle"};
};

} // namespace VR::GrabCamera
