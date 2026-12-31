// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <cstddef>
#include <cstring>

#include "core/vr/coop_pose.h"
#include "core/vr/dual_blades.h"
#include "core/vr/moonlight.h"

// The lit Holy Moonlight Sword of another player of ours: its light, its runes, its hits' flares
// and its burst, as his own game has them. A packet of its own beside his arm frames, only while
// the sword is lit; a build that does not know it drops it. The receiver works the brightness out
// again from the same functions, so both games show the same light.
namespace VR::Moonlight {

// 14 bytes:
//   0  'B' 'M'   2  version (1)   3  sequence
//   4  bit 0: lit (0: it went out), bits 1..7: stack light (0: old sender, 1..97: +0..32%)
//   5  the level, uint8 / 255     6  the rise's swell, uint8 / 510
//   7  a number per hit counted   8  the count kept (0 .. 4)
//   9  how long ago that hit was, uint16 ms (65535: none)
//   11 how long ago the burst was, uint16 ms (65535: none)
//   13 how long ago the last kill was, uint8, steps of 2 ms (255: none)
// Ages, not clocks: the two PCs' clocks differ.
struct Glow {
    std::uint8_t seq{};
    bool lit{};
    float level{}, flare{};
    std::uint8_t serial{};
    std::uint8_t count{};
    std::uint16_t hit_ms{65535};
    std::uint16_t burst_ms{65535};
    std::uint8_t kill_2ms{255};
    std::uint8_t stacks{};
};
inline constexpr std::size_t GlowWire = 14;

inline std::array<std::uint8_t, GlowWire> EncodeGlow(const Glow& g) {
    const auto u8 = [](float v) {
        return static_cast<std::uint8_t>(std::isfinite(v) ? std::lround(std::clamp(v, 0.f, 255.f)) : 0);
    };
    const auto flags = static_cast<std::uint8_t>((g.stacks << 1) | (g.lit ? 1 : 0));
    std::array<std::uint8_t, GlowWire> out{'B', 'M', 1, g.seq, flags,
                                           u8(g.level * 255.f), u8(g.flare * 510.f), g.serial, g.count};
    std::memcpy(out.data() + 9, &g.hit_ms, 2);
    std::memcpy(out.data() + 11, &g.burst_ms, 2);
    out[13] = g.kill_2ms;
    return out;
}

inline bool DecodeGlow(const std::uint8_t* data, std::size_t size, Glow& g) {
    if (data == nullptr || size != GlowWire || data[0] != 'B' || data[1] != 'M' || data[2] != 1) {
        return false;
    }
    g = {};
    g.seq = data[3];
    g.lit = (data[4] & 1) != 0;
    g.stacks = std::min<std::uint8_t>(data[4] >> 1, 97);
    g.level = float(data[5]) / 255.f;
    g.flare = float(data[6]) / 510.f;
    g.serial = data[7];
    g.count = std::min<std::uint8_t>(data[8], BurstHits - 1);
    std::memcpy(&g.hit_ms, data + 9, 2);
    std::memcpy(&g.burst_ms, data + 11, 2);
    g.kill_2ms = data[13];
    return true;
}

// What our own sword is now, for the others. The hit's number changes with every hit counted.
inline Glow GlowOf(Time now, bool lit, const Charge& c, const Hits& h, Time kill) {
    const auto ms = [now](Time at, Time most) -> std::uint16_t {
        const Time age = (now - at) / 1'000'000;
        return static_cast<std::uint16_t>(at > 0 && age >= 0 && age < most ? age : 65535);
    };
    Glow g{};
    g.lit = lit;
    g.level = lit ? c.level : 0.f;
    g.flare = lit ? c.flare : 0.f;
    // A four-stack chain can keep glowing for 36 s. Keep the true hit age
    // so a late join or a relight never replays the original impact.
    const Time start = equipped_since.load(std::memory_order_relaxed);
    if (h.Current(start)) {
        const auto effect = StackEffects(h, now);
        if (effect.live || !h.count) {
            const Time limit = effect.live ? ReadyHits * KeepNs : KeepNs;
            g.hit_ms = ms(h.ns, limit / 1'000'000 + 1);
            if (lit && g.hit_ms != 65535) {
                g.count = static_cast<std::uint8_t>(effect.live);
                g.stacks = static_cast<std::uint8_t>(1.5f + 300.f * effect.glow);
            }
        }
    }
    if (h.burst >= start && h.burst > LastRoomExit()) g.burst_ms = ms(h.burst, 2'000);
    const Time kill_age = (now - kill) / 2'000'000;
    g.kill_2ms = kill > 0 && kill_age >= 0 && kill_age < 255 ? static_cast<std::uint8_t>(kill_age) : 255;
    return g;
}

// A stale pose can outlast the two final packets even while the trigger stays held.
struct GlowSender {
    Time sent_ns{};
    unsigned remaining{};

    bool Send(Time now, bool fresh, bool struck) {
        if (fresh) {
            if (!struck && now - sent_ns < 60'000'000) return false;
            remaining = 2;
        } else {
            if (!remaining) return false;
            --remaining;
        }
        sent_ns = now;
        return true;
    }
};

// One other player's sword here. The packets come about 15 a second: the level is eased between
// them. When they stop without the last word (a lost link, a crash) it holds HoldNs, then fades.
class PartnerGlow {
public:
    static constexpr Time HoldNs = 300'000'000;
    static constexpr Time GoneNs = 600'000'000;
    static constexpr std::uint16_t BurstNewMs = 900; // later than this it is over: not begun here

    // The receive side, in order. True: this packet starts a burst.
    bool Take(Time now, const Glow& g) {
        if (at_ && now - at_ < 1'000'000'000 && !Coop::Newer(g.seq, seq_)) return false;
        const auto when = [now](std::uint16_t ms) { return ms == 65535 ? Time{} : now - Time(ms) * 1'000'000; };
        from_ = Shown(now);
        // Legacy builds refreshed the whole count for six seconds on each hit.
        const float stacks = g.stacks ? float(g.stacks - 1) / 300.f
                                      : StackUnit * g.count * Ease((6000.f - float(g.hit_ms)) / 600.f);
        to_ = g.lit ? Envelope{g.level, g.flare + stacks, stacks} : Envelope{};
        gap_ = at_ ? std::clamp<Time>(now - at_, 16'000'000, 100'000'000) : 66'000'000;
        const bool struck = !at_ || g.serial != serial_;
        at_ = now;
        seq_ = g.seq;
        serial_ = g.serial;
        // Older senders expire the hit age but keep sending the old count.
        hits_.count = g.hit_ms == 65535 ? 0 : g.count;
        if (g.kill_2ms != 255 && !(kill_ && now - kill_ < 450'000'000))
            kill_ = now - Time(g.kill_2ms) * 2'000'000;
        // A hit's times are set once, when it is new: an uneven link never shakes its flare.
        if (!struck) return false;
        hits_.ns = when(g.hit_ms);
        hits_.burst = when(g.burst_ms);
        if (g.burst_ms >= BurstNewMs) return false;
        pending_ = now;
        return true;
    }

    // Called with a valid blade pose and map under the same lock as Take.
    bool ConsumeBurst(Time now) {
        if (!pending_ || now < pending_) return false;
        const bool fresh = now - pending_ < HoldNs;
        pending_ = 0;
        return fresh;
    }

    float Level(Time now) const { return Shown(now).level; }
    bool Lit(Time now) const { return Level(now) > 0.f; }

    // His light at `world` (his blade as it is drawn here), swung at `speed`.
    Light At(Time now, const std::array<float, 3>& world, float speed) const {
        const auto shown = Shown(now);
        const float flare = shown.flare + ImpactGlow(hits_, now);
        Light light{now, world, shown.level, Strength(shown.level, speed, now, kill_, flare)};
        light.ApplyStackLight(shown.stacks);
        return light;
    }
    const Hits& Struck() const { return hits_; }

private:
    struct Envelope {
        float level{}, flare{}, stacks{}; // flare includes stacks, as on the original light
    };
    Envelope Shown(Time now) const {
        if (!at_ || now < at_) return at_ ? from_ : Envelope{};
        const Time age = now - at_;
        const float t = std::min(1.f, float(age) / float(gap_));
        const float kept = 1.f - Ease(float(age - HoldNs) / float(GoneNs - HoldNs));
        const auto blend = [=](float a, float b) { return (a + (b - a) * t) * kept; };
        return {blend(from_.level, to_.level), blend(from_.flare, to_.flare),
                blend(from_.stacks, to_.stacks)};
    }

    Time at_{}, gap_{66'000'000};
    Envelope from_{}, to_{};
    std::uint8_t seq_{}, serial_{};
    Hits hits_{};
    Time kill_{}, pending_{};
};

// A pose and a glow can arrive in either order. Never let an old pose
// consume the new hunter's burst or a new pose display the old hunter's glow.
struct MoonPeer {
    std::uint32_t addr{};
    std::uint16_t port{};
    Time at_ns{}, since{};
    PartnerGlow glow{};

    bool Receive(Time now, Time session, const Glow& packet) {
        if (session < since) return false;
        if (session != since) {
            glow = {};
            since = session;
        }
        at_ns = now;
        glow.Take(now, packet);
        return true;
    }

    bool Matches(std::uint32_t address, std::uint16_t service, Time session) const {
        return at_ns && addr == address && port == service && since == session;
    }
};

// The others' lit swords as this game draws them, for the renderer: written by the game's pose
// tick, stale after FreshNs like our own. `newest`: one load says whether there is any.
struct Partner {
    Light light{};
    // Only the two flash times and the right blade are needed by the renderer.
    Time hit_ns{}, burst_ns{}, ready_ns{};
    std::array<float, 12> grip{};
    std::array<float, 3> base{}, tip{};
    std::int32_t model{};

    DualBlades::Lines RightBlade() const {
        DualBlades::Lines lines{};
        lines.model[1] = model;
        lines.base[1] = base;
        lines.tip[1] = tip;
        lines.moon_ready_ns = ready_ns;
        return lines;
    }
};
inline std::array<SeqLock<Partner>, 4> partners;
inline std::atomic<Time> partners_ns{0};

inline bool AnyPartner(Time now) {
    return Recent(now, partners_ns.load(std::memory_order_acquire));
}

inline bool LatestPartner(std::size_t i, Time now, Partner& out) {
    return i < partners.size() && partners[i].Load(out, 3) && Recent(now, out.light.ns) &&
           out.light.strength > 0.f;
}

// The upscaler's seam (Seam), another player's flares and burst counted too.
inline float SeamOfAll(Time now) {
    float seam = Seam(now);
    if (AnyPartner(now)) {
        for (std::size_t i = 0; i < partners.size(); ++i) {
            if (Partner p{}; LatestPartner(i, now, p)) {
                seam = std::max(seam, Seam(Hits{.ns = p.hit_ns, .burst = p.burst_ns}, now));
            }
        }
    }
    return seam;
}

} // namespace VR::Moonlight
