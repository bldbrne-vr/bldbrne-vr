// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include "core/vr/coop_difficulty.h"

// Co-op: what a VR player's build tells the other players' builds about his head and hands, beside
// the game's own netcode (which sends where he stands and which animation plays, never his arms).
// One small frame, sent on the P2P side channel (core/libraries/network/sockets.h P2PSideSend)
// about 30 times a second. Pure (tests/test_coop_pose.cpp).
//
// The poses are in the hunter's own frame: the origin at his feet (the game's character
// position), +y up, -z the way his body faces, metres; a receiver puts them on its copy of that
// hunter wherever the game's netcode has him, so the two never fight over where he stands.
namespace VR::Coop {

struct Vec3 {
    float x{0.0f}, y{0.0f}, z{0.0f};
};
struct Quat {
    float x{0.0f}, y{0.0f}, z{0.0f}, w{1.0f};
};
struct Pose {
    Vec3 pos{};
    Quat rot{};
};

enum Flags : std::uint8_t {
    // The Blood Vial is in his hand (armed, not yet used): the receiver shows the game's own
    // vial there.
    VialInHand = 1 << 0,
    LeftValid = 1 << 1,
    RightValid = 1 << 2,
    // The sender drives his arms himself right now (first person, not in a cinematic or a menu):
    // off, the receiver lets the game's own animation show.
    Driving = 1 << 3,
};

enum Finger : std::uint8_t {
    Thumb = 1 << 0,
    Index = 1 << 1,
    Middle = 1 << 2,
    RingPinky = 1 << 3,
    FingersValid = 1 << 7,
};
// The byte from the three curls the controllers give (0..1: thumb, index, the grip's three).
constexpr std::uint8_t PackFingers(float thumb, float index, float grip) {
    return static_cast<std::uint8_t>(FingersValid | (thumb > 0.5f ? Thumb : 0) | (index > 0.5f ? Index : 0) |
                                     (grip > 0.5f ? Middle | RingPinky : 0));
}

// A punch still closes the drawn fist. Leave the social-valid bit clear so
// even older peers ignore it for contact. Zero remains the native hand pose.
constexpr std::uint8_t PunchFingers = Index | Middle | RingPinky;
constexpr bool DrawCurls(std::uint8_t bits) {
    return (bits & FingersValid) || bits == PunchFingers;
}

struct Frame {
    std::uint8_t flags{0};
    std::uint16_t seq{0};
    // Where the sender's game has his hunter (world, m) and his body's facing (rad): the receiver
    // matches the frame to its copy of that hunter by it.
    Vec3 feet{};
    float yaw{0.0f};
    Pose head{};
    Pose left{};
    Pose right{};
    // Each hand's fingers in one byte (the user, 2026-12-08: "pack them in a single byte 4 fingers
    // 1bit each. Ring and pinky are 1 bit together"): a set bit is a curled finger; FingersValid:
    // the sender tracks that hand's fingers at all (off: the game's own hand shape stays).
    std::array<std::uint8_t, 2> fingers{}; // Left, Right
    // Where he looks, from his body's forward (rad): yaw + = toward his left arm, pitch + = up. head_valid
    // off: the game's own head stays.
    bool head_valid{false};
    float head_yaw{0.0f};
    float head_pitch{0.0f};
    // Each hand's weapon parts hidden on the sender (a held item puts the gun away, the music box
    // the right weapon; Left, Right): 0 none, 1 all four parts, 2 part 1 alone, 3 part 0 alone.
    std::array<std::uint8_t, 2> hide{};
    // The quick item he holds in his left hand (a Molotov, a bell, a knife: the game's goods id;
    // 0: none): the receiver draws it in his fist.
    std::uint16_t held{0};
    // His eye in his own frame (m; +-1.27 m to the sides, up to 2.55 m high): where his headset
    // is over his feet. The receiver's body solve leans, ducks and sizes his upper body to it.
    bool eye_valid{false};
    Vec3 eye{};
    // When the sender made it, on his own clock (steady time in 2 ms steps, one byte, a wrap every
    // 512 ms; no date, the user 2026-12-12: "a session based timestamp ... minimal number of
    // bytes"): the receiver plays his hands a little in the past, between two frames (HandTrack).
    std::uint8_t clock{0};
};

// The wire form, 36 bytes (the user, 2026-12-08: "Byte pack as much data as possible, hyper compress
// info"), little-endian:
//   0  'B' 'V'                      magic
//   2  version (high 4 bits) | flags (low 4 bits)
//   3  seq (8 bits; 30 a second, so a wrap every 8.5 s: Newer)
//   4  feet x, y, z: 3 x int16, half metres (the receiver only matches a hunter by it)
//  10  left hand, 9 bytes; 19 right hand, 9 bytes: 72 bits each, low bit first:
//        position x, y - 1 m, z: 3 x 11 bits signed, steps of 2 mm (+-2.046 m)
//        rotation: 2 bits (which component is the largest, left out) + 3 x 10 bits signed
//                  (the other three over 0.7071, its sign made positive)
//        fingers: 4 bits (Thumb, Index, Middle, RingPinky), then 1 bit FingersValid, then 2 bits:
//                 that hand's weapon parts hidden (Frame::hide)
//  28  head yaw, pitch: 2 x int8 in steps of 1.5 degrees (yaw -128: no head sent)
//  30  the quick item in his left hand: its goods id, uint16 (0: none)
//  32  his eye over his feet: x, z int8 and y uint8, centimetres (y 0: none sent): the lean, the
//      duck and his height
//  35  his clock: steady time in 2 ms steps, the low 8 bits (Frame::clock)
// The body's yaw is not sent (the game's netcode has it).
inline constexpr std::uint8_t Version = 7;
inline constexpr std::size_t WireSize = 36;
inline constexpr float HeadUnit = 0.02617994f; // 1.5 degrees a step: +-190 degrees in a byte
inline constexpr float HandYBias = 1.0f;

namespace Detail {
inline bool Finite(const Pose& pose) {
    return std::isfinite(pose.pos.x) && std::isfinite(pose.pos.y) && std::isfinite(pose.pos.z) &&
           std::isfinite(pose.rot.x) && std::isfinite(pose.rot.y) && std::isfinite(pose.rot.z) &&
           std::isfinite(pose.rot.w);
}
struct Bits {
    std::uint8_t* p;
    unsigned at{0};
    void Put(std::uint32_t v, unsigned n) {
        for (unsigned i = 0; i < n; ++i, ++at) {
            if ((v >> i) & 1u) {
                p[at >> 3] = static_cast<std::uint8_t>(p[at >> 3] | (1u << (at & 7)));
            }
        }
    }
};
struct BitsIn {
    const std::uint8_t* p;
    unsigned at{0};
    std::uint32_t Get(unsigned n) {
        std::uint32_t v = 0;
        for (unsigned i = 0; i < n; ++i, ++at) {
            v |= static_cast<std::uint32_t>((p[at >> 3] >> (at & 7)) & 1u) << i;
        }
        return v;
    }
    std::int32_t GetSigned(unsigned n) {
        const std::uint32_t v = Get(n);
        return (v & (1u << (n - 1))) ? static_cast<std::int32_t>(v) - (1 << n) : static_cast<std::int32_t>(v);
    }
};
inline std::uint32_t Quant(float v, float unit, int limit, unsigned bits) {
    const int q = std::clamp(static_cast<int>(std::lround(v / unit)), -limit, limit);
    return static_cast<std::uint32_t>(q) & ((1u << bits) - 1u);
}
inline void PutHand(std::uint8_t* at, const Pose& pose, std::uint8_t fingers, std::uint8_t hide) {
    Bits b{at};
    b.Put(Quant(pose.pos.x, 0.002f, 1023, 11), 11);
    b.Put(Quant(pose.pos.y - HandYBias, 0.002f, 1023, 11), 11);
    b.Put(Quant(pose.pos.z, 0.002f, 1023, 11), 11);
    float q[4] = {pose.rot.x, pose.rot.y, pose.rot.z, pose.rot.w};
    const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(len > 1e-6f)) {
        q[0] = q[1] = q[2] = 0.0f;
        q[3] = 1.0f;
    } else {
        for (float& c : q) {
            c /= len;
        }
    }
    unsigned big = 0;
    for (unsigned i = 1; i < 4; ++i) {
        if (std::fabs(q[i]) > std::fabs(q[big])) {
            big = i;
        }
    }
    const float sign = q[big] < 0.0f ? -1.0f : 1.0f;
    b.Put(big, 2);
    for (unsigned i = 0; i < 4; ++i) {
        if (i != big) {
            b.Put(Quant(q[i] * sign, 0.70710678f / 511.0f, 511, 10), 10);
        }
    }
    b.Put(fingers & 0x0Fu, 4);
    b.Put((fingers & FingersValid) ? 1u : 0u, 1); // bit 69
    b.Put(hide & 3u, 2);                          // bits 70, 71 (72 bits a hand, no more)
}
inline void GetHand(const std::uint8_t* at, Pose& pose, std::uint8_t& fingers, std::uint8_t& hide) {
    BitsIn b{at};
    pose.pos.x = static_cast<float>(b.GetSigned(11)) * 0.002f;
    pose.pos.y = static_cast<float>(b.GetSigned(11)) * 0.002f + HandYBias;
    pose.pos.z = static_cast<float>(b.GetSigned(11)) * 0.002f;
    const unsigned big = b.Get(2);
    float q[4]{};
    float sum = 0.0f;
    for (unsigned i = 0; i < 4; ++i) {
        if (i != big) {
            q[i] = static_cast<float>(b.GetSigned(10)) * (0.70710678f / 511.0f);
            sum += q[i] * q[i];
        }
    }
    q[big] = std::sqrt(std::max(0.0f, 1.0f - sum));
    // (Three components at their largest are longer than 1: always a unit rotation out.)
    const float norm = std::sqrt(sum + q[big] * q[big]);
    for (float& v : q) {
        v = norm > 1e-6f ? v / norm : 0.0f;
    }
    if (!(norm > 1e-6f)) {
        q[3] = 1.0f;
    }
    pose.rot = {q[0], q[1], q[2], q[3]};
    fingers = static_cast<std::uint8_t>(b.Get(4));
    if (b.Get(1) & 1u) {
        fingers = static_cast<std::uint8_t>(fingers | FingersValid);
    }
    hide = static_cast<std::uint8_t>(b.Get(2));
}
} // namespace Detail

inline std::array<std::uint8_t, WireSize> Encode(const Frame& f) {
    std::array<std::uint8_t, WireSize> out{};
    out[0] = 'B';
    out[1] = 'V';
    out[2] = static_cast<std::uint8_t>((Version << 4) | (f.flags & 0x0F));
    out[3] = static_cast<std::uint8_t>(f.seq);
    const float feet[3] = {f.feet.x, f.feet.y, f.feet.z};
    for (int i = 0; i < 3; ++i) {
        const float v = std::isfinite(feet[i]) ? feet[i] : 0.0f;
        const auto q = static_cast<std::int16_t>(std::clamp(std::lround(v * 2.0f), -32767L, 32767L));
        std::memcpy(out.data() + 4 + 2 * i, &q, 2);
    }
    Detail::PutHand(out.data() + 10, f.left, f.fingers[0], f.hide[0]);
    Detail::PutHand(out.data() + 19, f.right, f.fingers[1], f.hide[1]);
    const bool head = f.head_valid && std::isfinite(f.head_yaw) && std::isfinite(f.head_pitch);
    out[28] = static_cast<std::uint8_t>(static_cast<std::int8_t>(
        head ? std::clamp(std::lround(f.head_yaw / HeadUnit), -127L, 127L) : -128L));
    out[29] = static_cast<std::uint8_t>(static_cast<std::int8_t>(
        head ? std::clamp(std::lround(f.head_pitch / HeadUnit), -60L, 60L) : 0L));
    std::memcpy(out.data() + 30, &f.held, 2);
    if (f.eye_valid && std::isfinite(f.eye.x) && std::isfinite(f.eye.y) && std::isfinite(f.eye.z)) {
        out[32] = static_cast<std::uint8_t>(static_cast<std::int8_t>(std::clamp(std::lround(f.eye.x * 100.0f), -127L, 127L)));
        out[33] = static_cast<std::uint8_t>(std::clamp(std::lround(f.eye.y * 100.0f), 1L, 255L));
        out[34] = static_cast<std::uint8_t>(static_cast<std::int8_t>(std::clamp(std::lround(f.eye.z * 100.0f), -127L, 127L)));
    }
    out[35] = f.clock;
    return out;
}

// False for anything that is not a frame of this version (a stranger's packet, another build's).
// Every bit pattern of a right-sized frame decodes to bounded numbers: positions within 2.05 m
// of the feet's column, unit rotations.
inline bool Decode(const std::uint8_t* data, std::size_t size, Frame& f) {
    if (data == nullptr || size != WireSize || data[0] != 'B' || data[1] != 'V' ||
        (data[2] >> 4) != Version) {
        return false;
    }
    f = {};
    f.flags = static_cast<std::uint8_t>(data[2] & 0x0F);
    f.seq = data[3];
    std::int16_t q[3]{};
    std::memcpy(q, data + 4, 6);
    f.feet = {q[0] * 0.5f, q[1] * 0.5f, q[2] * 0.5f};
    Detail::GetHand(data + 10, f.left, f.fingers[0], f.hide[0]);
    Detail::GetHand(data + 19, f.right, f.fingers[1], f.hide[1]);
    const auto yaw = static_cast<std::int8_t>(data[28]);
    const auto pitch = static_cast<std::int8_t>(data[29]);
    f.head_valid = yaw != -128;
    f.head_yaw = f.head_valid ? static_cast<float>(yaw) * HeadUnit : 0.0f;
    f.head_pitch = f.head_valid ? static_cast<float>(std::clamp<int>(pitch, -60, 60)) * HeadUnit : 0.0f;
    std::memcpy(&f.held, data + 30, 2);
    f.eye_valid = data[33] != 0;
    if (f.eye_valid) {
        f.eye = {static_cast<std::int8_t>(data[32]) * 0.01f, data[33] * 0.01f,
                 static_cast<std::int8_t>(data[34]) * 0.01f};
    }
    f.clock = data[35];
    return true;
}

// A frame's clock byte from a steady time (ns).
inline constexpr std::int64_t ClockStepNs = 2'000'000;
constexpr std::uint8_t ClockOf(std::int64_t steady_ns) {
    return static_cast<std::uint8_t>((steady_ns / ClockStepNs) & 0xFF);
}

// The other player's hands as we draw them (the user, 2026-12-12: "Play your partner's hands about
// 50 ms in the past, blending evenly between the two frames on either side of that moment"): his
// frames by his clock, his clock mapped onto ours by the quickest arrival lately; the hands are
// drawn a short interval behind that, between the two frames around the moment, so they move evenly
// however the network spaces his frames. Past his newest frame his hands go on the way they moved
// for at most CarryOnNs, slowing to a stop, then hold. A gap of GapNs, or a clock that runs
// backward, starts afresh. Pure; the receiver's mutex guards it.
//
// The delay is PlayDelayNs at least, more when his frames come further apart or later than his
// quickest (a game at a low frame rate sends less often; a busy route delays some): his largest
// gap between frames lately plus his latest arrival, up to MaxDelayNs, so his hands rarely run
// past his newest frame (in the mock at 30 fps they did a third of the time, 50 ms behind, and
// jumped back on every turn of the hand). Once moving, the delay changes slowly (DelaySlew).
inline constexpr std::int64_t PlayDelayNs = 50'000'000;
inline constexpr std::int64_t MaxDelayNs = 150'000'000;
inline constexpr float DelaySlew = 0.1f; // the delay changes by at most a tenth of the time passing
inline constexpr std::int64_t CarryOnNs = 100'000'000;
inline constexpr std::int64_t GapNs = 200'000'000;
struct HandTrack {
    struct Sample {
        std::int64_t t{}; // his clock, unwrapped (ns)
        std::array<Pose, 2> hand{};
        std::array<bool, 2> valid{};

        bool RepeatsAfterIdle(const Sample& before) const {
            return t - before.t >= 100'000'000 && valid == before.valid &&
                   std::memcmp(&hand, &before.hand, sizeof(hand)) == 0;
        }
    };
    std::array<Sample, 8> s{};
    int n{0};
    std::int64_t offset{};    // our arrival time minus his clock (ns): the quickest lately
    std::int64_t last_in{};   // our time of his newest frame
    std::uint8_t last_clock{};
    std::array<std::int64_t, 8> late{}; // each frame's arrival after his quickest (ns), with s
    std::int64_t delay{PlayDelayNs};    // the delay in use (ns), eased toward wanted
    std::int64_t wanted{PlayDelayNs};   // only changes when a frame arrives
    std::int64_t drawn_at{0};           // our time of the last Hands()
    // (Tests: how often the hands went past his newest frame, the largest drop of the mapping.)
    mutable int carried{0};
    std::int64_t drop_most{0};
    float sent_fastest{0.0f}; // his left hand's fastest between two of his frames (m/s)

    void Push(std::uint8_t clock, std::int64_t now, const Pose& left, bool left_valid, const Pose& right,
              bool right_valid) {
        std::int64_t t = 0;
        if (n == 0 || now - last_in > GapNs) {
            n = 0;
            t = 0;
        } else {
            const auto d = static_cast<std::uint8_t>(clock - last_clock);
            if (d == 0 || d >= 128) {
                return; // (a repeat, or older than the newest)
            }
            t = s[static_cast<std::size_t>(n - 1)].t + d * ClockStepNs;
        }
        // (The mapping may only grow slowly, half a millisecond a frame: a slower route lately is
        // followed in seconds, a quicker one at once.)
        const std::int64_t before = offset;
        offset = n == 0 ? now - t : std::min(offset + 500'000, now - t);
        if (n != 0 && before - offset > drop_most) {
            drop_most = before - offset;
        }
        // A stationary sender sends keepalives roughly 100 ms apart. When it resumes
        // fast updates, start from the last identical pose. Never discard motion or
        // shorten the buffer for a sender that is still updating slowly.
        if (n >= 3 && delay > PlayDelayNs) {
            const auto last = static_cast<std::size_t>(n - 1);
            const auto& prev = s[last];
            if (t - prev.t <= PlayDelayNs && prev.RepeatsAfterIdle(s[last - 1]) &&
                s[last - 1].RepeatsAfterIdle(s[last - 2])) {
                s[0] = prev;
                late[0] = late[last];
                n = 1;
            }
        }
        if (n == static_cast<int>(s.size())) {
            std::move(s.begin() + 1, s.end(), s.begin());
            std::move(late.begin() + 1, late.end(), late.begin());
            --n;
        }
        late[static_cast<std::size_t>(n)] = now - t - offset;
        if (n > 0 && left_valid && s[static_cast<std::size_t>(n - 1)].valid[0]) {
            const Sample& p = s[static_cast<std::size_t>(n - 1)];
            const float dx = left.pos.x - p.hand[0].pos.x, dy = left.pos.y - p.hand[0].pos.y,
                        dz = left.pos.z - p.hand[0].pos.z;
            const float dt = static_cast<float>(t - p.t) * 1e-9f;
            if (dt > 0.0f) {
                sent_fastest = std::max(sent_fastest, std::sqrt(dx * dx + dy * dy + dz * dz) / dt);
            }
        }
        s[static_cast<std::size_t>(n++)] = {t, {left, right}, {left_valid, right_valid}};
        last_in = now;
        last_clock = clock;
        wanted = Wanted();
        // A single sample was stationary. Seed the buffer from the first real interval
        // before motion starts, rather than spending the first second overshooting it.
        if (n == 2)
            delay = wanted;
    }

    // Allow for both the longest recent send interval and the latest arrival.
    std::int64_t Wanted() const {
        std::int64_t gap = 0, most_late = 0;
        for (int i = 0; i < n; ++i) {
            if (i > 0) {
                gap = std::max(gap, s[static_cast<std::size_t>(i)].t - s[static_cast<std::size_t>(i - 1)].t);
            }
            most_late = std::max(most_late, late[static_cast<std::size_t>(i)]);
        }
        return std::clamp(gap + most_late + 5'000'000, PlayDelayNs, MaxDelayNs);
    }

    // The hands at our time `now`; false: nothing to draw yet.
    bool Hands(std::int64_t now, std::array<Pose, 2>& out, std::array<bool, 2>& valid) {
        if (n == 0) {
            return false;
        }
        const std::int64_t passed = drawn_at != 0 && now > drawn_at ? now - drawn_at : 0;
        const auto step = static_cast<std::int64_t>(static_cast<float>(passed) * DelaySlew);
        delay = drawn_at == 0 ? wanted : delay + std::clamp(wanted - delay, -step, step);
        drawn_at = now;
        const std::int64_t at = now - offset - delay;
        const Sample& newest = s[static_cast<std::size_t>(n - 1)];
        if (n == 1 || at >= newest.t) {
            out = newest.hand;
            valid = newest.valid;
            ++carried;
            if (n >= 2) {
                // On the way his last two frames went, slowing to a stop: v (b - b^2 / 2C).
                const Sample& before = s[static_cast<std::size_t>(n - 2)];
                const float span = static_cast<float>(newest.t - before.t);
                const float b = static_cast<float>(std::min(at - newest.t, CarryOnNs));
                const float c = static_cast<float>(CarryOnNs);
                // Extrapolating a whole slow update can hit a palm that the sender
                // never reached. Keep full prediction through 50 ms and taper to
                // zero at 100 ms. Interpolated frames are unchanged.
                const float trust = std::clamp((c - span) / (c * .5f), 0.f, 1.f);
                const float go = span > 0.f ? (b - b * b / (2.f * c)) / span * trust : 0.f;
                for (std::size_t h = 0; h < 2; ++h) {
                    if (valid[h] && before.valid[h]) {
                        out[h].pos.x += (newest.hand[h].pos.x - before.hand[h].pos.x) * go;
                        out[h].pos.y += (newest.hand[h].pos.y - before.hand[h].pos.y) * go;
                        out[h].pos.z += (newest.hand[h].pos.z - before.hand[h].pos.z) * go;
                    }
                }
            }
            return true;
        }
        int i = n - 2;
        while (i > 0 && s[static_cast<std::size_t>(i)].t > at) {
            --i;
        }
        const Sample& a = s[static_cast<std::size_t>(std::max(i, 0))];
        const Sample& b = s[static_cast<std::size_t>(std::max(i, 0) + 1)];
        if (at <= a.t) {
            out = a.hand;
            valid = a.valid;
            return true;
        }
        const float k = static_cast<float>(at - a.t) / static_cast<float>(b.t - a.t);
        for (std::size_t h = 0; h < 2; ++h) {
            valid[h] = b.valid[h];
            if (!a.valid[h] || !b.valid[h]) {
                out[h] = b.hand[h];
                continue;
            }
            const Pose& p = a.hand[h];
            const Pose& q = b.hand[h];
            out[h].pos = {p.pos.x + (q.pos.x - p.pos.x) * k, p.pos.y + (q.pos.y - p.pos.y) * k,
                          p.pos.z + (q.pos.z - p.pos.z) * k};
            // (The shorter way round, then normalised: frames 33 ms apart turn little.)
            const float dot = p.rot.x * q.rot.x + p.rot.y * q.rot.y + p.rot.z * q.rot.z + p.rot.w * q.rot.w;
            const float sg = dot < 0.0f ? -1.0f : 1.0f;
            Quat r{p.rot.x + (q.rot.x * sg - p.rot.x) * k, p.rot.y + (q.rot.y * sg - p.rot.y) * k,
                   p.rot.z + (q.rot.z * sg - p.rot.z) * k, p.rot.w + (q.rot.w * sg - p.rot.w) * k};
            const float len = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w);
            out[h].rot = len > 1e-6f ? Quat{r.x / len, r.y / len, r.z / len, r.w / len} : q.rot;
        }
        return true;
    }
};

// Session hello is separate from arm frames so their wire format stays compatible.
struct HpPolicy {
    std::uint16_t boss{}, enemy{};
    bool normalize_native{}; // local only, never encoded in the v1 fallback
    bool operator==(const HpPolicy&) const = default;
};
constexpr HpPolicy PresetHp(DifficultyPolicy policy) {
    return {static_cast<std::uint16_t>(policy.boss_hp), static_cast<std::uint16_t>(policy.enemy_hp),
            policy.guests != 0};
}
// Guests report whether they hear everyone. Only the host decides that everyone agreed,
// then repeats the decision even if a guest-to-guest link goes quiet. A guest that missed
// the last vote can therefore catch up without waiting for that link to return.
// With an older build among them it stays off for everyone, and the game does what it does by itself.
struct ClassicParty {
    enum class Owner { Local, Silent, Pending, Confirmed };
    static constexpr std::int64_t DoubtNs = 3'000'000'000; // (a load silences the hellos one by one)
    std::uint64_t room{};
    std::int64_t doubt{}, last_join{};
    std::uint16_t host_member{};
    // connected: the members a link is up to; speaking: those whose hello is fresh; able: those of
    // them who know the same Classic rule. joined stays fixed across port changes.
    // agreeing: those of them who hear everyone (StaggerHello::all).
    // The room's partners as this counts them: a fourth one is the held seat of a guest who is back.
    static constexpr std::size_t Members(std::size_t partners) {
        return partners == MaxGuests + 1 ? MaxGuests : partners;
    }
    // We hear everyone, and each knows the rule: our own word to them.
    static constexpr bool Hears(std::size_t members, int connected, int able) {
        return members >= 1 && members <= MaxGuests && connected == static_cast<int>(members) &&
               able == connected;
    }
    // The guests it is agreed for, 0: it is not. (No link at all, as in our own load: not now, but the
    // agreement stays.)
    unsigned Select(std::int64_t now, std::uint64_t active_room, std::size_t members, int connected,
                    int speaking, int able, int agreeing, std::int64_t joined, Owner owner = Owner::Local,
                    std::uint16_t host = 0) {
        if (!active_room || members < 1 || members > MaxGuests) {
            *this = {};
            return 0;
        }
        if (room != active_room || last_join != joined || host_member != host) {
            *this = {};
        }
        if ((owner == Owner::Confirmed && able > 0 && connected > 0) ||
            (owner == Owner::Local && Hears(members, connected, able) && agreeing == connected)) {
            room = active_room;
            last_join = joined;
            host_member = host;
        }
        // Allow the host to finish loading, but do not retain a withdrawn decision.
        if (owner != Owner::Pending && (owner == Owner::Confirmed || speaking <= able)) {
            doubt = 0;
        } else if (!doubt) {
            doubt = now;
        } else if (now - doubt >= DoubtNs) {
            room = 0;
        }
        return room && connected > 0 ? static_cast<unsigned>(members) : 0;
    }
};
// Only the owner multiplies the settings. The v1 hello carries final bonuses,
// including for older guests, whose decoders reject anything above +300%.
inline constexpr std::uint16_t MaxHpBonus = 300;
// Only the preset name travels (DifficultyHello). The wider bonuses are local to HpRate.
inline constexpr unsigned HpBonusBits = 10;
inline constexpr std::uint16_t MaxPresetBonus = (1u << HpBonusBits) - 1;
static_assert([] {
    for (const auto& scale : party_scales)
        for (unsigned i = 0; i < MaxGuests; ++i)
            if (scale.boss_hp[i] > MaxPresetBonus || scale.enemy_hp[i] > MaxPresetBonus)
                return false;
    return true;
}(), "Co-op HP bonuses must fit the HpRate fields");
inline HpPolicy PartyHp(HpPolicy settings, std::size_t confirmed_guests, bool per_guest) {
    // Keep the flat settings in a disabled hello. Sending zero during a reconnect
    // would make guests treat a temporary loss of agreement as an explicit opt-out.
    if (!per_guest || confirmed_guests < 2 || confirmed_guests > MaxGuests)
        return settings;
    const auto total = [confirmed_guests](std::uint16_t pct) {
        return static_cast<std::uint16_t>(std::min<std::size_t>(MaxHpBonus, pct * confirmed_guests));
    };
    return {total(settings.boss), total(settings.enemy)};
}
struct SessionHello {
    std::uint64_t room{};
    HpPolicy hp{};
    std::uint8_t seq{};
    bool world_host{}; // Native hunter type, shared for remote actor matching.
    bool enabled{}; // Only the matching room owner decides when the group is ready.
};
inline const HpPolicy* SessionHp(std::uint64_t room, bool owner, bool ready,
                                 const HpPolicy& local, const SessionHello& owner_hello) {
    if (!room || !ready) {
        return nullptr;
    }
    if (owner) {
        return &local;
    }
    return owner_hello.room == room && owner_hello.enabled ? &owner_hello.hp : nullptr;
}
inline bool AllHpPeersReady(std::size_t members, int peers, int capable) {
    return peers > 0 && static_cast<std::size_t>(peers) == members && capable == peers;
}

// A reconnect can produce native packets before the peer sends a new hello.
// Preserve the original deadline on every reconnect attempt. A suspended
// pose loop can also miss every hello during a long boss introduction.
struct HpReconnectGrace {
    // The first guest can leave a cutscene ~2s ahead of the host. Allow
    // another two seconds for the host's preset and both guests' echoes.
    static constexpr std::int64_t ResumeWindow = 4'000'000'000;
    static constexpr std::int64_t Window = 5'000'000'000;
    std::uint64_t room{}, revision{};
    std::int64_t until{};
    HpPolicy applied{};
    Difficulty preset{};
    DifficultyPolicy Effective() const {
        return room && applied.normalize_native ? PolicyFor(preset, static_cast<unsigned>(confirmed_count))
                                                : DifficultyPolicy{};
    }
    std::uint64_t preset_group{}; // the room where a preset with two guests or more was agreed
    std::int64_t fallback_after{};
    std::size_t confirmed_count{};
    std::array<std::uint64_t, 8> confirmed{};

    const HpPolicy* Select(std::int64_t now, std::uint64_t active_room, std::uint64_t authority_revision,
                           std::size_t members, const HpPolicy* agreed, std::span<const std::uint64_t> peers,
                           std::int64_t previous_tick = 0, Difficulty voted = Difficulty::Custom) {
        // The v1 hello can resume a few ticks before the preset handshake.
        // Do not briefly stack the fallback bonus on a native boss multiplier.
        // The shipping legacy hello is 0/0 even on Normal, Hard and Nightmare.
        // It says nothing about a pending preset vote. Only bridge an already
        // confirmed preset, never a legacy opt-out or a different membership.
        const bool legacy = agreed && !agreed->normalize_native;
        const bool fallback = legacy && (agreed->boss || agreed->enemy);
        if (room && room == active_room && revision == authority_revision && members == confirmed_count &&
            (!agreed || (applied.normalize_native && legacy)) &&
            std::all_of(peers.begin(), peers.end(), [this](auto id) {
                const auto end = confirmed.begin() + confirmed_count;
                return std::find(confirmed.begin(), end, id) != end;
            })) {
            // Only resume with the same party. The previous tick must itself
            // have confirmed the preset, so a retry can never renew the grace.
            // A pause just shorter than Window also ages out the three-second
            // hellos. Give the vote time to finish on the first tick back.
            if (applied.normalize_native && previous_tick > 0 && now - previous_tick >= 3'000'000'000 &&
                until - previous_tick == Window && peers.size() == members)
                until = now + ResumeWindow;
            if (now < until)
                return &applied;
        }
        if (active_room && agreed && (agreed->boss || agreed->enemy) &&
            !peers.empty() && peers.size() == members && members <= confirmed.size()) {
            // When a reserved seat finally expires, the survivors' older
            // hellos can precede the smaller party's preset by one or two ticks.
            // Stay native during that gap. Never reuse the larger party's HP.
            if (fallback && preset_group == active_room && members < confirmed_count &&
                std::all_of(peers.begin(), peers.end(), [this](auto id) {
                    const auto end = confirmed.begin() + confirmed_count;
                    return std::find(confirmed.begin(), end, id) != end;
                })) {
                if (!fallback_after)
                    fallback_after = now + 1'500'000'000;
                if (now < fallback_after) {
                    room = 0;
                    return nullptr;
                }
            }
            preset_group = agreed->normalize_native && members >= 2 ? active_room : 0;
            fallback_after = 0;
            room = active_room;
            revision = authority_revision;
            until = now + Window;
            applied = *agreed;
            preset = voted;
            confirmed_count = members;
            std::copy(peers.begin(), peers.end(), confirmed.begin());
            return &applied;
        }
        room = 0;
        return nullptr;
    }
};
inline constexpr std::size_t HelloWire = 17;
inline auto EncodeHello(const SessionHello& h) {
    std::array<std::uint8_t, HelloWire> b{'B', 'H', 1, h.seq};
    for (unsigned i = 0; i < 8; ++i) {
        b[4 + i] = static_cast<std::uint8_t>(h.room >> (8 * i));
    }
    b[12] = static_cast<std::uint8_t>(h.hp.boss);
    b[13] = static_cast<std::uint8_t>(h.hp.boss >> 8);
    b[14] = static_cast<std::uint8_t>(h.hp.enemy);
    b[15] = static_cast<std::uint8_t>(h.hp.enemy >> 8);
    b[16] = static_cast<std::uint8_t>(h.enabled) | (static_cast<std::uint8_t>(h.world_host) << 1);
    return b;
}
inline bool DecodeHello(const std::uint8_t* b, std::size_t size, SessionHello& h) {
    if (!b || size != HelloWire || b[0] != 'B' || b[1] != 'H' || b[2] != 1 || b[16] > 3) {
        return false;
    }
    SessionHello out{};
    for (unsigned i = 0; i < 8; ++i) {
        out.room |= std::uint64_t{b[4 + i]} << (8 * i);
    }
    out.hp = {static_cast<std::uint16_t>(b[12] | b[13] << 8),
              static_cast<std::uint16_t>(b[14] | b[15] << 8)};
    if (!out.room || out.hp.boss > MaxHpBonus || out.hp.enemy > MaxHpBonus) {
        return false;
    }
    out.seq = b[3];
    out.enabled = (b[16] & 1) != 0;
    out.world_host = (b[16] & 2) != 0;
    h = out;
    return true;
}

// "I know Classic's numbers", for this room and party size. The v1 health hello stays byte-for-byte
// compatible: older builds ignore this separate packet rather than rejecting our HP settings.
struct StaggerHello {
    std::uint64_t room{};
    std::uint8_t guests{};
    bool all{}; // guest: hears every partner. Host: the whole party agreed.
    bool owner{}; // Do not mistake a guest's old vote for a decision after a host change.

    // It stands for Classic's numbers (party_scales): change it with them, so neither build mistakes
    // the other for a compatible peer. BH2 (0.9.9) had none, BH9 only one for three guests, BH10
    // (one day of builds) no `all`. A BH11 host said only that it heard everyone.
    // BH12 used the previous three- and four-hunter Classic values.
    static constexpr std::uint8_t Version = 13, All = 0x80, Host = 0x40;
    auto Encode() const {
        const auto flags = static_cast<std::uint8_t>(guests | (all ? All : 0) | (owner ? Host : 0));
        std::array<std::uint8_t, 12> wire{'B', 'H', Version, flags};
        for (unsigned i = 0; i < 8; ++i)
            wire[4 + i] = static_cast<std::uint8_t>(room >> (8 * i));
        return wire;
    }

    static StaggerHello Decode(const std::uint8_t* data, std::size_t size) {
        if (!data || size != 12 || data[0] != 'B' || data[1] != 'H' || data[2] != Version)
            return {};
        StaggerHello h{0, static_cast<std::uint8_t>(data[3] & ~(All | Host)),
                       (data[3] & All) != 0, (data[3] & Host) != 0};
        if (h.guests < 1 || h.guests > MaxGuests)
            return {};
        for (unsigned i = 0; i < 8; ++i)
            h.room |= std::uint64_t{data[4 + i]} << (8 * i);
        return h;
    }

    bool Matches(std::uint64_t id, std::size_t count, std::int64_t received,
                 std::int64_t since, std::int64_t now) const {
        return room && room == id && guests == count && received >= since &&
               received <= now && now - received < 3'000'000'000;
    }
};

// This packet's version stands for the exact PolicyFor table. Change it when changing those
// numbers. BH1 remains the owner's legacy policy throughout negotiation.
enum class DifficultyStep : std::uint8_t { Propose, Accept, Confirm };
struct DifficultyHello {
    // BH3 used shorter revive waits and variable cuts per vial.
    // BH4 had Normal 44/66, Hard 55/85 and Nightmare 75/110 health (12-18: a notch harder).
    // BH5 adjusted only Gascoigne's steering and had no damage reports.
    // BH6 used lower boss stagger bonuses (25/40/55 percent per guest).
    // BH7 used 30/45/60 percent boss stagger resistance per guest.
    // BH8 (0.9.9) had weaker enemies for every party, weaker bosses for two guests and no numbers for three.
    // BH9 used the previous three- and four-hunter presets. BH10 through BH13 are Classic.
    // BH14 had the same health but lower Hard and Nightmare stagger resistance.
    // BH15 had lower Normal stagger resistance for three and four hunters.
    // BH16 had lower health, stagger resistance and limb HP for three and four hunters.
    static constexpr std::uint8_t Version = 17;
    std::uint64_t room{};
    std::uint8_t guests{};
    Difficulty preset{};
    DifficultyStep step{};
    std::uint8_t seq{};

    auto Encode() const {
        std::array<std::uint8_t, 15> b{'B', 'H', Version, guests};
        for (unsigned i = 0; i < 8; ++i)
            b[4 + i] = static_cast<std::uint8_t>(room >> (8 * i));
        b[12] = static_cast<std::uint8_t>(preset);
        b[13] = static_cast<std::uint8_t>(step);
        b[14] = seq;
        return b;
    }
    static DifficultyHello Decode(const std::uint8_t* b, std::size_t size) {
        if (!b || size != 15 || b[0] != 'B' || b[1] != 'H' || b[2] != Version ||
            b[3] < 1 || b[3] > MaxGuests || !b[12] || b[12] > 3 || b[13] > 2)
            return {};
        DifficultyHello h{0, b[3], ParseDifficulty(b[12]), static_cast<DifficultyStep>(b[13]), b[14]};
        for (unsigned i = 0; i < 8; ++i)
            h.room |= std::uint64_t{b[4 + i]} << (8 * i);
        return h;
    }
    bool Matches(std::uint64_t id, std::size_t count, std::int64_t received,
                 std::int64_t since, std::int64_t now) const {
        return room && room == id && guests == count && received >= since &&
               received <= now && now - received < 3'000'000'000;
    }
};

struct DifficultyVotes {
    DifficultyHello host{};
    std::array<unsigned, 4> accepts{};
    void Note(const DifficultyHello& h, bool from_owner) {
        if (from_owner && h.step != DifficultyStep::Accept)
            host = h;
        else if (!from_owner && h.step == DifficultyStep::Accept)
            ++accepts[static_cast<unsigned>(h.preset)];
    }

    // Every guest echoes the owner's proposal. Only the matching owner can
    // confirm it, after receiving matching echoes from its whole roster.
    DifficultyHello Reply(std::uint64_t room, std::size_t count, bool owner, bool ready,
                          Difficulty local, bool damage_hook, std::uint8_t seq) const {
        const auto preset = owner ? local : host.preset;
        if (!ready || !room || count < 1 || count > MaxGuests || preset == Difficulty::Custom ||
            (!owner && (host.room != room || host.guests != count)) ||
            (!damage_hook && PolicyFor(preset, static_cast<unsigned>(count)).RaisesDamage()))
            return {};
        const auto step = !owner ? DifficultyStep::Accept :
                          accepts[static_cast<unsigned>(preset)] == count ? DifficultyStep::Confirm :
                                                                            DifficultyStep::Propose;
        return {room, static_cast<std::uint8_t>(count), preset, step, seq};
    }
    DifficultyPolicy Agreed(const DifficultyHello& sent) const {
        if (sent.room && (sent.step == DifficultyStep::Confirm ||
            (sent.step == DifficultyStep::Accept && host.step == DifficultyStep::Confirm &&
             host.preset == sent.preset && host.room == sent.room && host.guests == sent.guests)))
            return PolicyFor(sent.preset, sent.guests);
        return {};
    }
};

// Arcade mode in co-op (the user, 2026-12-21: "in multiplayer, the host decides if it's arcade
// mode or truthful soulslike"): the room's host says his mode twice a second; a guest plays by it
// for as long as it is his room's current host's word. GuestMode keeps it through a load or
// rejoin for ModeHoldNs, until the new host speaks or the hunter has left the visit. Every
// switch moves the guest's max HP (and a lower max cuts his health), so the mode never flickers. A packet of its own: older builds drop it unread and each plays by his own
// mode (core/vr/assist_settings.h).
inline constexpr std::int64_t ModeHoldNs = 60'000'000'000;
struct ModeHello {
    static constexpr std::uint8_t Version = 1;
    std::uint64_t room{};
    bool arcade{};

    auto Encode() const {
        std::array<std::uint8_t, 12> b{'B', 'A', Version, static_cast<std::uint8_t>(arcade ? 1 : 0)};
        for (unsigned i = 0; i < 8; ++i)
            b[4 + i] = static_cast<std::uint8_t>(room >> (8 * i));
        return b;
    }
    static ModeHello Decode(const std::uint8_t* b, std::size_t size) {
        if (!b || size != 12 || b[0] != 'B' || b[1] != 'A' || b[2] != Version || b[3] > 1)
            return {};
        ModeHello h{0, b[3] != 0};
        for (unsigned i = 0; i < 8; ++i)
            h.room |= std::uint64_t{b[4 + i]} << (8 * i);
        return h;
    }
};
// The mode a player plays by: -1 his own; else the host's (0 Truthful, 1 Arcade). `owner`: he
// hosts the room he is in; `current`: `heard` (the last host word, `heard_ns` when; it may be a
// moment newer than `now`, another thread stamps it) is from his room's current owner, for it.
constexpr int HostMode(bool owner, bool current, const ModeHello& heard, std::int64_t heard_ns,
                       std::int64_t now) {
    if (owner || !heard.room || heard_ns <= 0)
        return -1;
    if (current || now - heard_ns < ModeHoldNs)
        return heard.arcade ? 1 : 0;
    return -1;
}

// Seamless co-op (the user, 2026-12-11): "this game keeps the session through a boss kill". A
// packet of its own, so older builds' hello stays as it was (they drop this one unread). Every
// player the game sends to must say it, or no game keeps the session (each ends as the game does).
// Also says whether this player is down (a death kept, waiting to get up) and whether his boss
// bar is up (a dead partner stays down while it is).
inline constexpr std::size_t SeamlessWire = 4;
struct SeamlessState {
    bool on{}, dead{}, boss{};
};
inline std::array<std::uint8_t, SeamlessWire> EncodeSeamless(const SeamlessState& s) {
    return {'B', 'S', 2,
            static_cast<std::uint8_t>((s.on ? 1 : 0) | (s.dead ? 2 : 0) | (s.boss ? 4 : 0))};
}
inline bool DecodeSeamless(const std::uint8_t* b, std::size_t size, SeamlessState& s) {
    // (Version 2 from 12-12: a build whose whereabouts and world chunks carry the room. An older
    // build's word is not ours, so the two never keep a session they cannot follow through.)
    if (!b || size != SeamlessWire || b[0] != 'B' || b[1] != 'S' || b[2] != 2 || b[3] > 7) {
        return false;
    }
    s = {(b[3] & 1) != 0, (b[3] & 2) != 0, (b[3] & 4) != 0};
    return true;
}
inline constexpr std::int64_t SeamlessSilenceNs = 3'000'000'000;
struct SeamlessSeen {
    std::uint32_t addr{};
    std::uint16_t port{};
    std::int64_t at_ns{};
    bool on{};
    bool dead{};
    bool boss{};
    std::int64_t gap_from_ns{}, gap_end_ns{};

    void Receive(std::uint32_t a, std::uint16_t p, std::int64_t now, SeamlessState state) {
        if (addr != a || port != p || !on) {
            gap_from_ns = gap_end_ns = 0;
        } else if (now - at_ns >= SeamlessSilenceNs) {
            gap_from_ns = at_ns;
            gap_end_ns = now;
        }
        addr = a;
        port = p;
        at_ns = now;
        on = state.on;
        dead = state.dead;
        boss = state.boss;
    }
};
struct SeamlessMember {
    std::uint32_t addr{};
    std::uint16_t port{};
    std::int64_t first_ns{}; // since when the game sends to him (a rejoin starts again)
};
// True when there is a partner and every one of them said "on" since he joined, lately.
inline bool AllSeamless(std::int64_t now, std::span<const SeamlessMember> members,
                        std::span<const SeamlessSeen> seen,
                        std::int64_t fresh_ns = SeamlessSilenceNs) {
    return !members.empty() &&
           std::all_of(members.begin(), members.end(), [&](const SeamlessMember& m) {
               return std::any_of(seen.begin(), seen.end(), [&](const SeamlessSeen& s) {
                   return s.on && s.addr == m.addr && s.port == m.port && s.at_ns >= m.first_ns &&
                          now - s.at_ns < fresh_ns;
               });
           });
}

// Seamless co-op, the host's whereabouts for a guest to follow ('B','F'): his map (the game's
// packed map, (area << 24) | (block << 16)), where he stands, how many loads he has finished in
// this session (a new count = he travelled), whether his next load is the Hunter's Dream, and his
// room (its id's low 32 bits: a word of a room before this one is not for this session).
inline constexpr std::size_t FollowWire = 30;
struct Follow {
    std::uint8_t seq{}, loads{};
    bool dream{};
    std::uint32_t map{};
    float x{}, y{}, z{}, heading{};
    std::uint32_t room{};
};
inline std::array<std::uint8_t, FollowWire> EncodeFollow(const Follow& f) {
    std::array<std::uint8_t, FollowWire> b{'B', 'F', 2, f.seq, f.loads,
                                           static_cast<std::uint8_t>(f.dream ? 1 : 0)};
    std::memcpy(b.data() + 6, &f.map, 4);
    const float v[4] = {std::isfinite(f.x) ? f.x : 0.0f, std::isfinite(f.y) ? f.y : 0.0f,
                        std::isfinite(f.z) ? f.z : 0.0f, std::isfinite(f.heading) ? f.heading : 0.0f};
    std::memcpy(b.data() + 10, v, 16);
    std::memcpy(b.data() + 26, &f.room, 4);
    return b;
}
inline bool DecodeFollow(const std::uint8_t* b, std::size_t size, Follow& f) {
    if (!b || size != FollowWire || b[0] != 'B' || b[1] != 'F' || b[2] != 2 || b[5] > 1) {
        return false;
    }
    Follow out{b[3], b[4], b[5] != 0};
    std::memcpy(&out.map, b + 6, 4);
    std::memcpy(&out.room, b + 26, 4);
    float v[4];
    std::memcpy(v, b + 10, 16);
    for (const float x : v) {
        if (!std::isfinite(x) || std::abs(x) > 20000.0f) {
            return false;
        }
    }
    out.x = v[0];
    out.y = v[1];
    out.z = v[2];
    out.heading = v[3];
    if (out.map == 0 || out.map == 0xFFFFFFFFu) {
        return false;
    }
    f = out;
    return true;
}

// Seamless co-op, the host's world state for one map block ('B','W'): the event flag groups a
// block owns (kinds 1, 6 and 7: bosses, doors, shortcuts, lamps lit, NPC and object states; not
// kind 5, the item pickups: loot stays each player's own), 10 groups of 125 bytes a kind. One
// snapshot = 30 groups in 4 chunks of up to 8, so a datagram stays near 1 KB.
inline constexpr std::size_t FlagGroupBytes = 125;
inline constexpr std::size_t BlockGroups = 30;
inline constexpr std::size_t ChunkGroups = 8;
inline constexpr std::size_t BlockChunks = (BlockGroups + ChunkGroups - 1) / ChunkGroups;
inline constexpr std::size_t WorldHeader = 16; // ... + the host's room (its id's low 32 bits)
// The flag group key of group `index` of the block `map` ((area << 24) | (block << 16)); 0 when
// the map is outside the scheme.
constexpr std::uint32_t BlockGroupKey(std::uint32_t map, std::size_t index) {
    const std::uint32_t area = (map >> 24) & 0xFF, block = (map >> 16) & 0xFF;
    constexpr std::uint32_t kinds[3] = {1, 6, 7};
    if (area == 0 || area > 99 || block > 9 || index >= BlockGroups) {
        return 0;
    }
    return kinds[index / 10] * 10'000 + area * 100 + block * 10 + static_cast<std::uint32_t>(index % 10);
}
// The last world packet has six groups. Older peers leave the top two bits
// clear and ignore them on receipt. Only mirror an unambiguous sky, never
// neighbouring global flags (quests, inventory, etc.).
static_assert(BlockGroups % ChunkGroups == 6);
constexpr std::uint8_t SkyCode(std::uint8_t flags) {
    switch (flags & 0xe0) { // 9800, 9801, 9802 (group 9, byte 100, MSB first)
    case 0x80: return 1;
    case 0x40: return 2;
    case 0x20: return 3;
    default: return 0;
    }
}
constexpr std::uint8_t WithSky(std::uint8_t flags, std::uint8_t sky) {
    return sky >= 1 && sky <= 3 ? (flags & 0x1f) | (0x100u >> sky) : flags;
}

struct WorldChunk {
    std::uint32_t map{};
    std::uint16_t snap{};
    std::uint8_t first{}, count{}, present{}; // present: a bit per group of this chunk
    std::array<std::array<std::uint8_t, FlagGroupBytes>, ChunkGroups> groups{};
    std::uint32_t room{};
};
// The receiver tracks one bit per chunk, so a short chunk must never count as complete.
constexpr bool CompleteWorldChunk(const WorldChunk& c) {
    return c.first < BlockGroups && c.first % ChunkGroups == 0 &&
           c.count == std::min(ChunkGroups, BlockGroups - c.first);
}
inline std::size_t EncodeWorld(const WorldChunk& c, std::uint8_t* out, std::size_t cap) {
    const std::size_t size = WorldHeader + c.count * FlagGroupBytes;
    if (!out || !CompleteWorldChunk(c) || cap < size) {
        return 0;
    }
    out[0] = 'B';
    out[1] = 'W';
    out[2] = 2;
    std::memcpy(out + 3, &c.map, 4);
    std::memcpy(out + 7, &c.snap, 2);
    out[9] = c.first;
    out[10] = c.count;
    out[11] = c.present;
    std::memcpy(out + 12, &c.room, 4);
    for (std::size_t i = 0; i < c.count; ++i) {
        std::memcpy(out + WorldHeader + i * FlagGroupBytes, c.groups[i].data(), FlagGroupBytes);
    }
    return size;
}
inline bool DecodeWorld(const std::uint8_t* b, std::size_t size, WorldChunk& c) {
    if (!b || size < WorldHeader || b[0] != 'B' || b[1] != 'W' || b[2] != 2) {
        return false;
    }
    WorldChunk out{};
    std::memcpy(&out.map, b + 3, 4);
    std::memcpy(&out.snap, b + 7, 2);
    out.first = b[9];
    out.count = b[10];
    out.present = b[11];
    std::memcpy(&out.room, b + 12, 4);
    if (!CompleteWorldChunk(out) || size != WorldHeader + out.count * FlagGroupBytes ||
        BlockGroupKey(out.map, 0) == 0 || (out.map & 0xFFFF) != 0) {
        return false;
    }
    for (std::size_t i = 0; i < out.count; ++i) {
        std::memcpy(out.groups[i].data(), b + WorldHeader + i * FlagGroupBytes, FlagGroupBytes);
    }
    c = out;
    return true;
}

// What the partners said lately: is one of them up (alive, or not one of ours: unknown counts as
// up only through `seen`), and does one of the living have a boss bar up.
struct PartnerLife {
    bool any_alive{}, any_dead{}, boss_up{};
    int reported{}; // members with a fresh report
};
inline PartnerLife PartnersLife(std::int64_t now, std::span<const SeamlessMember> members,
                                std::span<const SeamlessSeen> seen,
                                std::int64_t fresh_ns = 3'000'000'000) {
    PartnerLife out{};
    for (const auto& m : members) {
        for (const auto& s : seen) {
            if (s.addr == m.addr && s.port == m.port && s.at_ns >= m.first_ns &&
                now - s.at_ns < fresh_ns) {
                ++out.reported;
                out.any_alive |= !s.dead;
                out.any_dead |= s.dead;
                out.boss_up |= !s.dead && s.boss;
                break;
            }
        }
    }
    return out;
}

// Is `seq` newer than `last` (8 bits on the wire, wrapping)? Late and repeated frames are dropped.
constexpr bool Newer(std::uint16_t seq, std::uint16_t last) {
    const auto d = static_cast<std::uint8_t>(seq - last);
    return d != 0 && d < 0x80;
}

// Is world snapshot `snap` newer than `last` (16 bits on the wire, wrapping)? A late or repeated
// snapshot of a block never replaces a newer one.
constexpr bool NewerSnap(std::uint16_t snap, std::uint16_t last) {
    const auto d = static_cast<std::uint16_t>(snap - last);
    return d != 0 && d < 0x8000;
}

// A frame older than this is no longer shown (the sender left VR, lost the link, or is gone): the
// game's own animation shows again.
inline constexpr double StaleS = 0.5;

// Initial identity needs a unique match in both directions. This prevents the first native
// pose callback from claiming a nearby peer whose actual actor has not been observed yet.
struct HunterObservations {
    struct Sample {
        std::uint32_t handle{};
        bool host{};
        Vec3 feet{};
        std::int64_t time{};
    };
    std::array<Sample, 4> actors{};
    void Observe(Sample sample) {
        auto* slot = &actors.front();
        for (auto& actor : actors) {
            if (actor.handle == sample.handle) {
                slot = &actor;
                break;
            }
            if (actor.time < slot->time) {
                slot = &actor;
            }
        }
        *slot = sample;
    }
    bool Exclusive(const Sample& current, Vec3 feet, float best, bool role_known, int peers) const {
        int live = 0;
        for (const auto& a : actors) {
            if (!a.time || current.time - a.time > 500'000'000) {
                continue;
            }
            ++live;
            if (a.handle == current.handle || (role_known && a.host != current.host)) {
                continue;
            }
            const float x = a.feet.x - feet.x, y = a.feet.y - feet.y, z = a.feet.z - feet.z;
            if (x*x + y*y + z*z <= best + 1.0f) {
                return false;
            }
        }
        return peers > 0 && live >= peers;
    }
};

// ---- A whip's chain -----------------------------------------------------------------------------
// The physical whip's chain (core/vr/whip_chain.h) is simulated on the sender's hand; the game's
// netcode knows nothing of it. Its points go beside the arm frame while the chain is driven, in
// the weapon part's own space (the hand's grip: the receiver's copy of the part hangs on the hand
// the arm frame already puts in place).
//   0  'B' 'W'      magic
//   2  version (1)
//   3  sequence
//   4  the weapon's variation / 100 (22 the Threaded Cane, 24 the Beast Cutter)
//   5  the number of chain points n (3..40)
//   6  point 0: 3 x int16, millimetres
//   12 every second point after it, and the last: 3 x int8 each, steps of 4 mm from the sent point
//      before it AS THE RECEIVER HAS IT (so the rounding never adds up along the chain)
// 26 points: 51 bytes. The points between are the curve through their neighbours (Catmull-Rom).
inline constexpr int ChainMaxPoints = 40;
inline constexpr std::size_t ChainMaxWire = 12 + 3 * (ChainMaxPoints / 2 + 1);
inline constexpr float ChainStep = 0.004f;
struct Chain {
    std::uint8_t seq{0};
    int variation{0};
    int n{0};
    std::array<Vec3, ChainMaxPoints> p{};
};
namespace Detail {
// The indices sent: 0, 2, 4, ... and the last.
inline int ChainSent(int n, std::array<int, ChainMaxPoints>& idx) {
    int count = 0;
    for (int i = 0; i < n; i += 2) {
        idx[static_cast<std::size_t>(count++)] = i;
    }
    if ((n - 1) % 2 != 0) {
        idx[static_cast<std::size_t>(count++)] = n - 1;
    }
    return count;
}
} // namespace Detail

// The bytes written (0: not a chain that can be sent).
inline std::size_t EncodeChain(const Chain& c, std::uint8_t* out, std::size_t cap) {
    if (c.n < 3 || c.n > ChainMaxPoints || cap < ChainMaxWire) {
        return 0;
    }
    for (int i = 0; i < c.n; ++i) {
        const Vec3& v = c.p[static_cast<std::size_t>(i)];
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
            return 0;
        }
    }
    std::array<int, ChainMaxPoints> idx{};
    const int sent = Detail::ChainSent(c.n, idx);
    out[0] = 'B';
    out[1] = 'W';
    out[2] = 1;
    out[3] = c.seq;
    out[4] = static_cast<std::uint8_t>(std::clamp(c.variation / 100, 0, 255));
    out[5] = static_cast<std::uint8_t>(c.n);
    float at[3] = {c.p[0].x, c.p[0].y, c.p[0].z};
    for (int a = 0; a < 3; ++a) {
        const auto q = static_cast<std::int16_t>(std::clamp(std::lround(at[a] * 1000.0f), -32767L, 32767L));
        std::memcpy(out + 6 + 2 * a, &q, 2);
        at[a] = static_cast<float>(q) * 0.001f;
    }
    std::size_t w = 12;
    for (int k = 1; k < sent; ++k) {
        const Vec3& v = c.p[static_cast<std::size_t>(idx[static_cast<std::size_t>(k)])];
        const float want[3] = {v.x, v.y, v.z};
        for (int a = 0; a < 3; ++a) {
            const auto q = static_cast<std::int8_t>(
                std::clamp(std::lround((want[a] - at[a]) / ChainStep), -127L, 127L));
            out[w++] = static_cast<std::uint8_t>(q);
            at[a] += static_cast<float>(q) * ChainStep;
        }
    }
    return w;
}

inline bool DecodeChain(const std::uint8_t* data, std::size_t size, Chain& c) {
    if (data == nullptr || size < 12 || data[0] != 'B' || data[1] != 'W' || data[2] != 1) {
        return false;
    }
    const int n = data[5];
    if (n < 3 || n > ChainMaxPoints) {
        return false;
    }
    std::array<int, ChainMaxPoints> idx{};
    const int sent = Detail::ChainSent(n, idx);
    if (size != 12 + 3 * static_cast<std::size_t>(sent - 1)) {
        return false;
    }
    c = {};
    c.seq = data[3];
    c.variation = data[4] * 100;
    c.n = n;
    std::int16_t q[3]{};
    std::memcpy(q, data + 6, 6);
    std::array<Vec3, ChainMaxPoints> key{};
    key[0] = {q[0] * 0.001f, q[1] * 0.001f, q[2] * 0.001f};
    for (int k = 1; k < sent; ++k) {
        const std::uint8_t* d = data + 12 + 3 * (k - 1);
        const Vec3& b = key[static_cast<std::size_t>(k - 1)];
        key[static_cast<std::size_t>(k)] = {b.x + static_cast<std::int8_t>(d[0]) * ChainStep,
                                            b.y + static_cast<std::int8_t>(d[1]) * ChainStep,
                                            b.z + static_cast<std::int8_t>(d[2]) * ChainStep};
    }
    for (int k = 0; k < sent; ++k) {
        c.p[static_cast<std::size_t>(idx[static_cast<std::size_t>(k)])] = key[static_cast<std::size_t>(k)];
    }
    // The points between two sent ones (always halfway: the curve through the four round them).
    for (int k = 0; k + 1 < sent; ++k) {
        const int i0 = idx[static_cast<std::size_t>(k)], i1 = idx[static_cast<std::size_t>(k + 1)];
        if (i1 - i0 != 2) {
            continue;
        }
        const Vec3& p1 = key[static_cast<std::size_t>(k)];
        const Vec3& p2 = key[static_cast<std::size_t>(k + 1)];
        const Vec3& p0 = key[static_cast<std::size_t>(k > 0 ? k - 1 : k)];
        const Vec3& p3 = key[static_cast<std::size_t>(k + 2 < sent ? k + 2 : k + 1)];
        c.p[static_cast<std::size_t>(i0 + 1)] = {(-p0.x + 9.0f * p1.x + 9.0f * p2.x - p3.x) / 16.0f,
                                                 (-p0.y + 9.0f * p1.y + 9.0f * p2.y - p3.y) / 16.0f,
                                                 (-p0.z + 9.0f * p1.z + 9.0f * p2.z - p3.z) / 16.0f};
    }
    return true;
}

// ---- A hand's tendrils (the Kos Parasite with the Milkweed rune) -------------------------------
// Three tendrils a hand, each a short chain in its part's own space, packed as the whip's chain:
//   0  'B' 'T'   2  version (1)   3  sequence
//   4  the hand (0 right, 1 left)
//   5  for each of the three: its point count n (0: not sent; else 3..TendrilMaxPoints), point 0 as
//      3 x int16 millimetres, then every second point and the last as 3 x int8 steps of 6 mm from
//      the sent point before it as the receiver has it (a tendril of 4 points or fewer: all).
// The right hand's three of 9 points: 62 bytes.
inline constexpr int TendrilMaxPoints = 12;
inline constexpr float TendrilStep = 0.006f;
inline constexpr std::size_t TendrilsMaxWire = 5 + 3 * (1 + 6 + 3 * (TendrilMaxPoints / 2 + 1));
struct Tendrils {
    std::uint8_t seq{0};
    int hand{0};
    std::array<int, 3> n{};
    std::array<std::array<Vec3, TendrilMaxPoints>, 3> p{};
};

namespace Detail {
inline int TendrilSent(int n, std::array<int, ChainMaxPoints>& idx) {
    if (n > 4) {
        return ChainSent(n, idx);
    }
    for (int i = 0; i < n; ++i) {
        idx[static_cast<std::size_t>(i)] = i;
    }
    return n;
}
} // namespace Detail

inline std::size_t EncodeTendrils(const Tendrils& t, std::uint8_t* out, std::size_t cap) {
    if (cap < TendrilsMaxWire || t.hand < 0 || t.hand > 1) {
        return 0;
    }
    out[0] = 'B';
    out[1] = 'T';
    out[2] = 1;
    out[3] = t.seq;
    out[4] = static_cast<std::uint8_t>(t.hand);
    std::size_t w = 5;
    bool any = false;
    for (std::size_t i = 0; i < 3; ++i) {
        int n = t.n[i];
        for (int k = 0; k < n && k < TendrilMaxPoints; ++k) {
            const Vec3& v = t.p[i][static_cast<std::size_t>(k)];
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
                n = 0;
            }
        }
        if (n < 3 || n > TendrilMaxPoints) {
            out[w++] = 0;
            continue;
        }
        any = true;
        out[w++] = static_cast<std::uint8_t>(n);
        std::array<int, ChainMaxPoints> idx{};
        const int sent = Detail::TendrilSent(n, idx);
        float at[3] = {t.p[i][0].x, t.p[i][0].y, t.p[i][0].z};
        for (int a = 0; a < 3; ++a) {
            const auto q = static_cast<std::int16_t>(std::clamp(std::lround(at[a] * 1000.0f), -32767L, 32767L));
            std::memcpy(out + w, &q, 2);
            w += 2;
            at[a] = static_cast<float>(q) * 0.001f;
        }
        for (int k = 1; k < sent; ++k) {
            const Vec3& v = t.p[i][static_cast<std::size_t>(idx[static_cast<std::size_t>(k)])];
            const float want[3] = {v.x, v.y, v.z};
            for (int a = 0; a < 3; ++a) {
                const auto q = static_cast<std::int8_t>(
                    std::clamp(std::lround((want[a] - at[a]) / TendrilStep), -127L, 127L));
                out[w++] = static_cast<std::uint8_t>(q);
                at[a] += static_cast<float>(q) * TendrilStep;
            }
        }
    }
    return any ? w : 0;
}

inline bool DecodeTendrils(const std::uint8_t* data, std::size_t size, Tendrils& t) {
    if (data == nullptr || size < 8 || data[0] != 'B' || data[1] != 'T' || data[2] != 1 || data[4] > 1) {
        return false;
    }
    t = {};
    t.seq = data[3];
    t.hand = data[4];
    std::size_t r = 5;
    for (std::size_t i = 0; i < 3; ++i) {
        if (r >= size) {
            return false;
        }
        const int n = data[r++];
        if (n == 0) {
            continue;
        }
        if (n < 3 || n > TendrilMaxPoints) {
            return false;
        }
        std::array<int, ChainMaxPoints> idx{};
        const int sent = Detail::TendrilSent(n, idx);
        if (r + 6 + 3 * static_cast<std::size_t>(sent - 1) > size) {
            return false;
        }
        std::int16_t q[3]{};
        std::memcpy(q, data + r, 6);
        r += 6;
        std::array<Vec3, TendrilMaxPoints> key{};
        key[0] = {q[0] * 0.001f, q[1] * 0.001f, q[2] * 0.001f};
        for (int k = 1; k < sent; ++k) {
            const Vec3& b = key[static_cast<std::size_t>(k - 1)];
            key[static_cast<std::size_t>(k)] = {b.x + static_cast<std::int8_t>(data[r]) * TendrilStep,
                                                b.y + static_cast<std::int8_t>(data[r + 1]) * TendrilStep,
                                                b.z + static_cast<std::int8_t>(data[r + 2]) * TendrilStep};
            r += 3;
        }
        auto& p = t.p[i];
        for (int k = 0; k < sent; ++k) {
            p[static_cast<std::size_t>(idx[static_cast<std::size_t>(k)])] = key[static_cast<std::size_t>(k)];
        }
        for (int k = 0; k + 1 < sent; ++k) {
            const int i0 = idx[static_cast<std::size_t>(k)], i1 = idx[static_cast<std::size_t>(k + 1)];
            if (i1 - i0 != 2) {
                continue;
            }
            const Vec3& p1 = key[static_cast<std::size_t>(k)];
            const Vec3& p2 = key[static_cast<std::size_t>(k + 1)];
            const Vec3& p0 = key[static_cast<std::size_t>(k > 0 ? k - 1 : k)];
            const Vec3& p3 = key[static_cast<std::size_t>(k + 2 < sent ? k + 2 : k + 1)];
            p[static_cast<std::size_t>(i0 + 1)] = {(-p0.x + 9.0f * p1.x + 9.0f * p2.x - p3.x) / 16.0f,
                                                   (-p0.y + 9.0f * p1.y + 9.0f * p2.y - p3.y) / 16.0f,
                                                   (-p0.z + 9.0f * p1.z + 9.0f * p2.z - p3.z) / 16.0f};
        }
        t.n[i] = n;
    }
    return r == size && (t.n[0] != 0 || t.n[1] != 0 || t.n[2] != 0);
}

// ---- The weapon parts' clip (a trick transform, the saw's and the wheel's spin) -------------------
// The VR build plays a transform on the weapon's parts alone (no hunter animation the game would
// replicate): the clip and its time go beside it, 30 a second while one plays. 10 bytes:
//   0  'B' 'C'   2  version (1)   3  sequence   4  the clip id, int32   8  its time, uint16, 1/500 s
struct WeaponClip {
    std::uint8_t seq{0};
    std::int32_t clip{-1};
    float time{0.0f};
};
inline constexpr std::size_t WeaponClipWire = 10;
inline std::size_t EncodeWeaponClip(const WeaponClip& c, std::uint8_t* out, std::size_t cap) {
    if (cap < WeaponClipWire || c.clip < 0 || !std::isfinite(c.time)) {
        return 0;
    }
    out[0] = 'B';
    out[1] = 'C';
    out[2] = 1;
    out[3] = c.seq;
    std::memcpy(out + 4, &c.clip, 4);
    const auto t = static_cast<std::uint16_t>(std::clamp(std::lround(c.time * 500.0f), 0L, 65535L));
    std::memcpy(out + 8, &t, 2);
    return WeaponClipWire;
}
inline bool DecodeWeaponClip(const std::uint8_t* data, std::size_t size, WeaponClip& c) {
    if (data == nullptr || size != WeaponClipWire || data[0] != 'B' || data[1] != 'C' || data[2] != 1) {
        return false;
    }
    c.seq = data[3];
    std::memcpy(&c.clip, data + 4, 4);
    std::uint16_t t{};
    std::memcpy(&t, data + 8, 2);
    c.time = static_cast<float>(t) / 500.0f;
    return c.clip >= 0;
}

// ---- Something done to an enemy that the game does not carry -----------------------------------
// Measured 2026-12-09 between two copies: an enemy's place set on one game reaches the other by
// the game's own sync (a push needs nothing), a write to its health does not (the host's value
// comes back within 3 s). So a health change our features write themselves goes beside it, to be
// written on every game. Measured the same day: an enemy thrown into its living ragdoll (a hammer's
// knockdown, the Arm's fling) lies on the ground on that game alone, standing on the other. So the
// throw goes beside it too, for every game that has the ragdoll to play it. Sent twice (a lost one
// must not lose it):
//   0  'B' 'E'   2  version (1)   3  sequence   4  kind   5  the enemy's handle, uint32
//   kind 1, health down, 11 bytes:  9  the amount, uint16
//   kind 2, thrown, 15 bytes:       9  where it was struck from its root, 3 x int8, steps of 2 cm
//                                   12 the velocity it is thrown with, 3 x int8, steps of 0.1 m/s
//   kind 3, its time, 12 bytes:     9  the rate its time runs at (a hold, a visceral's slow
//                                      motion), uint8, steps of 0.01 (100: its own time again)
//                                   10 for how long from now, uint8, steps of 10 ms (the sender
//                                      repeats it while it lasts; one that stops coming runs out)
//                                   11 0 (so its size is no other kind's)
//   kind 6, killed and thrown, 25 bytes (a VR swing's kill goes limp at once and is thrown by the
//   blow on the killer's game; the others played the death animation. Sent when it goes limp there;
//   each other game does the same to its copy once it has died there too):
//                                   9  bit 0 the blade's velocity is there, 1 the stake's blast,
//                                      2 the Rifle Spear's shot, 3 a charged attack, 4 a swing,
//                                      5 extra swing impulse (older builds ignore this bit)
//                                   10 which push (0 normal, 1 two-handed heavy, 2 charged,
//                                      3 the stake's blast, 4 the spear's shot)
//                                   11 where it was struck, from its place, 3 x int8, steps of 2 cm
//                                   14 where the killer stood, from its place, 3 x int16, cm
//                                   20 the blade's velocity at the hit, 3 x int8, steps of 0.25 m/s
//                                   23 the blade's speed at the hit, uint8, steps of 0.2 m/s
//                                   24 the swing's tip speed, uint8, steps of 0.2 m/s
//   kind 5, where it stands, 21 bytes (after its living ragdoll on the sender's game: the game
//   itself carries an enemy's place only while it fights someone, so two copies that lay apart
//   stayed apart; each other game moves its copy there):
//                                   9  its place, 3 x int32, mm
//   kind 4, on a tether, 38 bytes (the Amygdalan Arm's hooked enemy, limp and hauled by the hand:
//   each game runs its own ragdoll of it from the holder's hand; every packet whole, so one that
//   missed the start takes it up from the next):
//                                   9  bit 0 the start (its first 0.2 s), 1 held, 2 the line clear
//                                   10 the hand from the enemy's place at the start, 3 x int16, cm
//                                   16 the hand's velocity, 3 x int8, steps of 0.1 m/s
//                                   19 the lever's way out from the hand, 3 x int8 / 127 (0: none)
//                                   22 the holder's world scale, uint8, steps of 0.02
//                                   23 his Strength, uint8
//                                   24 where it was hooked from its place, 3 x int8, steps of 2 cm
//                                   27 the rope, uint8, steps of 2 cm
//                                   28 the yank's velocity, 3 x int8, steps of 0.1 m/s
//                                   31 the yank's power, uint8 / 200
//                                   32 where its pelvis is on the holder's game, from its place
//                                      at the start, 3 x int16, cm (the others' copies follow it;
//                                      sent on while it flies and lies, not held)
//   kind 7, thrown back and staggered by the Moonlight Sword's burst (its own shove, no hit's: the
//   game keeps the place of the copy that runs the enemy, so each copy makes it):
//                                   9  which way, int16, radians x 10000
//                                   11 how far, uint8, cm
struct EnemyEvent {
    std::uint8_t seq{0};
    std::uint8_t kind{0};
    std::uint32_t handle{0};
    std::uint16_t amount{0};
    Vec3 offset{};
    Vec3 velocity{};
    float rate{1.0f};
    float hold_s{0.0f};
    // (kind 4; `offset` where it was hooked, `velocity` the hand's)
    bool begin{false}, held{false}, clear{false};
    Vec3 grip{};
    Vec3 lever{};
    Vec3 launch{};
    Vec3 pelvis{};
    float scale{1.0f};
    std::uint8_t strength{0};
    float rope{0.0f};
    float power{1.0f};
    Vec3 place{}; // (kind 5)
    // (kind 6; `offset` where it was struck, `velocity` the blade's)
    std::uint8_t kill_flags{0};
    std::uint8_t push{0};
    Vec3 killer{};
    float hit_speed{0.0f};
    float tip_speed{0.0f};
    float yaw{0.0f}, metres{0.0f}; // (kind 7)
};
inline constexpr std::uint8_t EnemyHealthDown = 1;
inline constexpr std::uint8_t EnemyThrown = 2;
inline constexpr std::uint8_t EnemyRate = 3;
inline constexpr float EnemyRateMax = 2.5f;   // (what a packet may ask: never a runaway)
inline constexpr float EnemyRateHoldMax = 1.5f; // seconds
inline constexpr std::uint8_t EnemyTether = 4;
inline constexpr std::uint8_t EnemyPlace = 5;
inline constexpr std::uint8_t EnemyKilled = 6;
inline constexpr std::uint8_t EnemyBurst = 7;
inline constexpr std::uint8_t EnemyKinds = 7; // 1 .. this
inline constexpr std::uint8_t KillBlade = 1, KillStake = 2, KillSpear = 4, KillCharged = 8,
                              KillSwing = 16, KillExtraImpact = 32;
inline constexpr std::uint8_t KillMask =
    KillBlade | KillStake | KillSpear | KillCharged | KillSwing | KillExtraImpact;
inline constexpr std::size_t EnemyEventWire = 38; // the largest
inline std::size_t EncodeEnemyEvent(const EnemyEvent& e, std::uint8_t* out, std::size_t cap) {
    if (cap < EnemyEventWire ||
        (e.kind != EnemyHealthDown && e.kind != EnemyThrown && e.kind != EnemyRate &&
         e.kind != EnemyTether && e.kind != EnemyPlace && e.kind != EnemyKilled &&
         e.kind != EnemyBurst) ||
        e.handle == 0) {
        return 0;
    }
    out[0] = 'B';
    out[1] = 'E';
    out[2] = 1;
    out[3] = e.seq;
    out[4] = e.kind;
    std::memcpy(out + 5, &e.handle, 4);
    if (e.kind == EnemyHealthDown) {
        std::memcpy(out + 9, &e.amount, 2);
        return 11;
    }
    if (e.kind == EnemyBurst) {
        if (!std::isfinite(e.yaw) || !std::isfinite(e.metres)) {
            return 0;
        }
        const auto way = static_cast<std::int16_t>(std::lround(std::remainder(e.yaw, 6.2831853f) * 10000.0f));
        std::memcpy(out + 9, &way, 2);
        out[11] = static_cast<std::uint8_t>(std::clamp(std::lround(e.metres * 100.0f), 0L, 255L));
        return 12;
    }
    if (e.kind == EnemyRate) {
        if (!std::isfinite(e.rate) || !std::isfinite(e.hold_s)) {
            return 0;
        }
        out[9] = static_cast<std::uint8_t>(std::clamp(std::lround(e.rate * 100.0f), 0L, 250L));
        out[10] = static_cast<std::uint8_t>(std::clamp(std::lround(e.hold_s * 100.0f), 0L, 150L));
        out[11] = 0;
        return 12;
    }
    if (e.kind == EnemyKilled) {
        const float all[] = {e.offset.x, e.offset.y, e.offset.z, e.killer.x, e.killer.y, e.killer.z,
                             e.velocity.x, e.velocity.y, e.velocity.z, e.hit_speed, e.tip_speed};
        for (const float f : all) {
            if (!std::isfinite(f)) {
                return 0;
            }
        }
        const auto s8 = [](float v, float step) {
            return static_cast<std::uint8_t>(
                static_cast<std::int8_t>(std::clamp(std::lround(v / step), -127L, 127L)));
        };
        out[9] = e.kill_flags & KillMask;
        out[10] = std::min<std::uint8_t>(e.push, 4);
        out[11] = s8(e.offset.x, 0.02f), out[12] = s8(e.offset.y, 0.02f), out[13] = s8(e.offset.z, 0.02f);
        const float k[3] = {e.killer.x, e.killer.y, e.killer.z};
        for (int i = 0; i < 3; ++i) {
            const auto cm = static_cast<std::int16_t>(std::clamp(std::lround(k[i] * 100.0f), -32767L, 32767L));
            std::memcpy(out + 14 + 2 * i, &cm, 2);
        }
        out[20] = s8(e.velocity.x, 0.25f), out[21] = s8(e.velocity.y, 0.25f), out[22] = s8(e.velocity.z, 0.25f);
        out[23] = static_cast<std::uint8_t>(std::clamp(std::lround(e.hit_speed * 5.0f), 0L, 255L));
        out[24] = static_cast<std::uint8_t>(std::clamp(std::lround(e.tip_speed * 5.0f), 0L, 255L));
        return 25;
    }
    if (e.kind == EnemyPlace) {
        const float p[3] = {e.place.x, e.place.y, e.place.z};
        for (int i = 0; i < 3; ++i) {
            if (!std::isfinite(p[i]) || std::fabs(p[i]) > 2.0e6f) {
                return 0;
            }
            const auto mm = static_cast<std::int32_t>(std::lround(static_cast<double>(p[i]) * 1000.0));
            std::memcpy(out + 9 + 4 * i, &mm, 4);
        }
        return 21;
    }
    if (e.kind == EnemyTether) {
        const float all[] = {e.grip.x,   e.grip.y,   e.grip.z,   e.velocity.x, e.velocity.y, e.velocity.z,
                             e.lever.x,  e.lever.y,  e.lever.z,  e.offset.x,   e.offset.y,   e.offset.z,
                             e.launch.x, e.launch.y, e.launch.z, e.scale,      e.rope,       e.power,
                             e.pelvis.x, e.pelvis.y, e.pelvis.z};
        for (const float f : all) {
            if (!std::isfinite(f)) {
                return 0;
            }
        }
        const auto i8 = [](float v, float step) {
            return static_cast<std::uint8_t>(
                static_cast<std::int8_t>(std::clamp(std::lround(v / step), -127L, 127L)));
        };
        const auto u8 = [](float v, float step) {
            return static_cast<std::uint8_t>(std::clamp(std::lround(v / step), 0L, 255L));
        };
        out[9] = static_cast<std::uint8_t>((e.begin ? 1 : 0) | (e.held ? 2 : 0) | (e.clear ? 4 : 0));
        const float g[3] = {e.grip.x, e.grip.y, e.grip.z};
        for (int i = 0; i < 3; ++i) {
            const auto cm = static_cast<std::int16_t>(std::clamp(std::lround(g[i] * 100.0f), -32767L, 32767L));
            std::memcpy(out + 10 + 2 * i, &cm, 2);
        }
        out[16] = i8(e.velocity.x, 0.1f), out[17] = i8(e.velocity.y, 0.1f), out[18] = i8(e.velocity.z, 0.1f);
        out[19] = i8(e.lever.x, 1.0f / 127.0f), out[20] = i8(e.lever.y, 1.0f / 127.0f);
        out[21] = i8(e.lever.z, 1.0f / 127.0f);
        out[22] = u8(e.scale, 0.02f);
        out[23] = e.strength;
        out[24] = i8(e.offset.x, 0.02f), out[25] = i8(e.offset.y, 0.02f), out[26] = i8(e.offset.z, 0.02f);
        out[27] = u8(e.rope, 0.02f);
        out[28] = i8(e.launch.x, 0.1f), out[29] = i8(e.launch.y, 0.1f), out[30] = i8(e.launch.z, 0.1f);
        out[31] = u8(e.power, 1.0f / 200.0f);
        const float pv[3] = {e.pelvis.x, e.pelvis.y, e.pelvis.z};
        for (int i = 0; i < 3; ++i) {
            const auto cm = static_cast<std::int16_t>(std::clamp(std::lround(pv[i] * 100.0f), -32767L, 32767L));
            std::memcpy(out + 32 + 2 * i, &cm, 2);
        }
        return 38;
    }
    const float v[6] = {e.offset.x, e.offset.y, e.offset.z, e.velocity.x, e.velocity.y, e.velocity.z};
    for (int i = 0; i < 6; ++i) {
        if (!std::isfinite(v[i])) {
            return 0;
        }
        out[9 + i] = static_cast<std::uint8_t>(static_cast<std::int8_t>(
            std::clamp(std::lround(v[i] / (i < 3 ? 0.02f : 0.1f)), -127L, 127L)));
    }
    return 15;
}
inline bool DecodeEnemyEvent(const std::uint8_t* data, std::size_t size, EnemyEvent& e) {
    if (data == nullptr || size < 11 || data[0] != 'B' || data[1] != 'E' || data[2] != 1) {
        return false;
    }
    e = {};
    e.seq = data[3];
    e.kind = data[4];
    std::memcpy(&e.handle, data + 5, 4);
    if (e.kind == EnemyHealthDown && size == 11) {
        std::memcpy(&e.amount, data + 9, 2);
    } else if (e.kind == EnemyRate && size == 12) {
        e.rate = std::min(static_cast<float>(data[9]) * 0.01f, EnemyRateMax);
        e.hold_s = std::min(static_cast<float>(data[10]) * 0.01f, EnemyRateHoldMax);
    } else if (e.kind == EnemyBurst && size == 12) {
        std::int16_t way{};
        std::memcpy(&way, data + 9, 2);
        e.yaw = static_cast<float>(way) * 0.0001f;
        e.metres = static_cast<float>(data[11]) * 0.01f;
    } else if (e.kind == EnemyKilled && size == 25) {
        const auto s8 = [&](int i, float step) { return static_cast<float>(static_cast<std::int8_t>(data[i])) * step; };
        e.kill_flags = data[9] & KillMask;
        e.push = std::min<std::uint8_t>(data[10], 4);
        e.offset = {s8(11, 0.02f), s8(12, 0.02f), s8(13, 0.02f)};
        std::int16_t cm[3]{};
        std::memcpy(cm, data + 14, 6);
        e.killer = {cm[0] * 0.01f, cm[1] * 0.01f, cm[2] * 0.01f};
        e.velocity = {s8(20, 0.25f), s8(21, 0.25f), s8(22, 0.25f)};
        e.hit_speed = static_cast<float>(data[23]) * 0.2f;
        e.tip_speed = static_cast<float>(data[24]) * 0.2f;
    } else if (e.kind == EnemyPlace && size == 21) {
        std::int32_t mm[3]{};
        std::memcpy(mm, data + 9, 12);
        e.place = {static_cast<float>(mm[0] * 0.001), static_cast<float>(mm[1] * 0.001),
                   static_cast<float>(mm[2] * 0.001)};
    } else if (e.kind == EnemyTether && size == 38) {
        const auto s8 = [&](int i, float step) { return static_cast<float>(static_cast<std::int8_t>(data[i])) * step; };
        e.begin = (data[9] & 1) != 0;
        e.held = (data[9] & 2) != 0;
        e.clear = (data[9] & 4) != 0;
        std::int16_t cm[3]{};
        std::memcpy(cm, data + 10, 6);
        e.grip = {cm[0] * 0.01f, cm[1] * 0.01f, cm[2] * 0.01f};
        e.velocity = {s8(16, 0.1f), s8(17, 0.1f), s8(18, 0.1f)};
        e.lever = {s8(19, 1.0f / 127.0f), s8(20, 1.0f / 127.0f), s8(21, 1.0f / 127.0f)};
        e.scale = static_cast<float>(data[22]) * 0.02f;
        e.strength = data[23];
        e.offset = {s8(24, 0.02f), s8(25, 0.02f), s8(26, 0.02f)};
        e.rope = static_cast<float>(data[27]) * 0.02f;
        e.launch = {s8(28, 0.1f), s8(29, 0.1f), s8(30, 0.1f)};
        e.power = std::min(static_cast<float>(data[31]) / 200.0f, 1.1f);
        std::memcpy(cm, data + 32, 6);
        e.pelvis = {cm[0] * 0.01f, cm[1] * 0.01f, cm[2] * 0.01f};
        if (e.scale < 0.25f || e.scale > 4.0f) {
            return false; // (no hold runs at such a scale: the receiver's own check would refuse it)
        }
    } else if (e.kind == EnemyThrown && size == 15) {
        const auto at = [&](int i, float step) { return static_cast<float>(static_cast<std::int8_t>(data[9 + i])) * step; };
        e.offset = {at(0, 0.02f), at(1, 0.02f), at(2, 0.02f)};
        e.velocity = {at(3, 0.1f), at(4, 0.1f), at(5, 0.1f)};
    } else {
        return false;
    }
    return e.handle != 0;
}

// ---- A launch (a throw, a shot's line) -----------------------------------------------------------
// The other games re-make a player's projectile with the game's own aim: the hand's real line goes
// beside it. 28 bytes (36 as plain floats until version 2; 21 with the start in quarter metres
// until version 3, when the start became a place the copy is put at: the Bowblade's volley starts
// 13 m up in the air, and the other game made every one of its arrows at the hunter's hand):
//   0  'B' 'L'   2  version (3)   3  sequence
//   4  the bullet's id, int32
//   8  where it starts: 3 x int32, mm
//   20 its velocity: 3 x int16, cm/s (+-327 m/s)
//   26 its gravity: uint8, steps of 0.2 m/s2 (0: the game's own flight)
//   27 bit 0: it goes through characters (the Bowblade's over-drawn arrow: a change to its own
//      bullet row on the shooter's game, which the copy has to get too)
//      bit 1: the shooter extended this Bowblade arrow's lifetime
//      bit 2: this arrow falls from the sky. Older v3 peers ignore both new bits.
inline constexpr std::int64_t LaunchPairNs = 700'000'000;
struct PeerRoute {
    std::uint64_t endpoint{};
    std::int64_t since{};
    bool operator==(const PeerRoute&) const = default;
};
struct HunterRoutes {
    struct Entry { std::uint32_t hunter{}; PeerRoute route{}; };
    std::array<Entry, 4> entries{};
    PeerRoute Find(std::uint32_t hunter) const {
        for (const auto& entry : entries) {
            if (entry.hunter == hunter) {
                return entry.route;
            }
        }
        return {};
    }
};
constexpr bool LaunchMatches(PeerRoute native_sender, PeerRoute packet_sender,
                             int native_bullet, int packet_bullet, std::int64_t age) {
    return native_sender.endpoint && native_sender == packet_sender && native_bullet == packet_bullet &&
           age >= 0 && age < LaunchPairNs;
}
inline constexpr std::size_t LaunchWire = 28;
struct Launch {
    std::uint8_t seq{0};
    std::int32_t bullet{0};
    Vec3 pos{};
    Vec3 vel{};
    float gravity{0.0f};
    bool pierce{false};
    bool extended_arrow{false};
    bool sky_volley{false};
};
inline bool EncodeLaunch(const Launch& l, std::uint8_t* out) {
    const float v[7] = {l.pos.x, l.pos.y, l.pos.z, l.vel.x, l.vel.y, l.vel.z, l.gravity};
    for (const float f : v) {
        if (!std::isfinite(f)) {
            return false;
        }
    }
    if (std::fabs(l.pos.x) > 2.0e6f || std::fabs(l.pos.y) > 2.0e6f || std::fabs(l.pos.z) > 2.0e6f) {
        return false;
    }
    out[0] = 'B';
    out[1] = 'L';
    out[2] = 3;
    out[3] = l.seq;
    std::memcpy(out + 4, &l.bullet, 4);
    for (int a = 0; a < 3; ++a) {
        const auto p = static_cast<std::int32_t>(std::lround(static_cast<double>(v[a]) * 1000.0));
        const auto q = static_cast<std::int16_t>(std::clamp(std::lround(v[3 + a] * 100.0f), -32767L, 32767L));
        std::memcpy(out + 8 + 4 * a, &p, 4);
        std::memcpy(out + 20 + 2 * a, &q, 2);
    }
    out[26] = static_cast<std::uint8_t>(std::clamp(std::lround(l.gravity * 5.0f), 0L, 255L));
    out[27] = (l.pierce ? 1 : 0) | (l.extended_arrow ? 2 : 0) | (l.sky_volley ? 4 : 0);
    return true;
}
inline bool DecodeLaunch(const std::uint8_t* data, std::size_t size, Launch& l) {
    if (data == nullptr || size != LaunchWire || data[0] != 'B' || data[1] != 'L' || data[2] != 3) {
        return false;
    }
    l.seq = data[3];
    std::memcpy(&l.bullet, data + 4, 4);
    std::int32_t p[3]{};
    std::int16_t q[3]{};
    std::memcpy(p, data + 8, 12);
    std::memcpy(q, data + 20, 6);
    l.pos = {static_cast<float>(p[0] * 0.001), static_cast<float>(p[1] * 0.001), static_cast<float>(p[2] * 0.001)};
    l.vel = {q[0] * 0.01f, q[1] * 0.01f, q[2] * 0.01f};
    l.gravity = data[26] * 0.2f;
    l.pierce = (data[27] & 1) != 0;
    l.extended_arrow = (data[27] & 2) != 0;
    l.sky_volley = (data[27] & 4) != 0;
    return true;
}

// A small correction belongs on the sender's ray even when the offset is below the
// 25 cm spawn tolerance used for throws. Ignore only the packet's millimetre rounding.
using LaunchPoint = std::array<float, 3>;
inline constexpr float LaunchGapM = 0.25f;
inline float LaunchGapSq(const LaunchPoint& a, const LaunchPoint& b) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x * x + y * y + z * z;
}

// Only credit distance already simulated along substantially the same path. A large
// turn or displaced start/end would jump over close targets. In those cases let the
// game check the new path from the muzzle, without extending the remaining lifetime.
inline LaunchPoint ShotPosition(const LaunchPoint& start, const LaunchPoint& current,
                                const LaunchPoint& origin, const LaunchPoint& velocity) {
    if (LaunchGapSq(start, origin) > LaunchGapM * LaunchGapM) {
        return origin;
    }
    const float travel2 = LaunchGapSq(current, start);
    if (travel2 == 0.0f) {
        return origin;
    }
    const auto [vx, vy, vz] = velocity;
    const float speed2 = vx * vx + vy * vy + vz * vz;
    if (!(speed2 > 0.0f) || !std::isfinite(speed2) || !std::isfinite(travel2)) {
        return current;
    }
    const float forward = (current[0] - start[0]) * vx + (current[1] - start[1]) * vy +
                          (current[2] - start[2]) * vz;
    constexpr float min_cos = 0.9961947f; // 5 degrees
    const float travel_speed = std::sqrt(travel2 * speed2);
    if (forward < min_cos * travel_speed) {
        return origin;
    }
    // A muzzle slightly behind the native one must not pull the shot back.
    const float along = (current[0] - origin[0]) * vx + (current[1] - origin[1]) * vy +
                        (current[2] - origin[2]) * vz;
    const float t = std::max(travel_speed, along) / speed2;
    const LaunchPoint on_ray{origin[0] + vx * t, origin[1] + vy * t, origin[2] + vz * t};
    return LaunchGapSq(on_ray, current) <= LaunchGapM * LaunchGapM ? on_ray : origin;
}

inline bool MoveLaunch(float gap_sq, bool straight_shot) {
    const float tolerance = straight_shot ? 0.001f : LaunchGapM;
    return gap_sq > tolerance * tolerance;
}

// ---- A partner's bottle shot out of the air -------------------------------------------------------
// BX v2: the thrower announces a throw ID. A gun or lash echoes that ID with the burst
// position. The native projectile handle and the thrower's network address are local to each
// game. A v1 burst has no identity and cannot safely select a bottle in a shared fight.
inline constexpr std::size_t BottleBurstWire = 28;
// How far the bottle on the receiving game may be from where the shooter saw it (his copy runs
// late by the trip there and back: 0.3 s of a 30 m/s throw, and room to spare).
inline constexpr float BottleBurstReachM = 15.0f;
inline constexpr std::int64_t BottleBurstFreshNs = 500'000'000; // a packet older than this is dropped
struct BottleBurst {
    std::uint64_t id{};
    bool launch{};
    std::int32_t bullet{0};
    Vec3 pos{};
};
inline bool EncodeBottleBurst(const BottleBurst& b, std::uint8_t* out) {
    if (!out || !b.id) {
        return false;
    }
    const float v[3] = {b.pos.x, b.pos.y, b.pos.z};
    for (const float f : v) {
        if (!std::isfinite(f) || std::fabs(f) > 2.0e6f) {
            return false;
        }
    }
    out[0] = 'B';
    out[1] = 'X';
    out[2] = 2;
    out[3] = b.launch;
    std::memcpy(out + 20, &b.id, 8);
    std::memcpy(out + 4, &b.bullet, 4);
    for (int a = 0; a < 3; ++a) {
        const auto p = static_cast<std::int32_t>(std::lround(static_cast<double>(v[a]) * 1000.0));
        std::memcpy(out + 8 + 4 * a, &p, 4);
    }
    return true;
}
inline bool DecodeBottleBurst(const std::uint8_t* data, std::size_t size, BottleBurst& b) {
    if (data == nullptr || size != BottleBurstWire || data[0] != 'B' || data[1] != 'X' ||
        data[2] != 2 || data[3] > 1) {
        return false;
    }
    std::memcpy(&b.id, data + 20, 8);
    if (!b.id) {
        return false;
    }
    b.launch = data[3] != 0;
    std::memcpy(&b.bullet, data + 4, 4);
    std::int32_t p[3]{};
    std::memcpy(p, data + 8, 12);
    b.pos = {static_cast<float>(p[0] * 0.001), static_cast<float>(p[1] * 0.001), static_cast<float>(p[2] * 0.001)};
    return true;
}
// Only pair a throw announcement with that hunter's native launch, in either arrival order.
// Never use the distance to the later explosion to choose between two different throws.
struct BottleInbox {
    struct Packet {
        BottleBurst event{};
        PeerRoute sender{};
        std::int64_t ns{};
        bool used{true};
    };
    std::array<Packet, 16> packets{}; // one announcement and one burst per tracked flight
    std::size_t next{};

    bool Receive(const BottleBurst& event, PeerRoute sender, std::int64_t now) {
        if (!event.id || !sender.endpoint) {
            return false;
        }
        for (const auto& p : packets) {
            if (p.event.id == event.id && p.event.launch == event.launch &&
                now - p.ns < 2'000'000'000) {
                return false; // duplicate, including after consumption
            }
        }
        packets[next++ % packets.size()] = {event, sender, now, false};
        return true;
    }

    // Called on a new packet or partner projectile. Touch only the local registry here.
    template <class Flight, std::size_t N>
    void Pair(std::array<Flight, N>& flights, std::int64_t now) {
        std::array<Packet*, N> candidates{};
        for (auto& p : packets) {
            const auto& e = p.event;
            if (p.used || !e.launch) {
                continue;
            }
            if (now - p.ns >= LaunchPairNs) {
                p.used = true;
                continue;
            }
            std::size_t found = N;
            for (std::size_t i = 0; i < N; ++i) {
                const auto& f = flights[i];
                if (!f.p || f.enemy) {
                    continue;
                }
                if (f.throw_id == e.id) {
                    p.used = true;
                    break;
                }
                if (f.throw_id || !LaunchMatches(f.partner, p.sender, f.bullet, e.bullet,
                                                 std::abs(f.ns - p.ns))) {
                    continue;
                }
                const float dx = f.from[0] - e.pos.x, dy = f.from[1] - e.pos.y, dz = f.from[2] - e.pos.z;
                if (!(dx * dx + dy * dy + dz * dz < 4.0f)) {
                    continue; // same 2 m tolerance as a native launch
                }
                if (found != N) {
                    p.used = true; // one announcement fits two native projectiles
                    break;
                }
                found = i;
            }
            if (found != N && !p.used) {
                if (auto* prior = candidates[found]) {
                    prior->used = p.used = true; // two announcements fit one projectile
                } else {
                    candidates[found] = &p;
                }
            }
        }
        for (std::size_t i = 0; i < N; ++i) {
            if (auto* p = candidates[i]; p && !p->used) {
                flights[i].throw_id = p->event.id;
                p->used = true;
            }
        }
    }

    bool Take(std::uint64_t id, std::int32_t bullet, std::int64_t now, Packet& out) {
        if (!id) {
            return false;
        }
        for (auto& p : packets) {
            if (!p.used && !p.event.launch && p.event.id == id && p.event.bullet == bullet &&
                now - p.ns < BottleBurstFreshNs) {
                p.used = true;
                out = p;
                return true;
            }
        }
        return false;
    }
};

// ---- When a frame is worth sending ----------------------------------------------------------------
// 30 frames a second while he moves; while nothing of his moved since the frame last sent (hands
// within 1.5 cm and 4 degrees, his eye within 1.5 cm, his look within 3 degrees, the same fingers,
// flags and item), one every 100 ms: the receiver holds the last pose (StaleS 0.5 s).
inline bool Moved(const Frame& a, const Frame& b) {
    if (a.flags != b.flags || a.fingers != b.fingers || a.held != b.held || a.hide != b.hide ||
        a.head_valid != b.head_valid || a.eye_valid != b.eye_valid) {
        return true;
    }
    const auto apart = [](const Vec3& p, const Vec3& q, float limit) {
        const float dx = p.x - q.x, dy = p.y - q.y, dz = p.z - q.z;
        return !(dx * dx + dy * dy + dz * dz <= limit * limit);
    };
    const auto turned = [](const Quat& p, const Quat& q) {
        const float dot = std::fabs(p.x * q.x + p.y * q.y + p.z * q.z + p.w * q.w);
        return !(dot >= 0.99939f); // cos(2 degrees): a turn of 4
    };
    return apart(a.left.pos, b.left.pos, 0.015f) || apart(a.right.pos, b.right.pos, 0.015f) ||
           turned(a.left.rot, b.left.rot) || turned(a.right.rot, b.right.rot) ||
           apart(a.eye, b.eye, 0.015f) || apart(a.feet, b.feet, 0.5f) ||
           std::fabs(a.head_yaw - b.head_yaw) > 0.052f || std::fabs(a.head_pitch - b.head_pitch) > 0.052f;
}

// ---- A weapon part's bones ------------------------------------------------------------------------
// A weapon whose shape our build drives bone by bone (the Amygdalan Arm's three, the bowstring):
// those bones' local transforms as the sender wrote them, for the receiver's copy of the part.
//   0  'B' 'P'   2  version (1)   3  sequence
//   4  the weapon's variation / 100   5  the first bone's index
//   6  the number of bones (1..8) in its low four bits, which of the hunter's four weapon parts
//      (0..3: the game's part slots 11..14) in the next two
//   7  each bone, 13 bytes: its translation 3 x int16 mm; its rotation in 32 bits (the largest
//      component's index, the other three at 10 bits); its scale 3 x uint8 in 32nds (0..7.97)
inline constexpr int BonesMax = 8;
inline constexpr std::size_t BonesMaxWire = 7 + 13 * BonesMax;
struct Bone {
    Vec3 t{};
    Quat q{};
    Vec3 s{1.0f, 1.0f, 1.0f};
};
struct Bones {
    std::uint8_t seq{0};
    int variation{0};
    int first{0};
    int n{0};
    int part{2}; // 0..3: his weapon part slots 11..14 (2: the trick form's)
    // The hunter's own skeleton instead of a weapon part's (byte 6's bit 6): the Chikage's scabbard
    // bone as his build carries it.
    bool body{false};
    std::array<Bone, BonesMax> b{};
};
inline std::size_t EncodeBones(const Bones& in, std::uint8_t* out, std::size_t cap) {
    if (in.n < 1 || in.n > BonesMax || in.first < 0 || in.first > 255 || cap < BonesMaxWire) {
        return 0;
    }
    out[0] = 'B';
    out[1] = 'P';
    out[2] = 1;
    out[3] = in.seq;
    out[4] = static_cast<std::uint8_t>(std::clamp(in.variation / 100, 0, 255));
    out[5] = static_cast<std::uint8_t>(in.first);
    out[6] = static_cast<std::uint8_t>(in.n | (std::clamp(in.part, 0, 3) << 4) | (in.body ? 0x40 : 0));
    for (int k = 0; k < in.n; ++k) {
        const Bone& b = in.b[static_cast<std::size_t>(k)];
        const float v[10] = {b.t.x, b.t.y, b.t.z, b.q.x, b.q.y, b.q.z, b.q.w, b.s.x, b.s.y, b.s.z};
        for (const float f : v) {
            if (!std::isfinite(f)) {
                return 0;
            }
        }
        std::uint8_t* at = out + 7 + 13 * k;
        for (int a = 0; a < 3; ++a) {
            const auto q = static_cast<std::int16_t>(std::clamp(std::lround(v[a] * 1000.0f), -32767L, 32767L));
            std::memcpy(at + 2 * a, &q, 2);
            at[10 + a] = static_cast<std::uint8_t>(std::clamp(std::lround(v[7 + a] * 32.0f), 0L, 255L));
        }
        // The rotation: its largest component left out (made positive), the others at 10 bits.
        float q[4] = {b.q.x, b.q.y, b.q.z, b.q.w};
        const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        if (!(len > 1e-6f)) {
            q[0] = q[1] = q[2] = 0.0f;
            q[3] = 1.0f;
        } else {
            for (float& c : q) {
                c /= len;
            }
        }
        unsigned big = 0;
        for (unsigned i = 1; i < 4; ++i) {
            if (std::fabs(q[i]) > std::fabs(q[big])) {
                big = i;
            }
        }
        const float sign = q[big] < 0.0f ? -1.0f : 1.0f;
        std::uint32_t word = big;
        unsigned shift = 2;
        for (unsigned i = 0; i < 4; ++i) {
            if (i != big) {
                word |= Detail::Quant(q[i] * sign, 0.70710678f / 511.0f, 511, 10) << shift;
                shift += 10;
            }
        }
        std::memcpy(at + 6, &word, 4);
    }
    return 7 + 13 * static_cast<std::size_t>(in.n);
}
inline bool DecodeBones(const std::uint8_t* data, std::size_t size, Bones& out) {
    if (data == nullptr || size < 7 || data[0] != 'B' || data[1] != 'P' || data[2] != 1) {
        return false;
    }
    const int n = data[6] & 0x0F;
    if (n < 1 || n > BonesMax || (data[6] & 0x80) != 0 || size != 7 + 13 * static_cast<std::size_t>(n)) {
        return false;
    }
    out = {};
    out.seq = data[3];
    out.variation = data[4] * 100;
    out.first = data[5];
    out.n = n;
    out.part = (data[6] >> 4) & 3;
    out.body = (data[6] & 0x40) != 0;
    for (int k = 0; k < n; ++k) {
        const std::uint8_t* at = data + 7 + 13 * k;
        Bone& b = out.b[static_cast<std::size_t>(k)];
        std::int16_t t[3]{};
        std::memcpy(t, at, 6);
        b.t = {t[0] * 0.001f, t[1] * 0.001f, t[2] * 0.001f};
        b.s = {at[10] / 32.0f, at[11] / 32.0f, at[12] / 32.0f};
        std::uint32_t word{};
        std::memcpy(&word, at + 6, 4);
        const unsigned big = word & 3u;
        float q[4]{};
        float sum = 0.0f;
        unsigned shift = 2;
        for (unsigned i = 0; i < 4; ++i) {
            if (i != big) {
                const std::uint32_t raw = (word >> shift) & 0x3FFu;
                const int v = (raw & 0x200u) ? static_cast<int>(raw) - 1024 : static_cast<int>(raw);
                q[i] = static_cast<float>(v) * (0.70710678f / 511.0f);
                sum += q[i] * q[i];
                shift += 10;
            }
        }
        q[big] = std::sqrt(std::max(0.0f, 1.0f - sum));
        const float norm = std::sqrt(sum + q[big] * q[big]);
        for (float& c : q) {
            c = norm > 1e-6f ? c / norm : 0.0f;
        }
        if (!(norm > 1e-6f)) {
            q[3] = 1.0f;
        }
        b.q = {q[0], q[1], q[2], q[3]};
    }
    return true;
}

} // namespace VR::Coop
