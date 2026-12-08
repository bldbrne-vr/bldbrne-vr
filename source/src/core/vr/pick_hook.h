// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "core/vr/arm_ik.h"

// The Church Pick as an anchor (vr.ini pick_hook). The user, 2026-12-02: "in two handed mode ...
// it act as a hook for the hunter ... smash it down and pull - we slide forward ... It doesn't
// grant invincibility frames but can be used to get out of the way fast." It was a gesture at
// first (a hard plant, a pull past a threshold, then a fixed dash). After two headset sessions
// the user, 2026-12-03: "the church pick needs to be too deep/low in the ground for it to work.
// Second it feels like a swipe and then it happens. I want it to feel more like an anchor, if I
// press left and it touches the ground, then based on my hands movements I can slide myself or
// launch myself. like think of it like skating or paddling"; "Let go and you keep that speed and
// glide - yes, but also if it has enough momentum no need to let go"; and "I want to be able to
// vault (jump high) too ... even if I am walking, running, or stationary". And: "hold trigger
// then do a move like a paddle which pushes the weapon down to the ground and pushes it
// backwards, to make myself slide forward". After the third session (118 anchors, a median of
// 80 cm made, no vault at all): "it needs more momentum it feels it doesn't move much. I also
// cannot anchor it down and 'push' with my hands forward to slide backwards"; "vaulting should
// work by moving forward (eg running) and pushing the weapon down while holding trigger... like
// the olympic vaulting sport"; "vaulting should not be possible if we are stationary, a little
// hard when we walk and easy when we run. And we should be able to really fly off". After the
// fourth (the vaults worked; all five floor slides ended "the pick came off" with the hands 10
// to 22 cm on): "sliding on floor still feels a bit, like if I move my hand a tiny bit it
// misses"; "as we slide the pick slides too and that can make it lose tracking or have little
// variations in height, so once we slide starts unless we lift up more or do a bigger move it
// should maybe still slide".
//
// The rule, pure (tests/test_pick_hook.cpp), each presenter frame while the pick is held in both
// hands:
//  - ANCHORED once the pick touches something with the left trigger held (the map: the ground,
//    a slope, a wall, a ceiling, however gently: core/vr/weapon_wall.h Touching::touching; or an
//    enemy its swing hit, for LatchS), until the trigger is let go or the pick is taken away. In
//    the ground it HOLDS THROUGH THE STROKE: a pull toward the chest lifts the pick's head off
//    the floor at once (the pick is rigid, the hands rise), and that is no letting go: StickS
//    after its last touch, while the hands have not risen LiftM from where they were then. (A
//    wall or a ceiling: LostS off it, as before: there the pull itself keeps it on.)
//  - THE HANDS DRIVE THE BODY: while anchored, the hands' level way (measured from the head, so
//    a step in the room is none) moves the hunter the other way, `gain` for one, this frame: he
//    hauls himself along on where the pick bites, wherever that is by now (a paddle's stroke
//    counts to its end, the pick beside or behind him). A PUSH (the hands' way forward of where
//    he looks) sends him back, but only a meant one: with the pick ON the surface that frame;
//    not while the hands RISE as they go forward (PushRise: the pick brought back for the next
//    stroke, its head still dragging); not within PushAfterPullS of a pull (the same return,
//    kept low: in the fourth headset session a drive that made 2.4 m left him 0.9 m on); and
//    not in the first SettleS (the swing's own follow-through as the pick lands). The other way
//    round too: the hands drawn back off the floor within PushAfterPullS of a push are the push
//    being taken back, no pull (the mock's push slid him 1.5 m back and its retract 1.1 m on
//    again).
//  - MOMENTUM: his speed is the hands' when they are the faster, and otherwise fades by itself
//    (Fade: a slow pull stops soon, a fast one carries). A pull faster than
//    LaunchFromSpeed adds up to `launch` of itself: the body outruns the hands, the pick tears
//    free on its own (its touch is lost) and he glides on, the trigger still held or not. A
//    speed the hands no longer give ends after `slide_m` (the pick dragged along under him or
//    not), or when the game cannot move him on (Input::blocked).
//  - THE VAULT: on the move (Input::going: never standing), the pick driven DOWN into the
//    ground (or a slope) with the trigger held, as a vaulter plants the pole: the hands' run
//    down (VaultNeed: hard at a walk, easy at a run; steeper than VaultSteep against their way
//    back or to the sides, so a paddle's stroke is none; forward is free) that ends as the pick
//    bites, or goes on after: Event::Vault, a jump the game side makes
//    (core/vr/bloodborne_melee.h RequestPickHop) the way he is going, the bigger the faster he
//    goes (VaultHop: a hop at a walk, a flight at a sprint). The run is counted before the
//    touch as well: the pick is heavy and lands after the hands have stopped (the mock's plant
//    anchored with no way down left), within PlantS. From the plant itself: no pause first (the
//    third session's rule waited SettleS for a second thrust, and no vault was ever made).
// The presenter feeds it and passes each frame's way to the game (PushPickDrive), which moves the
// hunter with the game's own warp and stops him at a wall, a low wall, an overhang, a drop and in
// front of an enemy (the user: "Make sure we don't clip through walls etc"; no dodge clip, so no
// invincibility) and takes the stamina by the metre. Nothing of it runs unless the Church Pick is
// held in both hands.
// OpenXR LOCAL space (+y up), metres, seconds.
namespace VR::PickHook {

using Body::Vec3;

constexpr std::int32_t Family = 300; // the Church Pick (core/vr/two_hand_grip.h's handle table)

inline constexpr float MaxSlideM = 8.f;

struct Settings {
    bool enabled{true};
    // 1.5 / 1.5 / 1.0 s since the third headset session ("it needs more momentum": a stroke
    // of its 1.2 to 1.6 m/s made a median of 80 cm; 1.0 / 1.3 / 0.8 s before).
    float gain{1.5f};      // pick_hook_gain: the body's way for the hands' way while anchored
    float launch{1.5f};    // pick_hook_launch: what a fast pull adds of itself (0: none)
    float glide_s{1.0f};   // pick_hook_glide_ms: how long a speed carries (Fade's time)
    float slide_m{6.0f};   // pick_hook_slide_m: no glide goes further (the user: "up the max
                           // distance from 4m to 6m")
    int stamina{30};       // pick_hook_stamina: what slide_m of way costs (5 a metre)
    int vault_stamina{20}; // pick_hook_vault_stamina: what a vault costs
    float vault_up_m{1.3f}; // pick_hook_vault_up_cm: how high a vault goes at a jog (a walk's
                            // 0.8, a sprint's 1.25 times that)
    float vault_m{1.0f};    // pick_hook_vault_cm: how far, over and above his own speed's way
};

constexpr float GroundUp = 0.6f;     // the surface's normal this much up: ground
constexpr float WallUp = 0.2f;       // ... within this of level: a wall; under it: a ceiling
constexpr float SettleS = 0.12f;     // the swing's follow-through as it lands: no push yet
constexpr float PushRise = 0.4f;     // the hands rising this much of their way forward: the pick
                                     // being lifted for the next stroke, no push
constexpr float LostS = 0.12f;       // the pick off a wall or a ceiling this long: the anchor
                                     // is gone
constexpr float StickS = 1.0f;       // ... off the ground this long (0.6 s at first: the user,
                                     // "unless we lift up more ... it should maybe still slide"), or
constexpr float LiftM = 0.25f;       // ... the hands this much higher than at its last touch
constexpr float PullSpeed = 0.3f;    // the hands' m/s back: a pull ...
constexpr float PushAfterPullS = 0.6f; // ... and no push sooner after one
// The user, 2026-12-03, fifth session: "I can't push backwards ... I can go forwards, but
// backwards doesn't really happen". In the ground a push needs the pick to have touched no longer
// ago than this (a pick pushed along the floor skims it: its touch flickers), and the plant's own
// follow-through (the first SettleS) is no pull that holds a push back for PushAfterPullS.
constexpr float PushTouchS = 0.25f;
// (0.3 until the sixth session: of the hands' 4.3 m forward with the pick in the floor 2.6 m
// was refused as rising; the user: "loosen it a tiny tiny bit", PushRise 0.4.) And on the run a
// plant is no push (the user: "sometimes when I am running and pushing it down it gets tricked
// and does a backwards thing"): the hands going down as steeply as forward or more, or a vault's
// run down still counting (down_), plant the pick; his own run this fast (Input::going: the
// stick's or the sprint's) leaves no push at all.
constexpr float PushRunSpeed = 3.0f;
// A tracking pop (the hands "moving" 6 cm in one frame, the two close on the grip) is no stroke
// (the review, 2026-12-03: one bad frame flung him at 9.5 m/s): a frame's way is at most twice the
// last frame's, or SpikeFloorMps of way at least; and a frame shorter than MinSpeedDt counts as
// that long for its speed.
constexpr float SpikeFloorMps = 1.0f;
constexpr float MinSpeedDt = 1.0f / 240.0f;
constexpr float LatchS = 0.6f;       // an enemy holds the pick this long (it has no touch)
constexpr float GlitchM = 0.5f;      // the hands "moved" further in one frame: a recenter
constexpr float MaxSpeed = 9.5f;     // m/s: no faster (the first slide's pace)
constexpr float LaunchFromSpeed = 0.5f, LaunchFullSpeed = 1.8f; // the hands' m/s: the launch
constexpr float FadeBrake = 1.0f;    // m/s^2 off any speed besides its fading (a slow one stops)
constexpr float LaunchFeel = 3.0f;   // the hands let him go at this speed: the launch's feel
                                     // (the haptics) ...
constexpr float LaunchAfterS = 0.08f; // ... once they have not driven him for this long (a
                                     // stroke's speed wavers: the mock's one stroke told it four
                                     // times)
// The plant a vault takes, by how fast he goes (the user: "not ... if we are stationary, a
// little hard when we walk and easy when we run"): the hands' m/s down, over how much. A walk's
// is a hard smash (lowering the pick to paddle is slower, or goes back as well: at 1.5 m/s over
// 12 cm the mock's walking stroke vaulted); a sprint's is a light one.
constexpr float VaultWalk = 1.0f, VaultRun = 5.5f; // his m/s: the hardest, the easiest
struct Plant {
    float speed, travel;
};
constexpr Plant VaultNeed(float going) {
    const float ease = std::clamp((going - VaultWalk) / (VaultRun - VaultWalk), 0.0f, 1.0f);
    return {2.6f - 1.3f * ease, 0.24f - 0.14f * ease};
}
// ... and the hop it makes ("we should be able to really fly off"; "when we run like a high
// jump like before. Not ridiculously or absurd, but fun"): higher and longer aloft the faster he
// goes (0.8 of up_m in 0.55 s at a walk, 1.25 of it in 0.8 s at a sprint), and his own speed's
// way further on top of base_m.
struct Hop {
    float up_m, forward_m, seconds;
};
inline constexpr float MaxVaultHeightM = 3.0f;
constexpr Hop VaultHop(float going, float power, float up_m, float base_m) {
    const float run = std::clamp((going - 1.5f) / 5.0f, 0.0f, 1.0f);
    const float seconds = 0.55f + 0.25f * run;
    const float height = up_m * (0.8f + 0.45f * run) * (0.9f + 0.1f * std::clamp(power, 0.0f, 1.0f));
    return {std::min(height, MaxVaultHeightM),
            std::min(base_m + std::max(going, 0.0f) * seconds, MaxSlideM), seconds};
}
constexpr float PlantS = 0.2f;       // ... ended no longer ago than this as the pick bites
constexpr float VaultSteep = 2.0f;   // ... and this much faster down than back or sideways
constexpr float GoingSpeed = 0.5f;   // his own walk or run at least this fast: he can vault
constexpr float VaultCooldownS = 0.6f; // no anchor again sooner after one
// Latched on an enemy the hunter is hauled in close: he stops this far from its body (70 cm
// otherwise, the Chikage dash's: an enemy the pick reaches is nearer than that).
constexpr float LatchStopM = 0.35f;

// What the pick is in (the log's, and the vault's: only from the ground or a slope).
enum class Surface : std::uint8_t { Ground, Slope, Wall, Ceiling, Enemy };
constexpr Surface SurfaceOf(float up) {
    return up >= GroundUp ? Surface::Ground
           : up > WallUp  ? Surface::Slope
           : up >= -WallUp ? Surface::Wall
                           : Surface::Ceiling;
}
constexpr const char* SurfaceName(Surface s) {
    return s == Surface::Ground    ? "the ground"
           : s == Surface::Slope   ? "a slope"
           : s == Surface::Wall    ? "a wall"
           : s == Surface::Ceiling ? "a ceiling"
                                   : "an enemy";
}

// A speed fading by itself over `dt`: by its share (glide_s) and a little flat braking.
inline Vec3 Fade(Vec3 v, float dt, float glide_s) {
    const float speed = Body::Length(v);
    if (!(speed > 1e-4f) || !std::isfinite(speed)) {
        return {};
    }
    const float left = speed * std::exp(-dt / std::max(glide_s, 0.05f)) - FadeBrake * dt;
    return left > 0.0f ? v * (left / speed) : Vec3{};
}

// The hunter's way since a drive began, for the game (one atomic word: 0.1 mm a step, +-104 m,
// and the drive it belongs to, so a new drive never reads the last one's way).
constexpr std::int64_t DriveUnit = 10'000; // steps a metre
constexpr std::int64_t DriveLimit = (1 << 20) - 1;
constexpr std::uint64_t PackDrive(std::uint32_t serial, float x, float z) {
    const auto q = [](float m) {
        const float steps = m * static_cast<float>(DriveUnit);
        const std::int64_t n = !(steps == steps) ? 0
                               : steps >= static_cast<float>(DriveLimit) ? DriveLimit
                               : steps <= -static_cast<float>(DriveLimit) ? -DriveLimit
                               : static_cast<std::int64_t>(steps + (steps < 0 ? -0.5f : 0.5f));
        return static_cast<std::uint64_t>(n) & 0x1FFFFFu;
    };
    return (static_cast<std::uint64_t>(serial & 0x3FFFFFu) << 42) | (q(x) << 21) | q(z);
}
struct DriveWay {
    std::uint32_t serial{0};
    float x{0.0f}, z{0.0f};
};
constexpr DriveWay UnpackDrive(std::uint64_t word) {
    const auto m = [](std::uint64_t bits) {
        const std::int64_t n = static_cast<std::int64_t>(bits & 0x1FFFFFu) -
                               ((bits & 0x100000u) != 0 ? (std::int64_t{1} << 21) : 0);
        return static_cast<float>(n) / static_cast<float>(DriveUnit);
    };
    return {static_cast<std::uint32_t>(word >> 42), m(word >> 21), m(word)};
}

struct Input {
    float dt{0.0f};
    bool active{false};   // the pick in both hands, gameplay, head and hands tracked
    bool armed{false};    // the left trigger held
    bool touching{false}; // the pick on the map now (this update's contact)
    Vec3 normal{};        // ... the surface's normal there (unit, out of it)
    std::uint32_t enemy_serial{0}; // the pick's hits on an enemy so far
    Vec3 head{};
    Vec3 forward{0.0f, 0.0f, -1.0f}; // where the head looks
    Vec3 hands{};         // the middle of the two hands
    bool blocked{false};  // the game could not move him on (a wall, a drop, an enemy, no
                          // stamina): his speed is gone
    float going{0.0f};    // his own walk or run now (m/s, about; 0: standing: no vault)
    // ... of it, ahead of where he looks (m/s; < 0: all of `going`): only a run ahead makes a
    // push a plant (backing away at full stick a push is still one).
    float going_ahead{-1.0f};
    // A new anchor may bite (the presenter: not while the vault carries him).
    bool may_anchor{true};
};

enum class Event : std::uint8_t {
    None,
    Anchored, // the pick bites: the hands drive the body
    Free,     // it let go (Output::why): what speed there is carries on
    Vault,    // planted on the move: the jump (Output::speed, Output::power), his own way
};

struct Output {
    Event event{Event::None};
    Surface surface{Surface::Ground};
    const char* why{nullptr}; // Free: why (the log's)
    bool anchored{false};
    Vec3 move{};        // the hunter's way this frame (level, metres)
    float speed{0.0f};  // his speed now (m/s; Vault: his own walk's or run's)
    bool launched{false}; // the hands' drive ended at LaunchFeel or faster: he carries on (once)
    float power{0.0f};  // Vault: 0 .. 1 by how hard the plant was
    // Free / Vault, the log's: the hands' level way while it held, their longest run down and
    // its speed (a session's numbers to tune the vault by).
    float hands_m{0.0f}, down_m{0.0f}, down_mps{0.0f};
    // ... and their way forward (after SettleS): taken as a push, or not, and why not: the pick
    // off the surface, the hands rising, too soon after a pull.
    float push_m{0.0f}, push_off_m{0.0f}, push_rise_m{0.0f}, push_after_pull_m{0.0f};
    float push_plant_m{0.0f}; // ... a plant (going down, or on the run)
};

class Hook {
public:
    void Reset() {
        *this = {};
    }
    [[nodiscard]] bool Anchored() const {
        return anchored_;
    }
    // Something still to pass on: anchored, or a speed carrying.
    [[nodiscard]] bool Moving() const {
        return anchored_ || Body::LengthSq(v_) > 0.0f;
    }

    Output Update(const Settings& s, const Input& in) {
        Output out{};
        const float dt = std::isfinite(in.dt) ? std::clamp(in.dt, 0.0f, 0.1f) : 0.0f;
        cooldown_ = std::max(0.0f, cooldown_ - dt);
        // (A hit made while the pick was not ours is never an anchor.)
        const bool hit = have_enemy_ && in.enemy_serial != enemy_;
        enemy_ = in.enemy_serial;
        have_enemy_ = true;
        const auto free = [&](const char* why) {
            anchored_ = false;
            out.event = Event::Free;
            out.why = why;
            out.surface = surface_;
            out.hands_m = hands_;
            out.down_m = down_top_;
            out.down_mps = down_speed_;
            out.push_m = push_[0];
            out.push_off_m = push_[1];
            out.push_rise_m = push_[2];
            out.push_after_pull_m = push_[3];
            out.push_plant_m = push_[4];
        };
        if (!s.enabled) {
            if (anchored_) {
                free("pick_hook turned off");
            }
            v_ = {};
            have_rel_ = have_enemy_ = false;
            return out;
        }
        if (!in.active) {
            // (No anchor without the pick in both hands; a speed he has carries on.)
            if (anchored_) {
                free("the pick no longer held in both hands (or tracking, a menu)");
            }
            have_rel_ = have_enemy_ = false;
            return Carry(s, in, dt, out);
        }
        // The hands' way this frame, from the head: a step in the room is no pull.
        const Vec3 rel = in.hands - in.head;
        Vec3 step = have_rel_ ? rel - rel_ : Vec3{};
        rel_ = rel;
        have_rel_ = true;
        if (!(Body::Length(step) <= GlitchM)) {
            step = {};
            v_ = {};
            if (anchored_) {
                free("the hands jumped (a recenter)");
                return out;
            }
        }
        // Where he looks, level (the last one that was, looking straight up or down).
        Vec3 look = in.forward;
        look.y = 0.0f;
        const float looking = Body::Length(look);
        if (std::isfinite(looking) && looking > 0.2f) {
            ahead_ = look * (1.0f / looking);
        }
        // The hands' level way, and their way back and to the sides (`drag`: forward left out).
        Vec3 level = step;
        level.y = 0.0f;
        const float forth = Body::Dot(level, ahead_);
        const Vec3 drag = forth > 0.0f ? level - ahead_ * forth : level;
        // The hands driving DOWN with the trigger held (the vault's plant): their run, anchored
        // yet or not.
        const float down = dt > 0.0f ? -step.y / dt : 0.0f;
        const Plant need = VaultNeed(in.going);
        if (in.armed && down >= need.speed && -step.y >= VaultSteep * Body::Length(drag)) {
            down_ -= step.y;
            down_peak_ = std::max(down_peak_, down);
            down_age_ = 0.0f;
        } else {
            down_age_ += dt;
            if (down_age_ > PlantS) {
                down_ = down_peak_ = 0.0f;
            }
        }
        if (!anchored_ && in.armed && in.may_anchor && (in.touching || hit) && cooldown_ <= 0.0f) {
            anchored_ = true;
            held_ = lost_ = 0.0f;
            hands_ = down_top_ = down_speed_ = 0.0f;
            last_level_ = 0.0f;
            push_ = {};
            pulled_ = pushed_ = PushAfterPullS; // (anchored and pushed at once: a push)
            touch_y_ = rel.y;
            surface_ = hit ? Surface::Enemy : SurfaceOf(in.normal.y);
            out.event = Event::Anchored;
        } else if (anchored_) {
            held_ += dt;
            // Every bite into the map holds as the floor's does (the user, 2026-12-03: "I just
            // don't want if the pick bites like v or > or ^ to behave differently ... of course
            // the hands matter"): a wall's or a ceiling's let go 0.12 s off it, and hauled only on
            // the frames the dragging pick touched (LostS: the pick demo, a 40 cm pull: 0 m on a
            // wall, 2.78 m on the floor). An enemy's latch is its own.
            const bool floor = surface_ != Surface::Enemy;
            if (surface_ != Surface::Enemy) {
                lost_ = in.touching ? 0.0f : lost_ + dt;
                if (in.touching) {
                    touch_y_ = rel.y;
                }
            }
            if (!in.armed) {
                free("the left trigger let go");
            } else if (surface_ == Surface::Enemy) {
                if (held_ > LatchS) {
                    free("the latch let go");
                }
            } else if (floor && rel.y - touch_y_ > LiftM) {
                free("the pick lifted away");
            } else if (lost_ > (floor ? StickS : LostS)) {
                free("the pick came off");
            }
        }
        Vec3 pull{}; // the speed the hands give him this frame
        if (anchored_ && dt > 0.0f) {
            // The pick on the surface this frame (an enemy's latch has no touch to lose). In the
            // ground a pull counts off it too, while the anchor holds: the stroke lifts it.
            const bool biting = in.touching || surface_ == Surface::Enemy;
            const bool floor = surface_ != Surface::Enemy; // (every map bite: as the floor's)
            // (The plant's follow-through, the first SettleS, is no pull.)
            pulled_ = held_ >= SettleS && forth < 0.0f && -forth >= PullSpeed * dt
                          ? 0.0f
                          : pulled_ + dt;
            // Forward is a push only when it is meant (the rule's notes, above). In the ground
            // the pick skimming along it is on it (PushTouchS).
            const bool on = biting || (floor && lost_ <= PushTouchS);
            const bool rising = step.y > PushRise * forth;
            const float ahead = in.going_ahead >= 0.0f ? in.going_ahead : in.going;
            const bool plant = -step.y >= forth || down_ > 0.0f || ahead >= PushRunSpeed;
            const bool push = on && held_ >= SettleS && !rising && !plant &&
                              pulled_ >= PushAfterPullS;
            if (forth > 0.0f && held_ >= SettleS) {
                push_[push ? 0 : !on ? 1 : rising ? 2 : plant ? 4 : 3] += forth;
            }
            if (!push) {
                level = drag;
            }
            pushed_ = push && forth >= PullSpeed * dt ? 0.0f : pushed_ + dt;
            // (A pop of the tracking is no stroke: SpikeFloorMps.)
            const float speed_dt = std::max(dt, MinSpeedDt);
            const float raw = Body::Length(level);
            const float most = std::max(2.0f * last_level_, SpikeFloorMps * speed_dt);
            if (raw > most && raw > 0.0f) {
                level = level * (most / raw);
            }
            last_level_ = raw;
            const float hand_speed = Body::Length(level) / speed_dt;
            hands_ += Body::Length(level);
            // (Off the floor the stroke still counts, but not as a push is taken back; a push
            // counts as it is one, its pick skimming the floor.)
            if ((push || biting || (floor && pushed_ >= PushAfterPullS)) && hand_speed > 0.0f &&
                std::isfinite(hand_speed)) {
                const float k =
                    1.0f + std::max(s.launch, 0.0f) *
                               std::clamp((hand_speed - LaunchFromSpeed) /
                                              (LaunchFullSpeed - LaunchFromSpeed),
                                          0.0f, 1.0f);
                pull = level * (-std::max(s.gain, 0.0f) * k / speed_dt);
                const float speed = Body::Length(pull);
                if (speed > MaxSpeed) {
                    pull = pull * (MaxSpeed / speed);
                }
            }
            // The vault: on the move, the pick driven down into the ground (the hands' run,
            // above). Standing, the same plant only anchors.
            if (surface_ == Surface::Ground || surface_ == Surface::Slope) {
                if (down_ > down_top_) {
                    down_top_ = down_;
                    down_speed_ = down_peak_;
                }
                if (in.going >= GoingSpeed && down_ >= need.travel) {
                    free("the vault");
                    out.event = Event::Vault;
                    out.power = std::clamp((down_peak_ - need.speed) / 2.0f, 0.0f, 1.0f);
                    out.speed = in.going; // (his own way: his facing, the game's)
                    cooldown_ = VaultCooldownS;
                    v_ = {};
                    down_ = down_peak_ = 0.0f;
                    return out;
                }
            }
        }
        // His speed: the hands' when they are the faster, else what there was, fading.
        v_ = Fade(v_, dt, s.glide_s);
        const bool driven = Body::LengthSq(pull) > Body::LengthSq(v_);
        if (driven) {
            v_ = pull;
            way_ = 0.0f; // (the glide's way is counted from the hands' last push)
        }
        out = Carry(s, in, dt, out, false);
        // The launch's feel: once for each time the hands gave him his speed and then let go.
        coasted_ = driven ? 0.0f : coasted_ + dt;
        driven_ = driven || driven_;
        if (driven_ && coasted_ >= LaunchAfterS) {
            out.launched = out.speed >= LaunchFeel;
            driven_ = false;
        }
        return out;
    }

private:
    // This frame's way at the speed he has (faded already when `fade` is false).
    Output Carry(const Settings& s, const Input& in, float dt, Output out, bool fade = true) {
        if (fade) {
            v_ = Fade(v_, dt, s.glide_s);
        }
        way_ += Body::Length(v_) * dt;
        if (in.blocked || way_ >= std::min(s.slide_m, MaxSlideM)) {
            v_ = {};
        }
        out.anchored = anchored_;
        if (anchored_ || out.event == Event::Free) {
            out.surface = surface_;
        }
        out.speed = Body::Length(v_);
        out.move = v_ * dt;
        return out;
    }

    bool anchored_{false}, have_rel_{false}, have_enemy_{false};
    bool driven_{false}; // the hands gave him his speed, and its launch is not told yet
    float coasted_{0.0f}; // ... how long since they last did
    std::uint32_t enemy_{0};
    Surface surface_{Surface::Ground};
    float held_{0.0f};     // anchored this long
    float lost_{0.0f};     // ... the pick off the surface this long
    float touch_y_{0.0f};  // ... the hands' height (from the head) at its last touch
    float pulled_{0.0f};   // ... and how long since the hands last pulled,
    float pushed_{0.0f};   // ... and pushed
    float last_level_{0.0f}; // the hands' level way last frame (the spike filter)
    std::array<float, 5> push_{}; // the hands' way forward: a push, off, rising, after a pull, a
                                  // plant
    float down_{0.0f};     // the hands' run down, the trigger held (the vault's plant) ...
    float down_peak_{0.0f}; // ... its top speed
    float down_age_{0.0f};  // ... and how long ago it last grew
    float hands_{0.0f}, down_top_{0.0f}, down_speed_{0.0f}; // (the log's: Output::hands_m ...)
    float way_{0.0f};      // the glide's way since the hands last gave him his speed
    float cooldown_{0.0f};
    Vec3 rel_{}, v_{};
    Vec3 ahead_{0.0f, 0.0f, -1.0f}; // where he looks, level
};

} // namespace VR::PickHook
