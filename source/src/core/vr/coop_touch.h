// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include "core/vr/arm_ik.h"
#include "core/vr/coop_pose.h"

namespace VR::Coop::Touch {
using Body::Vec3;
using Time = std::int64_t;
constexpr Time Ms = 1'000'000;
enum class Cue : std::uint8_t { None, Slap, Bump, Clasp, Glass, Revive };
constexpr Time ImpactCooldown = 240 * Ms;

// One small mailbox per hand. The audio and XR threads consume independently.
// No callback, queue or new packet on the pose thread.
inline std::array<std::atomic<std::uint64_t>, 2> last_cue{};
// The delayed vial pulse has no sound. Keep it out of the contact mailboxes
// so a receipt cannot erase a hand or bottle sound waiting for the mixer.
inline std::atomic<std::uint64_t> last_revive{};
inline std::atomic<Time> left_offer{};
inline bool Offered(Time now) {
    const auto at = left_offer.load(std::memory_order_relaxed);
    return at && now >= at && now - at < 100 * Ms;
}
inline void Signal(unsigned hand, Cue cue, Time now) {
    if (cue == Cue::None || hand >= last_cue.size() || now <= 0)
        return;
    auto& channel = cue == Cue::Revive ? last_revive : last_cue[hand];
    channel.store((static_cast<std::uint64_t>(now) & ~7ULL) | static_cast<unsigned>(cue),
                  std::memory_order_relaxed);
}
struct Listener {
    std::uint64_t seen{};
    Cue Poll(unsigned hand, Time now) {
        return hand < last_cue.size() ? Read(last_cue[hand], now) : Cue::None;
    }
    Cue Read(const std::atomic<std::uint64_t>& channel, Time now) {
        const auto next = channel.load(std::memory_order_relaxed);
        if (next == seen)
            return Cue::None;
        const auto at = static_cast<Time>(next & ~7ULL);
        if (at > now)
            return Cue::None;
        seen = next;
        return now - at < 150 * Ms ? static_cast<Cue>(next & 7) : Cue::None;
    }
};

struct HapticListener {
    std::array<Listener, 2> hands{};
    Listener revive{};
    Cue Poll(unsigned hand, Time now) {
        if (hand >= hands.size())
            return Cue::None;
        const Cue contact = hands[hand].Poll(hand, now);
        if (hand != 0)
            return contact;
        // A direct contact wins. Consume both so the lighter pulse cannot
        // arrive a frame later and interrupt the impact.
        const Cue pulse = revive.Read(last_revive, now);
        return contact != Cue::None ? contact : pulse;
    }
};

struct Hand {
    Vec3 centre{}, normal{};
    std::uint8_t bits{};
    bool Valid() const {
        return (bits & FingersValid) && Body::IsFinite(centre);
    }
    bool Open() const {
        return !(bits & (Index | Middle | RingPinky));
    }
    bool Grip() const {
        return (bits & (Middle | RingPinky)) == (Middle | RingPinky);
    }
    bool Fist() const {
        return Grip() && (bits & Index);
    }
};

// The palm facing and centre come from the actual knuckle positions, expressed
// relative to the controller's weapon attachment. The thumb can rest on a button.
inline Hand Palm(Vec3 wrist, Vec3 index, Vec3 middle, Vec3 little, Vec3 inside, std::uint8_t bits) {
    const Vec3 along = middle - wrist;
    auto n = Body::Normalize(Body::Cross(along, little - index));
    if (!(Body::LengthSq(n) > .9f))
        return {};
    if (Body::Dot(n, inside - middle) < 0)
        n = -n;
    return {middle - along * .20f + n * .008f, n, bits};
}

struct Result {
    Vec3 shift{}; // applies only to the local IK input. The partner takes the opposite share.
    Cue cue{};
    bool offer{}, held{};
};

// One state per pair of hands. Distances are in game metres. Follow the swept
// centres, so a fast slap between two samples still feels like a single impact.
struct Pair {
    // Cover up to 150 ms of playback delay plus the blended end of the reach.
    // Stopping, changing gesture or moving away still cancels immediately.
    static constexpr Time ImpactMemory = 200 * Ms;
    Vec3 last{}, axis{};
    Time when{}, open_until{}, quiet_until{}, approach_until{}, slap_until{}, bump_until{};
    bool contact{}, held{};
    Result Step(Hand a, Hand b, bool same_side, Time now) {
        if (!a.Valid() || !b.Valid()) {
            *this = {};
            return {};
        }
        const Vec3 delta = a.centre - b.centre;
        const Vec3 motion = delta - last;
        const float travel2 = Body::LengthSq(motion);
        const auto dt = now - when;
        if (!when || dt <= 0 || dt > 120 * Ms || !(travel2 < .32f * .32f)) {
            *this = {};
            last = delta;
            when = now;
            return {};
        }
        const auto prev = last;
        last = delta;
        when = now;
        const float distance2 = Body::LengthSq(delta);
        const bool facing = Body::Dot(a.normal, b.normal) < -.35f;
        const bool open = a.Open() && b.Open();
        const bool fists = a.Fist() && b.Fist();
        const bool squeeze = a.Grip() && b.Grip();
        if (held && (!squeeze || distance2 > .205f * .205f)) {
            held = false;
            open_until = 0;
        }
        // Opposed normals alone also describe two backs of hands. Allow a little
        // overlap for delayed tracking, but cancel a pending grip if either turns away.
        const bool palms = same_side && facing && Body::Dot(a.normal, delta) < .02f &&
                           Body::Dot(b.normal, delta) > -.02f;
        if (!palms || distance2 > .135f * .135f || fists) {
            approach_until = open_until = 0;
        } else {
            // Finger bits can arrive before the buffered palm reaches us. Both
            // hands must have approached open. An unchanged sample may wait out
            // the same 110 ms window, but cannot refresh it or survive a reversal.
            const bool closing = Body::Dot(motion, delta) < 0.f;
            if (!closing && travel2 > 0.f)
                approach_until = 0;
            else if (closing && open && now >= open_until)
                approach_until = now + 110 * Ms;
            const bool buffered = now < approach_until && (a.Open() || b.Open() || squeeze);
            if (distance2 < .095f * .095f && (open || buffered)) {
                open_until = now + 700 * Ms;
                approach_until = 0;
            }
        }
        Result r{};
        r.offer = open_until > now;
        if (!held && r.offer && squeeze && distance2 < .102f * .102f) {
            held = true;
            axis = Body::Normalize(delta, -a.normal);
            r.cue = Cue::Clasp;
            open_until = 0;
        }
        if (held) {
            approach_until = bump_until = 0;
            // Each hand lends half its movement. Either person can simply pull away.
            r.held = true;
            slap_until = 0;
            Vec3 correction = axis * .055f - delta;
            r.shift = correction * std::min(.5f, .065f / std::max(.001f, Body::Length(correction)));
            contact = true;
            return r;
        }
        const float radius = fists ? .090f : open ? .054f : .067f;
        if (!contact) {
            const float t =
                travel2 > 1e-9f ? std::clamp(-Body::Dot(prev, motion) / travel2, 0.f, 1.f) : 0;
            const bool hit = Body::LengthSq(prev + motion * t) <= radius * radius;
            const Vec3 toward = Body::Normalize(prev, -a.normal);
            const float approach = -Body::Dot(motion, toward) * (1e9f / static_cast<float>(dt));
            // HandTrack can blend the end of a fast swing into a slower final
            // segment at low packet rates. Keep its speed evidence only while
            // both open palms continue closing along the impact direction.
            if (!open || !facing || approach <= .10f || approach >= 14.f ||
                Body::Dot(a.normal, toward) >= -.32f || Body::Dot(b.normal, toward) <= .32f)
                slap_until = 0;
            else if (approach > .58f)
                slap_until = now + ImpactMemory;
            // Remember only the same gesture. A stop, reversal or change
            // from palms to fists must not carry impact speed into a tap.
            if (!fists || approach < .03f || approach >= 14.f)
                bump_until = 0;
            else if (approach > .20f)
                bump_until = now + ImpactMemory;
            if (hit) {
                contact = true;
                axis = toward;
                // If tracking resumes inside the radius, separate the hands
                // visually but wait for a real entry before playing an impact.
                if (now >= quiet_until && Body::LengthSq(prev) > radius * radius) {
                    if (now < bump_until)
                        r.cue = Cue::Bump;
                    if (now < slap_until)
                        r.cue = Cue::Slap;
                    if (r.cue != Cue::None)
                        quiet_until = now + ImpactCooldown;
                }
                bump_until = slap_until = 0;
            }
        }
        if (distance2 > .135f * .135f)
            contact = false;
        if (contact) {
            // Keep the original side of contact even if a fast swing passes through.
            // Let go smoothly beyond reach rather than dragging a real controller.
            const float projection = Body::Dot(delta, axis);
            const float lateral2 = std::max(0.f, distance2 - projection * projection);
            const float extent = std::sqrt(std::max(0.f, radius * radius - lateral2));
            const float weight = std::clamp((.135f - Body::Length(delta)) / .045f, 0.f, 1.f);
            if (extent > 0.f)
                r.shift = axis * (weight * std::clamp((extent - projection) * .5f, 0.f, .055f));
        }
        return r;
    }
};

struct SocialPose {
    Time since{}, stamp{};
    std::uint32_t actor{};
    std::array<Hand, 2> hand{};
};
struct SocialPush {
    Time since{}, stamp{};
    std::uint32_t actor{};
    std::array<Vec3, 2> offset{};
};

struct Group {
    struct Peer {
        std::array<std::array<Pair, 2>, 2> pairs{};
        Time since{};
        std::uint32_t actor{};
    };
    std::array<Peer, 4> peers{};
    std::array<Time, 2> quiet_until{}; // one swing can sweep through two nearby partners
    struct Output {
        std::array<Vec3, 2> shift{};
        std::array<Cue, 2> cue{};
        std::array<SocialPush, 4> push{};
        bool offer{};
    };
    Output Step(const std::array<Hand, 2>& mine, std::array<SocialPose, 4>& poses, Time now) {
        return Step(mine, poses, now, [](size_t) { return false; });
    }
    template <typename IsPunching>
    Output Step(const std::array<Hand, 2>& mine, std::array<SocialPose, 4>& poses, Time now,
                IsPunching punching) {
        Output out{};
        // Keep only the best two candidates per local hand. The other
        // local hand can claim at most one of them.
        struct Candidate {
            float score{1.f}; // valid scores are at most the squared search radius
            size_t slot{}, hand{};
            Result result{};
            Time invitation{}, approaching{};
        };
        std::array<Candidate, 2> first{}, second{};
        for (size_t p = 0; p < peers.size(); ++p) {
            auto& peer = peers[p];
            auto& pose = poses[p];
            if (!pose.stamp || now < pose.stamp || now - pose.stamp > 200 * Ms)
                pose = {};
            if (peer.since != pose.since || peer.actor != pose.actor) {
                peer = {};
                peer.since = pose.since;
                peer.actor = pose.actor;
            }
            out.push[p] = {pose.since, now, pose.actor};
            if (!pose.stamp)
                continue;
            // Keep the approach even when another hand was closer last frame.
            for (size_t i = 0; i < 2; ++i) {
                for (size_t j = 0; j < 2; ++j) {
                    auto& pair = peers[p].pairs[i][j];
                    const auto& other = poses[p].hand[j];
                    const float d = Body::LengthSq(mine[i].centre - other.centre);
                    if (!(d < .35f * .35f) || !mine[i].Valid() || !other.Valid()) {
                        if (pair.when)
                            pair = {};
                        continue;
                    }
                    const bool held = pair.held;
                    auto r = pair.Step(mine[i], other, i == j, now);
                    if (now < quiet_until[i] && (r.cue == Cue::Slap || r.cue == Cue::Bump))
                        r.cue = Cue::None;
                    // Prioritize a held hand, then a clasp in progress, then
                    // an actual impact. Within a tier the nearest partner wins.
                    const bool gripping = r.offer && (mine[i].Grip() || other.Grip());
                    float score = d;
                    if (r.held)
                        score -= held ? 4.f : 3.f;
                    else if (gripping)
                        score -= 2.f;
                    else if (r.cue != Cue::None)
                        score -= 1.f;
                    if (score < first[i].score) {
                        second[i] = first[i];
                        first[i] = {score, p, j, r, pair.open_until, pair.approach_until};
                    } else if (score < second[i].score) {
                        second[i] = {score, p, j, r, pair.open_until, pair.approach_until};
                    }
                    // Only a selected pair may retain a grip or invitation.
                    pair.held = false;
                    pair.approach_until = pair.open_until = 0;
                }
            }
        }
        if (first[0].slot == first[1].slot && first[0].hand == first[1].hand) {
            const size_t other = first[1].score < first[0].score ? 0 : 1;
            first[other] = second[other];
        }
        for (size_t a = 0; a < 2; ++a) {
            const auto& [score, slot, b, r, invitation, approaching] = first[a];
            if (score >= 1.f)
                continue;
            auto& pair = peers[slot].pairs[a][b];
            pair.held = r.held;
            pair.open_until = invitation;
            pair.approach_until = approaching;
            // Only check combat when an actual correction or grip claim is pending.
            const bool offer = a == 0 && (r.offer || r.held);
            const bool moved = Body::LengthSq(r.shift) > 0.f;
            if ((r.offer || r.held || approaching > now || r.cue != Cue::None || moved) &&
                punching(a)) {
                // Consume contact without a social sound, pulse or delayed handshake.
                pair.held = false;
                pair.approach_until = pair.open_until = 0;
                continue;
            }
            if (offer || moved) {
                out.shift[a] = r.shift;
                out.push[slot].offset[b] = -r.shift;
                out.offer |= offer;
            }
            out.cue[a] = r.cue;
            if (r.cue == Cue::Slap || r.cue == Cue::Bump)
                quiet_until[a] = now + ImpactCooldown;
        }

        return out;
    }
};

// Glass shoulders and necks. Distances use the actual held model axes and scale.
struct Bottle {
    Vec3 shoulder{}, rim{};
    float scale{};
};
struct Toast {
    Time when{}, quiet_until{};
    std::uintptr_t partner{};
    float previous{};
    bool touching{};
    bool Step(Bottle a, Bottle b, std::uintptr_t id, Time now) {
        if (!(a.scale > 0 && b.scale > 0 && a.scale < 4 && b.scale < 4) || !id) {
            *this = {};
            return false;
        }
        if (partner == id && now == when)
            return false;
        if (partner != id)
            quiet_until = 0;
        float gap = 100.f;
        for (int i = 0; i < 3; ++i) {
            const auto p = a.shoulder + (a.rim - a.shoulder) * (.5f * i);
            for (int j = 0; j < 3; ++j) {
                const auto q = b.shoulder + (b.rim - b.shoulder) * (.5f * j);
                const float radii = (i ? .018f : .029f) * a.scale + (j ? .018f : .029f) * b.scale;
                gap = std::min(gap, Body::Length(p - q) - radii);
            }
        }
        const Time dt = now - when;
        const bool fresh = when && partner == id && dt > 0 && dt < 120 * Ms;
        const float speed = fresh ? (previous - gap) * (1e9f / static_cast<float>(dt)) : 0.f;
        const bool hit = fresh && !touching && gap <= .014f && speed > .10f && speed < 10.f &&
                         now >= quiet_until;
        if (hit)
            quiet_until = now + 320 * Ms;
        touching = gap <= .014f || (fresh && touching && gap < .06f);
        previous = gap;
        partner = id;
        when = now;
        return hit;
    }
};

// A toast is a continuous approach by the same two visible bottles. The
// quick-item draw list is compacted every frame, so keep history by peer slot.
struct Toasts {
    std::array<Toast, 4> peers{};
    Time previous{}, current{};
    void Begin(Time now) {
        if (now != current) {
            previous = current;
            current = now;
        }
    }
    bool Step(size_t slot, Bottle a, Bottle b, std::uintptr_t id) {
        if (slot >= peers.size())
            return false;
        auto& toast = peers[slot];
        // A missing draw breaks the approach, not the same partner's cooldown.
        if (toast.when != previous && toast.when != current)
            toast.when = 0;
        return toast.Step(a, b, id, current);
    }
};
} // namespace VR::Coop::Touch
