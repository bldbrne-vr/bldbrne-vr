// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the GNU Affero General Public License v3.0 or later (LICENSES/AGPL-3.0-or-later.txt).
// You may copy, modify and redistribute this file, in source or compiled form, ONLY under that licence:
// keep every copyright notice, credit Bldbrne-VR, and publish your complete source under the same
// licence. Any other use is copyright infringement and terminates your rights under it (AGPL-3.0 s. 8).

#include "core/vr/s1_dynamic_resolution.h"
#include "core/file_sys/file_override.h"
#include "core/vr/outgoing_damage.h"
#include "core/vr/free_camera.h"
#include "core/vr/monocular.h"
#include "core/vr/mirror_world.h"
#include "core/vr/summon_bell.h"
#include "core/vr/smooth_turn.h"
#include "core/vr/lever_settings.h"
#include "core/vr/eye_distance.h"
#include "core/vr/eye_history.h"
#include "core/vr/y_menu.h"
#include "core/vr/card_memory.h"
#include "core/vr/card_tier.h"
#include "core/vr/game_reflections.h"
#include "core/vr/lamp_channel.h"
#include "core/vr/bloodborne_enemy_bars.h"
#include "core/vr/lock_follow.h"
#include "common/sync_log.h"
#include <algorithm>
#include <atomic>
#include "core/vr/color_settings.h"
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "common/logging/log.h"
#include "common/memory_patcher.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "common/thread.h"
#include "core/vr/audio_settings.h"
#include "core/vr/blade_sounds.h"
#include "core/vr/body_settings.h"
#include "core/vr/camera_frame.h"
#include "core/vr/camera_gap.h"
#include "core/vr/desktop_mirror.h"
#include "core/vr/dlss_model.h"
#include "core/vr/evasion.h"
#include "core/vr/eye_cant.h"
#include "core/vr/eye_fov_cache.h"
#include "core/vr/graphics_settings.h"
#include "core/vr/gun_settings.h"
#include "core/vr/head_room.h"
#include "core/vr/body_channel.h"
#include "core/vr/roomscale_walk.h"
#include "core/vr/live_tune.h"
#include "core/vr/play_style.h"
#include "core/vr/page_pad.h"
#include "core/vr/pad_zoom.h"
#include "core/vr/melee_settings.h"
#include "core/vr/loading_tips.h"
#include "core/vr/rolling_mist.h"
#include "core/vr/bow.h"
#include "core/vr/torch_lift.h"
#include "core/vr/trick_weapons.h"
#include "core/vr/player_body.h"
#include "core/vr/pose_gestures.h"
#include "core/vr/quick_settings.h"
#include "core/vr/render_steady.h"
#include "core/vr/render_taa.h"
#include "core/vr/render_tilt.h"
#include "core/vr/seqlock.h"
#include "core/vr/transform_settings.h"
#include "core/vr/aa_transition.h"
#include "core/vr/flat_look.h"
#include "input/flat_mouse.h"
#include "core/vr/flip_ticket.h"
#include "core/vr/two_hand_settings.h"
#include "core/vr/vr_ini.h"
#include "core/vr/bloodborne_frame_rate.h"
#include "core/vr/vr_session.h"
#include "core/vr/native_turn.h"
#include "core/vr/weapon_voice.h"
#include "core/vr/whip_settings.h"
#include "input/controller.h"
#include "video_core/fast_render.h"

namespace VR {

namespace {

constexpr float Pi = 3.14159265358979323846f;
constexpr float DegToRad = Pi / 180.0f;

s64 NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

float WrapAngle(float a) {
    while (a > Pi) {
        a -= 2.0f * Pi;
    }
    while (a < -Pi) {
        a += 2.0f * Pi;
    }
    return a;
}

// Stereo mode as one word: bit 8 = stereo on, low byte = stereo_mode.
constexpr u32 PackStereo(bool stereo, s32 mode) {
    return (stereo ? 0x100u : 0u) | (static_cast<u32>(mode) & 0xFFu);
}

StereoConfig UnpackStereo(u32 word) {
    return {(word & 0x100u) != 0, static_cast<s32>(static_cast<s8>(word & 0xFFu))};
}

// Live modes of the in-VR switch: 0 = mono, 1 = AER (stereo_mode 1), 2 = DIBR (stereo_mode 2).
constexpr s32 LiveModeCount = 3;

s32 LiveMode(StereoConfig config) {
    if (!config.stereo) {
        return 0;
    }
    return config.mode == 1 ? 1 : config.mode == 2 ? 2 : 0;
}

// The Monocular's stabilized aim (core/vr/monocular.h Stabilizer): a tracking-space direction
// in the space of the optic's sample, the head forward it was computed against and the share of
// a head step it takes (to carry it to the renderer's own head sample), published by the
// presenter with it.
struct MonocularAimSample {
    float x{0.0f}, y{0.0f}, z{-1.0f};
    float hx{0.0f}, hy{0.0f}, hz{-1.0f};
    float gain{1.0f};
    u32 valid{0};
};

struct State {
    Settings settings{};
    // These standalone values do not publish any accompanying state.
    std::atomic<int> empty_vial_refill{Lamps::DefaultVialsWhenOut};
    std::atomic<int> low_bullet_refill{Lamps::DefaultBulletsWhenLow};
    // Bit 0 is enabled, bits 1..2 are the tier, initially Medium.
    std::atomic<u8> lamp_shadow_request{2};
    Aa::FrameTransition aa_transition;
    std::atomic_bool enabled{false};
    std::atomic_bool simulated{false};
    std::atomic<u32> display_mode{static_cast<u32>(DisplayMode::Auto)};
    // The stereo mode in effect (game thread writes, any thread reads) and the one the live
    // switch asked for (input thread writes); the camera tick applies the request between pairs.
    std::atomic<u32> stereo_word{PackStereo(true, 2)};
    std::atomic<u32> stereo_request{PackStereo(true, 2)};

    std::mutex head_mutex;
    HeadState head{};
    // The last published sample that was tracked (GetLastTrackedHead; under head_mutex).
    HeadState tracked_head{};
    // One coherent input sample: [space serial:30 | steady milliseconds:32 | eye+1:2].
    std::atomic<u64> monocular_sample{0};
    std::atomic<float> monocular_zoom{1.0f};
    std::atomic<float> monocular_strength{0.0f};
    SeqLock<MonocularAimSample> monocular_aim;

    std::atomic<float> pending_turn{0.0f};
    std::atomic<float> arms_turn{0.0f};     // claimed by the arms' pose copy, not yet applied
    std::atomic<bool> arms_claimed{false};  // a pose copy claimed since the last camera update
    // SetSmoothTurnRate: the smooth turn's speed (radians a second) and when it was read; the
    // time the last turn was taken up to (TakeSmoothTurn; 0: none since driving began).
    std::atomic<float> smooth_rate{0.0f};
    std::atomic<s64> smooth_rate_ns{0};
    std::atomic<s64> smooth_from_ns{0};

    // Game thread.
    bool driving{false};
    s32 tick_eye{1};       // last stereo_mode 1 eye; 1 = the next update starts a pair
    s32 shift_tick{1};     // last stereo_mode 0 frame parity; 1 = the next update starts a pair
    s64 pair_tick_ns{0};   // last first-eye update
    u64 pair_serial{0};    // stereo_mode 1 pairs started
    HeadState pair_head{}; // head sample of the pair's first eye (the second eye renders with it)
    bool vfov_raised_logged{false};
    // render_pitch_bias_deg: the bias of the last driven update (radians) and how many times it
    // switched on or off (logged, the first few).
    float tilt_bias{0.0f};
    u32 tilt_switches{0};
    // render_steady (core/vr/render_steady.h): the held render pose, and its statistics for the
    // periodic log line (camera updates held / dragged / followed, the render-vs-head offset).
    Steady::State steady{};
    bool steady_on{false};
    u32 steady_switches{0};
    u64 steady_counts[4]{};
    double steady_off_deg_sum{0.0};
    double steady_off_mm_sum{0.0};
    float steady_off_deg_max{0.0f};
    float steady_off_mm_max{0.0f};
    std::atomic_bool first_person_detected{false};
    bool pad_turn_armed{true};
    std::atomic<float> flat_look_pitch{0.0f}; // --flat-first-person: where the right stick looks (+ up)
    float pad_pitch{NAN};       // third person: the orbit pitch the right stick set (NAN = none)
    bool pad_pitch_fast{false}; // the stick is moving the pitch this tick
    bool pad_zoomed{false};     // L3 + right stick zoomed (PollPadTurn: saved when let go)
    float pad_zoom_next{NAN};   // ... its distance for the next pair's first eye (NAN: none)
    // The play style's settings are in (LoadSettings, after the one-time migrations, which save
    // the player's own values even when the style sets that key): PlayStyleForces from then on.
    std::atomic_bool play_style_live{false};
    u32 turn_serial{0};
    float orbit_pitch{0.0f};
    std::atomic_bool game_owns{true};
    float base_yaw{};
    float facing_turn_yaw{}; // camera thread only, carried in the same snapshot as the view
    std::mutex roomscale_mutex;
    Roomscale::Controller roomscale_walk{}; // camera thread only
    Roomscale::Output roomscale_out{};      // under roomscale_mutex
    s64 roomscale_input_ns{}, roomscale_output_ns{};
    bool roomscale_allowed{}, roomscale_applied{};
    bool roomscale_logged_walking{}; // camera thread: transition diagnostics
    const char* roomscale_why{""};   // the presenter's reason it gives no stick (a literal)
    float roomscale_far_s{};         // camera thread: the neck out past the start, not walking
    s64 roomscale_why_ns{};          // ... the last such log
    Vec3 head_origin{};               // head position the 6DoF offset is measured from
    Vec3 neck_origin{};               // neck pivot at the same moment (physical evasion)
    std::atomic_bool recenter{false}; // recapture head_origin on the next tick
    // A gap in the camera updates (camera_stale_ms, core/vr/camera_gap.h), game thread: what the
    // last driven update left the game camera at, whether a gap interrupted driving (the next
    // takeover may resume), its length, and how many gaps were logged.
    CameraGap::Last gap_last{};
    bool gap_pending{false};
    s64 gap_ns{0};
    u32 gap_count{0};
    bool recenter_deferred{false};    // game thread: logged that a menu holds it back
    // Height (player_body.h), game thread: the floor's height in the space the view was last
    // carried into (shift_applied), from the newest head sample that had it (moved with a
    // recenter, dropped on a change without its pose).
    bool floor_known{false};
    float floor_y{0.0f};
    // As the player: the eye offset of the last tick that knew the floor (kept while a recenter's
    // unknown shift drops it for a sample or two, instead of falling back to the hunter's).
    bool player_offset_known{false};
    float player_offset{0.0f};
    // The eye offset the newest tick used (HeightEyeOffsetM; any thread) and what was logged last.
    std::atomic<float> eye_offset_now{0.0f};
    std::atomic<float> body_offset_now{0.0f}; // HeightBodyOffsetM (any thread)
    std::atomic<bool> eye_offset_set{false};
    float eye_offset_logged{-1000.0f};
    int height_mode_logged{-1}; // 0 hunter, 1 player, 2 player without a floor, 3 player seated
    int height_adjust_logged{-1000};
    // Tracking space changes (ShiftTrackingSpace, presenter frame thread; shift_mutex): the space
    // the published heads are located in and the last changes by serial (SpaceShiftBetween: the
    // camera tick carries the view from the space it last saw into its head sample's, several
    // changes composed; frames in flight and held hands are moved the same way).
    std::mutex shift_mutex;
    std::atomic<u32> space_serial{0};
    Space::ShiftLog<32> shift_log{};
    // Game thread: the space the view was last carried into; for the presenter its serial and the
    // first camera record placed in it.
    u32 shift_applied{0};
    std::atomic<u32> shift_applied_serial{0};
    std::atomic<u64> shift_first_record{0};
    bool shift_log_pending{false}; // log the first driven view after the shift
    float last_view_yaw{0.0f};     // the last driven tick's view yaw (that log)
    std::atomic<s64> last_tick_ns{0};
    std::atomic<s64> first_gameplay_tick_ns{0};
    std::array<Fov, 2> last_valid_eye_fov{}; // camera thread only
    // Each eye's turn from the head (canted displays), the newest valid sample's: camera thread.
    std::array<Quat, 2> last_eye_cant{{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}}};
    std::atomic<float> frame_seconds{1.0f / 60.0f};
    std::atomic_bool locked_on{false};
    // Lock-on follow (core/vr/lock_follow.h): the game's lock-on hook's latest reading (any
    // thread), the follower (camera thread) and its request to release the lock (the presenter).
    std::atomic_bool lock_target_locked{false};
    std::atomic_bool lock_target_have{false};
    std::atomic<float> lock_target_yaw{0.0f};
    std::atomic<s64> lock_target_ns{0};
    std::atomic_bool lock_cancel{false};
    LockFollow::Follower lock_follow{};
    u32 lock_follow_snaps{0};
    float lock_follow_turned{0.0f};
    float lock_follow_episode{0.0f}; // smooth: this turn back to the target so far
    u32 lock_follow_frames{0};       // updates following, and of them ...
    u32 lock_follow_blind{0};        // ... with no fresh target reading
    std::atomic<float> lock_follow_turn_out{0.0f}; // TakeLockFollowTurn
    std::atomic_bool lock_aim{false};    // the game's camera faces the target (LockAimYaw)
    std::atomic<float> lock_aim_yaw{0.0f};
    std::atomic<float> lock_target_dist{0.0f};
    std::atomic<float> lock_target_pitch{0.0f}; // + up, from his eyes
    float lock_follow_last_off{0.0f};  // logs: the target off the view at its last reading
    float lock_follow_last_dist{0.0f}; // logs: and its distance
    bool lock_follow_up_close{false};  // logs: the view holding still up close
    std::atomic_bool lock_stick_lets_go{false}; // LockStickLetsGo
    bool lock_follow_not_boss_logged{false};    // logs: a lock with no boss bar (once a lock)
    u32 lock_trace_n{0};               // VR_LOCK_TRACE
    s64 lock_trace_t0{0};
    std::atomic_bool game_menu{false};
    // The interactive visceral's hold is installed (SetVisceralFirstPerson): the hunter's throws
    // play in first person.
    std::atomic_bool visceral_first_person{false};
    std::atomic<s64> game_menu_ns{0};
    std::atomic<s64> game_menu_open_ns{0}; // the last sample with a menu open
    std::atomic<float> game_menu_zoom{1.0f};
    std::atomic<u8> game_menu_class{0}; // UiClass of the open menu
    std::atomic<float> game_menu_pitch{0.0f}; // its canvas's pitch offset (degrees)
    std::atomic<s32> game_menu_grid{-2};      // the Options grid's cursor cell (-2: not the grid)
    // UI layer: the presenter can show it; a menu whose frames have no composite (the UI layer
    // cannot take it) goes to the frozen panel until it closes.
    std::atomic_bool ui_layer_available{false};
    std::atomic_bool ui_marker_fallback{false};
    u32 ui_marker_missing{
        0}; // GPU thread: immersive UI-layer frames in a row without the composite
    std::atomic_bool npc_talking{false};
    std::atomic<s64> npc_subtitle_ns{0};     // latest visible subtitle (includes fade tail)
    std::atomic<s64> npc_talk_ns{0};         // the last sample
    std::atomic<s64> npc_talk_since_ns{0};   // the start of the current talking stretch
    std::atomic<s64> npc_line_ns{0};         // the last sample with a line playing (not stuck)
    std::atomic<s64> npc_conversation_ns{0}; // ... or with that line's talk UI still up
    std::atomic<s64> plain_hud_ns{0};        // the last PublishPlainHud sample
    std::atomic<s64> item_pickup_ns{0};
    std::atomic<s64> action_prompt_ns{0};   // last sample with an action prompt up
    std::atomic<s64> busy_ui_ns{0};          // ... the last one with more than the HUD up
    // The shown menu panel's yaw and pitch, whether it is set and the tracking space it is in
    // (menu_aim_mutex: the four together, so a tick never takes an aim from another space).
    struct MenuAim {
        bool valid{false};
        float yaw{0.0f};
        float pitch{0.0f};
        u32 space{0};
    };
    std::mutex menu_aim_mutex;
    MenuAim menu_aim{};
    // Game thread: the menu panel froze the view at this head sample (menu_frozen).
    bool menu_frozen{false};
    HeadState menu_head{};
    std::atomic<u32> rumble{0}; // small << 8 | large
    std::atomic<float> current_vfov{0.0f};
    std::atomic<float> camera_aspect{0.0f}; // last render camera aspect read (0 = none yet)

    // Camera records (game thread writes, GPU thread reads).
    static constexpr size_t RecordCount = 64;
    std::mutex record_mutex;
    std::array<CameraRecord, RecordCount> records{};
    u64 next_record_id{1};
    std::string camera_thread; // name of the thread of the camera updates

    // Flip association (record_mutex): one entry per submitted flip that the GPU thread has not
    // reached yet, oldest first. The game builds the next frame while the GPU thread still
    // draws the last one, so the newest record at the flip is often already the next frame's.
    struct FlipEntry {
        u64 ticket;
        u64 record;
    };
    static constexpr size_t FlipQueueSize = 32;
    std::array<FlipEntry, FlipQueueSize> flip_queue{};
    size_t flip_head{0};
    size_t flip_count{0};
    u64 next_flip_ticket{1};
    std::string submit_thread; // name of the thread of the first flip submission
    // Statistics, logged every 600 flips.
    u32 flips{0};
    u32 flips_older{0};     // the queued record was older than the newest at the flip
    u64 flips_older_max{0}; // ... by this many records at most
    u32 flips_unmatched{0}; // no queued entry for the flip: the newest record was used
    u32 flips_dropped{0};   // entries discarded (never flipped, or the queue overflowed)
    u32 flips_redrawn{0};   // tagged with their first draw's update, not the flip's (older)
    size_t flip_depth_max{0};

    // GPU thread.
    s32 current_eye{0};
    float current_draw_shift{0.0f};
    float current_hud{0.0f};
    bool current_frame_immersive{false};
    bool current_frame_dibr{false}; // the frame being drawn is immersive stereo_mode 2
    // aa_mode=taa: the frame being drawn's jitter, the phase counter, the last resolve's render
    // size, whether this frame was resolved and how many jittered frames in a row were not.
    TaaJitter current_taa_jitter{};
    std::atomic<u32> upscaler_jitter_phases{0}; // SetUpscalerJitter (render thread)
    u32 taa_phase{0};
    u32 taa_width{0}, taa_height{0};
    bool taa_resolved_frame{false};
    u32 taa_unresolved{0};
    bool current_frame_menu{false}; // the frame being drawn goes to the menu panel
    s32 current_frame_ui{0};        // the UI layer of the frame being drawn (UiLayerFrameMode)
    u8 current_frame_ui_class{0};   // ... and the menu class while it is drawn
    u32 menu_held_frames{0};        // FrameTag::hold in a row
    bool hud_phase{false};
    // The camera update the frame being drawn was built with: DrawFrameRecord at its first draw
    // (StereoForDraw), 0 = no draw yet. The frame is tagged with it (OnGpuFrameBoundary).
    u64 frame_first_record{0};
    bool frame_drawn{false};
    // The Monocular's window of the frame being drawn (record_mutex; monocular.h FrameWindow):
    // the GPU thread's first DrawFrameRecord after a flip takes it, every later one of that frame
    // gets it. monocular_frame moves on at every flip (OnGpuFrameBoundary).
    Monocular::FrameWindow frame_monocular;
    std::atomic<u64> monocular_frame{0};
    u64 last_boundary_record{0};
    u32 boundaries_without_tick{0};
    s32 last_tag_eye{-1};
    u32 eye_repeats{0};
    u64 boundary_count{0};
    u64 frame_seq{0}; // FrameTag::seq
    u64 shift_pair{0};           // stereo_mode 0 pairs (a left frame and the right frame after it)
    bool shift_realigned{false}; // the last boundary repeated an eye to follow the updates
    u32 shift_realigns{0};       // ... how often since the last log line
    std::atomic_bool immersive_now{false};
    std::atomic<float> main_aspect{16.0f / 9.0f};

    // Instant injection hand-off (input thread <-> game thread). Request word:
    // sequence << 48 | request time in ms << 2 | phase (idle, preparing, pending, taken).
    std::atomic<u64> inject_request{0};
    u64 inject_partner{}; // written only while preparing, read only while taken
    std::atomic<u64> inject_awaited{0}; // the request word the input thread waits for
    std::atomic<u32> inject_result{0};  // sequence << 8 | InjectResult
    std::atomic<u32> inject_sequence{0};
    std::atomic_bool inject_available{false};
    std::atomic<s64> player_alive_ns{0}; // last main-player update seen by the hook
    u32 inject_dead_expiries{0};         // input thread
    std::atomic<u32> item_heals{0};      // NoteItemHeal (the heal vignette)
    std::atomic<u32> hits_taken{0};      // NoteHitTaken (the hit vignette)
    std::atomic<float> hit_fraction{0.0f}; // ... the last one's share of max HP
    std::atomic<u64> held_request{0};    // PublishHeldRequest (VR::Held::PackRequest)
    std::atomic<u64> vial_drain{0};      // PublishVialDrain (VR::Held::PackDrain)
    SeqLock<HeldStatus> held_status{};   // PublishHeldStatus (the main player's update)

    // Cinematic flat mode. The machine runs in the main-player update (site A: one update at a
    // time, usually on a job worker thread, not the loop thread that places the camera); the
    // phase is published as one word: start time in ms << 20 | the phase's fade in ms << 8 |
    // phase.
    Cinematic::Machine cinematic{};
    std::atomic<u64> cinematic_word{0};
    // cinematic_ladder_skip (UpdateCinematic, LadderSkipNow): the latest update's skip, stamped.
    std::atomic_bool ladder_skip_black{false};
    std::atomic<s8> ladder_skip_climb{0};
    std::atomic<float> ladder_skip_rate{1.0f};
    std::atomic<s64> ladder_skip_ns{0};
    s64 ladder_lead_ns{0}; // the ladder gate's last "lead" exit (UpdateCinematic's thread)
    std::atomic_bool cinematic_suppress{false}; // Tab during a cinematic (escape hatch)
    std::atomic_bool resync_to_head{false};     // the next camera takeover returns from one
    Cinematic::Fader cinematic_fader{};         // presenter frame thread (CinematicBrightness)
    // When the presenter last brought first-person VR (the projection) up, -1 while the virtual
    // screen is shown (NoteCinematicLayer): the way back ends once VR has faded in.
    std::atomic<s64> cinematic_projection_ns{-1};
    // After a load: until when first-person VR waits for the arrival animation
    // (Cinematic::Machine::ArrivalHoldUntil, 0 = no wait), and the camera tick that first found
    // the main player's updates stopped (the wait before the first update after the load).
    std::atomic<s64> arrival_hold_until{0};
    s64 arrival_wait_since{0}; // camera tick thread
    s64 arrival_seen_until{0}; // camera tick thread: the last wait's end
    // The loading page's end: the camera's first tick after a gap in which a new main player
    // arrived (camera tick thread), counted for the machine (Signals::load_end, taken by the
    // main player's update).
    s64 load_end_ns{0};
    std::atomic<u64> load_end_serial{0};
    u64 load_end_taken{0};
    bool arrival_holding{false}; // camera tick thread: ArrivalHold held the camera last tick
};

// FAST_CPU_LEAN_SCOPES: the state's address once it is constructed, a plain load per S() (both
// stages call it several times per draw); the function-local static's guard reads thread-local
// storage on every call. '0': it is never published and every call takes the guard, as before.
std::atomic<State*> g_state{};
SHAD_NO_INLINE State& FirstS() {
    static State state;
    if (FastRender::g_lean_scopes) {
        g_state.store(&state, std::memory_order_release);
    }
    return state;
}
State& S() {
    if (State* const state = g_state.load(std::memory_order_acquire)) [[likely]] {
        return *state;
    }
    return FirstS();
}

// The camera record of the frame the GPU thread is drawing (record_mutex held): the oldest flip
// it has not reached yet; with none queued the frame's flip is not submitted yet and it is the
// newest camera update. The frame is tagged with the same record (pose_lag_frames included), so
// the HUD depth and the DIBR capture always agree with the tag.
thread_local const CameraRecord* draw_camera_override{};
// Owned by the command decoder. Worker draws inherit the value in their camera
// packet, even when that worker hasn't reached the preceding flip yet.
thread_local u8 producer_resolution_drop{};
thread_local bool producer_native_resolution{};
// The step the last flip's draw records were widened with (CameraRecord::s1_previous_drop: the
// game's histories were drawn with it), and the largest one this flip's records have had so far
// (-1: none yet; a flip without a draw record keeps the last one's). Latched with the step, once a
// flip, so every pass of a flip and every thread reading its records agree (2026-11-24 review: a
// per-thread guess from record ids missed records that change within a flip and threads that see
// only some of the buffers).
thread_local u8 producer_previous_drop{};
thread_local int producer_flip_drop = -1;
// The thread that ends the frames (OnGpuFrameBoundary: the GPU thread) is the one that draws them;
// only its DrawFrameRecord takes a frame's Monocular window.
thread_local bool frame_boundary_thread{};
const CameraRecord& FrameRecordForDrawsLocked(const State& st) {
    if (draw_camera_override)
        return *draw_camera_override;
    const u64 latest = st.next_record_id - 1;
    const u64 id = st.flip_count != 0 ? st.flip_queue[st.flip_head].record : latest;
    return LaggedCameraRecord(st.records, id, latest, st.settings.pose_lag_frames);
}

// DrawFrameRecord (record_mutex held): FrameRecordForDrawsLocked, or, while the render-camera hook
// has not reported its projection yet (the game thread already placed the camera for its next
// frame), the newest update that has one. The presenter checks that its projection is the one of
// the frame's own update.
const CameraRecord& DrawFrameRecordLocked(const State& st) {
    if (draw_camera_override)
        return *draw_camera_override;
    const CameraRecord& record = FrameRecordForDrawsLocked(st);
    return DrawProjectionRecord(st.records, record, st.next_record_id - 1);
}

constexpr u64 InjectIdle = 0;
constexpr u64 InjectPending = 1;
constexpr u64 InjectTaken = 2;
constexpr u64 InjectPreparing = 3;
constexpr u64 InjectPhaseMask = 3;
constexpr u64 InjectTimeMask = (u64{1} << 46) - 1;
constexpr u64 InjectTimeoutMs = 300;
// Requests expired while the hook saw no player update for this long count as "hook dead".
constexpr s64 InjectHookDeadNs = 1'000'000'000;

u64 InjectNowMs() {
    return static_cast<u64>(NowNs() / 1'000'000) & InjectTimeMask;
}

u64 InjectAgeMs(u64 word) {
    return (InjectNowMs() - ((word >> 2) & InjectTimeMask)) & InjectTimeMask;
}

HeadState SimulatedHead() {
    if (FlatFirstPerson()) {
        // A head that never moves but nods with the right stick (FlatLook), and a 16:9 screen's
        // view for both "eyes".
        HeadState head{};
        head.valid = true;
        head.head.orientation =
            QuatFromYawPitch(0.0f, S().flat_look_pitch.load(std::memory_order_relaxed));
        const float h = 0.5f * S().settings.flat_fp_fov * DegToRad;
        const float v = std::atan(std::tan(h) * 9.0f / 16.0f);
        head.eye_fov[0] = head.eye_fov[1] = {-h, h, v, -v};
        return head;
    }
    const double t = S().settings.sim_motion ? static_cast<double>(NowNs()) * 1e-9 : 0.0;
    const float yaw = 0.6f * static_cast<float>(std::sin(t * 0.7));
    const float pitch = 0.25f * static_cast<float>(std::sin(t * 0.45));
    HeadState head{};
    head.valid = true;
    head.head.orientation = QuatFromYawPitch(yaw, pitch);
    head.head.position = {0.0f, 0.0f, 0.0f};
    const float h = 50.0f * DegToRad;
    const float v = 48.0f * DegToRad;
    head.eye_fov[0] = {-h, 0.8f * h, v, -v};
    head.eye_fov[1] = {-0.8f * h, h, v, -v};
    head.ipd = 0.064f;
    head.eye_pose[0].position = {-0.032f, 0.0f, 0.0f};
    head.eye_pose[1].position = {0.032f, 0.0f, 0.0f};
    return head;
}

// The vertical game FOV for the head's eye FOVs and the render aspect: both eyes plus the margin
// (each eye is cropped out of it). A fixed vfov_deg is used as given, except where the runtime
// always shows its own FOV (fovMutable false, Meta Link): a render narrower than the headset
// would be stretched over the eye there, so it is never narrower than the headset.
// `bias` (radians, + = the render camera looks lower than the head; render_pitch_bias_deg): the
// eyes as the pitched render sees them (core/vr/render_tilt.h CoverHalfVfov; 0 = as before).
// Each eye's view seen from the head: its located FOV, or with a canted display the cover of its
// turned view (core/vr/eye_cant.h).
std::array<Fov, 2> CoverFovs(const std::array<Fov, 2>& located, const std::array<Quat, 2>& cant) {
    return {Cant::Cover(located[0], cant[0]), Cant::Cover(located[1], cant[1])};
}

// The record's eyes: the located FOVs and turns, and the views the eye images are rendered with.
void SetRecordEyes(CameraRecord& record, const std::array<Fov, 2>& located,
                   const std::array<Quat, 2>& cant) {
    record.eye_located_fov = located;
    record.eye_cant = cant;
    record.eye_fov = CoverFovs(located, cant);
}

float ComputeVfov(const HeadState& head, float aspect, float bias = 0.0f) {
    const auto& s = S().settings;
    float half_v = 0.0f;
    float half_h = 0.0f;
    const std::array<Fov, 2> eyes =
        CoverFovs(head.eye_fov, {head.eye_pose[0].orientation, head.eye_pose[1].orientation});
    for (const auto& fov : eyes) {
        half_v = std::max({half_v, fov.angle_up, -fov.angle_down});
        half_h = std::max({half_h, fov.angle_right, -fov.angle_left});
    }
    const bool located = half_v > 0.0f && half_h > 0.0f;
    // Vertical half-angle that covers both eyes widened by `extra`.
    const auto cover = [&](float extra) {
        return Tilt::CoverHalfVfov(eyes, aspect, bias, extra);
    };
    // A5: the culling frustum from the eye union with one degree per edge (for near objects at
    // the offset eye origins), the headset's own FOVs whatever they are. Both modes keep the
    // asymmetric projection; this changes only the game camera. On by default since 2026-10-15
    // (the sewers: 16% fewer draws, +7 fps average, no popping in the headset);
    // VR_NATIVE_TIGHT_FRUSTUM=0 turns it off.
    static const bool tight_env = [] {
        const char* value = std::getenv("VR_NATIVE_TIGHT_FRUSTUM");
        return !(value && value[0] == '0');
    }();
    static const bool native_asymmetric = std::getenv("VR_NATIVE_STEREO") != nullptr &&
                                          std::getenv("VR_NATIVE_ASYMMETRIC") != nullptr;
    if (located && native_asymmetric && s.late_warp == 0 &&
        (tight_env || FastRender::On(FastRender::TightNativeFrustum))) {
        return 2.0f * cover(1.0f * DegToRad);
    }
    if (s.vfov_deg > 0.0f) {
        const float fixed = s.vfov_deg * DegToRad;
        return located && !head.fov_mutable ? std::max(fixed, 2.0f * cover(0.0f)) : fixed;
    }
    if (!located) {
        return 100.0f * DegToRad;
    }
    // While the bias applies the margin is at least render_pitch_min_margin_deg (Tilt::MarginDeg).
    return 2.0f *
           cover(Tilt::MarginDeg(s.fov_margin_deg, s.render_pitch_min_margin_deg, bias) * DegToRad);
}

// Clip-space x shift of `eye` (stereo_mode 0, HUD disparity): half the eye distance through the
// game's projection. Its horizontal scale comes from the render camera's aspect (`aspect`, else
// the last one the camera hook read, else the frame's W/H), as in the game's own projection.
float ComputeShift(s32 eye, float vfov, float aspect = 0.0f) {
    auto& st = S();
    const auto& s = st.settings;
    const HeadState head = GetHead();
    if (!(aspect > 0.0f)) {
        aspect = st.camera_aspect.load(std::memory_order_relaxed);
    }
    if (!(aspect > 0.0f)) {
        aspect = st.main_aspect.load(std::memory_order_relaxed);
    }
    const float p00 = 1.0f / (aspect * std::tan(vfov * 0.5f));
    const float half_ipd = 0.5f * EffectiveIpd(head) * s.world_scale;
    // Left eye = camera moved left = geometry moves right in clip space.
    const float sign = eye == 0 ? 1.0f : -1.0f;
    return sign * p00 * half_ipd;
}

// HUD panel parameter for the vertex shader: round(v) = scale * 16, fraction = the NDC
// disparity of a point at hud_depth_m for `eye` (-1 = mono). `aspect`: the frame's render camera
// aspect (0 = unknown).
float HudValue(s32 eye, float vfov, float aspect = 0.0f) {
    const auto& s = S().settings;
    const float scale = IsGameMenuOpen() ? s.menu_hud_scale : s.hud_scale;
    const float steps = std::clamp(std::round(scale * 16.0f), 1.0f, 16.0f);
    const float offset = (eye >= 0 && vfov > 0.0f)
                             ? ComputeShift(eye, vfov, aspect) / std::max(s.hud_depth_m, 0.25f)
                             : 0.0f;
    return steps + std::clamp(offset, -0.45f, 0.45f);
}

float ParseFinite(const std::string& value) {
    const float v = std::stof(value);
    if (!std::isfinite(v)) {
        throw std::invalid_argument{"a finite number expected"};
    }
    return v;
}

int ParseVialRefillCount(const std::string& value) {
    // Clamp before rounding so very large finite values cannot overflow.
    const float clamped = std::clamp(ParseFinite(value), static_cast<float>(Lamps::MinVialsWhenOut),
                                     static_cast<float>(Lamps::MaxVialsWhenOut));
    return static_cast<int>(std::lround(clamped));
}

int ParseBulletRefillCount(const std::string& value) {
    const float clamped =
        std::clamp(ParseFinite(value), static_cast<float>(Lamps::MinBulletsWhenLow),
                   static_cast<float>(Lamps::MaxBulletsWhenLow));
    return static_cast<int>(std::lround(clamped));
}

std::optional<u8> ParseLampShadowTier(std::string_view value) {
    if (value == "lite") return 0;
    if (value == "medium" || value == "0") return 1;
    if (value == "high" || value == "1") return 2;
    // Older files wrote "low". Keep the card's tier unless the file sets a known value.
    return std::nullopt;
}

constexpr u8 PackLampShadowRequest(LampShadowRequest request) {
    return static_cast<u8>((request.tier << 1) | request.enabled);
}

constexpr LampShadowRequest UnpackLampShadowRequest(u8 word) {
    return {(word & 1) != 0, static_cast<u8>(word >> 1)};
}

void PublishLampShadowRequest(std::optional<bool> enabled, std::optional<u8> tier) {
    // (The flat screen: flat_light_shadows decides, not the headset's light_shadows. Only when the
    // setting is published, never a frame.)
    if (enabled && *enabled && FlatScreen() && !S().settings.flat_light_shadows) {
        enabled = false;
    }
    auto& request = S().lamp_shadow_request;
    if (enabled && tier) {
        request.store(PackLampShadowRequest({*enabled, *tier}), std::memory_order_relaxed);
        return;
    }
    u8 old = request.load(std::memory_order_relaxed);
    u8 next;
    do {
        const auto current = UnpackLampShadowRequest(old);
        next = PackLampShadowRequest({enabled.value_or(current.enabled), tier.value_or(current.tier)});
    } while (!request.compare_exchange_weak(old, next, std::memory_order_relaxed));
}

void ParseSettingsLine(Settings& s, const std::string& key, const std::string& value) {
    const auto f = [&] { return std::stof(value); };
    const auto finite = [&] { return ParseFinite(value); };
    if (key == "graphics_config") {
        if (!Graphics::Publish(value))
            throw std::invalid_argument("Invalid graphics profile");
    } else if (key == "dlss_model") {
        // core/vr/dlss_model.h. vr.ini is read at start; ApplySetting (a VR page) is live: the
        // renderer recreates both DLSS eyes at the next frame.
        const auto model = Graphics::ParseDlssModel(value);
        if (!model)
            throw std::invalid_argument("dlss_model: builtin, auto, E, F, J, K, L or M");
        Graphics::dlss_model.store(*model, std::memory_order_relaxed);
    } else if (key == "foveation") {
        // vr_foveation.h: auto (-1), off/0, on/1, performance/2, light/3; live (the next
        // eye-sized pass, vk_scheduler.cpp FoveationNow).
        const int mode = value == "auto"          ? -1
                         : value == "off"         ? 0
                         : value == "on"          ? 1
                         : value == "performance" ? 2
                         : value == "light"       ? 3
                                                  : std::stoi(value);
        if (mode < -1 || mode > 3)
            throw std::invalid_argument("foveation: auto, off, on, performance, light or -1..3");
        Graphics::foveation.store(mode, std::memory_order_relaxed);
    } else if (key == "upscale_whole_frame") {
        // S1 (FAST bit 51, graphics_settings.h): read once, when the game's patch is applied.
        Graphics::whole_frame_requested.store(value == "1" || value == "true",
                                              std::memory_order_relaxed);
    } else if (key == "stereo") {
        s.stereo = value == "1" || value == "true";
    } else if (key == "world_scale") {
        s.world_scale = f();
    } else if (key == "ipd_scale") {
        s.ipd_scale = f();
    } else if (key == "ipd_mm") {
        s.ipd_mm = std::clamp(f(), 0.0f, 120.0f);
    } else if (key == "vfov_deg") {
        s.vfov_deg = f();
    } else if (key == "fov_margin_deg") {
        s.fov_margin_deg = f();
    } else if (key == "render_pitch_bias_deg") {
        s.render_pitch_bias_deg = std::clamp(f(), -Tilt::MaxBiasDeg, Tilt::MaxBiasDeg);
    } else if (key == "render_pitch_min_margin_deg") {
        s.render_pitch_min_margin_deg = std::clamp(f(), 0.0f, 20.0f);
    } else if (key == "pitch_limit_up_deg") {
        s.pitch_limit_up_deg = f();
    } else if (key == "pitch_limit_down_deg") {
        s.pitch_limit_down_deg = f();
    } else if (key == "snap_turn_deg") {
        s.snap_turn_deg.Store(f());
    } else if (key == "smooth_turn_deg_per_s") {
        s.smooth_turn_deg_per_s.Store(f());
    } else if (key == "pose_lag_frames") {
        s.pose_lag_frames = static_cast<s32>(f());
    } else if (key == "camera_stale_ms") {
        s.camera_stale_ms = f();
    } else if (key == "camera_gap_resume") {
        s.camera_gap_resume = f() != 0.0f;
    } else if (key == "pair_max_age_ms") {
        s.pair_max_age_ms = std::clamp(f(), 20.0f, 200.0f);
    } else if (key == "screen_distance_m") {
        s.screen_distance_m = f();
    } else if (key == "screen_width_m") {
        s.screen_width_m = f();
    } else if (key == "pose_prediction_ms") {
        s.pose_prediction_ms = f();
    } else if (key == "refresh_hz") {
        s.refresh_hz = std::max(f(), 0.0f);
    } else if (key == "xr_exit_on_stop_s") {
        // Retired 2026-10-09 (core/vr/session_exit.h): a session stop never closes the emulator
        // (the headset taken off while holding the controllers closed the game), only the
        // runtime's EXITING or the window's close. An old vr.ini line is accepted and ignored.
        LOG_INFO(Core, "VR: xr_exit_on_stop_s={} ignored (retired: taking the headset off never "
                 "closes the game; Quit in Meta Link or closing the window does)",
                 value);
    } else if (key == "xr_exit_teardown_ms") {
        s.xr_exit_teardown_ms = std::clamp(f(), 0.0f, 10000.0f);
    } else if (key == "xr_exit_terminate") {
        s.xr_exit_terminate = value == "1" || value == "true";
    } else if (key == "frame_cap") {
        s.frame_cap = value == "auto" ? -1
                      : value == "off" ? 0
                                       : std::clamp(static_cast<s32>(std::lround(f())), 0, 120);
        if (s.frame_cap > 0 && s.frame_cap < 20) {
            s.frame_cap = 20;
        }
    } else if (key == "frame_hooks") {
        s.frame_hooks = value == "1" || value == "true";
    } else if (key == "frame_hooks_seen") {
        s.frame_hooks_seen = value == "1" || value == "true";
    } else if (key == "nvidia_max_power") {
        s.nvidia_max_power = value == "1" || value == "true";
    } else if (key == "respawn_wait_s") {
        if (const float v = f(); std::isfinite(v))
            s.respawn_wait_s = std::clamp(v, 0.0f, 12.0f);
    } else if (key == "game_fps") {
        s.game_fps = value == "headset" ? 0 : std::clamp(static_cast<s32>(std::lround(f())), 0, 480);
        if (s.game_fps > 0 && s.game_fps < 20) {
            s.game_fps = 20;
        }
    } else if (key == "late_warp") {
        s.late_warp = std::clamp(static_cast<s32>(f()), 0, 1);
    } else if (key == "late_warp_motion") {
        s.late_warp_motion.Store(value == "1" || value == "true");
    } else if (key == "native_turn_warp") {
        s.native_turn_warp.Store(value == "1" || value == "true");
    } else if (key == "late_warp_fetch_once") {
        s.late_warp_fetch_once = value == "1" || value == "true";
    } else if (key == "late_warp_edge_blend") {
        s.late_warp_edge_blend = std::clamp(f(), 0.0f, 4.0f);
    } else if (key == "stereo_adopt_finished") {
        s.stereo_adopt_finished = std::clamp(static_cast<s32>(f()), 0, 2);
    } else if (key == "texture_aniso") {
        const s32 v = std::clamp(static_cast<s32>(std::lround(f())), 0, 16);
        s.texture_aniso = v <= 1 ? 0 : v <= 2 ? 2 : v <= 4 ? 4 : v <= 8 ? 8 : 16;
    } else if (key == "texture_lod_bias") {
        s.texture_lod_bias = std::clamp(f(), -2.0f, 1.0f);
    } else if (key == "sky_detail") {
        s.sky_detail = std::clamp(static_cast<s32>(f()), 0, 1); // the old 2 (8192 filter) = 1
    } else if (key == "aa_mode") {
        if (const auto mode = Aa::ParseMode(value)) {
            s.aa_mode = *mode;
        }
    } else if (key == "lod_bias") {
        s.lod_bias = std::clamp(std::stoi(value), -2, 0);
    } else if (key == "aa_fxaa_fs") {
        s.aa_fxaa_fs = std::stoull(value, nullptr, 0);
    } else if (key == "taa_jitter") {
        s.taa_jitter = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "taa_phases") {
        s.taa_phases = f() >= 12.0f ? 16 : 8;
    } else if (key == "taa_alpha_min") {
        s.taa_alpha_min = std::clamp(f(), 1.0f / 32.0f, 0.5f);
    } else if (key == "taa_clip_gamma") {
        s.taa_clip_gamma = std::clamp(f(), 0.5f, 2.0f);
    } else if (key == "taa_depth_reject") {
        s.taa_depth_reject = std::clamp(f(), 0.001f, 0.2f);
    } else if (key == "taa_stable_depth") {
        s.taa_stable_depth = value == "1" || value == "true";
    } else if (key == "taa_sharpen") {
        s.taa_sharpen = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "taa_filter_px") {
        s.taa_filter_px = std::clamp(f(), 0.2f, 0.55f);
    } else if (key == "taa_near_m") {
        s.taa_near_m = std::clamp(f(), 0.0f, 12.0f);
    } else if (key == "taa_near_alpha") {
        s.taa_near_alpha = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "taa_eye_taa") {
        const float v = f();
        s.taa_eye_taa = v < 0.0f ? -1.0f : v <= 0.0f ? 0.0f : std::clamp(v, 0.3f, 0.9f);
    } else if (key == "taa_luma_weight") {
        s.taa_luma_weight = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "taa_occluder") {
        s.taa_occluder = value == "1" || value == "true";
    } else if (key == "taa_edge_blend") {
        const float v = f();
        s.taa_edge_blend = v < 0.0f ? -1.0f : std::min(v, 4.0f);
    } else if (key == "taa_sharpen_lift") {
        s.taa_sharpen_lift = std::clamp(f(), 0.0f, 0.5f);
    } else if (key == "dibr_upscale_sharpen") {
        const float v = f();
        s.dibr_upscale_sharpen = v < 0.0f ? -1.0f : std::min(v, 1.0f);
    } else if (key == "taa_eye_sharpen") {
        const float v = f();
        s.taa_eye_sharpen = v < 0.0f ? -1.0f : std::min(v, 1.0f);
    } else if (key == "taa_debug") {
        s.taa_debug = std::clamp(static_cast<s32>(f()), 0, 3);
    } else if (key == "eye_size" || key == "eye_upscale") {
        // auto | panel | a factor (1 = off, 1.1 .. 2); 0 or less = auto (eye_upscale's old 0).
        std::string word{value};
        std::ranges::transform(word, word.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (word == "auto") {
            s.eye_size = EyeSize::Auto;
        } else if (word == "panel" || word == "native") {
            s.eye_size = EyeSize::Panel;
        } else if (const float v = f(); v <= 0.0f) {
            s.eye_size = EyeSize::Auto;
        } else {
            s.eye_size = EyeSize::Factor;
            s.eye_upscale = std::clamp(v, 1.0f, 2.0f);
        }
    } else if (key == "color_contrast") {
        Color::Set(Color::Control::Contrast, value);
    } else if (key == "color_saturation") {
        Color::Set(Color::Control::Saturation, value);
    } else if (key == "color_gamma") {
        Color::Set(Color::Control::Gamma, value);
    } else if (key == "eye_sharpen") {
        s.eye_sharpen = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "eye_size_min_factor") {
        s.eye_size_min_factor = std::clamp(f(), 1.0f, 2.0f);
    } else if (key == "dibr_eye_taa") {
        s.dibr_eye_taa = VR::EyeHistory::Override(f());
    } else if (key == "eye_taa") {
        const float v = f();
        s.eye_taa = v <= 0.0f ? 0.0f : std::clamp(v, 0.3f, 0.9f);
    } else if (key == "gpu_submit_ms") {
        const float v = f();
        s.gpu_submit_ms = v <= 0.0f ? 0.0f : std::clamp(v, 0.5f, 16.0f);
    } else if (key == "gpu_batching") {
        s.gpu_batching = value == "1" || value == "true" || value == "on";
    } else if (key == "perf_spec_memo") {
        s.perf_spec_memo = value == "1" || value == "true";
    } else if (key == "perf_rt_memo") {
        s.perf_rt_memo = value == "1" || value == "true";
    } else if (key == "perf_bind_memo") {
        s.perf_bind_memo = value == "1" || value == "true";
    } else if (key == "perf_copy_memo") {
        s.perf_copy_memo = value == "1" || value == "true";
    } else if (key == "perf_resync_memo") {
        s.perf_resync_memo = value == "1" || value == "true";
    } else if (key == "perf_depth_one_layout") {
        s.perf_depth_one_layout = value == "1" || value == "true";
    } else if (key == "desktop_mirror") {
        s.desktop_mirror = std::clamp(static_cast<s32>(std::lround(f())), 0, 60);
    } else if (key == "desktop_mirror_view") {
        s.desktop_mirror_view = static_cast<u8>(DesktopMirror::ParseView(value));
    } else if (key == "desktop_mirror_join_m") {
        s.desktop_mirror_join_m = std::clamp(f(), 0.0f, 1000.0f);
    } else if (key == "eye_taa_follow") {
        s.eye_taa_follow = value == "1" || value == "true";
    } else if (key == "eye_taa_gate_px") {
        s.eye_taa_gate_px = std::clamp(f(), 0.01f, 1.0f);
    } else if (key == "eye_taa_edge_cap") {
        s.eye_taa_edge_cap = std::clamp(f(), 0.1f, 1.0f);
    } else if (key == "eye_taa_jitter") {
        s.eye_taa_jitter = value == "true" ? 1.0f : std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "native_render_steady") {
        s.native_render_steady = value == "1" || value == "true";
    } else if (key == "native_render_steady_deg") {
        s.native_render_steady_deg = std::clamp(f(), 0.0f, 0.5f);
    } else if (key == "render_steady") {
        s.render_steady = value == "1" || value == "true";
    } else if (key == "render_steady_deg") {
        s.render_steady_deg = std::clamp(f(), 0.0f, 3.0f);
    } else if (key == "render_steady_mm") {
        s.render_steady_mm = std::clamp(f(), 0.0f, 20.0f);
    } else if (key == "render_steady_follow_deg_s") {
        s.render_steady_follow_deg_s = std::clamp(f(), 1.0f, 60.0f);
    } else if (key == "render_steady_follow_mm_s") {
        s.render_steady_follow_mm_s = std::clamp(f(), 5.0f, 500.0f);
    } else if (key == "late_warp_steady") {
        s.late_warp_steady = value == "1" || value == "true";
    } else if (key == "late_warp_steady_deg") {
        s.late_warp_steady_deg = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "late_warp_steady_mm") {
        s.late_warp_steady_mm = std::clamp(f(), 0.0f, 10.0f);
    } else if (key == "xr_depth") {
        s.xr_depth = value == "1" || value == "true";
    } else if (key == "xr_depth_debug_m") {
        s.xr_depth_debug_m = std::clamp(f(), 0.0f, 100.0f);
    } else if (key == "hud_scale") {
        s.hud_scale = f();
    } else if (key == "menu_mode") {
        s.menu_mode = value == "1" || value == "true";
    } else if (key == "menu_hud_scale") {
        s.menu_hud_scale = std::clamp(f(), 0.0625f, 1.0f);
    } else if (key == "menu_panel") {
        s.menu_panel = value == "1" || value == "true";
    } else if (key == "menu_present") {
        s.menu_present = value == "frozen" ? static_cast<s32>(MenuPresent::Frozen)
                         : value == "hud"  ? static_cast<s32>(MenuPresent::Hud)
                                           : static_cast<s32>(MenuPresent::Layer);
        s.menu_present_set = true;
    } else if (key == "ui_compose") {
        if (value == "eyes" || value == "layers") s.ui_compose_eyes = value == "eyes";
    } else if (key == "overlay_compose") {
        if (value == "eyes" || value == "layer") s.overlay_compose_eyes = value == "eyes";
    } else if (key == "ui_layer") {
        s.ui_layer = std::clamp(static_cast<s32>(f()), 0, 2);
    } else if (key == "ui_menu_distance_m") {
        s.ui_menu_distance_m = std::clamp(f(), 0.5f, 10.0f);
    } else if (key == "ui_menu_width_deg") {
        s.ui_menu_width_deg = std::clamp(f(), 30.0f, 150.0f);
    } else if (key == "ui_dialog_em_deg") {
        s.ui_dialog_em_deg = std::clamp(f(), 0.5f, 3.0f);
    } else if (key == "ui_dialog_max_deg") {
        // 0 = no cap of its own (the text size and the corners decide)
        s.ui_dialog_max_deg = f() <= 0.0f ? 0.0f : std::clamp(f(), 15.0f, 80.0f);
    } else if (key == "ui_menu_fit") {
        s.ui_menu_fit = value == "1" || value == "true";
    } else if (key == "ui_menu_max_width_deg") {
        // 0 = no cap of its own (the corners decide)
        s.ui_menu_max_width_deg = f() <= 0.0f ? 0.0f : std::clamp(f(), 30.0f, 150.0f);
    } else if (key == "ui_menu_max_height_deg") {
        s.ui_menu_max_height_deg = f() <= 0.0f ? 0.0f : std::clamp(f(), 20.0f, 90.0f);
    } else if (key == "ui_menu_fit_screen_wide") {
        s.ui_menu_fit_screen_wide = value == "1" || value == "true";
    } else if (key == "ui_menu_page") {
        s.ui_menu_page = value == "1" || value == "true";
    } else if (key == "ui_menu_snap") {
        s.ui_menu_snap = value == "1" || value == "true";
    } else if (key == "ui_travel_pitch_deg") {
        s.ui_travel_pitch_deg = std::clamp(f(), -30.0f, 30.0f);
    } else if (key == "ui_menu_corner_yaw_deg") {
        s.ui_menu_corner_yaw_deg = std::clamp(f(), 10.0f, 75.0f);
    } else if (key == "ui_menu_corner_pitch_deg") {
        s.ui_menu_corner_pitch_deg = std::clamp(f(), 10.0f, 75.0f);
    } else if (key == "ui_curved") {
        s.ui_curved = value == "1" || value == "true";
    } else if (key == "ui_hud_layout") {
        s.ui_hud_layout = value == "game" ? 1 : 0;
    } else if (key == "ui_hud_anchor") {
        s.ui_hud_anchor = value == "band" ? 1 : 0;
    } else if (key == "ui_hud_corner_yaw_deg") {
        s.ui_hud_corner_yaw_deg = std::clamp(f(), 5.0f, 60.0f);
    } else if (key == "ui_hud_corner_pitch_deg") {
        s.ui_hud_corner_pitch_deg = std::clamp(f(), -45.0f, 45.0f);
    } else if (key == "ui_hud_distance_m") {
        s.ui_hud_distance_m = std::clamp(f(), 0.5f, 10.0f);
    } else if (key == "ui_lower_push_m") {
        s.ui_lower_push_m = std::clamp(f(), 0.0f, 3.0f);
    } else if (key == "ui_hud_scale_deg") {
        s.ui_hud_scale_deg = std::clamp(f(), 0.01f, 0.1f);
    } else if (key == "ui_hud_pitch_deg") {
        s.ui_hud_pitch_deg = std::clamp(f(), -30.0f, 30.0f);
    } else if (key == "ui_hud_follow_deg") {
        s.ui_hud_follow_deg = std::clamp(f(), 0.0f, 90.0f);
    } else if (key == "ui_hud_follow_pitch_deg") {
        s.ui_hud_follow_pitch_deg = std::clamp(f(), 0.0f, 90.0f);
    } else if (key == "ui_hud_follow_pitch_down_deg") {
        s.ui_hud_follow_pitch_down_deg = std::clamp(f(), 0.0f, 90.0f);
    } else if (key == "ui_hud_follow_ms") {
        s.ui_hud_follow_ms = std::clamp(f(), 0.0f, 5000.0f);
    } else if (key == "ui_hand_fade") {
        s.ui_hand_fade = value == "1" || value == "true";
    } else if (key == "ui_hud_blade_alpha") {
        s.ui_hud_blade_alpha = std::clamp(f(), 0.05f, 1.0f);
    } else if (key == "ui_hud_lower_alpha") {
        s.ui_hud_lower_alpha = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "ui_look_down_hud") {
        s.ui_look_down_hud = value == "1" || value == "true";
    } else if (key == "ui_counters") {
        if (value == "look_down" || value == "0") {
            s.ui_counters = 0;
        } else if (value == "always" || value == "1") {
            s.ui_counters = 1;
        } else if (value == "hidden" || value == "2") {
            s.ui_counters = 2;
        } else {
            throw std::invalid_argument{"look_down, always or hidden expected"};
        }
    } else if (key == "ui_counters_pitch_deg") {
        s.ui_counters_pitch_deg = std::clamp(f(), 5.0f, 80.0f);
    } else if (key == "ui_counters_raise_deg") {
        s.ui_counters_raise_deg = std::clamp(f(), 0.0f, 30.0f);
    } else if (key == "ui_counters_pos") {
        if (value == "lower_middle" || value == "tray" || value == "0") {
            s.ui_counters_pos = 0;
        } else if (value == "corner" || value == "1") {
            s.ui_counters_pos = 1;
        } else if (value == "raised" || value == "2") {
            s.ui_counters_pos = 2;
        } else if (value == "under_status" || value == "3") {
            s.ui_counters_pos = 3;
        } else {
            throw std::invalid_argument{"lower_middle, corner, raised or under_status expected"};
        }
    } else if (key == "ui_counters_under_scale") {
        s.ui_counters_under_scale = std::clamp(finite(), 0.25f, 2.5f);
    } else if (key == "ui_counters_under_gap_deg") {
        s.ui_counters_under_gap_deg = std::clamp(finite(), 0.0f, 10.0f);
    } else if (key == "ui_counters_under_align") {
        s.ui_counters_under_centre = !(value == "left" || value == "0");
    } else if (key == "ui_counters_under_x_deg") {
        s.ui_counters_under_x_deg = std::clamp(finite(), -20.0f, 20.0f);
    } else if (key == "ui_counters_tray_top_deg") {
        s.ui_counters_tray_top_deg = std::clamp(f(), -40.0f, 10.0f);
    } else if (key == "ui_counters_tray_stack") {
        s.ui_counters_tray_stack = value == "1" || value == "true";
    } else if (key == "ui_counters_scale") {
        s.ui_counters_scale = std::clamp(f(), 0.5f, 2.5f);
    } else if (key == "ui_counters_gap_deg") {
        s.ui_counters_gap_deg = std::clamp(f(), 0.0f, 20.0f);
    } else if (key == "ui_status_left") {
        if (value == "auto" || value == "-1") {
            s.ui_status_left = -1;
        } else if (value == "look_down" || value == "0") {
            s.ui_status_left = 0;
        } else if (value == "always" || value == "1") {
            s.ui_status_left = 1;
        } else if (value == "hidden" || value == "2") {
            s.ui_status_left = 2;
        } else {
            throw std::invalid_argument{"auto, look_down, always or hidden expected"};
        }
    } else if (key == "shoulder_switch") {
        s.shoulder_switch = value == "1" || value == "true";
    } else if (key == "health_color") {
        s.health_color = value == "1" || value == "true";
    } else if (key == "stamina_color") {
        s.stamina_color = value == "1" || value == "true";
    } else if (key == "riposte_style") {
        s.riposte_style = value == "1" || value == "true";
    } else if (key == "call_beyond_fade_s") {
        s.call_beyond_fade_s = std::clamp(f(), 0.0f, 5.0f);
    } else if (key == "call_beyond_bright") {
        s.call_beyond_bright = std::clamp(f(), 0.0f, 2.0f);
    } else if (key == "call_beyond_flash") {
        s.call_beyond_flash = std::clamp(f(), 0.0f, 8.0f);
    } else if (key == "blacksky_aim_down_deg") {
        s.blacksky_aim_down_deg = std::clamp(f(), -10.0f, 10.0f);
    } else if (key == "health_color_strength") {
        s.health_color_strength = std::clamp(f(), 0.f, 1.f);
    } else if (key == "stamina_color_strength") {
        s.stamina_color_strength = std::clamp(f(), 0.f, 1.f);
    } else if (key == "hud_vitals") {
        if (value == "classic" || value == "0") {
            s.hud_vitals = 0;
        } else if (value == "wrist" || value == "1") {
            s.hud_vitals = 1;
        } else {
            throw std::invalid_argument{"classic or wrist expected"};
        }
    } else if (key == "vitals_gauge_scale") {
        s.vitals_gauge_scale = std::clamp(f(), 0.5f, 2.0f);
    } else if (key == "vitals_gauge_from_wrist_m") {
        s.vitals_gauge_from_wrist_m = std::clamp(f(), 0.0f, 0.15f);
    } else if (key == "vitals_gauge_standoff_m") {
        s.vitals_gauge_standoff_m = std::clamp(f(), 0.0f, 0.03f);
    } else if (key == "vitals_gauge_pull_m") {
        s.vitals_gauge_pull_m = std::clamp(f(), 0.0f, 0.15f);
    } else if (key == "vitals_heartbeat") {
        s.vitals_heartbeat = value == "1" || value == "true";
    } else if (key == "vitals_low_hp") {
        s.vitals_low_hp = std::clamp(f(), 0.05f, 0.6f);
    } else if (key == "vitals_heartbeat_mute_s") {
        s.vitals_heartbeat_mute_s = std::clamp(f(), 0.0f, 600.0f);
    } else if (key == "vitals_heartbeat_gain") {
        s.vitals_heartbeat_gain = std::clamp(f(), 0.0f, 2.0f);
    } else if (key == "vitals_edge") {
        s.vitals_edge = value == "1" || value == "true";
    } else if (key == "vitals_edge_strength") {
        s.vitals_edge_strength = std::clamp(f(), 0.0f, 2.0f);
    } else if (key == "ui_menu_hud") {
        s.ui_menu_hud = value == "1" || value == "true";
    } else if (key == "ui_menu_hud_off_canvas") {
        s.ui_menu_hud_off_canvas = value == "1" || value == "true";
    } else if (key == "ui_hud_slots") {
        s.ui_hud_slots = value == "1" || value == "true";
    } else if (key == "ui_rest_scale") {
        s.ui_rest_scale = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "ui_rest_depth_m") {
        s.ui_rest_depth_m = std::clamp(f(), 0.0f, 20.0f);
    } else if (key == "ui_rest_curved") {
        s.ui_rest_curved = value == "1" || value == "true";
    } else if (key == "ui_lock_marker_scale") {
        s.ui_lock_marker_scale = std::clamp(f(), 0.25f, 2.0f);
    } else if (key == "ui_lock_marker_alpha") {
        s.ui_lock_marker_alpha = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "ui_enemy_hp_bars") {
        s.ui_enemy_hp_bars = value == "1" || value == "true";
    } else if (key == "ui_boss_bar") {
        s.ui_boss_hp_bar = value == "1" || value == "true";
    } else if (key == "ui_partner_tags") {
        s.ui_partner_tags = Ini::PartnerTagsShown(value);
    } else if (key == "shadows_far") {
        s.shadows_far_reduced = value != "full" && value != "0";
    } else if (key == "water_reflections") {
        s.water_reflections = WaterReflectionsEnabled(value);
    } else if (key == "frame_overlap") {
        s.frame_overlap = value == "1" || value == "true" || value == "on";
    } else if (key == "canted_eyes") {
        s.canted_eyes = value == "1" || value == "true" || value == "on";
    } else if (key == "shadows_busy") {
        s.shadows_busy.Store(value == "1" || value == "true" || value == "on");
    } else if (key == "skip_hidden") {
        s.skip_hidden.Store(value == "1" || value == "true" || value == "on");
    } else if (key == "shadows_busy_on") {
        s.shadows_busy_on = std::clamp(static_cast<int>(std::lround(f())), 100, 100000);
    } else if (key == "shadows_busy_off") {
        s.shadows_busy_off = std::clamp(static_cast<int>(std::lround(f())), 100, 100000);
    } else if (key == "ui_boss_hp_bar") {
        // 0.3.0 and earlier (hidden by default, and that default written to every vr.ini): no
        // longer read, so every player gets the bar shown (0.3.1, design choice);
        // ui_boss_bar=0 hides it.
    } else if (key == "ui_vr_buttons") {
        s.ui_vr_buttons = value == "1" || value == "true";
    } else if (key == "ui_dialogue_backing") {
        if (value == "none" || value == "0") {
            s.ui_dialogue_backing = 0;
        } else if (value == "faint" || value == "1") {
            s.ui_dialogue_backing = 1;
        } else if (value == "game" || value == "2") {
            s.ui_dialogue_backing = 2;
        }
    } else if (key == "ui_conditions") {
        if (value == "view" || value == "0") {
            s.ui_conditions = 0;
        } else if (value == "game" || value == "1") {
            s.ui_conditions = 1;
        } else {
            throw std::invalid_argument{"view or game expected"};
        }
    } else if (key == "ui_conditions_pitch_deg") {
        s.ui_conditions_pitch_deg = std::clamp(f(), -40.0f, 40.0f);
    } else if (key == "ui_conditions_scale") {
        s.ui_conditions_scale = std::clamp(f(), 0.5f, 2.5f);
    } else if (key == "status_drain_pct") {
        s.status_drain_pct = std::clamp(static_cast<s32>(std::lround(f())), 0, 100);
    } else if (key == "ui_death_distance_m") {
        s.ui_death_distance_m = std::clamp(f(), 0.0f, 20.0f);
    } else if (key == "ui_death_pitch_deg") {
        s.ui_death_pitch_deg = std::clamp(f(), -45.0f, 45.0f);
    } else if (key == "ui_death_text_deg") {
        s.ui_death_text_deg = std::clamp(f(), 10.0f, 90.0f);
    } else if (key == "ui_banner_title") {
        s.ui_banner_title = value == "1" || value == "true";
    } else if (key == "ui_banner_text_deg") {
        s.ui_banner_text_deg = std::clamp(f(), 10.0f, 90.0f);
    } else if (key == "ui_veil") {
        s.ui_veil = value == "1" || value == "true";
    } else if (key == "ui_backdrop") {
        s.ui_backdrop_keep = value == "keep";
    } else if (key == "ui_grey") {
        s.ui_grey = std::clamp(f(), 0.25f, 0.9f);
    } else if (key == "ui_order") {
        s.ui_order = value == "1" || value == "true";
    } else if (key == "ui_empty_snap") {
        s.ui_empty_snap = value == "1" || value == "true";
    } else if (key == "ui_fade_ms") {
        s.ui_fade_ms = std::clamp(f(), 0.0f, 2000.0f);
    } else if (key == "menu_width_deg") {
        s.menu_width_deg = std::clamp(f(), 20.0f, 120.0f);
    } else if (key == "menu_distance_m") {
        s.menu_distance_m = std::clamp(f(), 0.5f, 10.0f);
    } else if (key == "menu_dim") {
        s.menu_dim = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "menu_curved") {
        s.menu_curved = value == "1" || value == "true";
    } else if (key == "menu_follow_deg") {
        s.menu_follow_deg = std::clamp(f(), 0.0f, 180.0f);
    } else if (key == "menu_dialog_zoom") {
        s.menu_dialog_zoom = std::clamp(f(), 1.0f, 2.5f);
    } else if (key == "menu_zoom_menus") {
        s.menu_zoom_menus = value;
    } else if (key == "vr_menu") {
        s.vr_menu = value == "1" || value == "true" ? 1 : 0;
    } else if (key == "seated_eye_cm") {
        const s32 cm = static_cast<s32>(std::lround(f()));
        s.seated_eye_cm = cm <= 0 ? 0 : std::clamp(cm, 50, 180);
    } else if (PlayerBody::IsHeightKey(key)) {
        // Your height (player_body.h): height_base, height_adjust_cm (clamped to -10..+10); the
        // older builds' game_height_cm / player_height_cm are ignored (said once each).
        PlayerBody::HeightSetting h{s.height_player ? PlayerBody::HeightBase::Player
                                                    : PlayerBody::HeightBase::Hunter,
                                    s.height_adjust_cm};
        switch (PlayerBody::ParseHeightSetting(h, key, value)) {
        case PlayerBody::HeightKey::Set:
            s.height_player = h.base == PlayerBody::HeightBase::Player;
            s.height_adjust_cm = h.adjust_cm;
            break;
        case PlayerBody::HeightKey::Legacy: {
            static bool said_game = false, said_player = false;
            bool& said = key == "game_height_cm" ? said_game : said_player;
            if (!said) {
                said = true;
                LOG_INFO(Core,
                         "VR: {}={} ignored (an older build's height row; Height and Adjust height "
                         "on the VR page replace it)",
                         key, value);
            }
            break;
        }
        case PlayerBody::HeightKey::Bad:
            throw std::invalid_argument(key == "height_base"
                                            ? "height_base is hunter or player"
                                            : "height_adjust_cm is a number of cm");
        case PlayerBody::HeightKey::Other:
            break;
        }
    } else if (key == "swap_sticks") {
        s.swap_sticks = value == "1" || value == "true";
    } else if (key == "left_handed") {
        s.left_handed = value == "1" || value == "true";
    } else if (key == "hud_depth_m") {
        s.hud_depth_m = f();
    } else if (key == "hud_after_vs") {
        s.hud_after_vs = std::stoull(value, nullptr, 0);
    } else if (key == "decoupled") {
        s.decoupled = value == "1" || value == "true";
    } else if (key == "orbit_pitch_deg") {
        s.orbit_pitch_deg = f();
    } else if (key == "pad_pitch") {
        s.pad_pitch = value == "1" || value == "true";
    } else if (key == "pad_pitch_deg_per_s") {
        s.pad_pitch_deg_per_s = std::clamp(finite(), 10.0f, 360.0f);
    } else if (key == "pad_pitch_invert") {
        s.pad_pitch_invert = value == "1" || value == "true";
    } else if (key == "pad_pitch_min_deg") {
        s.pad_pitch_min_deg = std::clamp(finite(), -80.0f, 80.0f);
    } else if (key == "pad_pitch_max_deg") {
        s.pad_pitch_max_deg = std::clamp(finite(), -80.0f, 80.0f);
    } else if (key == "tp_distance_scale") {
        s.tp_distance_scale = std::clamp(finite(), 0.5f, 1.0f);
    } else if (key == "tp_distance_pct") {
        // The VR page's Camera distance (a whole percent of the game's distance).
        s.tp_distance_scale = std::clamp(finite() / 100.0f, 0.5f, 1.0f);
    } else if (key == "tp_view_follows_pitch") {
        s.tp_view_follows_pitch = std::clamp(finite(), 0.0f, 1.0f);
    } else if (key == "lockon_pitch_max_deg") {
        s.lockon_pitch_max_deg = std::clamp(finite(), -30.0f, 90.0f);
    } else if (key == "lockon_follow") {
        s.lockon_follow = std::clamp(static_cast<int>(finite()), 0, 3);
    } else if (key == "lockon_follow_zone_deg") {
        s.lockon_follow_zone_deg = std::clamp(finite(), 5.0f, 90.0f);
    } else if (key == "lockon_cancel_deg") {
        s.lockon_cancel_deg = std::clamp(finite(), 20.0f, 180.0f);
    } else if (key == "lockon_cancel_s") {
        s.lockon_cancel_s = std::clamp(finite(), 0.0f, 5.0f);
    } else if (key == "lockon_follow_deg_per_s") {
        s.lockon_follow_deg_per_s = std::clamp(finite(), 20.0f, 360.0f);
    } else if (key == "lockon_follow_smooth_s") {
        s.lockon_follow_smooth_s = std::clamp(finite(), 0.05f, 1.5f);
    } else if (key == "lockon_follow_max_off_deg") {
        s.lockon_follow_max_off_deg = std::clamp(finite(), 3.0f, 30.0f);
    } else if (key == "lockon_follow_near_m") {
        s.lockon_follow_near_m = std::clamp(finite(), 0.0f, 3.0f);
    } else if (key == "lockon_follow_bosses_only") {
        s.lockon_follow_bosses_only = value == "1" || value == "true";
    } else if (key == "lockon_move_commit_s") {
        s.lockon_move_commit_s = std::clamp(finite(), 0.0f, 10.0f);
    } else if (key == "vertical_smoothing_ms") {
        // Longer would let the height drift in the 0.2-0.4 Hz band where motion sickness peaks.
        s.vertical_smoothing_ms = std::clamp(f(), 0.0f, 300.0f);
        if (f() > 300.0f) {
            LOG_WARNING(Core, "VR: vertical_smoothing_ms={} is above the 300 ms limit; using 300",
                        value);
        }
    } else if (key == "dodge_camera") {
        s.dodge_camera = value == "1" || value == "true";
    } else if (key == "follow_smoothing_ms") {
        s.follow_smoothing_ms = std::clamp(f(), 0.0f, 100.0f);
    } else if (key == "follow_rigid_seen") {
        s.follow_rigid_seen = value == "1" || value == "true";
    } else if (key == "hand_tremor_filter") {
        s.hand_tremor_filter = value == "1" || value == "true";
    } else if (key == "hand_rig") {
        s.hand_rig = value == "1" || value == "true";
    } else if (key == "hand_touch") {
        s.hand_touch = value == "1" || value == "true";
    } else if (key == "loading_tips") {
        s.loading_tips = value == "1" || value == "true";
    } else if (key == "corpse_hands") {
        s.corpse_hands = value == "1" || value == "true";
    } else if (key == "weighted_weapons") {
        s.weighted_weapons = value == "2" ? 2 : (value == "1" || value == "true" ? 1 : 0);
    } else if (key == "weapon_weight") {
        const float amount = f();
        s.weapon_weight = std::isfinite(amount) ? std::clamp(amount, 0.0f, 1.0f) : 0.0f;
        s.weapon_weight_legacy = s.weapon_weight > 0.0f; // the default file's 0 is no tuning
    } else if (key == "weapon_mesh_weight") {
        s.weapon_mesh_weight = value == "1" || value == "true";
    } else if (key == "weapon_pose_motor") {
        s.weapon_pose_motor = value == "1" || value == "true";
    } else if (key == "weapon_lift_response") {
        const float amount = f();
        s.weapon_lift_response = std::isfinite(amount) ? std::clamp(amount,0.0f,1.0f) : 0.0f;
    } else if (key == "weapon_load_response") {
        const float amount = f();
        s.weapon_load_response = std::isfinite(amount) ? std::clamp(amount,0.0f,1.0f) : 0.0f;
    } else if (key == "weapon_gravity") {
        const float amount = f();
        s.weapon_gravity = std::isfinite(amount) ? std::clamp(amount,0.0f,1.0f) : 0.0f;
    } else if (key == "pair_lock_position") {
        s.pair_lock_position = value == "1" || value == "true";
    } else if (key == "dodge_vertical_ms") {
        s.dodge_vertical_ms = std::clamp(f(), 0.0f, 300.0f);
    } else if (key == "vertical_stop_factor") {
        s.vertical_stop_factor = std::clamp(f(), 0.1f, 1.0f);
    } else if (key == "fall_vertical_ms") {
        s.fall_vertical_ms = std::clamp(f(), 0.0f, 200.0f);
    } else if (key == "jump_height_scale") {
        s.jump_height_scale = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "jump_rise_m") {
        // Legacy cue: retain off, otherwise use the real animated height.
        s.jump_height_scale = f() > 0.f ? 1.f : 0.f;
    } else if (key == "dodge_dip_m") {
        s.dodge_dip_m = std::clamp(f(), 0.0f, 0.13f);
    } else if (key == "roll_chord") {
        s.roll_chord = value == "1" || value == "true";
    } else if (key == "lean_dodge") {
        s.lean_dodge = value == "1" || value == "true";
    } else if (key == "lean_dodge_speed") {
        s.lean_dodge_speed = std::clamp(f(), 0.5f, 5.0f);
    } else if (key == "lean_dodge_dist_m") {
        s.lean_dodge_dist_m = std::clamp(f(), 0.05f, 0.6f);
    } else if (key == "lean_dodge_cooldown_ms") {
        s.lean_dodge_cooldown_ms = std::clamp(f(), 200.0f, 5000.0f);
    } else if (key == "physical_evasion") {
        s.physical_evasion = value == "1" || value == "true";
    } else if (key == "evasion_gain") {
        s.evasion_gain = std::clamp(f(), 1.0f, 2.0f);
    } else if (key == "evasion_max_m") {
        s.evasion_max_m = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "evasion_lean_m") {
        s.evasion_lean_m = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "evasion_duck_m") {
        s.evasion_duck_m = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "evasion_wall") {
        s.evasion_wall = value == "1" || value == "true";
    } else if (key == "evasion_wall_margin_m") {
        s.evasion_wall_margin_m = std::clamp(f(), 0.0f, 0.3f);
    } else if (key == "evasion_wall_rise_mps") {
        s.evasion_wall_rise_mps = std::clamp(f(), 0.2f, 10.0f);
    } else if (key == "evasion_hold_ms") {
        s.evasion_hold_ms = std::clamp(f(), 0.0f, 10000.0f);
    } else if (key == "evasion_hold_tau_ms") {
        s.evasion_hold_tau_ms = std::clamp(f(), 50.0f, 5000.0f);
    } else if (key == "evasion_settle_ms") {
        s.evasion_settle_ms = std::clamp(f(), 0.0f, 10000.0f);
    } else if (key == "evasion_settle_tau_ms") {
        s.evasion_settle_tau_ms = std::clamp(f(), 50.0f, 10000.0f);
    } else if (key == "evasion_pelvis") {
        s.evasion_pelvis = value == "1" || value == "true";
    } else if (key == "evasion_feedback") {
        s.evasion_feedback = value == "1" || value == "true";
    } else if (key == "player_hp_bonus_pct") {
        s.player_hp_bonus_pct = std::clamp(static_cast<s32>(std::lround(f())), 0, 100);
        Assists::live.SetHpBonus(s.player_hp_bonus_pct);
    } else if (key == "empty_vial_refill") {
        s.empty_vial_refill = ParseVialRefillCount(value);
    } else if (key == "low_bullet_refill") {
        s.low_bullet_refill = ParseBulletRefillCount(value);
    } else if (key == "weapon_voice") {
        s.weapon_voice = value == "1" || value == "true";
    } else if (key == "weapon_voice_volume") {
        s.weapon_voice_volume = static_cast<s32>(std::lround(std::clamp(finite(), 0.0f, 200.0f)));
    } else if (key == "weapon_voice_heard") {
        s.weapon_voice_heard = WeaponVoice::ParseHeard(value);
    } else if (key == "outgoing_damage_pct") {
        s.outgoing_damage_pct = OutgoingDamage::Clamp(f());
        OutgoingDamage::live_percent.store(s.outgoing_damage_pct, std::memory_order_relaxed);
    } else if (key == "offhand_damage_pct") {
        s.offhand_damage_pct = std::clamp(static_cast<s32>(std::lround(f())), 0, 100);
    } else if (key == "melee_kill_ragdoll") {
        s.melee_kill_ragdoll = value == "1" || value == "true";
    } else if (key == "melee_ragdoll_impulse") {
        s.melee_ragdoll_impulse = std::clamp(f(), 0.0f, 3.0f);
    } else if (key == "melee_ragdoll_vanilla_pct") {
        s.melee_ragdoll_vanilla_pct = std::clamp(static_cast<s32>(std::lround(f())), 0, 100);
    } else if (key == "dodge_iframes_extra") {
        s.dodge_iframes_extra = std::clamp(static_cast<s32>(std::lround(f())), 0, 10);
        Assists::live.SetDodgeFrames(s.dodge_iframes_extra);
    } else if (key == "truthful_soulslike") {
        s.truthful_soulslike = !(value == "0" || value == "false");
    } else if (key == "dodge_steer_deg") {
        s.dodge_steer_deg = std::clamp(f(), 0.0f, DodgeSteer::MaxMaxDeg);
    } else if (key == "dodge_steer_deg_s") {
        s.dodge_steer_deg_s = std::clamp(f(), 0.0f, DodgeSteer::MaxRateDegS);
    } else if (key == "lean_iframes_ms") {
        s.lean_iframes_ms = std::clamp(static_cast<s32>(std::lround(f())), 0, 300);
    } else if (key == "lean_250_seen") {
        s.lean_250_seen = value == "1" || value == "true";
    } else if (key == "lean_iframes_cooldown_ms") {
        s.lean_iframes_cooldown_ms = std::clamp(f(), 200.0f, 5000.0f);
    } else if (key == "duck_speed") {
        s.duck_speed = std::clamp(f(), 0.5f, 3.0f);
    } else if (key == "lean_118_seen") {
        s.lean_118_seen = value == "1" || value == "true";
    } else if (key == "ragdoll_18_seen") {
        s.ragdoll_18_seen = value == "1" || value == "true";
    } else if (key == "ragdoll_13_seen") {
        s.ragdoll_13_seen = value == "1" || value == "true";
    } else if (key == "lean_112_seen") {
        s.lean_112_seen = value == "1" || value == "true";
    } else if (key == "lean_108_seen") {
        s.lean_108_seen = value == "1" || value == "true";
    } else if (key == "lean_107_seen") {
        s.lean_107_seen = value == "1" || value == "true";
    } else if (key == "lean_104_seen") {
        s.lean_104_seen = value == "1" || value == "true";
    } else if (key == "lean_100_seen") {
        s.lean_100_seen = value == "1" || value == "true";
    } else if (key == "lean_096_seen") {
        s.lean_096_seen = value == "1" || value == "true";
    } else if (key == "lean_0925_seen") {
        s.lean_0925_seen = value == "1" || value == "true";
    } else if (key == "lean_0895_seen") {
        s.lean_0895_seen = value == "1" || value == "true";
    } else if (key == "lean_0875_seen") {
        s.lean_0875_seen = value == "1" || value == "true";
    } else if (key == "lean_095_seen") {
        s.lean_095_seen = value == "1" || value == "true";
    } else if (key == "lean_cd_470_seen") {
        s.lean_cd_470_seen = value == "1" || value == "true";
    } else if (key == "lean_cd_500_seen") {
        s.lean_cd_500_seen = value == "1" || value == "true";
    } else if (key == "duck_127_seen") {
        s.duck_127_seen = value == "1" || value == "true";
    } else if (key == "duck_124_seen") {
        s.duck_124_seen = value == "1" || value == "true";
    } else if (key == "duck_170_seen") {
        s.duck_170_seen = value == "1" || value == "true";
    } else if (key == "heavy_130_seen") {
        s.heavy_130_seen = value == "1" || value == "true";
    } else if (key == "duck_iframes_ms") {
        s.duck_iframes_ms = std::clamp(static_cast<s32>(std::lround(f())), 0, 300);
    } else if (key == "lean_iframes") {
        // (Before 2026-10-15 evening: in the game's 1/30 s frames, 3 written by default. Ignored:
        // it would pin 100 ms over lean_iframes_ms' new default.)
    } else if (key == "dodge_attack") {
        s.dodge_attack = value == "1" || value == "true";
    } else if (key == "hit_shoot") {
        s.hit_shoot = value == "1" || value == "true";
    } else if (key == "dodge_attack_iframes") {
        s.dodge_attack_iframes = value == "1" || value == "true";
    } else if (key == "stereo_mode") {
        s.stereo_mode = std::clamp(static_cast<s32>(f()), 0, 2);
    } else if (key == "dibr_knee_m") {
        s.dibr_knee_m = std::clamp(f(), 0.0f, 2.0f);
    } else if (key == "dibr_near_clamp_m") {
        s.dibr_near_clamp_m = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "dibr_quality") {
        s.dibr_quality = std::clamp(static_cast<s32>(f()), 0, 2);
    } else if (key == "dibr_baseline_scale") {
        s.dibr_baseline_scale = std::clamp(f(), 0.0f, 2.0f);
    } else if (key == "dibr_debug_holes") {
        s.dibr_debug_holes = std::clamp(static_cast<s32>(f()), 0, 2);
    } else if (key == "dibr_seen") {
        s.dibr_seen = value == "1" || value == "true";
    } else if (key == "first_person") {
        s.first_person = static_cast<s32>(f());
    } else if (key == "play_style") {
        const auto style = PlayStyle::Parse(value);
        if (!style) {
            throw std::invalid_argument{"motion, gamepad_first or gamepad_third expected"};
        }
        s.play_style = static_cast<s32>(*style);
    } else if (key == "fp_eye_height_m") {
        s.fp_eye_height_m = f();
    } else if (key == "fp_forward_m") {
        s.fp_forward_m = f();
    } else if (key == "fp_near_m") {
        s.fp_near_m = f();
    } else if (key == "fp_near_down_m") {
        s.fp_near_down_m = std::clamp(f(), 0.0f, 0.5f);
    } else if (key == "fp_ahead_m") {
        s.fp_ahead_m = std::clamp(f(), 0.0f, 0.2f);
    } else if (key == "fp_ahead_down_m") {
        s.fp_ahead_down_m = std::clamp(f(), 0.0f, 0.2f);
    } else if (key == "camera_roll") {
        s.camera_roll = value == "1" || value == "true";
    } else if (key == "camera_roll_on_seen") {
        s.camera_roll_on_seen = value == "1" || value == "true";
    } else if (key == "positional") {
        s.positional = value == "1" || value == "true";
    } else if (key == "positional_limit_m") {
        s.positional_limit_m = f();
    } else if (key == "roomscale_walk") {
        s.roomscale_walk = value == "1" || value == "true";
    } else if (key == "roomscale_start_m") {
        s.roomscale_start_m = std::clamp(f(), 0.15f, 0.75f);
    } else if (key == "roomscale_stop_m") {
        s.roomscale_stop_m = std::clamp(f(), 0.03f, 0.70f);
    } else if (key == "roomscale_max_stick") {
        s.roomscale_max_stick = std::clamp(f(), 0.25f, 0.60f);
    } else if (key == "positional_limit_down_m") {
        s.positional_limit_down_m = std::clamp(f(), 0.0f, 1.5f);
    } else if (key == "controls") {
        s.controls_classic = value == "classic";
    } else if (key == "menu_hold") {
        s.menu_hold_screen = value == "screen";
    } else if (key == "y_menu") {
        // The env VR_Y_MENU's words too (one parser): auto / on, 1, true, yes / off, 0, false, no.
        const int parsed = VR::YMenu::ParseSetting(value);
        if (parsed < 0) {
            LOG_WARNING(Core, "VR: y_menu={} is not auto, on or off (or 1 / 0, true / false, yes / "
                              "no); using auto",
                        value);
        }
        s.y_menu = parsed < 0 ? 0 : parsed;
    } else if (key == "right_grip") {
        s.right_grip_draw = value == "draw";
    } else if (key == "sticky_grip") {
        s.sticky_grip = value == "1" || value == "true";
    } else if (key == "left_scheme") {
        s.left_scheme = std::clamp(static_cast<s32>(std::lround(f())), 1, 2);
    } else if (key == "heavy") {
        s.heavy_button = value == "button";
    } else if (key == "heavy_arc") {
        s.heavy_arc = value == "1" || value == "true";
    } else if (key == "heavy_arc_deg") {
        s.heavy_arc_deg = std::clamp(f(), 90.0f, 220.0f);
    } else if (key == "heavy_speed_scale") {
        const float v = f();
        s.heavy_speed_scale = v > 0.0f ? std::clamp(v, 0.3f, 3.0f) : 0.0f;
    } else if (key == "trigger_heavy_speed") {
        const float v = f();
        s.trigger_heavy_speed = v > 0.0f ? std::clamp(v, 1.0f, 12.0f) : 0.0f;
    } else if (key == "heavy_windup_deg") {
        s.heavy_windup_deg = std::clamp(f(), 80.0f, 150.0f);
    } else if (key == "seated") {
        s.seated = value == "1" || value == "true";
    } else if (key == "heavy_ready_tick") {
        s.heavy_ready_tick = value == "1" || value == "true";
    } else if (key == "blade_pitch_deg") {
        s.blade_pitch_deg = std::clamp(f(), -60.0f, 60.0f);
    } else if (key == "swing_windup_turn_deg") {
        s.swing_windup_turn_deg = std::clamp(f(), 0.0f, 90.0f);
    } else if (key == "swing_toward_front_deg") {
        s.swing_toward_front_deg = std::clamp(f(), 0.0f, 45.0f);
    } else if (key == "swing_windup_rejudge") {
        s.swing_windup_rejudge = value == "1" || value == "true";
    } else if (key == "swing_windup_share") {
        s.swing_windup_share = std::clamp(f(), 0.3f, 0.9f);
    } else if (key == "swing_face_enter_speed") {
        s.swing_face_enter_speed = std::clamp(f(), 0.0f, 10.0f);
    } else if (key == "inject") {
        s.inject = value == "1" || value == "true";
    } else if (key == "x_button") {
        s.x_fan = value != "vial";
    } else if (key == "inject_full_hp") {
        s.inject_full_hp = value == "1" || value == "true";
    } else if (key == "give_kit") {
        s.give_kit = value; // test / debug only (bloodborne_givekit.h)
    } else if (key == "give_kit_equip") {
        s.give_kit_equip = value == "1" || value == "true";
    } else if (key == "talk_guard") {
        // Removed 2026-11-11 (swings attack while an NPC talks); older vr.ini files keep the line.
    } else if (key == "vial_timeout_s") {
        s.vial_timeout_s = std::clamp(f(), 0.0f, 600.0f);
    } else if (key == "vial_zone_scale") {
        s.vial_zone_scale = std::clamp(f(), 0.5f, 2.0f);
    } else if (key == "overlay") {
        s.overlay = value == "1" || value == "true";
    } else if (key == "overlay_scale") {
        s.overlay_scale = std::clamp(f(), 0.5f, 1.0f);
    } else if (key == "overlay_msaa") {
        s.overlay_msaa = std::clamp(static_cast<s32>(std::lround(f())), 1, 8);
    } else if (key == "overlay_brightness") {
        s.overlay_brightness = std::clamp(f(), 0.1f, 4.0f);
    } else if (key == "vial_visual") {
        s.vial_visual = value == "1" || value == "true";
    } else if (key == "vial_offset_mm" || key == "vial_rot_deg") {
        // Three comma-separated values (grip X, Y, Z).
        std::array<float, 3> v{};
        if (std::sscanf(value.c_str(), "%f,%f,%f", &v[0], &v[1], &v[2]) != 3) {
            throw std::invalid_argument{"three values expected"};
        }
        const float limit = key == "vial_offset_mm" ? 50.0f : 180.0f;
        for (float& c : v) {
            c = std::clamp(c, -limit, limit);
        }
        (key == "vial_offset_mm" ? s.vial_offset_mm : s.vial_rot_deg) = v;
    } else if (key == "vial_holdout") {
        s.vial_holdout = value == "1" || value == "true";
    } else if (key == "vial_in_hand") {
        if (value != "game" && value != "overlay" && value != "controller") {
            throw std::invalid_argument{"game or overlay expected"};
        }
        s.vial_in_hand_game = value == "game";
    } else if (key == "vial_hide_left") {
        s.vial_hide_left = std::clamp(static_cast<s32>(std::lround(f())), 0, 2);
    } else if (key == "vial_hide_two_handed") {
        s.vial_hide_two_handed = value == "1" || value == "true";
    } else if (key == "vial_inject_hold_s") {
        s.vial_inject_hold_s = std::clamp(f(), 0.0f, 2.0f);
    } else if (key == "vial_inject_hold_frames") {
        s.vial_inject_hold_frames = std::clamp(static_cast<s32>(std::lround(f())), 0, 15);
    } else if (key == "vial_inject_hold_hands") {
        if (value != "both" && value != "vial") {
            throw std::invalid_argument{"both or vial expected"};
        }
        s.vial_inject_hold_both = value == "both";
    } else if (key == "vial_inject_hold_ms") {
        s.vial_inject_hold_ms = std::clamp(static_cast<s32>(std::lround(f())), 0, 1000);
    } else if (key == "vial_inject_release_ms") {
        s.vial_inject_release_ms = std::clamp(static_cast<s32>(std::lround(f())), 0, 1000);
    } else if (key == "vial_inject_drain") {
        s.vial_inject_drain = value == "1" || value == "true";
    } else if (key == "vial_inject_drain_ms") {
        s.vial_inject_drain_ms = std::clamp(static_cast<s32>(std::lround(f())), 50, 1000);
    } else if (key == "vial_inject_empty_ms") {
        s.vial_inject_empty_ms = std::clamp(static_cast<s32>(std::lround(f())), 0, 1000);
    } else if (key == "vial_needle") {
        s.vial_needle = value == "1" || value == "true";
    } else if (key == "vial_dibr_proxy") {
        s.vial_dibr_proxy = value == "1" || value == "true";
    } else if (key == "controller_models") {
        s.controller_models = std::clamp(static_cast<s32>(std::lround(f())), 0, 2);
    } else if (key == "laser") {
        s.laser = value == "1" || value == "true";
    } else if (key == "overlay_debug") {
        s.overlay_debug = value == "1" || value == "true";
    } else if (key == "heal_vignette") {
        s.heal_vignette = value == "1" || value == "true";
    } else if (key == "heal_vignette_strength") {
        s.heal_vignette_strength = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "heal_vignette_color") {
        // Three comma-separated values (r, g, b), display colour 0 .. 1.
        std::array<float, 3> v{};
        if (std::sscanf(value.c_str(), "%f,%f,%f", &v[0], &v[1], &v[2]) != 3) {
            throw std::invalid_argument{"three values expected"};
        }
        for (float& c : v) {
            c = std::clamp(c, 0.0f, 1.0f);
        }
        s.heal_vignette_color = v;
    } else if (key == "hit_vignette") {
        s.hit_vignette = value == "1" || value == "true";
    } else if (key == "dodge_glow") {
        s.dodge_glow = value == "1" || value == "true";
    } else if (key == "hit_vignette_strength") {
        s.hit_vignette_strength = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "hit_vignette_fade_ms") {
        s.hit_vignette_fade_ms = std::clamp(f(), 50.0f, 5000.0f);
    } else if (key == "hit_vignette_inner") {
        s.hit_vignette_inner = std::clamp(f(), 0.3f, 0.95f);
    } else if (key == "hit_vignette_directional") {
        s.hit_vignette_directional = value == "1" || value == "true";
    } else if (key == "vignette_in_warp") {
        s.vignette_in_warp = value == "1" || value == "true";
    } else if (key == "hit_haptics_directional") {
        s.hit_haptics_directional = value == "1" || value == "true";
    } else if (key == "stagger_vignette") {
        s.stagger_vignette = value == "1" || value == "true";
    } else if (key == "stagger_vignette_strength") {
        s.stagger_vignette_strength = std::clamp(f(), 0.0f, 1.5f);
    } else if (key == "stagger_vignette_merge_ms") {
        s.stagger_vignette_merge_ms = std::clamp(f(), 0.0f, 1000.0f);
    } else if (key == "stagger_vignette_fit") {
        s.stagger_vignette_fit = value == "1" || value == "true";
    } else if (key == "stagger_vignette_dip_ms") {
        s.stagger_vignette_dip_ms = std::clamp(f(), 0.0f, 400.0f);
    } else if (key == "hit_vignette_fit") {
        s.hit_vignette_fit = value == "1" || value == "true";
    } else if (key == "stagger_vignette_red") {
        s.stagger_vignette_red = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "hitstun_vignette") {
        s.hitstun_vignette =
            value == "true" ? 1 : std::clamp(static_cast<s32>(std::lround(f())), 0, 2);
    } else if (key == "hitstun_vignette_strength") {
        s.hitstun_vignette_strength = std::clamp(f(), 0.0f, 1.5f);
    } else if (key == "stagger_shorten_ms") {
        s.stagger_shorten_ms = std::clamp(f(), 0.0f, 400.0f);
    } else if (key == "hit_vignette_color") {
        // Three comma-separated values (r, g, b), display colour 0 .. 1.
        std::array<float, 3> v{};
        if (std::sscanf(value.c_str(), "%f,%f,%f", &v[0], &v[1], &v[2]) != 3) {
            throw std::invalid_argument{"three values expected"};
        }
        for (float& c : v) {
            c = std::clamp(c, 0.0f, 1.0f);
        }
        s.hit_vignette_color = v;
    } else if (key == "haptic_gain") {
        s.haptic_gain = std::clamp(f(), 0.0f, 1.5f);
    } else if (key == "haptic_floor") {
        s.haptic_floor = std::clamp(f(), 0.0f, 0.8f);
    } else if (key == "haptic_min_ms") {
        s.haptic_min_ms = std::clamp(f(), 0.0f, 100.0f);
    } else if (key == "haptic_startup_test") {
        s.haptic_startup_test = value == "1" || value == "true";
    } else if (key == "haptic_melee_hit") {
        s.haptic_melee_hit = std::clamp(f(), 0.0f, 1.5f);
    } else if (key == "haptic_melee_hit_ms") {
        s.haptic_melee_hit_ms = std::clamp(f(), 0.0f, 300.0f);
    } else if (key == "haptic_melee_crunch") {
        s.haptic_melee_crunch = value == "1" || value == "true";
    } else if (key == "haptic_hit_taken") {
        s.haptic_hit_taken = std::clamp(f(), 0.0f, 1.5f);
    } else if (key == "haptic_gun_hit") {
        s.haptic_gun_hit = std::clamp(f(), 0.0f, 1.5f);
    } else if (key == "haptic_throw_hit") {
        s.haptic_throw_hit = std::clamp(f(), 0.0f, 1.5f);
    } else if (key == "haptic_inject") {
        s.haptic_inject = std::clamp(f(), 0.0f, 1.5f);
    } else if (key == "haptic_hit_rumble") {
        s.haptic_hit_rumble = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "gestures") {
        s.gestures = value == "1" || value == "true";
    } else if (key == "sim_motion") {
        s.sim_motion = value == "1" || value == "true";
    } else if (key == "cinematic") {
        s.cinematic = value == "1" || value == "true";
    } else if (key == "cinematic_visceral") {
        s.cinematic_visceral = value == "1" || value == "true";
    } else if (key == "vr_grab_attacks") {
        s.vr_grab_attacks = value == "1" || value == "true";
    } else if (key == "cinematic_grabbed") {
        s.cinematic_grabbed = value == "1" || value == "true";
    } else if (key == "cinematic_objects") {
        s.cinematic_objects = value == "1" || value == "true";
    } else if (key == "cinematic_lamps") {
        s.cinematic_lamps = value == "1" || value == "true";
    } else if (key == "cinematic_pickup") {
        s.cinematic_pickup = value == "1" || value == "true";
    } else if (key == "lamp_travel") {
        Lamps::SetEnabled(value == "1" || value == "true");
    } else if (key == "physical_summon_bell") {
        SummonBell::enabled.store(value == "1" || value == "true");
    } else if (key == "physical_levers") {
        Lever::SetEnabled(value == "1" || value == "true");
    } else if (key == "pickup_instant") {
        s.pickup_instant = value == "1" || value == "true";
    } else if (key == "vr_interactions") {
        s.vr_interactions = value == "1" || value == "true";
    } else if (key == "light_shadows") {
        s.light_shadows = value == "1" || value == "true";
    } else if (key == "light_shadow_detail") {
        s.light_shadow_tier = ParseLampShadowTier(value).value_or(s.light_shadow_tier);
    } else if (key == "ambient_occlusion") {
        s.ambient_occlusion = value == "1" || value == "true";
    } else if (key == "moon_shadows") {
        s.moon_shadows = value == "1" || value == "true";
    } else if (key == "bounce_light") {
        s.bounce_light = value == "1" || value == "true";
    } else if (key == "fog_light") {
        s.fog_light = value == "1" || value == "true";
    } else if (key == "moon_shafts") {
        s.moon_shafts = value == "1" || value == "true";
    } else if (key == "fog_banks") {
        s.fog_banks = value == "1" || value == "true";
    } else if (key == "flat_fine_fog") {
        s.flat_fine_fog = value == "1" || value == "true";
    } else if (key == "flat_res") {
        unsigned w = 0, h = 0;
        if (std::sscanf(value.c_str(), "%ux%u", &w, &h) == 2 && w >= 1280 && w <= 5120 && h >= 720 &&
            h <= 2880 && w % 8 == 0 && h % 8 == 0) {
            s.flat_width = static_cast<int>(w);
            s.flat_height = static_cast<int>(h);
        } else {
            s.flat_width = s.flat_height = 0;
        }
    } else if (key == "coop_boss_hp_pct") {
        s.coop_boss_hp_pct = std::clamp(std::atoi(value.c_str()), 0, 300);
    } else if (key == "coop_enemy_hp_pct") {
        s.coop_enemy_hp_pct = std::clamp(std::atoi(value.c_str()), 0, 300);
    } else if (key == "coop_allow_joins") {
        s.coop_allow_joins = value == "1" || value == "true" || value == "on" || value == "yes";
    } else if (key == "coop_difficulty") {
        s.coop_difficulty = value == "0" ? 0 : value == "2" ? 2 : value == "3" ? 3 : 1;
    } else if (key == "coop_personal_treasures") {
        s.coop_personal_treasures = value == "1" || value == "true" || value == "on" || value == "yes";
    } else if (key == "coop_independent_drops") {
        s.coop_independent_drops = value == "1" || value == "true" || value == "on" || value == "yes";
    } else if (key == "coop_shared_boss_progression") {
        s.coop_shared_boss_progression = value == "1" || value == "true" || value == "on" || value == "yes";
    } else if (key == "coop_seamless") {
        s.coop_seamless = !(value == "0" || value == "false" || value == "off" || value == "no");
    } else if (key.starts_with("friends_")) {
        // Co-op with friends (friends_coop, friends_password, friends_name, ...): read by
        // core/libraries/np/friends/friends_coop.cpp at start.
    } else if (key == "flat_fp_fov") {
        s.flat_fp_fov = std::clamp(finite(), 60.0f, 120.0f);
    } else if (key == "flat_fp_turn_deg_per_s") {
        s.flat_fp_turn_deg_per_s = std::clamp(finite(), 30.0f, 480.0f);
    } else if (key == "flat_mouse_speed") {
        s.flat_mouse_speed = std::clamp(finite(), 0.1f, 5.f);
    } else if (key == "flat_mouse_invert") {
        s.flat_mouse_invert = value == "1" || value == "true";
    } else if (key == "flat_fp_invert") {
        s.flat_fp_invert = value == "1" || value == "true";
    } else if (key == "flat_light_shadows") {
        s.flat_light_shadows = value == "1" || value == "true";
    } else if (key == "flat_fps_counter") {
        s.flat_fps_counter = value == "1" || value == "true";
    } else if (key == "flat_fps") {
        s.flat_fps = std::clamp(std::atoi(value.c_str()), 30, 480);
    } else if (key == "ground_mist") {
        s.ground_mist = value == "1" || value == "true";
    } else if (key == "rolling_mist") {
        s.rolling_mist = value == "1" || value == "true";
    } else if (key == "moon_shafts_quality") {
        s.moon_shafts_quality = std::clamp(std::atoi(value.c_str()), 0, 2);
    } else if (key == "cinematic_look") {
        s.cinematic_look = std::clamp(std::atoi(value.c_str()), 0, 100);
    } else if (key == "filmic_highlights") {
        s.filmic_highlights = value == "1" || value == "true";
    } else if (key == "eye_adaptation") {
        s.eye_adaptation = value == "1" || value == "true";
    } else if (key == "camera_fill_light") {
        s.camera_fill_light = value == "1" || value == "true";
    } else if (key == "wet_streets") {
        s.wet_streets = value == "1" || value == "true";
    } else if (key == "stone_detail") {
        s.stone_detail.Store(value == "1" || value == "true");
    } else if (key == "raised_bricks") {
        s.raised_bricks = value == "1" || value == "true";
    } else if (key == "upscale_focus") {
        s.upscale_focus = std::clamp(std::atoi(value.c_str()), 0, 3);
        Graphics::upscale_focus.store(s.upscale_focus, std::memory_order_relaxed);
    } else if (key == "doll_respec") {
        s.doll_respec = value == "1" || value == "true";
    } else if (key == "pickup_reach") {
        s.pickup_reach = std::clamp(f(), 0.5f, 2.0f);
    } else if (key == "auto_name") {
        s.auto_name = value == "1" || value == "true";
    } else if (key == "body_fill_lights") {
        s.body_fill_lights = value == "true"    ? 1
                             : value == "false" ? 0
                                                : std::clamp(std::stoi(value), 0, 2);
    } else if (key == "fill_lights_lazy_seen") {
        s.fill_lights_lazy_seen = value == "1" || value == "true";
    } else if (key == "fill_lights_075_seen") {
        s.fill_lights_075_seen = value == "1" || value == "true";
    } else if (key == "fill_light_yaw_share") {
        s.fill_light_yaw_share = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "fill_light_yaw_catchup") {
        s.fill_light_yaw_catchup = std::clamp(f(), 0.0f, 10.0f);
    } else if (key == "fill_light_pitch_share") {
        s.fill_light_pitch_share = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "fill_light_pitch_catchup") {
        s.fill_light_pitch_catchup = std::clamp(f(), 0.0f, 10.0f);
    } else if (key == "glow_near_m") {
        s.glow_near_m = std::clamp(f(), 0.0f, 50.0f);
    } else if (key == "glow_push") {
        s.glow_push = value == "1" || value == "true";
    } else if (key == "glow_push_side") {
        s.glow_push_side = std::clamp(f(), 0.0f, 1.0f);
    } else if (key == "cinematic_scripted") {
        s.cinematic_scripted = value == "1" || value == "true";
    } else if (key == "cinematic_item") {
        s.cinematic_item = value == "1" || value == "true";
    } else if (key == "cinematic_levelup") {
        s.cinematic_levelup = value == "1" || value == "true";
    } else if (key == "cinematic_foggate") {
        s.cinematic_foggate = value == "1" || value == "true";
    } else if (key == "cinematic_fade_ms") {
        s.cinematic_fade_ms = std::clamp(f(), 0.0f, 2000.0f);
    } else if (key == "cinematic_return_fade_ms") {
        const float v = f();
        s.cinematic_return_fade_ms = v < 0.0f ? -1.0f : std::min(v, 2000.0f);
    } else if (key == "cinematic_exit_ms") {
        s.cinematic_exit_ms = std::clamp(f(), 0.0f, 5000.0f);
    } else if (key == "cinematic_min_ms") {
        s.cinematic_min_ms = std::clamp(f(), 0.0f, 10000.0f);
    } else if (key == "cinematic_release") {
        s.cinematic_release = value == "1" || value == "true";
    } else if (key == "cinematic_death_hold") {
        s.cinematic_death_hold = value == "1" || value == "true";
    } else if (key == "cinematic_throw_timeout_s") {
        s.cinematic_throw_timeout_s = std::clamp(f(), 1.0f, 120.0f);
    } else if (key == "cinematic_ladder") {
        s.cinematic_ladder = value == "1" || value == "true";
    } else if (key == "cinematic_ladder_enter_delay_ms") {
        s.cinematic_ladder_enter_delay_ms = std::clamp(f(), 0.0f, 10000.0f);
    } else if (key == "ladder_enter_400_seen") {
        s.ladder_enter_400_seen = value == "1" || value == "true";
    } else if (key == "ladder_enter_360_seen") {
        s.ladder_enter_360_seen = value == "1" || value == "true";
    } else if (key == "cinematic_ladder_min_flat_ms") {
        s.cinematic_ladder_min_flat_ms = std::clamp(f(), 0.0f, 60000.0f);
    } else if (key == "ladder_min_1000_seen") {
        s.ladder_min_1000_seen = value == "1" || value == "true";
    } else if (key == "newgfx_096_seen") {
        s.newgfx_096_seen = value == "1" || value == "true";
    } else if (key == "cinematic_ladder_exit_lead_ms") {
        s.cinematic_ladder_exit_lead_ms = std::clamp(f(), 0.0f, 5000.0f);
    } else if (key == "cinematic_ladder_reenter_ms") {
        s.cinematic_ladder_reenter_ms = std::clamp(f(), 0.0f, 10000.0f);
    } else if (key == "cinematic_ladder_fade_ms") {
        s.cinematic_ladder_fade_ms = std::clamp(f(), 0.0f, 2000.0f);
    } else if (key == "cinematic_ladder_skip") {
        s.cinematic_ladder_skip = value == "1" || value == "true";
    } else if (key == "ladder_skip_on_seen") {
        s.ladder_skip_on_seen = value == "1" || value == "true";
    } else if (key == "lockon_smooth_seen") {
        s.lockon_smooth_seen = value == "1" || value == "true";
    } else if (key == "cinematic_ladder_skip_speed") {
        s.cinematic_ladder_skip_speed = std::clamp(f(), 1.0f, Cinematic::LadderSkipMaxSpeed);
    } else if (key == "cinematic_ladder_combat_exit") {
        s.cinematic_ladder_combat_exit = value == "1" || value == "true";
    } else if (key == "cinematic_ladder_damage_pct") {
        s.cinematic_ladder_damage_pct = std::clamp(f(), 0.0f, 100.0f);
    } else if (!Body::ParseBodySetting(key, value) && !Quick::ParseQuickSetting(key, value) &&
               !Gun::ParseGunSetting(key, value) && !Melee::ParseMeleeSetting(key, value) &&
               !Transform::ParseTransformSetting(key, value) &&
               !PoseGesture::ParsePoseSetting(key, value) && !Whip::ParseWhipSetting(key, value) &&
               !TwoHand::ParseTwoHandSetting(key, value) && !Sound::ParseAudioSetting(key, value) &&
               !Bow::ParseBowSetting(key, value) && !Torch::ParseTorchSetting(key, value) &&
               !Tricks::ParseTrickSetting(key, value) &&
               !BladeSound::ParseBladeSoundSetting(key, value)) {
        LOG_WARNING(Core, "VR: unknown setting '{}'", key);
    }
}

// The neck pivot of a head pose (LOCAL space): physical evasion measures leans from it.
Vec3 NeckPivot(const Pose& head) {
    const auto& q = head.orientation;
    const Evade::Vec3 neck = Evade::NeckFromEye({head.position.x, head.position.y, head.position.z},
                                                q.x, q.y, q.z, q.w);
    return {neck.x, neck.y, neck.z};
}

} // Anonymous namespace

bool LagTestEnabled();

Aa::Mode GetActiveAaMode() {
    return S().aa_transition.Active();
}

Aa::Mode GetRequestedAaMode() {
    return S().aa_transition.Requested();
}

Settings& GetSettings() {
    return S().settings;
}

void LoadingTips::PublishControls() {
    const auto& s = GetSettings();
    const auto& melee = Melee::GetMeleeSettings();
    const bool motion = !s.controls_classic && CurrentPlayStyle() == PlayStyle::Style::Motion;
    const auto& two_hand = TwoHand::GetTwoHandSettings();
    const auto& quick = Quick::GetQuickSettings();
    const bool body = Body::GetBodySettings().body;
    const bool physical_vials = motion && body && s.inject && !s.right_grip_draw &&
                                quick.quick_items && quick.quick_arc;
    const bool pockets = physical_vials && quick.holster_mode != 0;
    controls.store({motion && s.shoulder_switch,
                    motion && melee.physical && melee.visceral && melee.visceral_thrust,
                    melee.visceral_pull, motion, two_hand.enabled && !s.right_grip_draw,
                    two_hand.optimized_controls,
                    pockets || (physical_vials && s.left_scheme == 2 && quick.belt_vial),
                    pockets && quick.shoulder_vial, StabConfigured(s, quick, body), s.loading_tips},
                   std::memory_order_relaxed);
}

int EmptyVialRefillCount() {
    return S().empty_vial_refill.load(std::memory_order_relaxed);
}

int LowBulletRefillCount() {
    return S().low_bullet_refill.load(std::memory_order_relaxed);
}

LampShadowRequest GetLampShadowRequest() {
    return UnpackLampShadowRequest(S().lamp_shadow_request.load(std::memory_order_relaxed));
}

void ApplyLampShadowChoice(std::string_view enabled, std::string_view tier) {
    PublishLampShadowRequest(enabled == "1" || enabled == "true", ParseLampShadowTier(tier));
}

namespace {
std::atomic<bool> g_flat_graphics{false}, g_flat_first_person{false};
}

// The launcher can select base lighting for VR (GTX 1080 / Ti). This only
// affects unset graphics options. Flat mode and VRAM sizing keep their defaults.
static CardTier::Defaults LightingDefaults(u64 card_bytes, bool flat) {
    const char* base = std::getenv("VR_BASE_LIGHTING");
    if (!flat && base && std::string_view(base) == "1")
        return CardTier::For(CardTier::Tier::Base);
    return CardTier::For(CardTier::Of(card_bytes));
}

void ApplyCardDefaults(Settings& settings) {
    const bool flat = g_flat_graphics.load(std::memory_order_relaxed);
    const u64 card_bytes = CardMemoryBytes();
    const auto by_card = LightingDefaults(card_bytes, flat);
    settings.light_shadows = by_card.lamp_shadows;
    settings.light_shadow_tier = CardTier::LampShadowTier(card_bytes); // (Low, Medium from 13.5 GiB)
    settings.fog_banks = by_card.fog_banks;
    settings.moon_shafts = by_card.moon_glow;
    settings.moon_shafts_quality = by_card.moon_glow_quality;
    settings.water_reflections = by_card.water_reflections;
    settings.wet_streets = by_card.wet_streets;
    settings.bounce_light = by_card.bounce_light;
    settings.ambient_occlusion = by_card.ambient_occlusion;
    settings.fog_light = by_card.lamp_glow;
    if (flat) {
        // The flat screen has the whole card (one view, no second eye; the user, 2026-12-08: "in
        // flat shadows can always be high, and higher volumetric fog resolution... But users can
        // still turn those off"): lamp shadows on at High and the fog on, whatever the card's
        // tier; vr.ini's own keys (light_shadows, light_shadow_detail, fog_banks, flat_fine_fog)
        // still win.
        settings.light_shadows = true;
        settings.light_shadow_tier = 2;
        settings.fog_banks = true;
    }
}

namespace {
// Initialize the frame settings before rendering starts. Live requests are queued separately.
void PublishFrameSettings() {
    auto& st = S();
    LoadingTips::PublishControls();
    RollingMistSetting().store(st.settings.rolling_mist, std::memory_order_relaxed);
    const u32 word = PackStereo(st.settings.stereo, st.settings.stereo_mode);
    st.stereo_word.store(word);
    st.stereo_request.store(word);
    st.aa_transition.Initialize(st.settings.aa_mode);
    Graphics::upscale_focus.store(st.settings.upscale_focus, std::memory_order_relaxed);
    GraphicsAsked().store(GraphicsAskedOf(st.settings), std::memory_order_release);
    st.empty_vial_refill.store(st.settings.empty_vial_refill, std::memory_order_relaxed);
    st.low_bullet_refill.store(st.settings.low_bullet_refill, std::memory_order_relaxed);
    PublishLampShadowRequest(st.settings.light_shadows, st.settings.light_shadow_tier);
}
// vr.ini in the user directory, or the file VR_INI names (test runs use their own copy and never
// touch the player's settings).
std::filesystem::path SettingsPath() {
    if (const char* override_path = std::getenv("VR_INI");
        override_path != nullptr && override_path[0] != '\0') {
        return std::filesystem::path{override_path};
    }
    return Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "vr.ini";
}
} // Anonymous namespace

// Arcade mode's gate (core/vr/assist_settings.h ArcadeEligible): at the start, and again when the
// VR page switches Control style (Motion / Buttons) live.
void UpdateArcade(const Settings& s) {
    const bool can = Assists::ArcadeEligible(
        static_cast<PlayStyle::Style>(s.play_style) == PlayStyle::Style::Motion, s.first_person != 0,
        s.controls_classic, g_flat_graphics.load(std::memory_order_relaxed));
    Assists::live.SetArcade(!s.truthful_soulslike, can);
    LOG_INFO(Core, "VR: {}{}{}", Assists::live.OwnArcade() ? "Arcade mode" : "Soulslike Experience",
             !s.truthful_soulslike && !can ? " (Arcade is first person with motion controls only)"
                                           : "",
             Assists::live.HostArcade() >= 0
                 ? fmt::format("; we play {} (the host's word)",
                               Assists::live.Arcade() ? "Arcade" : "Soulslike Experience")
                 : std::string{});
}

// play_style (core/vr/play_style.h): a gamepad style's settings over the file's, never saved
// (vr.ini keeps the player's own: back on Motion they are as they were). Both flat
// views use the same rules, whether there is a vr.ini to read or not.
static void ApplySessionStyle(Settings& loaded) {
    if (FlatFirstPerson()) {
        loaded.play_style = static_cast<s32>(PlayStyle::Style::PadFirst); // whatever the headset plays
    }
    S().play_style_live.store(true, std::memory_order_release);
    if (const auto style = static_cast<PlayStyle::Style>(loaded.play_style);
        style != PlayStyle::Style::Motion) {
        int count = 0;
        PlayStyle::ForEach(style, [&](std::string_view key, std::string_view value) {
            if (key == "lamp_travel") {
                // (The headset's only; the flat screen keeps the player's own: lamp_channel.h.)
                Lamps::SetStyleOff(value == "0");
                ++count;
                return;
            }
            try {
                ParseSettingsLine(loaded, std::string{key}, std::string{value});
                ++count;
            } catch (const std::exception& e) {
                LOG_WARNING(Core, "VR: play style {}: {}={} refused ({})", PlayStyle::Name(style),
                            key, value, e.what());
            }
        });
        LOG_INFO(Core, "VR: play style {}: {} settings set for it (vr.ini keeps yours)",
                 PlayStyle::Name(style), count);
    }
    if (FlatFirstPerson()) {
        // One view, no head to lean, roll or turn the picture with, and no presenter to warp it.
        for (const auto& [key, value] : FlatLook::Forced) {
            ParseSettingsLine(loaded, std::string{key}, std::string{value});
        }
        for (const auto& [key, value] : FlatLook::GameplayRules) {
            ParseSettingsLine(loaded, std::string{key}, std::string{value});
        }
        loaded.vfov_deg =
            2.0f * std::atan(std::tan(0.5f * loaded.flat_fp_fov * DegToRad) * 9.0f / 16.0f) / DegToRad;
    }
}

void LoadSettings() {
    const auto path = SettingsPath();
    // The new graphics by the card's memory first (card_tier.h): the file's keys then win.
    ApplyCardDefaults(S().settings);
    std::ifstream file{path};
    if (!file) {
        if (FlatFirstPerson()) {
            ApplySessionStyle(S().settings);
        }
        PublishFrameSettings();
        if (std::error_code ec; std::filesystem::exists(path, ec) || ec) {
            // There but unreadable (another program holds it, its permissions): the defaults
            // apply for this session and the player's file is left as it is.
            LOG_WARNING(Core, "VR: cannot read {}; the default settings apply and the file is "
                              "left as it is",
                        Common::FS::PathToUTF8String(path));
            return;
        }
        std::ofstream out{path};
        if (out) {
            const Settings d{};
            out << "# Bloodborne VR settings. Delete this file to restore defaults.\n"
                << "# starting stereo mode (in VR: Menu + left stick left/right steps mono / AER / "
                   "DIBR)\n"
                << "stereo=" << (d.stereo ? 1 : 0) << "\n"
                << "# 2 = depth-based stereo (one centre frame, both eyes every frame), 1 = "
                   "alternate-eye\n"
                << "# (each eye rendered from its own camera position), 0 = clip-space shift\n"
                << "stereo_mode=" << d.stereo_mode << "\n"
                << "# stereo_mode 2: nearer than dibr_knee_m (m) the depth is compressed so "
                   "nothing looks\n"
                << "# nearer than dibr_near_clamp_m (m); 0 = off\n"
                << "dibr_knee_m=" << d.dibr_knee_m << "\n"
                << "dibr_near_clamp_m=" << d.dibr_near_clamp_m << "\n"
                << "# stereo_mode 2 resampling: 1 = sharp (Catmull-Rom), 0 = linear\n"
                << "dibr_quality=" << d.dibr_quality << "\n"
                << "# stereo_mode 2 eye distance multiplier (0 = mono control, for tests)\n"
                << "dibr_baseline_scale=" << d.dibr_baseline_scale << "\n"
                << "# stereo_mode 2 debug: 1 = disocclusion holes green, 2 = also the HUD "
                   "magenta\n"
                << "dibr_debug_holes=" << d.dibr_debug_holes << "\n"
                << "# the one-time switch of an older stereo_mode=1 to 2 already happened\n"
                << "dibr_seen=1\n"
                << "# 1 = first person (camera in the hunter's head), 0 = third person\n"
                << "first_person=" << d.first_person << "\n"
                << "# 1 = left-handed: the world mirrored, the weapon in your left hand (motion "
                   "controls in first person; the next start)\n"
                << "left_handed=" << (d.left_handed ? 1 : 0) << "\n"
                << "fp_eye_height_m=" << d.fp_eye_height_m << "\n"
                << "fp_forward_m=" << d.fp_forward_m << "\n"
                << "fp_near_m=" << d.fp_near_m << "\n"
                << "# looking down, the near clip moves out to this (m; hides the collar under "
                   "your eyes), 0 = off\n"
                << "fp_near_down_m=" << d.fp_near_down_m << "\n"
                << "# the camera this much ahead of the hunter's eyes (m; his body stays behind "
                   "it), always / looking down\n"
                << "fp_ahead_m=" << d.fp_ahead_m << "\n"
                << "fp_ahead_down_m=" << d.fp_ahead_down_m << "\n"
                << "# 1 = the render camera rolls with your head, 0 = level camera\n"
                << "camera_roll=" << (d.camera_roll ? 1 : 0) << "\n"
                << "camera_roll_on_seen=1\n"
                << "# 1 = leaning/crouching moves the game camera (6DoF)\n"
                << "positional=" << (d.positional ? 1 : 0) << "\n"
                << "positional_limit_m=" << d.positional_limit_m << "\n"
                << "# ...and below your recentered head (a duck, leaning or not; 0 = "
                   "positional_limit_m)\n"
                << "positional_limit_down_m=" << d.positional_limit_down_m << "\n"
                << "# standing room-scale walking: start / stop distance (m), maximum walking stick\n"
                << "roomscale_walk=" << (d.roomscale_walk ? 1 : 0) << "\n"
                << "roomscale_start_m=" << d.roomscale_start_m << "\n"
                << "roomscale_stop_m=" << d.roomscale_stop_m << "\n"
                << "roomscale_max_stick=" << d.roomscale_max_stick << "\n"
                << "world_scale=" << d.world_scale << "\n"
                << "ipd_scale=" << d.ipd_scale << "\n"
                << "# eye distance in mm for the game cameras (0 = headset IPD). In VR: hold\n"
                << "# Menu + right stick up/down to change it, Menu + right stick click = reset\n"
                << "ipd_mm=" << d.ipd_mm << "\n"
                << "# 0 = derive the game FOV from the headset\n"
                << "vfov_deg=" << d.vfov_deg << "\n"
                << "# extra game FOV around the headset's; each eye is cropped to the headset FOV\n"
                << "fov_margin_deg=" << d.fov_margin_deg << "\n"
                << "# the game's render looks this many degrees below your head (DIBR with the "
                   "late warp,\n# which undoes it: nothing you see moves), so the late warp's "
                   "room for fast head\n# turns is shared between the top and the bottom of your "
                   "view; 0 = off\n"
                << "render_pitch_bias_deg=" << d.render_pitch_bias_deg << "\n"
                << "# while the bias applies, fov_margin_deg is at least this (a larger one is "
                   "kept)\n"
                << "render_pitch_min_margin_deg=" << d.render_pitch_min_margin_deg << "\n"
                << "# 1 = the game's render camera holds still while your head stays within "
                   "render_steady_deg /\n# _mm of it (standing still: no blinking aliasing), "
                   "follows at once faster than\n# render_steady_follow_deg_s / _mm_s; the late "
                   "warp shows your true head pose (DIBR)\n"
                << "render_steady=" << (d.render_steady ? 1 : 0) << "\n"
                << "# Native angular-only stabilization; position stays live. Experimental.\n"
                << "native_render_steady=" << (d.native_render_steady ? 1 : 0) << "\n"
                << "native_render_steady_deg=" << d.native_render_steady_deg << "\n"
                << "render_steady_deg=" << d.render_steady_deg << "\n"
                << "render_steady_mm=" << d.render_steady_mm << "\n"
                << "render_steady_follow_deg_s=" << d.render_steady_follow_deg_s << "\n"
                << "render_steady_follow_mm_s=" << d.render_steady_follow_mm_s << "\n"
                << "# 1 = standing still the late warp keeps one head pose (within "
                   "late_warp_steady_deg /\n# _mm), the headset turns the eyes to your head "
                   "(no blinking resampling)\n"
                << "late_warp_steady=" << (d.late_warp_steady ? 1 : 0) << "\n"
                << "late_warp_steady_deg=" << d.late_warp_steady_deg << "\n"
                << "late_warp_steady_mm=" << d.late_warp_steady_mm << "\n"
                << "pitch_limit_up_deg=" << d.pitch_limit_up_deg << "\n"
                << "pitch_limit_down_deg=" << d.pitch_limit_down_deg << "\n"
                << "# 0 = smooth turning\n"
                << "snap_turn_deg=" << d.snap_turn_deg.Load() << "\n"
                << "smooth_turn_deg_per_s=" << d.smooth_turn_deg_per_s.Load() << "\n"
                << "pose_lag_frames=" << d.pose_lag_frames << "\n"
                << "camera_stale_ms=" << d.camera_stale_ms << "\n"
                << "# 1 = after a hitch longer than camera_stale_ms the view keeps its heading and "
                   "6DoF\n# centre (a duck through a hitch stays a duck); 0 = taken again from your "
                   "head\n"
                << "camera_gap_resume=" << (d.camera_gap_resume ? 1 : 0) << "\n"
                << "pair_max_age_ms=" << d.pair_max_age_ms << "\n"
                << "screen_distance_m=" << d.screen_distance_m << "\n"
                << "screen_width_m=" << d.screen_width_m << "\n"
                << "pose_prediction_ms=" << d.pose_prediction_ms << "\n"
                << "# headset refresh rate to request in Hz (the highest supported rate at or "
                   "below it); 0 = runtime default\n"
                << "refresh_hz=" << d.refresh_hz << "\n"
                << "# A close first ends OpenXR (the session, the instance) within this many ms "
                   "(0 = not)\n"
                << "xr_exit_teardown_ms=" << d.xr_exit_teardown_ms << "\n"
                << "# 1 = then the process ends at once once the play time, the shader cache, a "
                   "save being\n# written and the log are done (Windows: no DLL detach can hang "
                   "it); 0 = the old exit\n"
                << "xr_exit_terminate=" << (d.xr_exit_terminate ? 1 : 0) << "\n"
                << "# 1 = every headset refresh the stereo view is re-made for where your head "
                   "is then\n# (turning and leaning smooth at the headset's rate); 0 = the game's "
                   "frames as they are\n"
                << "late_warp=" << d.late_warp << "\n"
                << "# 1 = with late_warp, a game frame shown for 2-3 refreshes also moves on with "
                   "your walking\n# and turning in the game (your own body stays put); 0 = head "
                   "motion only\n"
                << "late_warp_motion=" << (d.late_warp_motion.Load() ? 1 : 0) << "\n"
                << "native_turn_warp=" << (d.native_turn_warp.Load() ? 1 : 0) << "\n"
                << "# with late_warp: depth edges that move apart by less than this many pixels "
                   "between the\n# game frame and your view are blended, not stepped (less edge "
                   "crawl); 0 = off\n"
                << "late_warp_edge_blend=" << d.late_warp_edge_blend << "\n"
                << "# 1 = the late warp's eye pass fetches each texel of its sharp filter once "
                   "(the same\n# image, less GPU per refresh)\n"
                << "late_warp_fetch_once=" << (d.late_warp_fetch_once ? 1 : 0) << "\n"
                << "# 1 = after a stutter the newest finished game frame goes up while the GPU "
                   "catches up\n# (no half-second freeze and lurch); 0 = wait for the newest one "
                   "(before)\n"
                << "stereo_adopt_finished=" << d.stereo_adopt_finished << "\n"
                << "# picture quality: anisotropic filtering forced on the game's textures (0 = "
                   "the game's own,\n# 2 / 4 / 8 / 16) and a mip bias for its tiling textures "
                   "(negative = sharper, more shimmer)\n"
                << "texture_aniso=" << d.texture_aniso << "\n"
                << "texture_lod_bias=" << d.texture_lod_bias << "\n"
                << "# the sky panoramas, moons and clouds through a sharper copy made on the "
                   "GPU (1 = up to\n# 4096 wide, 2 = up to 8192 wide, 0 = the game's own "
                   "textures)\n"
                << "sky_detail=" << d.sky_detail << "\n"
                << "# anti-aliasing of the game frame the eyes are made from: smaa (SMAA 1x "
                   "in place of the\n# game's FXAA: crisper edges), fxaa (the game's own), taa "
                   "(temporal AA in the game\n# frame: a sub-pixel jitter and a reprojected "
                   "history, the steadiest edges in motion),\n# off (the game's AA off: the eyes' "
                   "temporal AA alone; vr.ini only)\n"
                << "aa_mode=" << Aa::Name(d.aa_mode) << "\n"
                << "# Distant detail: 0 Performance (the game's distant models), -1 Balanced, -2 "
                   "Quality\n# (full models at any distance); a change in game applies at once\n"
                << "lod_bias=" << d.lod_bias << "\n"
                << "# with aa_mode=taa: the jitter (0 .. 1 = +-half a render pixel), its cycle "
                   "(8 or 16),\n# the current frame's least share (the history's length: 1 / "
                   "it frames), the history's\n# clip box in sigma, the disocclusion test "
                   "(relative 1/z), the stable depth for the\n# DIBR (1 = on), the "
                   "sharpening of the result (0 .. 1), the current frame's filter (sigma\n# in "
                   "render px), the near field (m; 0 = off) and its least current-frame share\n# "
                   "(the weapon and hands), the eyes' TAA weight while it runs (-1 = eye_taa's "
                   "own),\n# the blend's luma weight (0 .. 1), the occluder test (1 = on), "
                   "late_warp_edge_blend and eye_sharpen while it runs (-1 = their own),\n"
                   "# the sharpening's lift below black for dark scenes (0 .. 0.5)\n"
                << "taa_jitter=" << d.taa_jitter << "\n"
                << "taa_phases=" << d.taa_phases << "\n"
                << "taa_alpha_min=" << d.taa_alpha_min << "\n"
                << "taa_clip_gamma=" << d.taa_clip_gamma << "\n"
                << "taa_depth_reject=" << d.taa_depth_reject << "\n"
                << "taa_stable_depth=" << (d.taa_stable_depth ? 1 : 0) << "\n"
                << "taa_sharpen=" << d.taa_sharpen << "\n"
                << "taa_filter_px=" << d.taa_filter_px << "\n"
                << "taa_near_m=" << d.taa_near_m << "\n"
                << "taa_near_alpha=" << d.taa_near_alpha << "\n"
                << "taa_eye_taa=" << d.taa_eye_taa << "\n"
                << "taa_luma_weight=" << d.taa_luma_weight << "\n"
                << "taa_occluder=" << (d.taa_occluder ? 1 : 0) << "\n"
                << "taa_edge_blend=" << d.taa_edge_blend << "\n"
                << "taa_eye_sharpen=" << d.taa_eye_sharpen << "\n"
                << "dibr_upscale_sharpen=" << d.dibr_upscale_sharpen << "\n"
                << "taa_sharpen_lift=" << d.taa_sharpen_lift << "\n"
                << "# the eyes enlarged with FSR 1 before the headset: auto (the runtime's "
                   "recommended size\n# = the Link app's render resolution), panel (to the "
                   "headset's own panel, Quest 3\n# 2064x2208 per eye, whatever the Link app's "
                   "render resolution), 1 = off, 1.1 .. 2 =\n# factor; then sharpened 0 (off) .. "
                   "1\n"
                << "eye_size="
                << (d.eye_size == EyeSize::Panel  ? std::string{"panel"}
                    : d.eye_size == EyeSize::Auto ? std::string{"auto"}
                                                  : fmt::format("{}", d.eye_upscale))
                << "\n"
                << "eye_sharpen=" << d.eye_sharpen << "\n"
                << "color_contrast=0\ncolor_saturation=0\ncolor_gamma=0\n"
                << "# with eye_size=auto: the eyes enlarged at least this much (never past the "
                   "panel), so a\n# large render still gets FSR's upscale, not only sharpening "
                   "(1 = off, 1 .. 2)\n"
                << "eye_size_min_factor=" << d.eye_size_min_factor << "\n"
                << "# the eyes' temporal anti-aliasing while you look around: how much of the "
                   "previous\n# refreshes each one keeps (0 = off, 0.5 .. 0.9)\n"
                << "eye_taa=" << d.eye_taa << "\n"
                << "# DIBR only: -1 = the DIBR default (0.25, never above eye_taa), 0 disables, 0..0.9 blends history\n"
                << "dibr_eye_taa=" << d.dibr_eye_taa << "\n"
                << "# with eye_taa: 1 = it also follows the game camera (walking, smooth turns), "
                   "0 = only\n# while the world stands still\n"
                << "eye_taa_follow=" << (d.eye_taa_follow ? 1 : 0) << "\n"
                << "# with eye_taa_follow, while the world moves: a history sample nearer than "
                   "the surface is\n# dropped above this parallax (eye px per refresh), and depth "
                   "edges keep at most\n# eye_taa_edge_cap of history (1 = no cap)\n"
                << "eye_taa_gate_px=" << d.eye_taa_gate_px << "\n"
                << "eye_taa_edge_cap=" << d.eye_taa_edge_cap << "\n"
                << "# with eye_taa: each game frame a sub-pixel step off, so still views smooth "
                   "out too\n# (0 = off, 1 = +-half a render pixel)\n"
                << "eye_taa_jitter=" << d.eye_taa_jitter << "\n"
                << "# the game frame's GPU work goes to the GPU every this many ms of the frame "
                   "(the late\n# warp then never waits behind a whole frame); 0 = all at the "
                   "flip\n"
                << "gpu_submit_ms=" << d.gpu_submit_ms << "\n"
                << "# GPU batching: 1 = the graphics card gets fewer, larger batches of work (a "
                   "little more\n# FPS, the same picture; only on processors with 12 or more "
                   "threads), 0 = off; applies at\n# the next start\n"
                << "gpu_batching=" << (d.gpu_batching ? 1 : 0) << "\n"
                << "# command-processor shortcuts, the image is the same (1 = on, 0 = off): the "
                   "pipeline\n# cache remembers each program's permutation for the same inputs, "
                   "the render\n# targets' descriptions by their registers, each shader's "
                   "texture bindings\n# by their T#s, and the copy shader's buffers while their "
                   "pages are unchanged\n"
                << "perf_spec_memo=" << (d.perf_spec_memo ? 1 : 0) << "\n"
                << "perf_rt_memo=" << (d.perf_rt_memo ? 1 : 0) << "\n"
                << "perf_bind_memo=" << (d.perf_bind_memo ? 1 : 0) << "\n"
                << "perf_copy_memo=" << (d.perf_copy_memo ? 1 : 0) << "\n"
                << "# GPU shortcuts, the image is the same (1 = on, 0 = off): a game image read "
                   "through a\n# buffer is copied into it again only after a write; the depth "
                   "target keeps one\n# view and layout when the game toggles depth writes\n"
                << "perf_resync_memo=" << (d.perf_resync_memo ? 1 : 0) << "\n"
                << "perf_depth_one_layout=" << (d.perf_depth_one_layout ? 1 : 0) << "\n"
                << "# the desktop window while the headset shows the game: present every Nth "
                   "frame (1 = every\n# frame, 2 = 30 Hz, 0 = none), showing the right or left "
                   "eye (right, left) or the flat\n# game frame (game)\n"
                << "desktop_mirror=" << d.desktop_mirror << "\n"
                << "desktop_mirror_view="
                << DesktopMirror::ViewName(static_cast<DesktopMirror::View>(d.desktop_mirror_view))
                << "\n"
                << "# the wide view (desktop_mirror_view=wide): where the two eyes join, the "
                   "distance (m) at which\n# they line up (near things repeat at the join; 0 = "
                   "infinity)\n"
                << "desktop_mirror_join_m=" << d.desktop_mirror_join_m << "\n"
                << "# 1 = the eyes go to the headset with their depth, so it can correct head "
                   "movement\n# too (positional timewarp; untested on Link: try it); 0 = "
                   "rotation only\n"
                << "xr_depth=" << (d.xr_depth ? 1 : 0) << "\n"
                << "# game frame rate cap for an even cadence on the headset: auto (the headset's "
                   "rate while\n# the PC holds it, else half of it; 72 Hz: none), off (the game's "
                   "own 60), or fps\n"
                << "frame_cap="
                << (d.frame_cap < 0    ? std::string{"auto"}
                    : d.frame_cap == 0 ? std::string{"off"}
                                       : std::to_string(d.frame_cap))
                << "\n"
                << "# 1 = the game's timing by hooks in its code (each frame's real time; read at "
                   "start); 0 = the\n# 60 FPS++ patch instead. game_fps = the game's highest "
                   "frame rate (0 = the headset's)\n"
                << "frame_hooks=" << (d.frame_hooks ? 1 : 0) << "\n"
                << "frame_hooks_seen=1\n"
                << "game_fps=" << d.game_fps << "\n"
                << "# the shortest loading screen after a death, in seconds (0 .. 12; the game's "
                   "own is 12, for the PS4's disk)\n"
                << "respawn_wait_s=" << d.respawn_wait_s << "\n"
                << "# 1 = NVIDIA: the driver keeps GPU clocks up for this executable (Prefer "
                   "maximum\n# performance; a mode you chose in the NVIDIA Control Panel is kept); "
                   "0 = takes it back\n"
                << "nvidia_max_power=" << (d.nvidia_max_power ? 1 : 0) << "\n"
                << "# swing the right controller to attack\n"
                << "gestures=" << (d.gestures ? 1 : 0) << "\n"
                << "# big swing = heavy attack: start wound up (blade behind your head or "
                   "shoulder, or raised\n"
                << "# high / arm out wide - a soft click tells you) and sweep through a large "
                   "arc. 0 = every swing is light\n"
                << "heavy_arc=" << (d.heavy_arc ? 1 : 0) << "\n"
                << "# blade sweep in degrees for a heavy (seated uses 85%)\n"
                << "heavy_arc_deg=" << d.heavy_arc_deg << "\n"
                << "# a rigid weapon's heavy also takes hand speed, each weapon its own: this times "
                   "them (1 = as they are, 0 = off: 2.5 m/s for all)\n"
                << "heavy_speed_scale=" << d.heavy_speed_scale << "\n"
                << "# the right trigger's heavy still takes a real swing: the hand speed in m/s "
                   "it needs, slower it is a light (0 = off: any swing)\n"
                << "trigger_heavy_speed=" << d.trigger_heavy_speed << "\n"
                << "# how far back the blade must start (degrees from pointing forward) to count "
                   "as wound up\n"
                << "heavy_windup_deg=" << d.heavy_windup_deg << "\n"
                << "heavy_130_seen=1\n"
                << "# 1 = playing seated (smaller heavy arc and wind-up)\n"
                << "seated=" << (d.seated ? 1 : 0) << "\n"
                << "# 1 = soft click when the weapon is wound up for a heavy\n"
                << "heavy_ready_tick=" << (d.heavy_ready_tick ? 1 : 0) << "\n"
                << "# blade angle relative to the controller grip; adjust if wind-ups are "
                   "misread\n"
                << "blade_pitch_deg=" << d.blade_pitch_deg << "\n"
                << "# overhead swings: a wind-up looped into its chop splits where the blade "
                   "turns back toward\n# the front by this many degrees (0 = off)\n"
                << "swing_windup_turn_deg=" << d.swing_windup_turn_deg << "\n"
                << "# a stroke whose blade comes this many degrees closer to the front is never a "
                   "wind-up (0 = off)\n"
                << "swing_toward_front_deg=" << d.swing_toward_front_deg << "\n"
                << "# 1 = a stroke ignored as a wind-up may still become the chop while it lasts\n"
                << "swing_windup_rejudge=" << (d.swing_windup_rejudge ? 1 : 0) << "\n"
                << "# a stroke is a wind-up (never an attack) when its blade went this share of "
                   "the way up, back or\n# out wide (0.5 = stricter; the Amygdalan Arm +0.1; the "
                   "whips have none)\n"
                << "swing_windup_share=" << d.swing_windup_share << "\n"
                << "# the weapon hand turns swings off at your face only once slower than this "
                   "(m/s) there;\n# a swing passing your face is not touching the headset (0 = "
                   "any speed)\n"
                << "swing_face_enter_speed=" << d.swing_face_enter_speed << "\n"
                << "# motion = swing the right controller to attack; classic = buttons only.\n"
                << "# Hold both stick clicks for 1 s to switch in game.\n"
                << "controls=" << (d.controls_classic ? "classic" : "motion") << "\n"
                << "# holding the left Menu button (0.7 s): recenter = recenter the view (where "
                   "you face becomes\n# forward, your head the neutral position); screen = "
                   "toggle the virtual screen (the old\n# binding). Tab on the keyboard toggles "
                   "the virtual screen either way\n"
                << "menu_hold=" << (d.menu_hold_screen ? "screen" : "recenter") << "\n"
                << "# Y as the menu button (motion layout, left_scheme=2), wherever Menu would "
                   "be: a Y tap opens\n# the game's menu, Y held 0.7 s recenters the view, held "
                   "2.5 s on a flat screen brings VR\n# back (hold Y + B stays the gestures; in "
                   "the game's menus B alone goes back). auto = only\n# where the runtime owns "
                   "the Menu button (SteamVR: its dashboard); on (1, true, yes) =\n# everywhere; "
                   "off (0, false, no) = never (Y's tap is the quick-item arc, Menu the menu)\n"
                << "y_menu=" << VR::YMenu::SettingName(d.y_menu) << "\n"
                << "# 1 = the VR tile in the game's Options grid (right of System) opens the VR "
                   "settings page;\n# 0 = the game's own grid, nothing patched\n"
                << "vr_menu=" << d.vr_menu << "\n"
                << "# motion: transform = the right grip transforms the weapon (L1) and swings "
                   "attack on their own;\n"
                << "# draw = the old clutch (hold the right grip to swing, the left grip "
                   "transforms)\n"
                << "right_grip=" << (d.right_grip_draw ? "draw" : "transform") << "\n"
                << "# right_grip=draw: 1 = a quick right-grip tap toggles the drawn weapon\n"
                << "sticky_grip=" << (d.sticky_grip ? 1 : 0) << "\n"
                << "# the left hand: 2 = the stick click sprints (A leaps while sprinting), the "
                   "left grip opens the\n# quick items, the trigger takes / throws on its release "
                   "/ uses, the grip at the left hip draws a\n# Blood Vial, Y's tap is the arc and "
                   "held Y the modifier; 1 = the old one: Y opens the quick items,\n# the grip "
                   "takes, the trigger uses, the stick click's tap opens them\n"
                << "left_scheme=" << d.left_scheme << "\n"
                << "# swing = right trigger tap / + swing = heavy, hold = charge; button = R2\n"
                << "heavy=" << (d.heavy_button ? "button" : "swing") << "\n"
                << "# X arms a Blood Vial in the left hand; touch your right wrist or stab your "
                   "thigh/belly\n"
                << "# to inject it at once (no animation). 0 = X is the normal vial button\n"
                << "inject=" << (d.inject ? 1 : 0) << "\n"
                << "# with inject=1 and left_scheme=2: fan = X opens the quick-item fan (as Y's "
                   "tap); vial = X arms a Blood Vial\n"
                << "x_button=" << (d.x_fan ? "fan" : "vial") << "\n"
                << "# 1 = allow injecting at full HP (the vial is wasted, as in the game)\n"
                << "inject_full_hp=" << (d.inject_full_hp ? 1 : 0) << "\n"
                << "# an armed vial disarms itself after this long (s); X disarms it any time, "
                   "0 = never\n"
                << "vial_timeout_s=" << d.vial_timeout_s << "\n"
                << "# the Blood Vial's stab zones (right arm, body, lap): how far they reach "
                   "beyond you, 0.5 .. 2\n"
                << "vial_zone_scale=" << d.vial_zone_scale << "\n"
                << "# 3D objects drawn on top of the game: the armed vial in your left hand, the "
                   "controllers\n"
                << "# (virtual screen, menus), ghost hands, the gun laser. 0 = none of them\n"
                << "overlay=" << (d.overlay ? 1 : 0) << "\n"
                << "# their image size (0.5 .. 1 of the headset's recommended size) and "
                   "anti-aliasing samples\n"
                << "overlay_scale=" << d.overlay_scale << "\n"
                << "overlay_msaa=" << d.overlay_msaa << "\n"
                << "overlay_brightness=" << d.overlay_brightness << "\n"
                << "# 1 = the armed Blood Vial is shown in your left hand\n"
                << "vial_visual=" << (d.vial_visual ? 1 : 0) << "\n"
                << "# where the vial sits in the left hand: offset in mm and rotation in degrees "
                   "(x,y,z)\n"
                << "vial_offset_mm=" << d.vial_offset_mm[0] << "," << d.vial_offset_mm[1] << ","
                << d.vial_offset_mm[2] << "\n"
                << "vial_rot_deg=" << d.vial_rot_deg[0] << "," << d.vial_rot_deg[1] << ","
                << d.vial_rot_deg[2] << "\n"
                << "# 1 = the hunter's fingers hide the vial where they wrap it\n"
                << "vial_holdout=" << (d.vial_holdout ? 1 : 0) << "\n"
                << "# game = the armed vial is the game's own, in the hunter's left hand (it\n"
                << "# follows his hand, his fingers hide it); overlay = a vial at your controller\n"
                << "vial_in_hand=" << (d.vial_in_hand_game ? "game" : "overlay") << "\n"
                << "# while the game's vial shows: 0 = keep the left weapon, 1 = hide it, 2 = hide "
                   "all its parts\n"
                << "vial_hide_left=" << d.vial_hide_left << "\n"
                << "# 1 = no vial during two-handed attacks\n"
                << "vial_hide_two_handed=" << (d.vial_hide_two_handed ? 1 : 0) << "\n"
                << "# the game's vial stays this long (s) after a stab\n"
                << "vial_inject_hold_s=" << d.vial_inject_hold_s << "\n"
                << "# a healed stab: fixed hand pause in milliseconds, independent of frame rate; "
                   "0 = off, followed by vial_inject_release_ms of easing; both = both hands, "
                   "vial = only the vial's\n"
                << "vial_inject_hold_ms=" << d.vial_inject_hold_ms << "\n"
                << "vial_inject_hold_hands=" << (d.vial_inject_hold_both ? "both" : "vial") << "\n"
                << "vial_inject_release_ms=" << d.vial_inject_release_ms << "\n"
                << "# a healed stab: 1 = the vial in his hand empties (its blood drops over "
                   "vial_inject_drain_ms, 50 .. 1000), then it goes away; 0 = it stays full\n"
                << "vial_inject_drain=" << (d.vial_inject_drain ? 1 : 0) << "\n"
                << "vial_inject_drain_ms=" << d.vial_inject_drain_ms << "\n"
                << "# then the empty vial stays this long (ms, 0 .. 1000) before it is put away\n"
                << "vial_inject_empty_ms=" << d.vial_inject_empty_ms << "\n"
                << "# 1 = a thin steel needle on the stabbing end of the vial in his hand (visual "
                   "only); 0 = none\n"
                << "vial_needle=" << (d.vial_needle ? 1 : 0) << "\n"
                << "# DIBR: 1 = the game's vial is given the depth of the hand (its glass has "
                   "none)\n"
                << "vial_dibr_proxy=" << (d.vial_dibr_proxy ? 1 : 0) << "\n"
                << "# controller models: 0 = never, 1 = on the virtual screen and in menus, 2 = "
                   "always\n"
                << "controller_models=" << d.controller_models << "\n"
                << "# 1 = a laser from the gun hand while you raise it to aim\n"
                << "laser=" << (d.laser ? 1 : 0) << "\n"
                << "# 1 = axes on both controllers (to check that the models sit in your hands)\n"
                << "overlay_debug=" << (d.overlay_debug ? 1 : 0) << "\n"
                << "# 1 = a soft green glow at the edges of the view whenever an item heals you\n"
                << "heal_vignette=" << (d.heal_vignette ? 1 : 0) << "\n"
                << "# its opacity at the edge of the view (0 .. 1) and colour (r,g,b 0 .. 1)\n"
                << "heal_vignette_strength=" << d.heal_vignette_strength << "\n"
                << "heal_vignette_color=" << d.heal_vignette_color[0] << ","
                << d.heal_vignette_color[1] << "," << d.heal_vignette_color[2] << "\n"
                << "# 1 = a blue glow at the edge of the view, on the side you leaned or ducked "
                   "to, while that dodge protects you (0: only the split Blade of Mercy and "
                   "Rakuyo show it; the dodge's sound always plays)\n"
                << "dodge_glow=" << (d.dodge_glow ? 1 : 0) << "\n"
                << "# 1 = a small red flash at the edges of the view when a hit takes HP\n"
                << "hit_vignette=" << (d.hit_vignette ? 1 : 0) << "\n"
                << "# its opacity at the edge of the view (0 .. 1) and colour (r,g,b 0 .. 1)\n"
                << "hit_vignette_strength=" << d.hit_vignette_strength << "\n"
                << "hit_vignette_color=" << d.hit_vignette_color[0] << ","
                << d.hit_vignette_color[1] << "," << d.hit_vignette_color[2] << "\n"
                << "# how long the red flash takes to fade out (ms)\n"
                << "hit_vignette_fade_ms=" << d.hit_vignette_fade_ms << "\n"
                << "# where the red starts: clear inside this share of the view from its centre, "
                   "full at the\n# edge (0.3 .. 0.95; 0.464 = the wider red before 2026-10-09, "
                   "larger = a thinner rim)\n"
                << "hit_vignette_inner=" << d.hit_vignette_inner << "\n"
                << "# 1 = the red flash shows on the edge toward where the blow came from (ahead = "
                   "top, behind = bottom)\n"
                << "hit_vignette_directional=" << (d.hit_vignette_directional ? 1 : 0) << "\n"
                << "# 1 = the vignettes are drawn into the eyes by the late warp (no extra "
                   "full-view layer\n# for the headset to blend); 0 = on the VR overlay's layer\n"
                << "vignette_in_warp=" << (d.vignette_in_warp ? 1 : 0) << "\n"
                << "# 1 = the controller on the side the blow came from vibrates stronger\n"
                << "hit_haptics_directional=" << (d.hit_haptics_directional ? 1 : 0) << "\n"
                << "# 1 = the edges of the view darken while a blow staggers or knocks the hunter "
                   "down (dizzy),\n# clearing as you can act again\n"
                << "stagger_vignette=" << (d.stagger_vignette ? 1 : 0) << "\n"
                << "# its darkness (1 = 0.55 at the edge for a stagger, 0.75 for a knockdown; 0 .. "
                   "1.5)\n"
                << "stagger_vignette_strength=" << d.stagger_vignette_strength << "\n"
                << "# a clearing fades to a faint rest at once and holds it this long (ms), so a "
                   "blow that staggers\n# again inside it reads as one daze (no flashing clear and "
                   "dark); 0 = the full fade at once\n"
                << "stagger_vignette_merge_ms=" << d.stagger_vignette_merge_ms << "\n"
                << "# 1 = the stagger vignette and the red hit flash fitted to what the headset "
                   "shows (darker:\n# 0.75 / 0.9 at the visible edge); 0 = the old fixed "
                   "degrees (mostly beyond a Quest 3's view)\n"
                << "stagger_vignette_fit=" << (d.stagger_vignette_fit ? 1 : 0) << "\n"
                << "hit_vignette_fit=" << (d.hit_vignette_fit ? 1 : 0) << "\n"
                << "# a stagger's first moment is darker for this long (ms; 0 = none)\n"
                << "stagger_vignette_dip_ms=" << d.stagger_vignette_dip_ms << "\n"
                << "# the red hit flash over the stagger's black keeps this share at full "
                   "darkness (thinner,\n# gone within 220 ms: a black tunnel, the blow's side a "
                   "brief red rim); 1 = as before\n"
                << "stagger_vignette_red=" << d.stagger_vignette_red << "\n"
                << "# the red hit flash held while a hit's stagger refuses your swings, gone as "
                   "the game takes\n# attacks again: 1 = a light stagger red, a heavy one black "
                   "with a red rim; 2 = every\n# stagger red (black only for knockdowns); 0 = "
                   "off (the black tunnel, a brief red flash)\n"
                << "hitstun_vignette=" << d.hitstun_vignette << "\n"
                << "# the held red's opacity (1 = the hit flash's own peak; 0 .. 1.5)\n"
                << "hitstun_vignette_strength=" << d.hitstun_vignette_strength << "\n"
                << "# the hunter's hit staggers end this much sooner (ms; played faster from "
                   "their start;\n# 0 = the game's)\n"
                << "stagger_shorten_ms=" << d.stagger_shorten_ms << "\n"
                << "# immersive vitals: wrist = the Blood Gauge on the left wrist (HP, rally, "
                   "stamina, bullets),\n# the game's HP cluster only when you look down; "
                   "classic = the game's HUD as before\n"
                << "shoulder_switch=" << d.shoulder_switch << "\n"
                << "health_color=" << d.health_color << "\n"
                << "stamina_color=" << d.stamina_color << "\n"
                << "health_color_strength=" << d.health_color_strength << "\n"
                << "stamina_color_strength=" << d.stamina_color_strength << "\n"
                << "# a visceral's rip (a parry riposte, a backstab): a short burst of black / "
                   "blood red / white\n# with black ink lines over the eyes (0 = off)\n"
                << "riposte_style=" << d.riposte_style << "\n"
                << "# A Call Beyond: the seconds the world's colour takes to come back once its "
                   "first star flies (0.4 of\n# it for a gathering let go; 0 = at once)\n"
                << "call_beyond_fade_s=" << d.call_beyond_fade_s << "\n"
                << "# ... how bright the gathered world goes, pale and luminous (0 = plain gray, "
                   "up to 2)\n"
                << "call_beyond_bright=" << d.call_beyond_bright << "\n"
                << "# ... how bright it flares once raised, icy blue (0 = no flare, up to 8)\n"
                << "call_beyond_flash=" << d.call_beyond_flash << "\n"
                << "# the pointed Blacksky Eye's shot this many degrees under the controller's aim "
                   "(negative = over)\n"
                << "blacksky_aim_down_deg=" << d.blacksky_aim_down_deg << "\n"
                << "hud_vitals=" << (d.hud_vitals == 0 ? "classic" : "wrist") << "\n"
                << "# the gauge: size, centre up the forearm from the wrist (m), stand-off above "
                   "the measured\n# sleeve (m), depth pull (m: the sleeve never hides it)\n"
                << "vitals_gauge_scale=" << d.vitals_gauge_scale << "\n"
                << "vitals_gauge_from_wrist_m=" << d.vitals_gauge_from_wrist_m << "\n"
                << "vitals_gauge_standoff_m=" << d.vitals_gauge_standoff_m << "\n"
                << "vitals_gauge_pull_m=" << d.vitals_gauge_pull_m << "\n"
                << "# low HP (wrist): a heartbeat in the left controller below vitals_low_hp of "
                   "max HP (quiet\n# vitals_heartbeat_mute_s after the last HP lost) and the "
                   "edges of the view darkening below 60%\n"
                << "vitals_heartbeat=" << (d.vitals_heartbeat ? 1 : 0) << "\n"
                << "vitals_low_hp=" << d.vitals_low_hp << "\n"
                << "vitals_heartbeat_mute_s=" << d.vitals_heartbeat_mute_s << "\n"
                << "vitals_heartbeat_gain=" << d.vitals_heartbeat_gain << "\n"
                << "vitals_edge=" << (d.vitals_edge ? 1 : 0) << "\n"
                << "vitals_edge_strength=" << d.vitals_edge_strength << "\n"
                << "haptic_gain=" << d.haptic_gain << "\n"
                << "# the weakest vibration tick (0 .. 0.8) and the shortest one (ms)\n"
                << "haptic_floor=" << d.haptic_floor << "\n"
                << "haptic_min_ms=" << d.haptic_min_ms << "\n"
                << "# 1 = a test buzz (left, then right controller) when gameplay starts\n"
                << "haptic_startup_test=" << (d.haptic_startup_test ? 1 : 0) << "\n"
                << "# combat vibration strengths (0 = none .. 1.5): a melee hit's impact, the "
                   "knock when you are hit, a bullet / a thrown item hitting, the injection\n"
                << "haptic_melee_hit=" << d.haptic_melee_hit << "\n"
                << "# a landed melee hit: full strength this long (ms, 0 = the old short crack); "
                   "1 = a heavy hit adds a second blow (the crunch)\n"
                << "haptic_melee_hit_ms=" << d.haptic_melee_hit_ms << "\n"
                << "haptic_melee_crunch=" << (d.haptic_melee_crunch ? 1 : 0) << "\n"
                << "haptic_hit_taken=" << d.haptic_hit_taken << "\n"
                << "haptic_gun_hit=" << d.haptic_gun_hit << "\n"
                << "haptic_throw_hit=" << d.haptic_throw_hit << "\n"
                << "haptic_inject=" << d.haptic_inject << "\n"
                << "# the game's own rumble for a blow on you x this (0 .. 1; 1 = as the game "
                   "sends it)\n"
                << "haptic_hit_rumble=" << d.haptic_hit_rumble << "\n"
                << "# HUD and menus become a panel of this size (0.0625 .. 1) at this depth\n"
                << "hud_scale=" << d.hud_scale << "\n"
                << "# in-game menus (inventory, notes, shops): menu controls (both sticks, A/X "
                   "confirm,\n"
                << "# B/Y back) while a menu is open\n"
                << "menu_mode=" << (d.menu_mode ? 1 : 0) << "\n"
                << "# 1 = menus on a sharp panel fixed where you looked when they opened (the "
                   "world around it\n"
                << "# frozen and dimmed); 0 = menus on the HUD panel at menu_hud_scale\n"
                << "menu_panel=" << (d.menu_panel ? 1 : 0) << "\n"
                << "# panel width in degrees, distance (m), brightness of the world around it (1 = "
                   "no dim)\n"
                << "menu_width_deg=" << d.menu_width_deg << "\n"
                << "menu_distance_m=" << d.menu_distance_m << "\n"
                << "menu_dim=" << d.menu_dim << "\n"
                << "# 1 = curved panel (same text size at the edges)\n"
                << "menu_curved=" << (d.menu_curved ? 1 : 0) << "\n"
                << "# looking this far (deg) away from the panel for 1 s brings it to you (0 = "
                   "never)\n"
                << "menu_follow_deg=" << d.menu_follow_deg << "\n"
                << "# small dialogs in the middle of the screen (the game's OK boxes) are shown "
                   "this much\n"
                << "# larger on the panel (1 = the same size as menus)\n"
                << "menu_dialog_zoom=" << d.menu_dialog_zoom << "\n"
                << "# the menus that are such dialogs (names from the log's 'VR menu: opening' "
                   "lines, comma-separated)\n"
                << "menu_zoom_menus=" << d.menu_zoom_menus << "\n"
                << "menu_hud_scale=" << d.menu_hud_scale << "\n"
                << "hud_depth_m=" << d.hud_depth_m << "\n"
                << "# the game's UI on its own layers, sharp over the live stereo world: menus "
                   "on a canvas fixed\n"
                << "# where you looked, the HUD on a band low in the view (hud_scale then no "
                   "longer applies to it).\n"
                << "# 0 = off (the HUD panel above, menus on the frozen panel), 1 = on, 2 = check "
                   "only\n"
                << "ui_compose=eyes\n"
                << "overlay_compose=eyes\n"
                << "ui_layer=" << d.ui_layer << "\n"
                << "# where menus go: layer (the UI layer's canvas), frozen (the menu panel over a "
                   "frozen,\n"
                << "# dimmed world), hud (the HUD panel)\n"
                << "menu_present=layer\n"
                << "# menu canvas distance (m) and width (deg; text = width / 80 deg), small "
                   "dialogs' text size (deg)\n"
                << "ui_menu_distance_m=" << d.ui_menu_distance_m << "\n"
                << "ui_menu_width_deg=" << d.ui_menu_width_deg << "\n"
                << "ui_dialog_em_deg=" << d.ui_dialog_em_deg << "\n"
                << "# small dialogs and notes: the box at most this wide (deg; 0 = no cap)\n"
                << "ui_dialog_max_deg=" << d.ui_dialog_max_deg << "\n"
                << "# 1 = full menus cropped to their content and shown as large as fits (the "
                   "dialogs' text size\n"
                << "# at most, never smaller than the whole menu; when > 0 at most this wide and "
                   "tall, deg); 0 = the\n# whole menu\n"
                << "ui_menu_fit=" << (d.ui_menu_fit ? 1 : 0) << "\n"
                << "ui_menu_max_width_deg=" << d.ui_menu_max_width_deg << "\n"
                << "ui_menu_max_height_deg=" << d.ui_menu_max_height_deg << "\n"
                << "# 0 = a screen-wide dim over a menu (the shop's quantity box, a fade) does "
                   "not grow its crop; 1 = it does (the old way)\n"
                << "ui_menu_fit_screen_wide=" << (d.ui_menu_fit_screen_wide ? 1 : 0) << "\n"
                << "# 1 = a page over the whole screen (Status from the Options grid) grows "
                   "the crop; 0 = kept like a dim\n"
                << "ui_menu_page=" << (d.ui_menu_page ? 1 : 0) << "\n"
                << "# 1 = a menu's new page is shown at its size and place at once; 0 = eased "
                   "(zooms into place)\n"
                << "ui_menu_snap=" << (d.ui_menu_snap ? 1 : 0) << "\n"
                << "# the headstone's travel list: this many degrees below (-) where you look "
                   "(its entries are at the top of a tall panel); 0 = centred\n"
                << "ui_travel_pitch_deg=" << d.ui_travel_pitch_deg << "\n"
                << "# every menu, dialog and note keeps its corners within this many degrees of "
                   "its centre\n"
                << "# (across / up and down): inside the view both eyes share, with a margin\n"
                << "ui_menu_corner_yaw_deg=" << d.ui_menu_corner_yaw_deg << "\n"
                << "ui_menu_corner_pitch_deg=" << d.ui_menu_corner_pitch_deg << "\n"
                << "# 1 = curved canvas and HUD band\n"
                << "ui_curved=" << (d.ui_curved ? 1 : 0) << "\n"
                << "# HUD: belt (HP, items, echoes, prompts as pieces of their own) or game "
                   "(where the game\n"
                << "# draws it, at hud_scale)\n"
                << "ui_hud_layout=belt\n"
                << "# the belt is fixed to: view (HP and items in the view's lower-left corner, "
                   "echoes lower\n"
                << "# right, prompts lower middle, as on the flat screen) or band (a band that "
                   "follows your\n"
                << "# head lazily)\n"
                << "ui_hud_anchor=view\n"
                << "# view: the HUD's outer edges this far left / right of the view's centre and "
                   "its rows this\n"
                << "# far below (-) it (deg)\n"
                << "ui_hud_corner_yaw_deg=" << d.ui_hud_corner_yaw_deg << "\n"
                << "ui_hud_corner_pitch_deg=" << d.ui_hud_corner_pitch_deg << "\n"
                << "# HUD distance (m), size (deg per 1080p pixel: 0.042 = text 1 deg), height (+ "
                   "= up, deg)\n"
                << "ui_hud_distance_m=" << d.ui_hud_distance_m << "\n"
                << "# Subtitles, prompts and item pickups this much further than the HUD (m)\n"
                << "ui_lower_push_m=" << d.ui_lower_push_m << "\n"
                << "ui_hud_scale_deg=" << d.ui_hud_scale_deg << "\n"
                << "ui_hud_pitch_deg=" << d.ui_hud_pitch_deg << "\n"
                << "# band: it follows your head beyond these angles (deg: sideways, up, down) "
                   "with this time\n# constant (ms)\n"
                << "ui_hud_follow_deg=" << d.ui_hud_follow_deg << "\n"
                << "ui_hud_follow_pitch_deg=" << d.ui_hud_follow_pitch_deg << "\n"
                << "ui_hud_follow_pitch_down_deg=" << d.ui_hud_follow_pitch_down_deg << "\n"
                << "ui_hud_follow_ms=" << d.ui_hud_follow_ms << "\n"
                << "# 1 = a HUD piece fades while a hand, the arm or the weapon is in front of "
                   "it\n"
                << "ui_hand_fade=" << (d.ui_hand_fade ? 1 : 0) << "\n"
                << "# ... to this opacity when only the blade is in front of it\n"
                << "ui_hud_blade_alpha=" << d.ui_hud_blade_alpha << "\n"
                << "# ... but the action prompts, pickups and subtitles never below this for "
                   "your hands, arms or body\n# (1 = they do not fade for them; the blade "
                   "and the gun still fade them)\n"
                << "ui_hud_lower_alpha=" << d.ui_hud_lower_alpha << "\n"
                << "# Show the HUD when looking down. Does not change the wrist gauge or always-visible HUD.\n"
                << "ui_look_down_hud=" << (d.ui_look_down_hud ? 1 : 0) << "\n"
                << "# echoes / insight counters in gameplay: look_down (shown while you look "
                   "down more than\n# ui_counters_pitch_deg below the horizon), always or "
                   "hidden (menus always show them)\n"
                << "ui_counters="
                << (d.ui_counters == 1   ? "always"
                    : d.ui_counters == 2 ? "hidden"
                                         : "look_down")
                << "\n"
                << "ui_counters_pitch_deg=" << d.ui_counters_pitch_deg << "\n"
                << "# ... where they appear looking down: lower_middle (the tray, below the "
                   "view's centre),\n# corner (their HUD corner), raised (right of the "
                   "centre, ui_counters_raise_deg higher)\n# or under_status (smaller, under "
                   "the HP cluster)\n"
                << "ui_counters_pos="
                << (d.ui_counters_pos == 1   ? "corner"
                    : d.ui_counters_pos == 2 ? "raised"
                    : d.ui_counters_pos == 3 ? "under_status"
                                             : "lower_middle")
                << "\n"
                << "# the tray: its top this far below the view's centre (deg), its size, the "
                   "gap between its clusters (deg),\n# 1 = one column (the HP cluster over the "
                   "counters), 0 = side by side\n"
                << "ui_counters_tray_top_deg=" << d.ui_counters_tray_top_deg << "\n"
                << "ui_counters_scale=" << d.ui_counters_scale << "\n"
                << "ui_counters_gap_deg=" << d.ui_counters_gap_deg << "\n"
                << "ui_counters_tray_stack=" << (d.ui_counters_tray_stack ? 1 : 0) << "\n"
                << "# ui_counters_pos=raised: this much higher than their corner (deg)\n"
                << "ui_counters_raise_deg=" << d.ui_counters_raise_deg << "\n"
                << "# HP / stamina / items cluster in gameplay: auto (look_down with "
                   "hud_vitals=wrist, else always),\n# look_down (with the counters, in the "
                   "tray), always or hidden\n"
                << "ui_status_left="
                << (d.ui_status_left == 0   ? "look_down"
                    : d.ui_status_left == 1 ? "always"
                    : d.ui_status_left == 2 ? "hidden"
                                            : "auto")
                << "\n"
                << "# 1 = HP, stamina, items and echoes shown under a full menu (the game does "
                   "not pause)\n"
                << "ui_menu_hud=" << (d.ui_menu_hud ? 1 : 0) << "\n"
                << "# 1 = that HUD only under the menu, never inside its canvas (no stray item "
                   "name in a large menu's crop); 0 = the old way\n"
                << "ui_menu_hud_off_canvas=" << (d.ui_menu_hud_off_canvas ? 1 : 0) << "\n"
                << "# 1 = the HUD's widgets each drawn in rows of their own above and below the "
                   "game's 16:9 picture (no piece ever holds another's UI; needs a restart)\n"
                << "ui_hud_slots=" << (d.ui_hud_slots ? 1 : 0) << "\n"
                << "# lock-on markers, enemy tags, banners: scale (0 = auto: lined up with the "
                   "world on the belt)\n"
                << "# and distance (m, 0 = auto: 3 m on the belt)\n"
                << "ui_rest_scale=" << d.ui_rest_scale << "\n"
                << "ui_rest_depth_m=" << d.ui_rest_depth_m << "\n"
                << "# ... on a curve around you, so enemy tags face you as you turn (0 = flat)\n"
                << "ui_rest_curved=" << (d.ui_rest_curved ? 1 : 0) << "\n"
                << "# the lock-on marker (the glow on the locked-on target): its size and "
                   "brightness (1 / 1 = as the game draws it)\n"
                << "ui_lock_marker_scale=" << d.ui_lock_marker_scale << "\n"
                << "ui_lock_marker_alpha=" << d.ui_lock_marker_alpha << "\n"
                << "# the bars over the enemies you hit or lock on to (and their damage "
                   "numbers): 1 = shown, 0 = hidden\n# (the boss bar: ui_boss_bar)\n"
                << "ui_enemy_hp_bars=" << (d.ui_enemy_hp_bars ? 1 : 0) << "\n"
                << "# the boss's health bar: 0 = hidden, 1 = shown near the top of the view\n"
                << "ui_boss_bar=" << (d.ui_boss_hp_bar ? 1 : 0) << "\n"
                << "# far shadows: reduced = the farthest shadow cascade is not drawn (fewer draws "
                   "in big areas), full = all of it\n"
                << "shadows_far=" << (d.shadows_far_reduced ? "reduced" : "full") << "\n"
                << "# water reflections: 1 = the scene mirrored in water, 0 = left out (more FPS "
                   "where there is water)\n"
                << "# (not set: by your graphics card's memory, on from 12 GB; remove the # and "
                   "set 0 or 1 to choose)\n"
                << "#water_reflections=1\n"
                << "# fewer shadows when busy: 1 = above shadows_busy_on draws a frame the "
                   "next-farthest shadow cascade\n# is skipped too, until the frames fall below "
                   "shadows_busy_off; 0 = off\n"
                << "shadows_busy=" << (d.shadows_busy.Load() ? 1 : 0) << "\n"
                << "shadows_busy_on=" << d.shadows_busy_on << "\n"
                << "shadows_busy_off=" << d.shadows_busy_off << "\n"
                << "# skip hidden scenery: 1 = scenery the graphics card finds behind walls is not "
                   "drawn\n# (default, native stereo and the flat screen; scenery can appear a few "
                   "frames late around\n# corners), 0 = off\n"
                << "skip_hidden=" << (d.skip_hidden.Load() ? 1 : 0) << "\n"
                << "# frame overlap: 1 = the game prepares its next frame while the renderer "
                   "finishes this one\n# (smoother in busy views), 0 = off; applies at the next "
                   "start\n"
                << "frame_overlap=" << (d.frame_overlap ? 1 : 0) << "\n"
                << "# angled screens (Pimax): 1 = each eye turned to its own screen before the "
                   "headset, 0 = the\n# headset's software turns them; headsets with straight "
                   "screens are never affected\n"
                << "canted_eyes=" << (d.canted_eyes ? 1 : 0) << "\n"
                << "# the game's button icons as the VR controllers' (cross A, circle B, square "
                   "LG, triangle RG,\n# L1 LT, R1 RT, OPTIONS Menu; the action prompts: cross B, "
                   "circle A, triangle X);\n# 0 = the DualShock 4's (at the start)\n"
                << "ui_vr_buttons=" << (d.ui_vr_buttons ? 1 : 0) << "\n"
                << "# the dark box behind the NPCs' subtitles: none = the words alone, faint, "
                   "game = the game's own\n# (at the start)\n"
                << "ui_dialogue_backing="
                << (d.ui_dialogue_backing == 1   ? "faint"
                    : d.ui_dialogue_backing == 2 ? "game"
                                                 : "none")
                << "\n"
                << "# the status build-up meter (poison, bleed, frenzy, ...): view = a small "
                   "piece under the view's centre\n# while a build-up shows, game = where the "
                   "game draws it (top centre, out of view in VR)\n"
                << "ui_conditions=" << (d.ui_conditions == 1 ? "game" : "view") << "\n"
                << "# ... its first row this many degrees from the view's centre (+ = up), its "
                   "size x the HUD's\n"
                << "ui_conditions_pitch_deg=" << d.ui_conditions_pitch_deg << "\n"
                << "ui_conditions_scale=" << d.ui_conditions_scale << "\n"
                << "# poison, rapid poison, bleed and frenzy build-ups drain this many percent "
                   "faster (0 = the game's rate;\n# only while falling, never beasthood, never "
                   "enemies)\n"
                << "status_drain_pct=" << d.status_drain_pct << "\n"
                << "# YOU DIED as a title fixed where you looked: distance (m, 0 = off: lined up "
                   "with the eyes),\n# its centre's pitch from the horizon and its width "
                   "(degrees)\n"
                << "ui_death_distance_m=" << d.ui_death_distance_m << "\n"
                << "ui_death_pitch_deg=" << d.ui_death_pitch_deg << "\n"
                << "ui_death_text_deg=" << d.ui_death_text_deg << "\n"
                << "# 1 = every banner (PREY SLAUGHTERED, the echoes regained, ...) as that title; "
                   "0 = only YOU DIED\n"
                << "ui_banner_title=" << (d.ui_banner_title ? 1 : 0) << "\n"
                << "# the banners' size: the widest (PREY SLAUGHTERED) this many degrees across\n"
                << "ui_banner_text_deg=" << d.ui_banner_text_deg << "\n"
                << "# 1 = the game's menu dim and fades darken the world itself\n"
                << "ui_veil=" << (d.ui_veil ? 1 : 0) << "\n"
                << "# 1 = head turns only the view (comfortable); 0 = head swings the orbit\n"
                << "decoupled=" << (d.decoupled ? 1 : 0) << "\n"
                << "orbit_pitch_deg=" << d.orbit_pitch_deg << "\n"
                << "# third person: a gamepad's right stick up/down raises or lowers the camera "
                   "(1 = on),\n# its speed (deg/s), 1 = inverted, its lowest and highest pitch "
                   "(deg)\n"
                << "pad_pitch=" << (d.pad_pitch ? 1 : 0) << "\n"
                << "pad_pitch_deg_per_s=" << d.pad_pitch_deg_per_s << "\n"
                << "pad_pitch_invert=" << (d.pad_pitch_invert ? 1 : 0) << "\n"
                << "pad_pitch_min_deg=" << d.pad_pitch_min_deg << "\n"
                << "pad_pitch_max_deg=" << d.pad_pitch_max_deg << "\n"
                << "# third person: the camera's distance as a share of the game's (0.5 .. 1, "
                   "1 = the game's)\n"
                << "tp_distance_scale=" << d.tp_distance_scale << "\n"
                << "# third person: how much the view tilts with the camera's pitch (0 = level, "
                   "1 = fully)\n"
                << "tp_view_follows_pitch=" << d.tp_view_follows_pitch << "\n"
                << "# third person, locked on: the highest camera pitch (deg, 90 = no cap)\n"
                << "lockon_pitch_max_deg=" << d.lockon_pitch_max_deg << "\n"
                << "# first person, locked on: the view turns to keep the target in front (0 = "
                   "off, 1 = snap,\n# 2 = smooth past a zone, 3 = always centred: the VR page's "
                   "Smooth); looking away\n# from it releases the lock\n"
                << "lockon_follow=" << d.lockon_follow << "\n"
                << "lockon_smooth_seen=1\n"
                << "# how far the target may move before the view turns (deg)\n"
                << "lockon_follow_zone_deg=" << d.lockon_follow_zone_deg << "\n"
                << "# looking this far from the target (deg) for this long (s, 0 = never) "
                   "releases the lock\n"
                << "lockon_cancel_deg=" << d.lockon_cancel_deg << "\n"
                << "lockon_cancel_s=" << d.lockon_cancel_s << "\n"
                << "# smooth: the fastest turn (deg/s)\n"
                << "lockon_follow_deg_per_s=" << d.lockon_follow_deg_per_s << "\n"
                << "# centred: the camera's smoothing (s; more = smoother, trails further)\n"
                << "lockon_follow_smooth_s=" << d.lockon_follow_smooth_s << "\n"
                << "# centred: never further than this off the middle (deg)\n"
                << "lockon_follow_max_off_deg=" << d.lockon_follow_max_off_deg << "\n"
                << "# up close (m from the target, along the ground): the view holds still; 0 = never\n"
                << "lockon_follow_near_m=" << d.lockon_follow_near_m << "\n"
                << "# only while a boss bar is up (there the turn stick lets go and turns); 0 = every enemy\n"
                << "lockon_follow_bosses_only=" << (d.lockon_follow_bosses_only ? 1 : 0) << "\n"
                << "# a direction held on the left stick keeps going the same way while the view "
                   "turns,\n# easing back to the view over this long (s, 0 = the stick "
                   "always follows the view)\n"
                << "lockon_move_commit_s=" << d.lockon_move_commit_s << "\n"
                << "# smooths camera height on stairs, slopes and landings (ms, 0 = off, max "
                   "300)\n"
                << "vertical_smoothing_ms=" << d.vertical_smoothing_ms << "\n"
                << "# first person: the view travels with the body when you dodge; height "
                   "changes from\n"
                << "# stairs/falls are smoothed (0 = old camera)\n"
                << "dodge_camera=" << (d.dodge_camera ? 1 : 0) << "\n"
                << "# horizontal follow of the body (ms, 0 = rigid; 40 = softer)\n"
                << "follow_smoothing_ms=" << d.follow_smoothing_ms << "\n"
                << "# the one-time switch of an older follow_smoothing_ms=25 to 0 already happened\n"
                << "follow_rigid_seen=1\n"
                << "# the hands' tremor damped while nearly still (adaptive filtering reduces motion lag)\n"
                << "hand_tremor_filter=" << (d.hand_tremor_filter ? 1 : 0) << "\n"
                << "# unarmed hands' fingers follow the controller (thumb on the buttons, index on "
                   "the trigger, the grip)\n"
                << "hand_rig=" << (d.hand_rig ? 1 : 0) << "\n"
                << "# unarmed hands' fingers bend on what they touch, each on its own (walls, the "
                   "weapon in your\n# other hand), and the palm stops at that weapon; no sparks "
                   "(needs hand_rig and weapon_wall)\n"
                << "hand_touch=" << (d.hand_touch ? 1 : 0) << "\n"
                << "# the game's loading pages show a VR tip now and then, worded for your "
                   "controls;\n# 0: the game's own pages only\n"
                << "loading_tips=" << (d.loading_tips ? 1 : 0) << "\n"
                << "# unarmed hands push corpses and hold them with a squeeze (drag, lift, throw)\n"
                << "corpse_hands=" << (d.corpse_hands ? 1 : 0) << "\n"
                << "# experimental weapon weight + air resistance: 0 off, 1 on; fractions soften it\n"
                << "# weighted weapons: rigid weapon weight, gravity and air resistance\n"
                << "# weighted_weapons: 0 off, 1 regular (default), 2 light\n"
                << "weighted_weapons=1\n"
                << "weapon_weight=" << d.weapon_weight << "\n"
                << "# optional gravity sag: 0 off, 1 full; requires weapon_weight > 0\n"
                << "# optional bounded load compliance; requires weight and gravity\n"
                << "weapon_pose_motor=" << d.weapon_pose_motor << "\n"
                << "weapon_lift_response=" << d.weapon_lift_response << "\n"
                << "weapon_load_response=" << d.weapon_load_response << "\n"
                << "weapon_gravity=" << d.weapon_gravity << "\n"
                << "# measured weapon geometry, experimental and independent of gravity\n"
                << "weapon_mesh_weight=" << d.weapon_mesh_weight << "\n"
                << "# both eyes of a stereo pair use one body position (correct depth while "
                   "moving)\n"
                << "pair_lock_position=" << (d.pair_lock_position ? 1 : 0) << "\n"
                << "# height smoothing during a dodge (ms)\n"
                << "dodge_vertical_ms=" << d.dodge_vertical_ms << "\n"
                << "# multiplies vertical_smoothing_ms while you stand still (0.1 .. 1)\n"
                << "vertical_stop_factor=" << d.vertical_stop_factor << "\n"
                << "# height smoothing while falling and landing (ms)\n"
                << "fall_vertical_ms=" << d.fall_vertical_ms << "\n"
                << "# jump_height_scale: fraction of actual animated lift (1 = full, 0 = off)\n"
                << "# dodge_dip_m: roll duck in metres; 0 disables, sidesteps/backsteps stay level\n"
                << "jump_height_scale=" << d.jump_height_scale << "\n"
                << "dodge_dip_m=" << d.dodge_dip_m << "\n"
                << "# A+B (motion controls): tap, or hold while moving = the game's roll toward "
                   "the stick\n"
                << "# (centred: back); hold 1.2 s standing still = the weapon grip adjust; 0 = "
                   "A and B as before\n"
                << "roll_chord=" << (d.roll_chord ? 1 : 0) << "\n"
                << "# experimental, standing only (motion controls): a quick sideways or "
                   "backward lean or\n"
                << "# step of your head dodges that way (1 = on)\n"
                << "lean_dodge=" << (d.lean_dodge ? 1 : 0) << "\n"
                << "# head speed (m/s) and head travel within 250 ms (m) that count as a lean\n"
                << "lean_dodge_speed=" << d.lean_dodge_speed << "\n"
                << "lean_dodge_dist_m=" << d.lean_dodge_dist_m << "\n"
                << "# shortest time between two lean dodges (ms)\n"
                << "lean_dodge_cooldown_ms=" << d.lean_dodge_cooldown_ms << "\n"
                << "# physical evasion: your real lean, step and duck move the hunter's "
                   "hurtboxes\n"
                << "# (no dodge animation, no i-frames); turns lean_dodge off\n"
                << "physical_evasion=" << (d.physical_evasion ? 1 : 0) << "\n"
                << "# hurtbox offset per metre of lean (a little extra for the game's coarse "
                   "hits)\n"
                << "evasion_gain=" << d.evasion_gain << "\n"
                << "# horizontal lean cap (m), the ankle-pivot lean range (m), the duck cap (m; "
                   "at most\n# positional_limit_down_m)\n"
                << "evasion_max_m=" << d.evasion_max_m << "\n"
                << "evasion_lean_m=" << d.evasion_lean_m << "\n"
                << "evasion_duck_m=" << d.evasion_duck_m << "\n"
                << "# the hurtboxes never go into walls (1 = on), the gap they keep (m) and how "
                   "fast\n# a wall's limit lets go (m/s)\n"
                << "evasion_wall=" << (d.evasion_wall ? 1 : 0) << "\n"
                << "evasion_wall_margin_m=" << d.evasion_wall_margin_m << "\n"
                << "evasion_wall_rise_mps=" << d.evasion_wall_rise_mps << "\n"
                << "# a lean counts fully this long (ms), then fades with this time constant "
                   "(0 = no limit)\n"
                << "evasion_hold_ms=" << d.evasion_hold_ms << "\n"
                << "evasion_hold_tau_ms=" << d.evasion_hold_tau_ms << "\n"
                << "# small drift held still this long (ms) slowly stops counting (0 = never "
                   "settle at all)\n"
                << "evasion_settle_ms=" << d.evasion_settle_ms << "\n"
                << "evasion_settle_tau_ms=" << d.evasion_settle_tau_ms << "\n"
                << "evasion_pelvis=" << (d.evasion_pelvis ? 1 : 0) << "\n"
                << "# haptics: a faint knock when a wall stops your lean, a whoosh when a blow "
                   "misses\n# you because you leaned (1 = on)\n"
                << "evasion_feedback=" << (d.evasion_feedback ? 1 : 0) << "\n"
                << "# extra max HP for the hunter in % (makes VR a little easier), 0 = vanilla\n"
                << "player_hp_bonus_pct=" << d.player_hp_bonus_pct << "\n"
                << "# 1 = Soulslike Experience, the game as it is; 0 = Arcade mode in first person "
                   "with motion controls\n# (40% shorter stamina regen pauses, one more swing per "
                   "weapon, attacks never cut a dodge short,\n# +1 dodge frame, +10% max HP, "
                   "10% stronger pushes). Set in the launcher; in co-op the host's mode wins\n"
                << "truthful_soulslike=" << (d.truthful_soulslike ? 1 : 0) << "\n"
                << "# Blood Vials you get when you die or rest at a lamp with none carried and "
                   "none\n# stored (1..8; solo, online or offline)\n"
                << "empty_vial_refill=" << d.empty_vial_refill << "\n"
                << "# Quicksilver Bullets you are topped up to when you die or rest at a lamp "
                   "with fewer\n# carried and none stored (0..20, 0 = none; solo, online or offline)\n"
                << "low_bullet_refill=" << d.low_bullet_refill << "\n"
                << "# 1 = a weapon's voice line the first time it comes to hand (voice/<weapon>.mp3 "
                   "next to the\n# emulator); its volume in % (0..200). weapon_voice_heard lists "
                   "the lines heard: remove it to\n# hear them all again\n"
                << "weapon_voice=" << (d.weapon_voice ? 1 : 0) << "\n"
                << "weapon_voice_volume=" << d.weapon_voice_volume << "\n"
                << "# extra damage in % for the left-hand weapon (gun etc.), 0 = vanilla\n"
                << "offhand_damage_pct=" << d.offhand_damage_pct << "\n"
                << "# outgoing HP damage adjustment (-30..30 percent), 0 = unchanged\n"
                << "outgoing_damage_pct=" << d.outgoing_damage_pct << "\n"
                << "# 1 = an enemy your blade kills goes limp at once (its death animation cut "
                   "short) if its death ends in the\n# ragdoll; bullets, fire bombs, the left hand, "
                   "viscerals and backstabs keep the death animation; 0 = always the game's\n"
                << "melee_kill_ragdoll=" << (d.melee_kill_ragdoll ? 1 : 0) << "\n"
                << "# the push your blade gives that ragdoll (1 = the tuned default, 0 = none, "
                   "up to 3)\n"
                << "melee_ragdoll_impulse=" << d.melee_ragdoll_impulse << "\n"
                << "# the chance in % that such a kill plays the game's own death animation "
                   "anyway (and its ragdoll at the end,\n# no push): one roll per kill; 18 = "
                   "about one in six (the default), 0 = always limp at once, 100 = never\n"
                << "melee_ragdoll_vanilla_pct=" << d.melee_ragdoll_vanilla_pct << "\n"
                << "# the one-time switch of the older default 22 to 18 already happened\n"
                << "ragdoll_18_seen=1\n"
                << "ragdoll_13_seen=1\n"
                << "# extra invincibility after a quickstep's or roll's own i-frames, in 1/30 s "
                   "frames (0 .. 10; backsteps have none), 0 = vanilla\n"
                << "dodge_iframes_extra=" << d.dodge_iframes_extra << "\n"
                << "# the left stick gently bends a quickstep or backstep toward where it points: "
                   "at most this\n# many degrees off the game's direction (0 = off, up to 45), "
                   "turning this many degrees a second\n"
                << "dodge_steer_deg=" << d.dodge_steer_deg << "\n"
                << "dodge_steer_deg_s=" << d.dodge_steer_deg_s << "\n"
                << "# a quick sideways or backward lean of the head (lean_dodge_speed / _dist_m) "
                   "makes you invulnerable for this\n# many ms of game time, at most once per the "
                   "cooldown; no dodge and no animation (0 .. 300, 0 = off;\n# standing, motion "
                   "controls). A lean that goes on 4 cm further: 90 ms more\n"
                << "lean_iframes_ms=" << d.lean_iframes_ms << "\n"
                << "# the one-time switch of an older default lean_iframes_ms (180, 200) to 250 "
                   "already happened\n"
                << "lean_250_seen=1\n"
                << "lean_118_seen=1\n"
                << "lean_112_seen=1\n"
                << "lean_108_seen=1\n"
                << "lean_107_seen=1\n"
                << "lean_104_seen=1\n"
                << "lean_100_seen=1\n"
                << "lean_096_seen=1\n"
                << "lean_0925_seen=1\n"
                << "lean_0895_seen=1\n"
                << "lean_0875_seen=1\n"
                << "lean_095_seen=1\n"
                << "lean_cd_470_seen=1\n"
                << "lean_cd_500_seen=1\n"
                << "lean_iframes_cooldown_ms=" << d.lean_iframes_cooldown_ms << "\n"
                << "# a quick duck of the head (down at least duck_speed m/s and 17 cm) makes "
                   "you invulnerable for this many ms of game\n# time, sharing the lean's "
                   "cooldown (0 .. 300, 0 = off; standing, motion controls)\n"
                << "duck_iframes_ms=" << d.duck_iframes_ms << "\n"
                << "duck_speed=" << d.duck_speed << "\n"
                << "duck_127_seen=1\n"
                << "duck_124_seen=1\n"
                << "duck_170_seen=1\n"
                << "# 1 = a swing or a gun shot works at any moment of a dodge (the dodge goes on), "
                   "0 = they wait for the dodge's attack window\n# (needs arm_keep_on_dodge=1: "
                   "a dodge that takes the arms takes no attack)\n"
                << "dodge_attack=" << (d.dodge_attack ? 1 : 0) << "\n"
                << "# 0 = attacking during a dodge ends its invincibility at once (fair), 1 = it "
                   "stays (pure fun)\n"
                << "dodge_attack_iframes=" << (d.dodge_attack_iframes ? 1 : 0) << "\n"
                << "# 1 = a gun that fires at the pull still fires while an enemy's hit staggers "
                   "you (on your feet; not knocked down or\n# grabbed), 0 = it waits for the "
                   "stagger, as the game (needs arm_keep_on_hit=1; swings, dodges and items "
                   "always wait)\n"
                << "hit_shoot=" << (d.hit_shoot ? 1 : 0) << "\n"
                << "# flat screen (the game's own camera) during scripted full-body animations\n"
                << "cinematic=" << (d.cinematic ? 1 : 0) << "\n"
                << "# your viscerals, ripostes, backstabs\n"
                << "cinematic_visceral=" << (d.cinematic_visceral ? 1 : 0) << "\n"
                << "# enemy grabs (a fatal one returns to VR at the death, see "
                   "cinematic_death_hold)\n"
                << "cinematic_grabbed=" << (d.cinematic_grabbed ? 1 : 0) << "\n"
                << "# enemy grabs in VR, following the animated body (0 = existing behavior)\n"
                << "vr_grab_attacks=" << (d.vr_grab_attacks ? 1 : 0) << "\n"
                << "# doors, gates, levers, elevators, chests, coffins\n"
                << "cinematic_objects=" << (d.cinematic_objects ? 1 : 0) << "\n"
                << "# lighting/using lamps\n"
                << "cinematic_lamps=" << (d.cinematic_lamps ? 1 : 0) << "\n"
                << "# the game's pickup animation (only with pickup_instant=0; short; 0 if it "
                   "flickers)\n"
                << "cinematic_pickup=" << (d.cinematic_pickup ? 1 : 0) << "\n"
                << "# Rest and travel solo, online or offline (0 = vanilla lamp menu).\n"
                << "# In seamless co-op with friends the host can travel only.\n"
                << "lamp_travel=1\n"
                << "# grab and pull supported levers with either hand (0 = original interaction)\n"
                << "physical_levers=1\n"
                << "# First-person NPC signs: B draws a bell, shake to summon, B cancels\n"
                << "physical_summon_bell=1\n"
                << "# item pickups in first-person VR: the game's 'picked up' pop-up at once, no "
                   "pickup animation (0 = the game's animation)\n"
                << "pickup_instant=" << (d.pickup_instant ? 1 : 0) << "\n"
                << "# VR interactions: 1 = chests, coffins, doors and gates open in front of you "
                   "and lamps light at once, without the hunter's animation (lamps from the next "
                   "start); 0 = the hunter's animations\n"
                << "vr_interactions=" << (d.vr_interactions ? 1 : 0) << "\n"
                << "# foveated upscaling: DLSS or FSR only on the middle of each eye, a TAA "
                   "around it (0 off, 1 quality, 2 medium, 3 performance;\n# native stereo with "
                   "DLSS or FSR, not DLSS 5; adjustable in game)\n"
                << "upscale_focus=" << d.upscale_focus << "\n"
                << "# the lights near you (a lantern, a torch, a gun's flash) cast shadows (read "
                   "at start)\n"
                << "# (not set: by your graphics card's memory, on from 12 GB)\n"
                << "#light_shadows=1\n"
                << "# their detail: the lamps whose shadow edges are sharp near you: lite = two "
                   "lamps to 3 m,\n# medium = three to 5 m, high = five to 6 m (more GPU; read at "
                   "start)\n"
                << "#light_shadow_detail=medium\n"
                << "# ray-traced-style ambient occlusion in place of the game's (read at "
                   "start)\n"
                << "# (not set: by your graphics card's memory, on from 10 GB)\n"
                << "#ambient_occlusion=1\n"
                << "# the moon's shadows sharp at an object's foot and softer above it, and "
                   "short shadows of small things at your feet (read at start)\n"
                << "moon_shadows=" << (d.moon_shadows ? 1 : 0) << "\n"
                << "# one bounce of the scene's light onto what is round it (read at "
                   "start)\n"
                << "# (not set: by your graphics card's memory, on from 13.8 GiB)\n"
                << "#bounce_light=1\n"
                << "# lamps, candles and torches light the air round them (read at "
                   "start)\n"
                << "# (not set: by your graphics card's memory, on from 10 GB)\n"
                << "#fog_light=1\n"
                << "# moonlight in the air: beams through windows and trees, moonlit mist with "
                   "the shadows' dark pockets (read at start)\n"
                << "# (not set: by your graphics card's memory, on from 12 GB; always on with "
                   "fog_banks)\n"
                << "#moon_shafts=1\n"
                << "# the fog: the game's lingering fog banks drawn by the mod's fog, lit by lamps "
                   "and the moon, and the ground mist (read at start)\n"
                << "# (not set: by your graphics card's memory, on from 12 GB)\n"
                << "#fog_banks=1\n"
                << "# ground mist where the area has it (the Forbidden Woods); needs moon_shafts "
                   "(acts at once)\n"
                << "ground_mist=" << (d.ground_mist ? 1 : 0) << "\n"
                << "# the mist rolls (the Forbidden Woods, the Hunter's Dream) and Hemwick has low "
                   "ribbons of it;\n# 0: the still mist from before (read at start)\n"
                << "rolling_mist=" << (d.rolling_mist ? 1 : 0) << "\n"
                << "# their quality: 0 low (cheapest), 1 medium, 2 high (read at start)\n"
                << "# (not set: by your graphics card's memory, 0 at 12 GB, 1 from 13.8 GiB)\n"
                << "#moon_shafts_quality=1\n"
                << "# the cinematic look: deeper blacks and a film curve on the game's colors, "
                   "0..100 (0 = the game's own look; acts at once)\n"
                << "cinematic_look=" << d.cinematic_look << "\n"
                << "# filmic highlights: fire, lamps and the moon fade into their own colour "
                   "instead of flat white (acts at once)\n"
                << "filmic_highlights=" << (d.filmic_highlights ? 1 : 0) << "\n"
                << "eye_adaptation=" << (d.eye_adaptation ? 1 : 0) << "\n"
                << "# the game's fill light that floats ahead of the camera: 0 = removed (dark "
                   "places stay dark), 1 = the game's (it never casts a shadow; read at once)\n"
                << "camera_fill_light=" << (d.camera_fill_light ? 1 : 0) << "\n"
                << "# wet streets: puddles, wet stones and polished floors mirror what is round "
                   "them (the game's unused screen-space reflections; read at start)\n"
                << "# (not set: by your graphics card's memory, on from 13.8 GiB)\n"
                << "#wet_streets=1\n"
                << "# raised brickwork: brick walls, stone blocks and roof shingles get real "
                   "depth, their joints sunk and shaded (read at once)\n"
                << "raised_bricks=" << (d.raised_bricks ? 1 : 0) << "\n"
                << "# stone detail: fine grain on nearby stonework; needs raised_bricks=1 "
                   "(read at once)\n"
                << "stone_detail=" << (d.stone_detail.Load() ? 1 : 0) << "\n"
                << "# the Doll offers a respec: in her Level Up, move points between attributes "
                   "at the same level (0 = her list as the game has it)\n"
                << "doll_respec=" << (d.doll_respec ? 1 : 0) << "\n"
                << "# how far an item on the ground offers its pick-up prompt: the game's "
                   "radius times this (1 = the game's)\n"
                << "pickup_reach=" << d.pickup_reach << "\n"
                << "# a new hunter's name box answered at once with a random name (the system "
                   "keyboard cannot be seen\n# in the headset; 0 = the keyboard)\n"
                << "auto_name=" << (d.auto_name ? 1 : 0) << "\n"
                << "# the game's camera-attached fill lights: 0 = your head, the game's look; 1 = "
                   "the hunter's heading;\n# 2 = a lazy camera (a share of a head turn at once, "
                   "the rest over the catch-up seconds)\n"
                << "body_fill_lights=" << d.body_fill_lights << "\n"
                << "fill_lights_lazy_seen=1\n"
                << "fill_lights_075_seen=1\n"
                << "fill_light_yaw_share=" << d.fill_light_yaw_share << "\n"
                << "fill_light_yaw_catchup=" << d.fill_light_yaw_catchup << "\n"
                << "fill_light_pitch_share=" << d.fill_light_pitch_share << "\n"
                << "fill_light_pitch_catchup=" << d.fill_light_pitch_catchup << "\n"
                << "# a light glow's god rays (the strange moon's aurora) only where the scene behind "
                   "is farther than this,\n# metres, not over your hands or people near you (0 = "
                   "over everything, the game's)\n"
                << "glow_near_m=" << d.glow_near_m << "\n"
                << "# the god rays' fan point pushed as far as the flat game pushes it, not twice as "
                   "far on the wide headset view\n# (steady as you turn your head; 0 = the game's)\n"
                << "glow_push=" << (d.glow_push ? 1 : 0) << "\n"
                << "# with glow_push: how much of the push's sideways part is kept, 0..1 (it pivots the "
                   "rays round the light as you turn;\n# 1 = the flat game's, 0 = none)\n"
                << "glow_push_side=" << d.glow_push_side << "\n"
                << "# NPC talk, scripted event animations, revival\n"
                << "cinematic_scripted=" << (d.cinematic_scripted ? 1 : 0) << "\n"
                << "# a canned item use from the quick-item arc (the Shaman Bone Blade's stab): "
                   "flat while the game plays it, back at its cancel window\n"
                << "cinematic_item=" << (d.cinematic_item ? 1 : 0) << "\n"
                << "# the Doll's Level Up: 0 = the hunter's kneel stays in first-person VR and "
                   "Level Up is on the menu panel; 1 = flat (the game's camera, the menu on the "
                   "virtual screen)\n"
                << "cinematic_levelup=" << (d.cinematic_levelup ? 1 : 0) << "\n"
                << "# walking through a fog gate: 0 = it stays in first-person VR; 1 = flat\n"
                << "cinematic_foggate=" << (d.cinematic_foggate ? 1 : 0) << "\n"
                << "# fade to black when the flat screen comes (ms, 0 = hard cut)\n"
                << "cinematic_fade_ms=" << d.cinematic_fade_ms << "\n"
                << "# the way back: the screen cuts to black, first-person VR fades in (ms, 0 = "
                   "hard cut; -1 = the old way: the screen dims over cinematic_fade_ms first)\n"
                << "cinematic_return_fade_ms=" << d.cinematic_return_fade_ms << "\n"
                << "# back to VR as soon as the game hands control back (its cancel window: the "
                   "grab's get-up), not at the end of the animation; 0 = at its end\n"
                << "cinematic_release=" << (d.cinematic_release ? 1 : 0) << "\n"
                << "# the cancel window open, or all signals off, this long before returning (ms)\n"
                << "cinematic_exit_ms=" << d.cinematic_exit_ms << "\n"
                << "# shortest flat period (ms)\n"
                << "cinematic_min_ms=" << d.cinematic_min_ms << "\n"
                << "# 0 = a death ends the flat view at once (YOU DIED in VR), 1 = a fatal grab "
                   "stays flat while HP is 0 (until respawn)\n"
                << "cinematic_death_hold=" << (d.cinematic_death_hold ? 1 : 0) << "\n"
                << "# a throw state this old (s) is ignored until it clears\n"
                << "cinematic_throw_timeout_s=" << d.cinematic_throw_timeout_s << "\n"
                << "# flat screen while climbing long ladders; getting on and off stay in VR\n"
                << "cinematic_ladder=" << (d.cinematic_ladder ? 1 : 0) << "\n"
                << "# climbing this long after getting on before going flat (ms)\n"
                << "cinematic_ladder_enter_delay_ms=" << d.cinematic_ladder_enter_delay_ms << "\n"
                << "ladder_enter_400_seen=1\n"
                << "ladder_enter_360_seen=1\n"
                << "# ladders whose predicted flat time is shorter stay in VR (ms)\n"
                << "cinematic_ladder_min_flat_ms=" << d.cinematic_ladder_min_flat_ms << "\n"
                << "ladder_min_1000_seen=1\n"
                << "newgfx_096_seen=1\n"
                << "# back to VR this long before the predicted dismount (ms, 0 = at it)\n"
                << "cinematic_ladder_exit_lead_ms=" << d.cinematic_ladder_exit_lead_ms << "\n"
                << "# no flat climb sooner than this after returning (ms)\n"
                << "cinematic_ladder_reenter_ms=" << d.cinematic_ladder_reenter_ms << "\n"
                << "# fade of ladder transitions (ms, 0 = hard cut)\n"
                << "cinematic_ladder_fade_ms=" << d.cinematic_ladder_fade_ms << "\n"
                << "# a long ladder's flat view stays black while the hunter climbs on by himself; "
                   "VR fades back in\n# where it would end (0 = the flat climb)\n"
                << "cinematic_ladder_skip=" << (d.cinematic_ladder_skip ? 1 : 0) << "\n"
                << "ladder_skip_on_seen=1\n"
                << "# his climbing pace behind the black (times the game's, 1 to 6)\n"
                << "cinematic_ladder_skip_speed=" << d.cinematic_ladder_skip_speed << "\n"
                << "# an attack, damage or a blocked climb on a ladder returns to VR\n"
                << "cinematic_ladder_combat_exit=" << (d.cinematic_ladder_combat_exit ? 1 : 0)
                << "\n"
                << "# an HP drop on a ladder is damage from this % of max HP (poison stays "
                   "below; 0 = any drop)\n"
                << "cinematic_ladder_damage_pct=" << d.cinematic_ladder_damage_pct << "\n"
                << "# vertex shader hash of the last scene pass; later draws are HUD/menus\n"
                << "hud_after_vs=0x" << std::hex << d.hud_after_vs << std::dec << "\n"
                << "# fragment shader hash of the game's FXAA draw (aa_mode)\n"
                << "aa_fxaa_fs=0x" << std::hex << d.aa_fxaa_fs << std::dec << "\n";
            Body::WriteBodyDefaults(out);
            Quick::WriteQuickDefaults(out);
            Gun::WriteGunDefaults(out);
            Melee::WriteMeleeDefaults(out);
            Transform::WriteTransformDefaults(out);
            PoseGesture::WritePoseDefaults(out);
            Whip::WriteWhipDefaults(out);
            TwoHand::WriteTwoHandDefaults(out);
            Sound::WriteAudioDefaults(out);
            Bow::WriteBowDefaults(out);
            Torch::WriteTorchDefaults(out);
            Tricks::WriteTrickDefaults(out);
            BladeSound::WriteBladeSoundDefaults(out);
        }
        LOG_INFO(Core, "VR: wrote default settings to {}", Common::FS::PathToUTF8String(path));
        return;
    }
    std::string line;
    // (The new graphics the player chose in the file, and whether the file names an upscaler:
    // the card's defaults below.)
    static constexpr std::array<std::string_view, 6> NativeHeavy{
        "light_shadows", "ambient_occlusion", "bounce_light", "fog_light", "moon_shafts", "fog_banks"};
    std::array<bool, NativeHeavy.size()> chosen{};
    bool graphics_named = false;
    while (std::getline(file, line)) {
        // `key = value` with spaces (or a CR) around either side reads like `key=value`.
        const auto kv = Ini::ParseLine(line);
        if (!kv) {
            continue;
        }
        try {
            ParseSettingsLine(S().settings, kv->key, kv->value);
            graphics_named = graphics_named || kv->key == "graphics_config";
            for (size_t i = 0; i < NativeHeavy.size(); ++i) {
                chosen[i] = chosen[i] || kv->key == NativeHeavy[i];
            }
        } catch (const std::exception&) {
            LOG_WARNING(Core, "VR: bad setting line '{}'", line);
        }
    }
    auto& loaded = S().settings;
    auto& bow = Bow::GetBowSettings();
    if (!bow.draw_58_seen) {
        if (Bow::MigrateDraw(bow)) {
            SaveSetting("bow_draw_cm", "58");
            SaveSetting("bow_over_cm", "2");
        }
        SaveSetting("bow_draw_58_seen", "1");
    }
    if (!bow.over_1500_seen) {
        if (Bow::MigrateOverdraw(bow)) SaveSetting("bow_over_ms", "1500");
        SaveSetting("bow_over_1500_seen", "1");
    }
    if (!bow.damage_108_seen) {
        if (bow.damage_pct == 105.0f) {
            bow.damage_pct = Bow::Settings{}.damage_pct;
            SaveSetting("bow_damage_pct", "108");
        }
        bow.damage_108_seen = true;
        SaveSetting("bow_damage_108_seen", "1");
    }
    if (!bow.volley_14_seen) {
        const int arrows = bow.volley_arrows;
        const float damage = bow.volley_damage_pct;
        const bool previous_seen = bow.volley_1220_seen;
        Bow::MigrateVolleyDefaults(bow);
        if (arrows != bow.volley_arrows) {
            SaveSetting("bow_volley_arrows", std::to_string(bow.volley_arrows));
        }
        if (damage != bow.volley_damage_pct) {
            SaveSetting("bow_volley_damage_pct", fmt::format("{}", bow.volley_damage_pct));
        }
        if (!previous_seen) {
            SaveSetting("bow_volley_1220_seen", "1");
        }
        SaveSetting("bow_volley_14_seen", "1");
    }
    // The card's defaults (card_tier.h) turn the new graphics on with an upscaler only: at native
    // they cost some 3.6 ms in the Woods, a third of a 90 Hz frame, and a player who runs native
    // has not chosen that. A key the player wrote wins either way (the review of a9958eed5,
    // 2026-11-20, which let them run without an upscaler).
    // (Not on the flat screen: one view has the whole card, and it has no upscaler to choose yet;
    // found 2026-12-08 when the user's flat sessions ran with all six switched off by this.)
    if (graphics_named && Graphics::Accepted().upscaler == Graphics::Upscaler::Off &&
        !g_flat_graphics.load(std::memory_order_relaxed)) {
        bool* const value[NativeHeavy.size()] = {&loaded.light_shadows, &loaded.ambient_occlusion,
                                                  &loaded.bounce_light,  &loaded.fog_light,
                                                  &loaded.moon_shafts,   &loaded.fog_banks};
        u32 off = 0;
        for (size_t i = 0; i < NativeHeavy.size(); ++i) {
            if (!chosen[i] && *value[i]) {
                *value[i] = false;
                ++off;
            }
        }
        if (off != 0) {
            LOG_INFO(Core, "VR: no upscaler: {} of the new graphics off by the card's defaults (vr.ini keys win)", off);
        }
    }
    if (loaded.stereo_mode == 1 && !loaded.dibr_seen) {
        // One time: settings written before depth-based stereo existed start in it (both eyes
        // from every game frame). AER stays one Menu + left stick press away, and a stereo_mode=1
        // set after this is kept.
        loaded.stereo_mode = 2;
        loaded.dibr_seen = true;
        SaveSetting("stereo_mode", "2");
        SaveSetting("dibr_seen", "1");
        LOG_INFO(Core, "VR: stereo_mode 1 -> 2 (DIBR is the new default; Menu + left stick "
                       "switches back)");
    }
    if (!loaded.follow_rigid_seen) {
        // One time (0.3.4): every vr.ini written before carries follow_smoothing_ms=25, the old
        // default, which would keep the spring that trailed the body (the arms jumped against the
        // view as the game eased him into and out of a walk). Another value someone chose stays,
        // and a 25 set after this is kept.
        if (loaded.follow_smoothing_ms == 25.0f) {
            loaded.follow_smoothing_ms = 0.0f;
            SaveSetting("follow_smoothing_ms", "0");
            LOG_INFO(Core, "VR: follow_smoothing_ms 25 -> 0 (the body is followed rigidly now)");
        }
        loaded.follow_rigid_seen = true;
        SaveSetting("follow_rigid_seen", "1");
    }
    if (!loaded.lean_250_seen) {
        // One time (0.8.0): a vr.ini written before carries lean_iframes_ms=200 (or 180 before
        // 2026-10-15), an old default, which would keep the shorter invulnerability. Another value
        // someone chose stays, and a 200 set after this is kept.
        if (loaded.lean_iframes_ms == 200 || loaded.lean_iframes_ms == 180) {
            LOG_INFO(Core, "VR: lean_iframes_ms {} -> 250 (the new default)",
                     loaded.lean_iframes_ms);
            loaded.lean_iframes_ms = 250;
            SaveSetting("lean_iframes_ms", "250");
        }
        loaded.lean_250_seen = true;
        SaveSetting("lean_250_seen", "1");
    }
    if (!loaded.ragdoll_18_seen) {
        // One time (2026-11-09: "make the 22% roll be 18%"): a vr.ini written before
        // carries melee_ragdoll_vanilla_pct=22, the old default. Another value stays.
        if (loaded.melee_ragdoll_vanilla_pct == 22) {
            LOG_INFO(Core, "VR: melee_ragdoll_vanilla_pct 22 -> 18 (the new default)");
            loaded.melee_ragdoll_vanilla_pct = 18;
            SaveSetting("melee_ragdoll_vanilla_pct", "18");
        }
        loaded.ragdoll_18_seen = true;
        SaveSetting("ragdoll_18_seen", "1");
    }
    if (!loaded.ragdoll_13_seen) {
        // One time (the user, 2026-12-13: "can we change the 18% to be 14%?", then "change it
        // from 14% to 13%"): a vr.ini written before carries melee_ragdoll_vanilla_pct=18, the old
        // default (or 14, a build of that afternoon). Another value stays.
        if (loaded.melee_ragdoll_vanilla_pct == 18 || loaded.melee_ragdoll_vanilla_pct == 14) {
            LOG_INFO(Core, "VR: melee_ragdoll_vanilla_pct {} -> 13 (the new default)",
                     loaded.melee_ragdoll_vanilla_pct);
            loaded.melee_ragdoll_vanilla_pct = 13;
            SaveSetting("melee_ragdoll_vanilla_pct", "13");
        }
        loaded.ragdoll_13_seen = true;
        SaveSetting("ragdoll_13_seen", "1");
    }
    if (!loaded.lean_118_seen) {
        // One time (2026-10-27: "reduce a little bit the speed of the lean"): a vr.ini
        // written before carries lean_dodge_speed=1.3, the old default. Another value stays.
        if (std::abs(loaded.lean_dodge_speed - 1.3f) < 1e-4f) {
            LOG_INFO(Core, "VR: lean_dodge_speed 1.3 -> 1.18 (the new default)");
            loaded.lean_dodge_speed = 1.18f;
            SaveSetting("lean_dodge_speed", "1.18");
        }
        loaded.lean_118_seen = true;
        SaveSetting("lean_118_seen", "1");
    }
    if (!loaded.lean_112_seen) {
        // One time (2026-11-01: "a tiny bit easier ... a bit less distance and tiny
        // bit less speed"): a vr.ini written before carries lean_dodge_speed=1.18 and
        // lean_dodge_dist_m=0.15, the old defaults. Other values stay.
        if (std::abs(loaded.lean_dodge_speed - 1.18f) < 1e-4f) {
            LOG_INFO(Core, "VR: lean_dodge_speed 1.18 -> 1.12 (the new default)");
            loaded.lean_dodge_speed = 1.12f;
            SaveSetting("lean_dodge_speed", "1.12");
        }
        if (std::abs(loaded.lean_dodge_dist_m - 0.15f) < 1e-4f) {
            LOG_INFO(Core, "VR: lean_dodge_dist_m 0.15 -> 0.12 (the new default)");
            loaded.lean_dodge_dist_m = 0.12f;
            SaveSetting("lean_dodge_dist_m", "0.12");
        }
        loaded.lean_112_seen = true;
        SaveSetting("lean_112_seen", "1");
    }
    if (!loaded.lean_108_seen) {
        // One time (2026-11-08: "a tiny tiny bit easier to dodge and maybe give it 20ms
        // more of invincibility"): a vr.ini written before carries lean_dodge_speed=1.12,
        // lean_dodge_dist_m=0.12 and lean_iframes_ms=250, the old defaults. Other values stay.
        if (std::abs(loaded.lean_dodge_speed - 1.12f) < 1e-4f) {
            LOG_INFO(Core, "VR: lean_dodge_speed 1.12 -> 1.08 (the new default)");
            loaded.lean_dodge_speed = 1.08f;
            SaveSetting("lean_dodge_speed", "1.08");
        }
        if (std::abs(loaded.lean_dodge_dist_m - 0.12f) < 1e-4f) {
            LOG_INFO(Core, "VR: lean_dodge_dist_m 0.12 -> 0.11 (the new default)");
            loaded.lean_dodge_dist_m = 0.11f;
            SaveSetting("lean_dodge_dist_m", "0.11");
        }
        if (loaded.lean_iframes_ms == 250) {
            LOG_INFO(Core, "VR: lean_iframes_ms 250 -> 270 (the new default)");
            loaded.lean_iframes_ms = 270;
            SaveSetting("lean_iframes_ms", "270");
        }
        loaded.lean_108_seen = true;
        SaveSetting("lean_108_seen", "1");
    }
    if (!loaded.lean_107_seen) {
        // One time (2026-11-10: "let's do 1.07m/s speed required"): a vr.ini written
        // before carries lean_dodge_speed=1.08, the old default. Another value stays.
        if (std::abs(loaded.lean_dodge_speed - 1.08f) < 1e-4f) {
            LOG_INFO(Core, "VR: lean_dodge_speed 1.08 -> 1.07 (the new default)");
            loaded.lean_dodge_speed = 1.07f;
            SaveSetting("lean_dodge_speed", "1.07");
        }
        loaded.lean_107_seen = true;
        SaveSetting("lean_107_seen", "1");
    }
    if (!loaded.lean_104_seen) {
        // One time (2026-11-10: "make it be 1.04 m/s ... also give 10ms more to the duck
        // dodge"): a vr.ini written before carries lean_dodge_speed=1.07 (1.08 was moved to it just
        // above) and duck_iframes_ms=125, the old defaults. Other values stay.
        if (std::abs(loaded.lean_dodge_speed - 1.07f) < 1e-4f) {
            LOG_INFO(Core, "VR: lean_dodge_speed 1.07 -> 1.04 (the new default)");
            loaded.lean_dodge_speed = 1.04f;
            SaveSetting("lean_dodge_speed", "1.04");
        }
        if (loaded.duck_iframes_ms == 125) {
            LOG_INFO(Core, "VR: duck_iframes_ms 125 -> 135 (the new default)");
            loaded.duck_iframes_ms = 135;
            SaveSetting("duck_iframes_ms", "135");
        }
        loaded.lean_104_seen = true;
        SaveSetting("lean_104_seen", "1");
    }
    if (!loaded.lean_100_seen) {
        // Slightly easier leans: migrate the previous default once, preserving other values.
        if (std::abs(loaded.lean_dodge_speed - 1.04f) < 1e-4f) {
            LOG_INFO(Core, "VR: lean_dodge_speed 1.04 -> 1.00 (the new default)");
            loaded.lean_dodge_speed = 1.00f;
            SaveSetting("lean_dodge_speed", "1.00");
        }
        loaded.lean_100_seen = true;
        SaveSetting("lean_100_seen", "1");
    }
    if (!loaded.lean_096_seen) {
        // One time (2026-11-20: "make the lean dodge a tiny tiny tiny bit easier to
        // trigger (lower speed wise), and give it 10ms more invincibility", then "0.96m/s to
        // trigger please"): a vr.ini written before carries lean_dodge_speed=1.00 and
        // lean_iframes_ms=270, the old defaults. Other values stay.
        if (std::abs(loaded.lean_dodge_speed - 1.00f) < 1e-4f) {
            LOG_INFO(Core, "VR: lean_dodge_speed 1.00 -> 0.96 (the new default)");
            loaded.lean_dodge_speed = 0.96f;
            SaveSetting("lean_dodge_speed", "0.96");
        }
        if (loaded.lean_iframes_ms == 270) {
            LOG_INFO(Core, "VR: lean_iframes_ms 270 -> 280 (the new default)");
            loaded.lean_iframes_ms = 280;
            SaveSetting("lean_iframes_ms", "280");
        }
        loaded.lean_096_seen = true;
        SaveSetting("lean_096_seen", "1");
    }
    if (!loaded.lean_0925_seen) {
        if (std::abs(loaded.lean_dodge_speed - 0.96f) < 1e-4f) {
            loaded.lean_dodge_speed = 0.925f;
            SaveSetting("lean_dodge_speed", "0.925");
        }
        loaded.lean_0925_seen = true;
        SaveSetting("lean_0925_seen", "1");
    }
    if (!loaded.lean_0895_seen) {
        // The user, 2026-12-09: the lean triggers at 0.03 m/s less. A vr.ini written before
        // carries lean_dodge_speed=0.925, the old default. Another value stays.
        if (std::abs(loaded.lean_dodge_speed - 0.925f) < 1e-4f) {
            loaded.lean_dodge_speed = 0.895f;
            SaveSetting("lean_dodge_speed", "0.895");
        }
        loaded.lean_0895_seen = true;
        SaveSetting("lean_0895_seen", "1");
    }
    if (!loaded.lean_0875_seen) {
        if (std::abs(loaded.lean_dodge_speed - 0.895f) < 1e-4f) {
            loaded.lean_dodge_speed = Lean::DefaultSpeed;
            SaveSetting("lean_dodge_speed", "0.875");
        }
        if (std::abs(loaded.lean_dodge_dist_m - 0.11f) < 1e-4f) {
            loaded.lean_dodge_dist_m = 0.10f; // (moved on below)
            SaveSetting("lean_dodge_dist_m", "0.10");
        }
        loaded.lean_0875_seen = true;
        SaveSetting("lean_0875_seen", "1");
    }
    if (!loaded.lean_095_seen) {
        // One time (the user, 2026-12-21: "make the full lean require 0.5cm less to trigger"): a
        // vr.ini written before carries 0.10, the old default. Other values stay.
        if (std::abs(loaded.lean_dodge_dist_m - 0.10f) < 1e-4f) {
            LOG_INFO(Core, "VR: lean_dodge_dist_m 0.10 -> 0.095 (the new default)");
            loaded.lean_dodge_dist_m = Lean::DefaultDistance;
            SaveSetting("lean_dodge_dist_m", "0.095");
        }
        loaded.lean_095_seen = true;
        SaveSetting("lean_095_seen", "1");
    }
    if (!loaded.lean_cd_470_seen) {
        // One time (2026-11-20: "it would be nice if the cooldown is 0.47s"): a vr.ini
        // written before carries the old default 480. Other values stay.
        if (std::abs(loaded.lean_iframes_cooldown_ms - 480.0f) < 0.5f) {
            LOG_INFO(Core, "VR: lean_iframes_cooldown_ms 480 -> 470 (the new default)");
            loaded.lean_iframes_cooldown_ms = 470.0f;
            SaveSetting("lean_iframes_cooldown_ms", "470");
        }
        loaded.lean_cd_470_seen = true;
        SaveSetting("lean_cd_470_seen", "1");
    }
    if (!loaded.lean_cd_500_seen) {
        // One time (the user, 2026-12-17: "make the cooldown 500ms"): a vr.ini written before
        // carries the old default 470. Other values stay.
        if (std::abs(loaded.lean_iframes_cooldown_ms - 470.0f) < 0.5f) {
            LOG_INFO(Core, "VR: lean_iframes_cooldown_ms 470 -> 500 (the new default)");
            loaded.lean_iframes_cooldown_ms = 500.0f;
            SaveSetting("lean_iframes_cooldown_ms", "500");
        }
        loaded.lean_cd_500_seen = true;
        SaveSetting("lean_cd_500_seen", "1");
    }
    if (!loaded.duck_127_seen) {
        // One time (2026-11-20: "make the duck dodge a tiny tiny bit easier to trigger
        // (Speed wise), and give it like 10ms more invincibility"): a vr.ini written before
        // carries duck_speed=1.3 and duck_iframes_ms=135, the old defaults. Other values stay.
        if (std::abs(loaded.duck_speed - 1.3f) < 1e-4f) {
            LOG_INFO(Core, "VR: duck_speed 1.3 -> 1.27 (the new default)");
            loaded.duck_speed = 1.27f;
            SaveSetting("duck_speed", "1.27");
        }
        if (loaded.duck_iframes_ms == 135) {
            LOG_INFO(Core, "VR: duck_iframes_ms 135 -> 145 (the new default)");
            loaded.duck_iframes_ms = 145;
            SaveSetting("duck_iframes_ms", "145");
        }
        loaded.duck_127_seen = true;
        SaveSetting("duck_127_seen", "1");
    }
    if (!loaded.duck_124_seen) {
        // Upgrade each former default independently, preserving custom values and off (0).
        if (std::abs(loaded.duck_speed - 1.27f) < 1e-4f) {
            loaded.duck_speed = Lean::DefaultDuckSpeed;
            SaveSetting("duck_speed", "1.24");
        }
        if (loaded.duck_iframes_ms == 145) {
            loaded.duck_iframes_ms = 160;
            SaveSetting("duck_iframes_ms", "160");
        }
        loaded.duck_124_seen = true;
        SaveSetting("duck_124_seen", "1");
    }
    if (!loaded.duck_170_seen) {
        // One time (the user, 2026-12-21: "the duck dodge a tiny bit"). Other values stay.
        if (loaded.duck_iframes_ms == 160) {
            loaded.duck_iframes_ms = Lean::DefaultDuckMs;
            SaveSetting("duck_iframes_ms", std::to_string(Lean::DefaultDuckMs));
        }
        loaded.duck_170_seen = true;
        SaveSetting("duck_170_seen", "1");
    }
    if (!loaded.heavy_130_seen) {
        // One time (2026-11-01: heavies "special, not easy to trigger"): a vr.ini
        // written before carries heavy_windup_deg=110, the old default. Another value stays.
        if (std::abs(loaded.heavy_windup_deg - 110.0f) < 1e-3f) {
            LOG_INFO(Core, "VR: heavy_windup_deg 110 -> 130 (the new default)");
            loaded.heavy_windup_deg = 130.0f;
            SaveSetting("heavy_windup_deg", "130");
        }
        loaded.heavy_130_seen = true;
        SaveSetting("heavy_130_seen", "1");
    }
    if (!loaded.fill_lights_lazy_seen) {
        // One time (2026-10-29: the lazy fill lights for everyone): a vr.ini written
        // before carries body_fill_lights=0, the old default. 1, someone's own choice, stays, and
        // 0 chosen after this is kept.
        if (loaded.body_fill_lights == 0) {
            LOG_INFO(Core, "VR: body_fill_lights 0 -> 2 (the new default, a lazy camera)");
            loaded.body_fill_lights = 2;
            SaveSetting("body_fill_lights", "2");
        }
        loaded.fill_lights_lazy_seen = true;
        SaveSetting("fill_lights_lazy_seen", "1");
    }
    if (!loaded.fill_lights_075_seen) {
        // One time (2026-11-02: "ever so slightly up the dampening", a tiny amount
        // sideways, a little more up and down): a vr.ini written before carries the old defaults,
        // fill_light_yaw_share=0.8, fill_light_pitch_share=0.15 and fill_light_pitch_catchup=0.8.
        // Other values stay.
        if (std::abs(loaded.fill_light_yaw_share - 0.8f) < 1e-4f) {
            LOG_INFO(Core, "VR: fill_light_yaw_share 0.8 -> 0.75 (the new default)");
            loaded.fill_light_yaw_share = 0.75f;
            SaveSetting("fill_light_yaw_share", "0.75");
        }
        if (std::abs(loaded.fill_light_pitch_share - 0.15f) < 1e-4f) {
            LOG_INFO(Core, "VR: fill_light_pitch_share 0.15 -> 0.1 (the new default)");
            loaded.fill_light_pitch_share = 0.1f;
            SaveSetting("fill_light_pitch_share", "0.1");
        }
        if (std::abs(loaded.fill_light_pitch_catchup - 0.8f) < 1e-4f) {
            LOG_INFO(Core, "VR: fill_light_pitch_catchup 0.8 -> 1 (the new default)");
            loaded.fill_light_pitch_catchup = 1.0f;
            SaveSetting("fill_light_pitch_catchup", "1");
        }
        loaded.fill_lights_075_seen = true;
        SaveSetting("fill_lights_075_seen", "1");
    }
    if (!loaded.frame_hooks_seen) {
        // One time (2026-10-27: the hooks on for everyone, auto-updates too): a vr.ini
        // that carries frame_hooks=0 from a test build gets the hooks. One set to 0 after this
        // (the hidden way back to 60 FPS++) stays.
        if (!loaded.frame_hooks) {
            LOG_INFO(Core, "VR: frame_hooks 0 -> 1 (the new default)");
            loaded.frame_hooks = true;
            SaveSetting("frame_hooks", "1");
        }
        loaded.frame_hooks_seen = true;
        SaveSetting("frame_hooks_seen", "1");
    }
    if (auto& quick = Quick::GetQuickSettings(); !quick.throw_nudge_seen) {
        // Existing vr.ini files include explicit defaults. Only advance the old stock values.
        const Quick::QuickSettings defaults{};
        const auto update = [](const char* key, float& value, float old_default, float new_default) {
            if (value == old_default) {
                value = new_default;
                SaveSetting(key, fmt::format("{}", value));
            }
        };
        update("throw_assist", quick.throw_assist, 0.325f, defaults.throw_assist);
        update("throw_assist_unlocked", quick.throw_assist_unlocked, 0.285f,
               defaults.throw_assist_unlocked);
        update("knife_assist", quick.knife_assist, 0.875f, defaults.knife_assist);
        quick.throw_nudge_seen = true;
        SaveSetting("throw_nudge_seen", "1");
    }
    if (auto& quick = Quick::GetQuickSettings(); !quick.throw_assist_up2_seen) {
        // One time (the user, 2026-12-13: the throw auto-aim 2% stronger across the board, locked
        // on and not 2% more): a
        // vr.ini written before carries the old stock strengths. Another value stays.
        const Quick::QuickSettings defaults{};
        const auto update = [](const char* key, float& value, float old_default, float new_default) {
            if (value == old_default) {
                LOG_INFO(Core, "VR: {} {} -> {} (the new default)", key, value, new_default);
                value = new_default;
                SaveSetting(key, fmt::format("{}", value));
            }
        };
        update("throw_assist", quick.throw_assist, 0.35f, defaults.throw_assist);
        update("throw_assist_unlocked", quick.throw_assist_unlocked, 0.31f,
               defaults.throw_assist_unlocked);
        update("knife_assist", quick.knife_assist, 0.90f, defaults.knife_assist);
        quick.throw_assist_up2_seen = true;
        SaveSetting("throw_assist_up2_seen", "1");
    }
    // (301: the 3.01 m/s default of 2026-12-14 also moves a saved 3.05, the default before it.)
    if (auto& whip = Whip::GetWhipSettings(); !whip.cutter_unroll_301_seen) {
        if (whip.UsesOldCutterUnrollDefault()) {
            const float speed = Whip::CutterLab::DefaultStartSpeed;
            LOG_INFO(Core, "VR: whip_cutter_unroll_speed {} -> {} (the new default)",
                     whip.cutter_lab.pstart, speed);
            whip.cutter_lab.pstart = speed;
            SaveSetting("whip_cutter_unroll_speed", fmt::format("{}", speed));
        }
        whip.cutter_unroll_305_seen = true;
        SaveSetting("cutter_unroll_305_seen", "1");
        whip.cutter_unroll_301_seen = true;
        SaveSetting("cutter_unroll_301_seen", "1");
    }
    if (auto& melee = Melee::GetMeleeSettings(); !melee.charge_146_seen) {
        if (melee.UsesOldChargeDefault()) {
            LOG_INFO(Core, "VR: melee_charge_s {} -> {} (the new default)", melee.charge_s,
                     Melee::MeleeSettings::DefaultChargeS);
            melee.charge_s = Melee::MeleeSettings::DefaultChargeS;
            SaveSetting("melee_charge_s", fmt::format("{}", melee.charge_s));
        }
        melee.charge_146_seen = true;
        SaveSetting("charge_146_seen", "1");
    }
    if (auto& melee = Melee::GetMeleeSettings(); !melee.regen_10ms_seen) {
        // One time (the user, 2026-12-10: the light swing's regen pause 10 ms shorter for every
        // weapon): a vr.ini written before carries 0.34 / 0.43 / 0.68, the old defaults. Another
        // value stays.
        const Melee::MeleeSettings d{};
        const auto move = [&](float& value, float old, float now, const char* key) {
            if (std::abs(value - old) < 1e-4f) {
                LOG_INFO(Core, "VR: {} {} -> {} (the new default)", key, old, now);
                value = now;
                SaveSetting(key, fmt::format("{}", now));
            }
        };
        const auto& old = Melee::MeleeSettings::OldLightRegenPauseS;
        move(melee.light_regen_pause_s, old[0], d.light_regen_pause_s, "melee_light_regen_pause_s");
        move(melee.light_regen_pause_medium_s, old[1], d.light_regen_pause_medium_s,
             "melee_light_regen_pause_medium_s");
        move(melee.light_regen_pause_large_s, old[2], d.light_regen_pause_large_s,
             "melee_light_regen_pause_large_s");
        melee.regen_10ms_seen = true;
        SaveSetting("regen_10ms_seen", "1");
    }
    if (auto& melee = Melee::GetMeleeSettings(); !melee.large_660_seen) {
        // One time (the user, 2026-12-10: "660ms for large please"): a vr.ini written by the 670 ms
        // build carries 0.67 for large weapons. Another value stays.
        const Melee::MeleeSettings d{};
        if (std::abs(melee.light_regen_pause_large_s - Melee::MeleeSettings::OldLargeRegenPause670S) <
            1e-4f) {
            LOG_INFO(Core, "VR: melee_light_regen_pause_large_s 0.67 -> {} (the new default)",
                     d.light_regen_pause_large_s);
            melee.light_regen_pause_large_s = d.light_regen_pause_large_s;
            SaveSetting("melee_light_regen_pause_large_s",
                        fmt::format("{}", d.light_regen_pause_large_s));
        }
        melee.large_660_seen = true;
        SaveSetting("large_660_seen", "1");
    }
    if (auto& melee = Melee::GetMeleeSettings(); !melee.regen_1213_seen) {
        // One time (the user, 2026-12-13: the light swing's regen pause 20 ms longer for every
        // weapon, 50 ms for large ones): a vr.ini written before carries 0.33 / 0.42 / 0.66, the
        // old defaults. Another value stays.
        const Melee::MeleeSettings d{};
        const auto move = [&](float& value, float old, float now, const char* key) {
            if (std::abs(value - old) < 1e-4f) {
                LOG_INFO(Core, "VR: {} {} -> {} (the new default)", key, old, now);
                value = now;
                SaveSetting(key, fmt::format("{}", now));
            }
        };
        const auto& old = Melee::MeleeSettings::OldLightRegenPause1210S;
        move(melee.light_regen_pause_s, old[0], d.light_regen_pause_s, "melee_light_regen_pause_s");
        move(melee.light_regen_pause_medium_s, old[1], d.light_regen_pause_medium_s,
             "melee_light_regen_pause_medium_s");
        move(melee.light_regen_pause_large_s, old[2], d.light_regen_pause_large_s,
             "melee_light_regen_pause_large_s");
        melee.regen_1213_seen = true;
        SaveSetting("regen_1213_seen", "1");
    }
    if (auto& melee = Melee::GetMeleeSettings(); !melee.large_790_seen) {
        // One time (the user, 2026-12-13: "big heavy weapons ... add +80ms of stamina regen
        // pause"): a vr.ini written by the 710 ms builds carries 0.71 for large. Another value stays.
        const Melee::MeleeSettings d{};
        if (std::abs(melee.light_regen_pause_large_s - Melee::MeleeSettings::OldLargeRegenPause710S) <
            1e-4f) {
            LOG_INFO(Core, "VR: melee_light_regen_pause_large_s 0.71 -> {} (the new default)",
                     d.light_regen_pause_large_s);
            melee.light_regen_pause_large_s = d.light_regen_pause_large_s;
            SaveSetting("melee_light_regen_pause_large_s",
                        fmt::format("{}", d.light_regen_pause_large_s));
        }
        melee.large_790_seen = true;
        SaveSetting("large_790_seen", "1");
    }
    if (auto& melee = Melee::GetMeleeSettings(); !melee.regen_1220_seen) {
        // One time (the user, 2026-12-20: "make the stamina regen like 10ms less (just 10ms)"): a
        // vr.ini written before carries 0.35 / 0.44 / 0.79, the old defaults. Another value stays.
        const Melee::MeleeSettings d{};
        const auto move = [&](float& value, float old, float now, const char* key) {
            if (std::abs(value - old) < 1e-4f) {
                LOG_INFO(Core, "VR: {} {} -> {} (the new default)", key, old, now);
                value = now;
                SaveSetting(key, fmt::format("{}", now));
            }
        };
        const auto& old = Melee::MeleeSettings::OldLightRegenPause1213S;
        move(melee.light_regen_pause_s, old[0], d.light_regen_pause_s, "melee_light_regen_pause_s");
        move(melee.light_regen_pause_medium_s, old[1], d.light_regen_pause_medium_s,
             "melee_light_regen_pause_medium_s");
        move(melee.light_regen_pause_large_s, old[2], d.light_regen_pause_large_s,
             "melee_light_regen_pause_large_s");
        melee.regen_1220_seen = true;
        SaveSetting("regen_1220_seen", "1");
    }
    if (auto& melee = Melee::GetMeleeSettings(); !melee.regen_425_760_seen) {
        // Only upgrade the exact defaults written by the previous build. Players
        // can set either old value again after this pass.
        const Melee::MeleeSettings d{};
        const auto& old = Melee::MeleeSettings::OldLightRegenPause1220S;
        if (melee.light_regen_pause_medium_s == old[1]) {
            melee.light_regen_pause_medium_s = d.light_regen_pause_medium_s;
            SaveSetting("melee_light_regen_pause_medium_s",
                        fmt::format("{}", d.light_regen_pause_medium_s));
        }
        if (melee.light_regen_pause_large_s == old[2]) {
            melee.light_regen_pause_large_s = d.light_regen_pause_large_s;
            SaveSetting("melee_light_regen_pause_large_s",
                        fmt::format("{}", d.light_regen_pause_large_s));
        }
        melee.regen_425_760_seen = true;
        SaveSetting("regen_425_760_seen", "1");
    }
    if (auto& quick = Quick::GetQuickSettings(); !quick.molotov_wide_seen) {
        // One time (the user, 2026-11-30: Molotovs easier to shoot, "strengthen that a bit"): a
        // vr.ini written before carries molotov_burst_deg=12, the old default. Another value stays.
        if (quick.molotov_burst_deg == 12.0f) {
            LOG_INFO(Core, "VR: molotov_burst_deg 12 -> 16 (the new default)");
            quick.molotov_burst_deg = 16.0f;
            SaveSetting("molotov_burst_deg", "16");
        }
        quick.molotov_wide_seen = true;
        SaveSetting("molotov_wide_seen", "1");
    }
    if (auto& quick = Quick::GetQuickSettings(); !quick.molotov_wide19_seen) {
        // One time (the user, 2026-12-18: "a tiny bit easier"): a saved 16, the old default
        // (or the 12 moved to it just above), becomes 19. Another value stays.
        if (quick.molotov_burst_deg == 16.0f) {
            LOG_INFO(Core, "VR: molotov_burst_deg 16 -> 19 (the new default)");
            quick.molotov_burst_deg = 19.0f;
            SaveSetting("molotov_burst_deg", "19");
        }
        quick.molotov_wide19_seen = true;
        SaveSetting("molotov_wide19_seen", "1");
    }
    if (auto& quick = Quick::GetQuickSettings(); !quick.fan_seen) {
        // One time (2026-10-27: Fan A the default): a vr.ini written before carries
        // quick_arc_pick=hover, the old default. sector, someone's own choice, stays, and Boxes
        // (hover) chosen after this is kept.
        if (!quick.pick_fan && !quick.pick_sector) {
            LOG_INFO(Core, "VR: quick_arc_pick hover -> fan (the new default)");
            quick.pick_fan = true;
            SaveSetting("quick_arc_pick", "fan");
        }
        // The look's key too (an old vr.ini has none): the launcher then shows Fan A or Fan B,
        // never "Custom".
        SaveSetting("quick_fan_style", quick.fan_style == 1 ? "brass" : "lancet");
        quick.fan_seen = true;
        SaveSetting("quick_fan_seen", "1");
    }
    if (auto& two = TwoHand::GetTwoHandSettings(); !two.zone_seen) {
        // One time (0.8.3, the tester 2026-10-28: the handle zone 9 -> 11 cm): every vr.ini written
        // before carries two_hand_zone_cm=9, the old default. Another value someone chose stays,
        // and a 9 set after this is kept.
        if (std::abs(two.zone_m - 0.09f) < 1e-4f) {
            LOG_INFO(Core, "VR: two_hand_zone_cm 9 -> 11 (the new default)");
            two.zone_m = 0.11f;
            SaveSetting("two_hand_zone_cm", "11");
        }
        two.zone_seen = true;
        SaveSetting("two_hand_zone_seen", "1");
    }
    if (auto& two = TwoHand::GetTwoHandSettings(); !two.zone_1125_seen) {
        // One time (the tester 2026-11-25: the handle zone 11 -> 11.3 cm, a little easier to take
        // with both hands): every vr.ini written before carries two_hand_zone_cm=11, the old
        // default (a 9 became 11 just above), or 11.34, the default for an hour the same evening
        // (d6feb2940, flag two_hand_zone_1134_seen). Another value someone chose stays, and an 11
        // set after this is kept.
        if (std::abs(two.zone_m - 0.11f) < 1e-4f || std::abs(two.zone_m - 0.1134f) < 1e-4f) {
            LOG_INFO(Core, "VR: two_hand_zone_cm {:.2f} -> 11.3 (the new default)", two.zone_m * 100.0f);
            two.zone_m = 0.113f;
            SaveSetting("two_hand_zone_cm", "11.3");
        }
        two.zone_1125_seen = true;
        SaveSetting("two_hand_zone_1125_seen", "1");
    }
    if (auto& two = TwoHand::GetTwoHandSettings(); !two.damage_seen) {
        // One time (the tester 2026-11-04: two-handed swings x1.05 -> x0.90): every vr.ini written
        // before carries two_hand_damage=1.05, or 1.1 (the default until 2026-10-13). Another
        // value someone chose stays, and a 1.05 set after this is kept.
        if (std::abs(two.damage - 1.05f) < 1e-4f || std::abs(two.damage - 1.1f) < 1e-4f) {
            LOG_INFO(Core, "VR: two_hand_damage {:.2f} -> 0.9 (the new default)", two.damage);
            two.damage = 0.9f;
            SaveSetting("two_hand_damage", "0.9");
        }
        two.damage_seen = true;
        SaveSetting("two_hand_damage_seen", "1");
    }
    if (auto& tricks = Tricks::GetTrickSettings(); !tricks.pull_seen) {
        // One time (2026-11-10: the split blades' pull 18 -> 15 cm): every vr.ini
        // written before carries hand_transform_pull_cm=18, the old default. Another value
        // someone chose stays, and an 18 set after this is kept.
        if (std::abs(tricks.pull_m - 0.18f) < 1e-4f) {
            LOG_INFO(Core, "VR: hand_transform_pull_cm 18 -> 15 (the new default)");
            tricks.pull_m = 0.15f;
            SaveSetting("hand_transform_pull_cm", "15");
        }
        tricks.pull_seen = true;
        SaveSetting("hand_transform_pull_seen", "1");
    }
    if (auto& tricks = Tricks::GetTrickSettings(); !tricks.cooldown_seen) {
        // One time (2026-11-10: Tonitrus' charge and the Boom Hammer's ignition again
        // after 8.5 s, was 10): every vr.ini written before carries charge_cooldown_s=10, the old
        // default. Another value someone chose stays, and a 10 set after this is kept.
        if (std::abs(tricks.charge_cooldown_s - 10.0f) < 1e-4f) {
            LOG_INFO(Core, "VR: charge_cooldown_s 10 -> 8.5 (the new default)");
            tricks.charge_cooldown_s = 8.5f;
            SaveSetting("charge_cooldown_s", "8.5");
        }
        tricks.cooldown_seen = true;
        SaveSetting("charge_cooldown_seen", "1");
    }
    // One time each (2026-11-26: the ladder fast climb to start "a tiny bit faster",
    // "make it be 0.4s", then "make the ladder kick in at 360ms"): every vr.ini written before
    // carries cinematic_ladder_enter_delay_ms=500 (before 0.9.77) or 400 (0.9.77), the old
    // defaults. Another value someone chose stays, and a 500 or 400 set after its step is kept.
    if (!loaded.ladder_enter_400_seen) {
        if (std::abs(loaded.cinematic_ladder_enter_delay_ms - 500.0f) < 1e-3f) {
            LOG_INFO(Core, "VR: cinematic_ladder_enter_delay_ms 500 -> 400 (the 0.9.77 default)");
            loaded.cinematic_ladder_enter_delay_ms = 400.0f;
            SaveSetting("cinematic_ladder_enter_delay_ms", "400");
        }
        loaded.ladder_enter_400_seen = true;
        SaveSetting("ladder_enter_400_seen", "1");
    }
    if (!loaded.ladder_enter_360_seen) {
        if (std::abs(loaded.cinematic_ladder_enter_delay_ms - 400.0f) < 1e-3f) {
            LOG_INFO(Core, "VR: cinematic_ladder_enter_delay_ms 400 -> 360 (the new default)");
            loaded.cinematic_ladder_enter_delay_ms = 360.0f;
            SaveSetting("cinematic_ladder_enter_delay_ms", "360");
        }
        loaded.ladder_enter_360_seen = true;
        SaveSetting("ladder_enter_360_seen", "1");
    }
    // Upgrade the former default once; preserve custom cutoffs and subsequent user edits.
    if (!loaded.ladder_min_1000_seen) {
        if (loaded.cinematic_ladder_min_flat_ms == 1500.0f) {
            loaded.cinematic_ladder_min_flat_ms = 1000.0f;
            SaveSetting("cinematic_ladder_min_flat_ms", "1000");
        }
        loaded.ladder_min_1000_seen = true;
        SaveSetting("ladder_min_1000_seen", "1");
    }
    if (!loaded.newgfx_096_seen) {
        // One time (0.9.6): a vr.ini written by 0.9.5 or before carries water_reflections (that
        // version's default, or the launcher's 0 for a small card), the only one of the new
        // graphics' keys it knew. From 0.9.6 it is by the card (card_tier.h): the old line goes,
        // and a choice made after this stays.
        RemoveSetting("water_reflections");
        loaded.water_reflections = LightingDefaults(
            CardMemoryBytes(), g_flat_graphics.load(std::memory_order_relaxed)).water_reflections;
        loaded.newgfx_096_seen = true;
        SaveSetting("newgfx_096_seen", "1");
    }
    if (!loaded.ladder_skip_on_seen) {
        // One time (2026-11-07: ladder skip on by default): a vr.ini written by 0.9.2
        // carries cinematic_ladder_skip=0, its default then. A 0 set after this is kept.
        if (!loaded.cinematic_ladder_skip) {
            LOG_INFO(Core, "VR: cinematic_ladder_skip 0 -> 1 (the new default)");
            loaded.cinematic_ladder_skip = true;
            SaveSetting("cinematic_ladder_skip", "1");
        }
        loaded.ladder_skip_on_seen = true;
        SaveSetting("ladder_skip_on_seen", "1");
    }
    if (!loaded.lockon_smooth_seen) {
        // One time (the user, 2026-11-28: lock-on follow on by default, Smooth): a vr.ini written
        // by 0.9.78 or 0.9.79 carries lockon_follow=0, its default then. An Off chosen after this
        // is kept.
        if (loaded.lockon_follow == 0) {
            LOG_INFO(Core, "VR: lockon_follow 0 -> 3 (the new default, Smooth)");
            loaded.lockon_follow = 3;
            SaveSetting("lockon_follow", "3");
        }
        // The same versions wrote ui_lock_marker_scale=0.88, their default, into every new vr.ini
        // (the key is on no page), so the smaller dot would never reach them. Any other size stays.
        if (loaded.ui_lock_marker_scale == 0.88f) {
            LOG_INFO(Core, "VR: ui_lock_marker_scale 0.88 -> 0.6 (the new default)");
            loaded.ui_lock_marker_scale = 0.6f;
            SaveSetting("ui_lock_marker_scale", "0.6");
        }
        loaded.lockon_smooth_seen = true;
        SaveSetting("lockon_smooth_seen", "1");
    }
    if (loaded.physical_evasion && loaded.lean_dodge) {
        // A quick lean would both roll and move the hurtboxes.
        loaded.lean_dodge = false;
        LOG_WARNING(Core, "VR: lean_dodge=1 is ignored while physical_evasion=1 (leaning moves "
                          "your hurtboxes instead of dodging)");
    }
    // Older generated files include camera_roll=0. Adopt the new default once so a later
    // camera_roll=0 still opts out.
    if (!loaded.camera_roll_on_seen) {
        if (!loaded.camera_roll) {
            loaded.camera_roll = true;
            SaveSetting("camera_roll", "1");
        }
        loaded.camera_roll_on_seen = true;
        SaveSetting("camera_roll_on_seen", "1");
    }
    LOG_INFO(Core, "VR: camera_roll={}", loaded.camera_roll ? 1 : 0);
    ApplySessionStyle(loaded);
    // Arcade mode (core/vr/assist_settings.h): Soulslike Experience unticked, in first person with
    // motion controls (no gamepad style, no flat screen). The launcher's choice, for this session.
    UpdateArcade(loaded);
    Assists::live.SetSessionArcade(Assists::live.OwnArcade()); // (what a host gives his room)
    PublishFrameSettings();
    if (g_flat_graphics.load(std::memory_order_relaxed)) {
        LOG_INFO(Core, "Flat graphics: lamp shadows {} (tier {}), ambient occlusion {}, bounce light {}, lamp glow {}, "
                       "moon shafts {}, fog banks {}, water reflections {}, wet streets {}",
                 loaded.light_shadows, loaded.light_shadow_tier, loaded.ambient_occlusion, loaded.bounce_light,
                 loaded.fog_light, loaded.moon_shafts, loaded.fog_banks, loaded.water_reflections, loaded.wet_streets);
    }
    LOG_INFO(Core, "VR: loaded settings from {}", Common::FS::PathToUTF8String(path));
}

PlayStyle::Style CurrentPlayStyle() {
    return static_cast<PlayStyle::Style>(S().settings.play_style);
}

bool PlayStyleForces(std::string_view key) {
    return S().play_style_live.load(std::memory_order_acquire) &&
           (PlayStyle::IsForced(CurrentPlayStyle(), Ini::Trim(key)) ||
            (FlatFirstPerson() && FlatLook::IsForced(Ini::Trim(key))));
}

const char* UiClassName(UiClass cls) {
    switch (cls) {
    case UiClass::None:
        return "none";
    case UiClass::Full:
        return "menu";
    case UiClass::Dialog:
        return "dialog";
    case UiClass::Note:
        return "note";
    }
    return "?";
}

void PublishGameMenu(bool open, float zoom, UiClass cls, float pitch_deg, s32 grid_cell) {
    auto& st = S();
    const s64 now = NowNs();
    st.game_menu.store(open, std::memory_order_relaxed);
    st.game_menu_zoom.store(open ? std::clamp(zoom, 1.0f, 3.0f) : 1.0f, std::memory_order_relaxed);
    st.game_menu_pitch.store(open ? std::clamp(pitch_deg, -30.0f, 30.0f) : 0.0f,
                             std::memory_order_relaxed);
    st.game_menu_class.store(static_cast<u8>(open ? cls : UiClass::None),
                             std::memory_order_relaxed);
    st.game_menu_grid.store(open ? std::max(grid_cell, -2) : -2, std::memory_order_relaxed);
    if (open) {
        st.game_menu_open_ns.store(now, std::memory_order_relaxed);
    }
    st.game_menu_ns.store(now, std::memory_order_release);
}

namespace {
constexpr s64 TalkStuckNs = 60'000'000'000; // a line flag on this long in a row is not trusted
constexpr s64 TalkUiNs = 30'000'000'000;    // the talk UI counts this long after the last line
constexpr s64 TalkGraceNs = 3'000'000'000;  // the conversation lasts this long after both end
} // Anonymous namespace

void PublishNpcSubtitle(bool shown) {
    if (shown) {
        S().npc_subtitle_ns.store(NowNs(), std::memory_order_relaxed);
    }
}

bool IsNpcSubtitleUp() {
    const s64 stamp = S().npc_subtitle_ns.load(std::memory_order_relaxed);
    const s64 now = NowNs();
    return stamp != 0 && now >= stamp && now - stamp < 500'000'000;
}

void PublishNpcTalking(bool talking, bool talk_ui) {
    auto& st = S();
    const s64 now = NowNs();
    if (talking && !st.npc_talking.load(std::memory_order_relaxed)) {
        st.npc_talk_since_ns.store(now, std::memory_order_relaxed);
    }
    const bool line =
        talking && now - st.npc_talk_since_ns.load(std::memory_order_relaxed) < TalkStuckNs;
    if (line) {
        st.npc_line_ns.store(now, std::memory_order_relaxed);
    }
    const s64 last_line = st.npc_line_ns.load(std::memory_order_relaxed);
    if (line || (talk_ui && last_line != 0 && now - last_line < TalkUiNs)) {
        st.npc_conversation_ns.store(now, std::memory_order_relaxed);
    }
    st.npc_talking.store(talking, std::memory_order_relaxed);
    st.npc_talk_ns.store(now, std::memory_order_release);
}

namespace {
std::atomic<bool> g_area_dim_removed{false};
} // Anonymous namespace

void PublishAreaDimRemoved(bool removed) {
    g_area_dim_removed.store(removed, std::memory_order_release);
}

bool IsAreaDimRemoved() {
    return g_area_dim_removed.load(std::memory_order_acquire);
}

namespace {
std::atomic<u64> g_transition_texture_cleanup{0};
std::atomic<s64> g_lamp_warp_ns{0};
std::atomic<s64> g_lamp_arrival_ns{0};
std::atomic<s64> g_player_arrival_ns{0};
} // Anonymous namespace

namespace {
std::atomic<s64> g_lamp_box_hidden_ns{0};
} // Anonymous namespace

void PublishLampBoxHidden(bool hidden) {
    g_lamp_box_hidden_ns.store(hidden ? NowNs() : 0, std::memory_order_release);
}

bool IsLampBoxHidden() {
    const s64 at = g_lamp_box_hidden_ns.load(std::memory_order_acquire);
    return at != 0 && NowNs() - at < 500'000'000;
}

void RequestTransitionTextureCleanup(bool area_changed) {
    // Preserve the strongest pending hint if the lamp arrival and generic player replacement
    // are published before the render thread consumes them. A later transition gets its own hint.
    u64 previous = g_transition_texture_cleanup.load(std::memory_order_relaxed);
    while (!g_transition_texture_cleanup.compare_exchange_weak(
        previous, ((previous & ~u64{1}) + 2) | (previous & 1) | u64{area_changed},
        std::memory_order_relaxed)) {}
}

u64 TakeTransitionTextureCleanupRequest() {
    return g_transition_texture_cleanup.fetch_and(~u64{1}, std::memory_order_relaxed);
}

void PublishLampWarp(bool arrived) {
    (arrived ? g_lamp_arrival_ns : g_lamp_warp_ns).store(NowNs(), std::memory_order_release);
}

bool LampWarpDeparting() {
    const s64 start = g_lamp_warp_ns.load(std::memory_order_acquire);
    const s64 now = NowNs();
    return start != 0 && g_lamp_arrival_ns.load(std::memory_order_acquire) < start &&
           now - start < 30'000'000'000;
}

bool LampWarpArrivedWithin(float seconds) {
    const s64 arrival = g_lamp_arrival_ns.load(std::memory_order_acquire);
    return arrival != 0 && arrival >= g_lamp_warp_ns.load(std::memory_order_acquire) &&
           NowNs() - arrival < static_cast<s64>(seconds * 1e9f);
}

void NotePlayerArrival() {
    g_player_arrival_ns.store(NowNs(), std::memory_order_release);
}

s64 LastPlayerArrivalNs() {
    return g_player_arrival_ns.load(std::memory_order_acquire);
}

bool PlayerArrivedWithin(float seconds) {
    const s64 arrival = g_player_arrival_ns.load(std::memory_order_acquire);
    return arrival != 0 && NowNs() - arrival < static_cast<s64>(seconds * 1e9f);
}

void PublishItemPickup(bool shown) {
    if (shown) {
        S().item_pickup_ns.store(NowNs(), std::memory_order_relaxed);
    }
}

bool IsItemPickupUp() {
    const s64 stamp = S().item_pickup_ns.load(std::memory_order_relaxed);
    const s64 now = NowNs();
    return stamp != 0 && now >= stamp && now - stamp < 1'000'000'000;
}

void PublishActionPrompt(bool shown) {
    if (shown) {
        S().action_prompt_ns.store(NowNs(), std::memory_order_relaxed);
    }
}

bool IsActionPromptUp() {
    const s64 stamp = S().action_prompt_ns.load(std::memory_order_relaxed);
    const s64 now = NowNs();
    // The game clears its flag before the movie finishes fading the prompt out.
    return stamp != 0 && now >= stamp && now - stamp < 1'000'000'000;
}

void PublishPlainHud(bool plain) {
    auto& st = S();
    const s64 now = NowNs();
    if (!plain) {
        st.busy_ui_ns.store(now, std::memory_order_relaxed);
    }
    st.plain_hud_ns.store(now, std::memory_order_release);
}

namespace {
std::atomic<u64> g_banner_serial{0};
std::atomic<u32> g_banner_type{0};
std::atomic<s64> g_banner_ns{0};
} // Anonymous namespace

void PublishBanner(u32 type) {
    g_banner_type.store(type, std::memory_order_relaxed);
    g_banner_ns.store(NowNs(), std::memory_order_relaxed);
    g_banner_serial.fetch_add(1, std::memory_order_release);
}

BannerEvent LatestBanner() {
    BannerEvent e{};
    e.serial = g_banner_serial.load(std::memory_order_acquire);
    e.type = g_banner_type.load(std::memory_order_relaxed);
    e.ns = g_banner_ns.load(std::memory_order_relaxed);
    return e;
}

bool IsPlainHud() {
    auto& st = S();
    const s64 now = NowNs();
    const s64 sample = st.plain_hud_ns.load(std::memory_order_acquire);
    // A second after the last prompt, text or talk: the frames drawn around it are not counted.
    return sample != 0 && now - sample < 500'000'000 &&
           now - st.busy_ui_ns.load(std::memory_order_relaxed) > 1'000'000'000 && !IsLockedOn() &&
           !IsNpcTalking();
}

bool IsHudTextUp() {
    auto& st = S();
    const s64 sample = st.plain_hud_ns.load(std::memory_order_acquire);
    return HudTextUp(NowNs(), sample, st.busy_ui_ns.load(std::memory_order_relaxed));
}

bool IsNpcTalking() {
    auto& st = S();
    const s64 stamp = st.npc_talk_ns.load(std::memory_order_acquire);
    const s64 now = NowNs();
    if (stamp == 0 || now - stamp >= 500'000'000) {
        return false;
    }
    const s64 conversation = st.npc_conversation_ns.load(std::memory_order_relaxed);
    return conversation != 0 && now - conversation < TalkGraceNs;
}

void SetVisceralFirstPerson(bool on) {
    S().visceral_first_person.store(on, std::memory_order_relaxed);
}

bool IsGameMenuOpen() {
    auto& st = S();
    const s64 stamp = st.game_menu_ns.load(std::memory_order_acquire);
    const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();
    return st.game_menu.load(std::memory_order_relaxed) && stamp != 0 &&
           now - stamp < 500'000'000;
}

UiClass DrawnFrameUiClass() {
    return static_cast<UiClass>(S().current_frame_ui_class);
}

UiClass GameMenuClass() {
    return IsGameMenuOpen()
               ? static_cast<UiClass>(S().game_menu_class.load(std::memory_order_relaxed))
               : UiClass::None;
}

float GameMenuPitchDeg() {
    return IsGameMenuOpen() ? S().game_menu_pitch.load(std::memory_order_relaxed) : 0.0f;
}

s32 GameMenuGridCell() {
    return IsGameMenuOpen() ? S().game_menu_grid.load(std::memory_order_relaxed) : -2;
}

MenuPresent MenuPresentMode() {
    const auto& s = S().settings;
    if (s.menu_present_set) {
        return static_cast<MenuPresent>(s.menu_present);
    }
    return s.menu_panel ? MenuPresent::Layer : MenuPresent::Hud;
}

void SetUiLayerAvailable(bool available) {
    S().ui_layer_available.store(available, std::memory_order_release);
}

bool UiLayerAvailable() {
    return S().ui_layer_available.load(std::memory_order_acquire);
}

s32 UiLayerFrameMode() {
    return S().current_frame_ui;
}

void NoteUiMarker(bool seen) {
    auto& st = S();
    if (seen || !IsGameMenuOpen()) {
        st.ui_marker_missing = 0;
        return;
    }
    if (++st.ui_marker_missing == 3 && !st.ui_marker_fallback.load(std::memory_order_relaxed)) {
        st.ui_marker_fallback.store(true, std::memory_order_relaxed);
        LOG_WARNING(Core, "VR ui: the open menu draws no composite (3 frames); it is shown on the "
                          "frozen menu panel until it closes");
    }
}

bool MenuPanelActive() {
    auto& st = S();
    const auto& s = st.settings;
    if (!s.menu_mode || !HasHeadset()) {
        return false;
    }
    switch (MenuPresentMode()) {
    case MenuPresent::Hud:
        return false;
    case MenuPresent::Layer:
        // The UI layer shows menus over the live world; the frozen panel only when it cannot
        // (off, unavailable, or a menu without the composite).
        if (st.ui_marker_fallback.load(std::memory_order_relaxed)) {
            if (!IsGameMenuOpen()) {
                st.ui_marker_fallback.store(false, std::memory_order_relaxed);
            }
        }
        if (const StereoConfig stereo = GetStereo();
            s.ui_layer == 1 && UiLayerAvailable() && !(stereo.stereo && stereo.mode == 0) &&
            !st.ui_marker_fallback.load(std::memory_order_relaxed)) {
            return false; // (the clip-shift mode has no UI layer)
        }
        break;
    case MenuPresent::Frozen:
        break;
    }
    // The virtual screen (chosen with Menu, or a cinematic's flat view) shows the game's own camera:
    // its menus stay on the screen, which is as large, instead of a panel over a frozen view that
    // is not being driven.
    if (GetDisplayMode() != DisplayMode::Auto || CinematicFlat()) {
        return false;
    }
    if (IsGameMenuOpen()) {
        return true;
    }
    // Chained menus (a talk list into a shop, Level Up) close and reopen within a frame or two.
    const s64 open = st.game_menu_open_ns.load(std::memory_order_relaxed);
    return open != 0 && NowNs() - open < 150'000'000;
}

float MenuPanelWidthDeg() {
    auto& st = S();
    return std::min(st.settings.menu_width_deg * st.game_menu_zoom.load(std::memory_order_relaxed),
                    150.0f);
}

void SetMenuPanelAim(bool shown, float yaw, float pitch) {
    auto& st = S();
    std::scoped_lock lk{st.menu_aim_mutex};
    if (shown) {
        // The presenter's thread also changes the space (ShiftTrackingSpace): this is its space.
        st.menu_aim = {true, yaw, pitch, st.space_serial.load(std::memory_order_acquire)};
    } else {
        st.menu_aim.valid = false;
    }
}

void SetEnabled(bool enabled) {
    S().enabled.store(enabled);
}

bool IsEnabled() {
    return S().enabled.load(std::memory_order_relaxed);
}

void SetFlatGraphics(bool on) {
    g_flat_graphics.store(on);
}
bool FlatRes(unsigned& width, unsigned& height) {
    const auto& st = S().settings;
    if (!g_flat_graphics.load(std::memory_order_relaxed) || st.flat_width <= 0 || st.flat_height <= 0) {
        return false;
    }
    width = static_cast<unsigned>(st.flat_width);
    height = static_cast<unsigned>(st.flat_height);
    return true;
}

int FlatFps() {
    return g_flat_graphics.load(std::memory_order_relaxed) ? std::clamp(S().settings.flat_fps, 30, 480) : 0;
}

bool FlatFineFog() {
    return g_flat_graphics.load(std::memory_order_relaxed) && S().settings.flat_fine_fog;
}
bool FlatScreen() {
    return g_flat_graphics.load(std::memory_order_relaxed);
}
void SetFlatCamera(DisplayMode initial) {
    FlatLook::turnaround.ChangeView(initial == DisplayMode::Auto);
    SetDisplayMode(initial);
    g_flat_graphics.store(true);
    g_flat_first_person.store(true);
    S().enabled.store(true);
    S().simulated.store(true);
}
bool FlatFirstPerson() {
    return g_flat_first_person.load(std::memory_order_relaxed);
}
bool HasHeadset() {
    return IsEnabled() && !FlatScreen();
}
bool GraphicsOn() {
    return S().enabled.load(std::memory_order_relaxed) || g_flat_graphics.load(std::memory_order_relaxed);
}

void SetSimulatedHead(bool enabled) {
    S().simulated.store(enabled);
}

bool IsSimulatedHead() {
    return S().simulated.load(std::memory_order_relaxed);
}

void PublishHead(const HeadState& state) {
    auto& st = S();
    std::scoped_lock lk{st.head_mutex};
    st.head = state;
    // The presenter publishes every sample after the ShiftTrackingSpace of the space it was
    // located in (same thread), so the current serial is that space's.
    st.head.space_serial = st.space_serial.load(std::memory_order_acquire);
    if (st.head.valid) {
        st.tracked_head = st.head;
    }
}

HeadState GetHead() {
    auto& st = S();
    if (st.simulated.load(std::memory_order_relaxed)) {
        return SimulatedHead();
    }
    std::scoped_lock lk{st.head_mutex};
    return st.head;
}

HeadState GetLastTrackedHead() {
    auto& st = S();
    if (st.simulated.load(std::memory_order_relaxed)) {
        return SimulatedHead();
    }
    std::scoped_lock lk{st.head_mutex};
    return st.head.valid ? st.head : st.tracked_head;
}

void PublishMonocularEye(s32 eye, u32 space_serial, s64 steady_ns, float zoom, float strength) {
    if (eye < 0 || eye > 1 || steady_ns <= 0 || !std::isfinite(zoom) ||
        !std::isfinite(strength)) {
        S().monocular_sample.store(0, std::memory_order_release);
        return;
    }
    S().monocular_zoom.store(std::clamp(zoom, 1.0f, VR::Monocular::MaxZoom),
                             std::memory_order_relaxed);
    S().monocular_strength.store(std::clamp(strength, 0.0f, 1.0f),
                                 std::memory_order_relaxed);
    const u64 ms = static_cast<u64>(steady_ns / 1'000'000) & 0xffff'ffffu;
    const u64 sample = (static_cast<u64>(space_serial & 0x3fff'ffffu) << 34) |
                       (ms << 2) | static_cast<u64>(eye + 1);
    S().monocular_sample.store(sample, std::memory_order_release);
}

s32 MonocularEye(u32 space_serial, s64 steady_ns) {
    const u64 sample = S().monocular_sample.load(std::memory_order_acquire);
    const u32 code = static_cast<u32>(sample & 3u);
    if (code == 0 || (sample >> 34) != (space_serial & 0x3fff'ffffu) || steady_ns <= 0) {
        return -1;
    }
    const u32 now_ms = static_cast<u32>(steady_ns / 1'000'000);
    const u32 sample_ms = static_cast<u32>((sample >> 2) & 0xffff'ffffu);
    return now_ms - sample_ms <= 180u ? static_cast<s32>(code) - 1 : -1;
}

float MonocularZoom() {
    return S().monocular_zoom.load(std::memory_order_relaxed);
}

float MonocularStrength() {
    return S().monocular_strength.load(std::memory_order_relaxed);
}

void PublishMonocularAim(bool valid, const std::array<float, 3>& aim,
                         const std::array<float, 3>& head, float gain) {
    bool finite = std::isfinite(gain);
    for (int i = 0; i < 3; ++i) {
        finite = finite && std::isfinite(aim[i]) && std::isfinite(head[i]);
    }
    S().monocular_aim.Store({aim[0], aim[1], aim[2], head[0], head[1], head[2], gain,
                             valid && finite ? 1u : 0u});
}

std::array<float, 2> MonocularShift(const Quat& head) {
    // A read that overlapped every try keeps this thread's last good aim (no jump back to the
    // centred window for a frame); before the first one there is no shift.
    thread_local MonocularAimSample aim{};
    S().monocular_aim.Load(aim, 4);
    if (aim.valid == 0) {
        return {0.0f, 0.0f};
    }
    // Carried to this head's forward first: the camera tick's head can be a sample apart.
    const std::array<float, 4> q{head.x, head.y, head.z, head.w};
    return Monocular::WindowShift(
        q, Monocular::Extrapolate({aim.x, aim.y, aim.z}, {aim.hx, aim.hy, aim.hz},
                                  Monocular::HeadForward(q), aim.gain));
}

// The smooth turn since the last one taken, at the speed the stick was last read at (core/vr/
// smooth_turn.h); none while the game owns the camera (AddTurn's rule), its time still taken.
float TakeSmoothTurn(s64 now) {
    auto& st = S();
    const s64 from = st.smooth_from_ns.exchange(now);
    if (st.settings.snap_turn_deg.Load() > 0.0f)
        return 0.0f; // Ignore the previous XR sample after switching to snap.
    const float turn = SmoothTurn::Step(st.smooth_rate.load(std::memory_order_relaxed),
                                        st.smooth_rate_ns.load(std::memory_order_acquire), from, now);
    return GameOwnsCamera() ? 0.0f : turn;
}

void SetSmoothTurnRate(float radians_per_second) {
    auto& st = S();
    st.smooth_rate.store(radians_per_second, std::memory_order_relaxed);
    st.smooth_rate_ns.store(NowNs(), std::memory_order_release);
}

float ClaimTurnForArms(bool claim) {
    auto& st = S();
    if (!claim) {
        return st.arms_turn.load();
    }
    const float queued = st.pending_turn.exchange(0.0f) + TakeSmoothTurn(NowNs());
    float total = st.arms_turn.load();
    while (!st.arms_turn.compare_exchange_weak(total, total + queued)) {
    }
    st.arms_claimed.store(true);
    return total + queued;
}

void AddTurn(float radians) {
    if (!IsImmersive() || GameOwnsCamera()) {
        return; // loading screens, cutscenes, lock-on: never queue turns
    }
    auto& turn = S().pending_turn;
    float expected = turn.load();
    while (!turn.compare_exchange_weak(expected, expected + radians)) {
    }
}

void ToggleScreenMode(const char* why) {
    const auto phase = CinematicPhase();
    if (phase == Cinematic::Phase::FadeOut || phase == Cinematic::Phase::Flat) {
        // Escape hatch (taken at the next player update): first-person VR comes back at once and
        // the rest of this animation (on a ladder: this climb) stays in VR. The display mode
        // stays Auto, so the gameplay controls stay and VR is back for good when it ends.
        S().cinematic_suppress.store(true);
        LOG_INFO(Core,
                 "VR cine: {} during a cinematic; back to first-person VR, this animation (or "
                 "ladder climb) stays in VR",
                 why);
        return;
    }
    const auto mode = GetDisplayMode();
    if (FlatFirstPerson()) {
        FlatLook::turnaround.ChangeView(mode == DisplayMode::Screen);
        if (mode == DisplayMode::Screen) {
            Input::FlatMouse::motion.BeginFirst(Input::FlatMouse::Motion::Clock::now());
            S().flat_look_pitch.store(0.0f, std::memory_order_relaxed);
        }
    }
    SetDisplayMode(mode == DisplayMode::Auto ? DisplayMode::Screen : DisplayMode::Auto);
}

void SetDisplayMode(DisplayMode mode) {
    S().display_mode.store(static_cast<u32>(mode));
    LOG_INFO(Core, "VR: display mode -> {}", mode == DisplayMode::Auto ? "auto" : "screen");
}

DisplayMode GetDisplayMode() {
    return static_cast<DisplayMode>(S().display_mode.load(std::memory_order_relaxed));
}

StereoConfig GetStereo() {
    return UnpackStereo(S().stereo_word.load(std::memory_order_acquire));
}

s32 CycleStereoMode(s32 direction) {
    auto& st = S();
    const s32 current = LiveMode(UnpackStereo(st.stereo_request.load()));
    const s32 next =
        ((current + (direction < 0 ? -1 : 1)) % LiveModeCount + LiveModeCount) % LiveModeCount;
    st.stereo_request.store(next == 0 ? PackStereo(false, st.settings.stereo_mode)
                                      : PackStereo(true, next));
    LOG_INFO(Core, "VR: stereo mode -> {}", StereoModeName(next));
    return next;
}

const char* StereoModeName(s32 live_mode) {
    switch (live_mode) {
    case 0:
        return "mono";
    case 1:
        return "AER (stereo_mode 1)";
    case 2:
        return "DIBR (stereo_mode 2)";
    default:
        return "unknown";
    }
}

namespace {
std::mutex free_camera_mutex;
FreeCamera::Input free_camera_input;
double free_camera_input_time{};
FreeCamera::Controller free_camera_controller; // game-camera thread only
}
std::atomic<bool>& FreeCameraOn() {
    // (Not on the flat screen: only the headset's controllers fly it and turn it off. In flat
    // first person it would hold the view and take the gamepad for the whole session.)
    static std::atomic<bool> on{[] {
        const char* value = std::getenv("VR_FREE_CAMERA");
        return value && std::strcmp(value, "1") == 0 && !FlatScreen();
    }()};
    return on;
}
std::atomic<bool> free_camera_restart{false}; // the next camera update starts at the hunter's view
FreeCamera::LoadEnd free_camera_load_end; // turned on in game: ends at the next load
bool IsManualFreeCamera() {
    return FreeCameraOn().load(std::memory_order_acquire);
}
bool IsBossSpectator() {
    return FreeCamera::spectator.Active([] { return NowNs(); });
}
bool IsFreeCamera() {
    return IsManualFreeCamera() || IsBossSpectator();
}
void SetFreeCamera(bool on, const char* why) {
    {
        std::scoped_lock lock{free_camera_mutex};
        free_camera_input = {};
    }
    free_camera_load_end.Set(on, S().load_end_serial.load(std::memory_order_acquire));
    free_camera_restart.store(true, std::memory_order_release);
    if (FreeCameraOn().exchange(on, std::memory_order_acq_rel) != on)
        LOG_INFO(Core, "VR free camera: {} ({})", on ? "on" : "off", why);
}
void SetFreeCameraInput(float right, float forward, float up, int speed, bool home) {
    if (!IsFreeCamera()) return;
    std::scoped_lock lock{free_camera_mutex};
    free_camera_input = {right, forward, up, speed, home}; // FreeCamera::SpeedOf reads it
    free_camera_input_time = static_cast<double>(NowNs()) * 1e-9;
}
void ResetFreeCamera() { free_camera_controller.Reset(); }
bool ApplyFreeCamera(const CameraOverride& camera, float* position, const Vec3* anchor) {
    // Turned on in game: a death, a travel or a quit (a load) ends it, back to the hunter, and
    // this frame already takes the hunter's camera (false).
    if (free_camera_load_end.Ends(S().load_end_serial.load(std::memory_order_acquire))) {
        SetFreeCamera(false, "a load (death, travel or quit)");
        return false;
    }
    static bool was_spectating = false;
    const bool spectating = IsBossSpectator();
    if (spectating != was_spectating) {
        was_spectating = spectating;
        free_camera_controller.Reset();
    }
    if (free_camera_restart.exchange(false, std::memory_order_acq_rel))
        free_camera_controller.Reset(); // turned on: from the hunter's view
    FreeCamera::Input input;
    double input_time;
    {
        std::scoped_lock lock{free_camera_mutex};
        input=free_camera_input; input_time=free_camera_input_time;
    }
    const FreeCamera::Point origin{position[0],position[1],position[2]};
    const FreeCamera::Point pivot=anchor ? FreeCamera::Point{anchor->x,anchor->y,anchor->z} : origin;
    const auto p=free_camera_controller.Step(origin,pivot,camera.view_yaw,
        GetSettings().world_scale,static_cast<double>(NowNs())*1e-9,
        S().load_end_serial.load(std::memory_order_acquire),camera.pair_first,input,input_time);
    position[0]=p.x+camera.render_offset.x;
    position[1]=p.y+camera.render_offset.y;
    position[2]=p.z+camera.render_offset.z;
    return true;
}

// The flat screen in first person: the right stick looks as in a shooter, sideways and up and
// down, and R3 held turns you round (core/vr/flat_look.h). Locked on, the stick is the game's (it
// switches targets), the view keeps the target in its middle (lockon_follow 3) and this looks up
// or down to it.
void PollFlatLook(float dt, bool game_orbit_mode, bool lock_on) {
    auto& st = S();
    const auto& s = st.settings;
    const auto phys = (*Common::Singleton<Input::GameControllers>::Instance())[0]->Physical();
    const auto stick = [&phys](Input::Axis axis, const char* tune) {
        const float held = (static_cast<float>(phys.axes[static_cast<size_t>(axis)]) - 128.0f) / 127.0f;
        const float t = Tune::Get(tune, NAN); // (tests: the stick as if held there)
        return std::isfinite(t) ? std::clamp(t, -1.0f, 1.0f) : held;
    };
    const auto look = FlatLook::Look(stick(Input::Axis::RightX, "pad.right_x"),
                                     stick(Input::Axis::RightY, "pad.right_y"),
                                     s.flat_fp_turn_deg_per_s * DegToRad, s.flat_fp_invert, dt);
    // (AddTurn takes a turn only while the view is ours: IsImmersive, !GameOwnsCamera.)
    const bool driving = st.driving && !game_orbit_mode;
    const bool gameplay = !game_orbit_mode && !lock_on && !IsFreeCamera() && !IsGameMenuOpen() &&
                          !FlatLook::pad_elsewhere.load(std::memory_order_relaxed);
    const bool may = driving && gameplay && IsImmersive() && !GameOwnsCamera();
    const float round = FlatLook::turnaround.Step(may, dt, NowNs());
    using Input::FlatMouse::FirstPoll;
    auto poll = may ? FirstPoll::Ready : FirstPoll::Blocked;
    if (!may && gameplay && !st.arrival_holding && !CinematicActive()) {
        poll = FirstPoll::WaitingForCamera;
    }
    const auto mouse = Input::FlatMouse::motion.First(s.flat_mouse_speed * Input::FlatMouse::RadPerCount,
                                                     s.flat_mouse_invert,
                                                     Input::FlatMouse::Motion::Clock::now(), poll);
    if (may) {
        AddTurn(look.yaw + mouse.x + round);
        st.flat_look_pitch.store(FlatLook::Pitch(st.flat_look_pitch.load(std::memory_order_relaxed),
                                                 look.pitch + mouse.y),
                                 std::memory_order_relaxed);
    } else if (driving && lock_on && st.lock_target_have.load(std::memory_order_relaxed)) {
        const float now = st.flat_look_pitch.load(std::memory_order_relaxed);
        st.flat_look_pitch.store(
            FlatLook::Follow(now, st.lock_target_pitch.load(std::memory_order_relaxed), dt),
            std::memory_order_relaxed);
    }
}

// Gamepad / keyboard right stick turns the view (the game's own camera input is disabled
// while the headset drives the camera). VR controllers turn through AddTurn directly. In first
// person the stick held back is the blink turnaround (openxr_presenter.cpp, pad_quick_turn).
void PollPadTurn(float dt) {
    auto& st = S();
    if (PagePad::GateShut()) {
        st.pad_turn_armed = false; // the VR page has the gamepad: a stick held through waits
        return;
    }
    // The gamepad's own buttons and sticks in one read (the emulated pad's physical layer: never
    // a VR stick we pass on).
    const auto phys = (*Common::Singleton<Input::GameControllers>::Instance())[0]->Physical();
    const auto stick = [&phys](Input::Axis axis) {
        return (static_cast<float>(phys.axes[static_cast<size_t>(axis)]) - 128.0f) / 127.0f;
    };
    // (Left-handed play: the view turns the way your thumb pushes in the mirrored world, as the VR
    // sticks' turn does, their x reversed by the presenter's GetVector.)
    const float x = MirrorWorld() ? -stick(Input::Axis::RightX) : stick(Input::Axis::RightX);
    const auto& s = st.settings;
    // Third person: the right stick's up / down raises or lowers the orbit camera (pad_pitch); in
    // gamepad third person with the left stick click held it zooms the camera in and out instead
    // (core/vr/pad_zoom.h), saved when L3 is let go (the VR page's Camera distance).
    bool zoom = false;
    if (!IsFirstPerson()) {
        float y = stick(Input::Axis::RightY); // - = up
        bool l3 = (phys.buttons & PagePad::Bit::L3) != 0;
        // VR_TUNE_FILE's pad.right_y and pad.l3 (captures with the mock runtime, which has no
        // gamepad): the stick as if held there (-1 .. 1), the left stick click as if held (1).
        if (const float t = Tune::Get("pad.right_y", NAN); std::isfinite(t)) {
            y = std::clamp(t, -1.0f, 1.0f);
        }
        if (const float t = Tune::Get("pad.l3", NAN); std::isfinite(t)) {
            l3 = t > 0.5f;
        }
        zoom = l3 && CurrentPlayStyle() == PlayStyle::Style::PadThird;
        if (zoom) {
            // The distance changes with a stereo pair's first eye (OnCameraTick, as the turn): both
            // eyes of a pair see one camera. The stick zooms only (no turn while L3 is held).
            const float from =
                std::isnan(st.pad_zoom_next) ? s.tp_distance_scale : st.pad_zoom_next;
            if (const float to = PadZoom::Step(from, y, dt); to != from) {
                st.pad_zoom_next = to;
                st.pad_zoomed = true;
            }
            st.pad_turn_armed = false; // a stick still pushed when L3 is let go turns nothing
            return;
        }
        if (s.pad_pitch) {
            constexpr float Dead = 0.2f;
            st.pad_pitch_fast = std::abs(y) > Dead;
            if (st.pad_pitch_fast) {
                const float lo = std::min(s.pad_pitch_min_deg, s.pad_pitch_max_deg) * DegToRad;
                const float hi = std::max(s.pad_pitch_min_deg, s.pad_pitch_max_deg) * DegToRad;
                if (std::isnan(st.pad_pitch)) {
                    st.pad_pitch = std::clamp(st.orbit_pitch, lo, hi);
                }
                // Past the dead zone from 0, so the stick starts gently. Pitch + = the camera
                // higher, looking down: stick up lowers it (the view looks up); pad_pitch_invert
                // flips it.
                const float amount =
                    (std::abs(y) - Dead) / (1.0f - Dead) * (y < 0.0f ? -1.0f : 1.0f);
                const float dir = s.pad_pitch_invert ? -1.0f : 1.0f;
                const float step = dir * amount * s.pad_pitch_deg_per_s * DegToRad *
                                   std::clamp(dt, 0.0f, 0.1f); // a hitch never jumps it
                st.pad_pitch = std::clamp(st.pad_pitch + step, lo, hi);
            }
        }
    }
    if (st.pad_zoomed) { // (not zooming now: L3 let go)
        st.pad_zoomed = false;
        const float scale = std::isnan(st.pad_zoom_next) ? s.tp_distance_scale : st.pad_zoom_next;
        const long pct = std::lround(scale * 100.0f);
        SaveSetting("tp_distance_pct", std::to_string(pct));
        LOG_INFO(Core, "VR: third-person camera zoom {}% of the game's distance (L3 + right stick)",
                 pct);
    }
    if (std::abs(x) < 0.3f) {
        st.pad_turn_armed = true;
        return;
    }
    if (const float snap = s.snap_turn_deg.Load(); snap > 0.0f) {
        if (st.pad_turn_armed && std::abs(x) > 0.7f) {
            AddTurn((x > 0.0f ? 1.0f : -1.0f) * snap * DegToRad);
            st.pad_turn_armed = false;
        }
    } else {
        AddTurn(x * s.smooth_turn_deg_per_s.Load() * DegToRad * dt);
    }
}

namespace {

// Game thread, every camera tick before the head is used, with the one head sample this tick
// uses: once it is located in a new tracking space (a recenter), carry the view over into that
// space (exactly its, not the newest: a change noted after the sample is carried with the next
// sample). The game heading of tracking forward turns by the space's yaw, exactly as much as
// every head yaw drops, so the view yaw (base - head), the hands' mapping into the game and the
// 6DoF offset stay as they were; the 6DoF and neck origins and the head samples the view holds (a
// stereo pair's, the menu's frozen one) are moved into the new space. Then the 6DoF origin is
// taken from the live head (RecenterPosition: the camera returns over the hunter; during a menu
// once it closes).
void ApplySpaceShift(State& st, const HeadState& sample) {
    if (!sample.valid) {
        return;
    }
    const u32 serial = sample.space_serial;
    // The same space, or an older one (the simulated head is always in space 0).
    if (static_cast<s32>(serial - st.shift_applied) <= 0) {
        return;
    }
    Space::Shift shift{};
    if (!SpaceShiftBetween(st.shift_applied, serial, shift)) {
        shift.known = false; // more than the log holds, or a change without its pose
    }
    const float base_before = st.base_yaw;
    if (shift.known) {
        st.base_yaw = Space::BaseYawAfter(st.base_yaw, shift);
        st.head_origin = Space::PointToNew(shift, st.head_origin);
        st.neck_origin = Space::PointToNew(shift, st.neck_origin);
        for (HeadState* held : {&st.pair_head, &st.menu_head}) {
            held->head.orientation = Space::RotationToNew(shift, held->head.orientation);
            held->head.position = Space::PointToNew(shift, held->head.position);
            held->floor_y = Space::PointToNew(shift, Vec3{0.0f, held->floor_y, 0.0f}).y;
        }
        st.floor_y = Space::PointToNew(shift, Vec3{0.0f, st.floor_y, 0.0f}).y;
    } else {
        st.floor_known = false; // the next sample's floor (in the new space) is taken
    }
    st.pair_head.space_serial = serial; // (unknown: they stay where they are)
    st.menu_head.space_serial = serial;
    st.recenter.store(true);
    ++st.turn_serial; // the eyes never pair images from the two spaces
    st.shift_applied = serial;
    st.shift_log_pending = st.driving;
    st.shift_first_record.store(st.next_record_id, std::memory_order_relaxed);
    st.shift_applied_serial.store(serial, std::memory_order_release);
    if (shift.known) {
        LOG_INFO(Core,
                 "VR: tracking space {} (recenter): forward turned {:.1f} deg, origin moved "
                 "({:.3f}, {:.3f}, {:.3f}) m; game heading of forward {:.1f} -> {:.1f} deg (the "
                 "view keeps its direction){}",
                 serial, shift.yaw / DegToRad, shift.x, shift.y, shift.z, base_before / DegToRad,
                 st.base_yaw / DegToRad, st.menu_frozen ? "; the menu's frozen view moved with it" : "");
    } else {
        LOG_INFO(Core, "VR: tracking space {} (recenter, its shift unknown: the runtime's without "
                       "its pose): only the 6DoF origin is taken again",
                 serial);
    }
}

// After a load the camera waits for the hunter's arrival (Cinematic::ArrivalHoldNs): the screen
// that showed the loading page stays up and the arrival goes flat straight from it, one switch at
// its end instead of VR, then the flat arrival and VR again. The wait runs from the loading page's
// end (load_end_ns: after a death the new main player arrives seconds before it) and from the
// machine's own window (ArrivalHoldUntil). Before the first main-player update the machine cannot
// tell: that wait starts at the first camera tick that finds the updates stopped (at most
// ArrivalHoldNs: a player hook that never runs costs that after a load). A cutscene file opened
// as the wait ends (the respawn scene in the Hunter's Dream) keeps the screen up until the remo
// rule takes the camera (bloodborne_camera.cpp RemoCutscene: 0.4 s without a player update). Only
// while the screen is up: first-person VR already shown is never taken back, and a menu is never
// held.
bool ArrivalWait(State& st, s64 now) {
    // Scenes on a screen off: the get-up on arriving at a lamp still goes flat (cinematic_lamps).
    if (!(st.settings.cinematic || st.settings.cinematic_lamps) || IsImmersive() ||
        MenuPanelActive()) {
        st.arrival_wait_since = 0;
        return false;
    }
    const s64 until = st.arrival_hold_until.load(std::memory_order_acquire);
    if (until != 0) {
        st.arrival_seen_until = until;
    }
    const s64 load_end_until = st.load_end_ns != 0 ? st.load_end_ns + Cinematic::ArrivalHoldNs : 0;
    if (now < until || now < load_end_until) {
        return true;
    }
    constexpr s64 CutsceneLeadNs = 1000 * Cinematic::Millis;
    const s64 opened = Core::FileSys::LastCutsceneOpenNs();
    const s64 seen = std::max(st.arrival_seen_until, load_end_until);
    if (seen != 0 && now < seen + CutsceneLeadNs && opened != 0 && now - opened < CutsceneLeadNs) {
        return true;
    }
    const s64 alive = st.player_alive_ns.load(std::memory_order_relaxed);
    if (alive != 0 && now - alive <= Cinematic::LongGapNs) {
        st.arrival_wait_since = 0;
        return false;
    }
    if (st.arrival_wait_since == 0) {
        st.arrival_wait_since = now;
    }
    return now - st.arrival_wait_since < Cinematic::ArrivalHoldNs;
}

bool ArrivalHold(State& st) {
    const s64 now = NowNs();
    const bool hold = ArrivalWait(st, now);
    if (hold != st.arrival_holding) {
        st.arrival_holding = hold;
        LOG_INFO(Core, "VR cine: arrival wait {}{}", hold ? "on (the screen stays up)" : "off",
                 st.load_end_ns != 0 && !hold
                     ? fmt::format(", {:.2f} s after the loading page ended",
                                   static_cast<double>(now - st.load_end_ns) * 1e-9)
                     : std::string{});
    }
    return hold;
}

} // namespace

bool KeepEyeFov() {
    static const bool enabled = [] {
        const char* value = std::getenv("VR_KEEP_EYE_FOV");
        return value && value[0] == '1';
    }();
    return enabled || FastRender::On(FastRender::KeepEyeFov);
}

double GameplaySeconds() {
    const s64 first = S().first_gameplay_tick_ns.load(std::memory_order_acquire);
    return first ? static_cast<double>(NowNs() - first) * 1e-9 : -1.0;
}

// VR_TEST_SMOOTH_TURN=<deg/s> (tests only): the presenter turns at that rate (UpdateGameplay);
// here every 5 s, the turn each camera update applied and the time between them.
float TestTurnRate() {
    static const float rate = [] {
        const char* v = std::getenv("VR_TEST_SMOOTH_TURN");
        return v ? static_cast<float>(std::atof(v)) : 0.0f;
    }();
    return rate;
}

void TestTurnTick(s64 now, float turn) {
    if (TestTurnRate() == 0.0f) {
        return;
    }
    static s64 last = 0, window = 0;
    static std::vector<float> dts, turns;
    if (last != 0) {
        dts.push_back(static_cast<float>(now - last) * 1e-6f);
        turns.push_back(std::abs(turn) / DegToRad);
    }
    last = now;
    if (window == 0) {
        window = now;
    }
    if (now - window < 5'000'000'000 || dts.size() < 2) {
        return;
    }
    const auto stats = [](const std::vector<float>& v, float& avg, float& sd, float& lo, float& hi) {
        double s = 0, s2 = 0;
        lo = v[0];
        hi = v[0];
        for (float x : v) {
            s += x;
            s2 += double(x) * x;
            lo = std::min(lo, x);
            hi = std::max(hi, x);
        }
        avg = static_cast<float>(s / v.size());
        sd = static_cast<float>(std::sqrt(std::max(0.0, s2 / v.size() - double(avg) * avg)));
    };
    float dt_avg, dt_sd, dt_lo, dt_hi, t_avg, t_sd, t_lo, t_hi;
    stats(dts, dt_avg, dt_sd, dt_lo, dt_hi);
    stats(turns, t_avg, t_sd, t_lo, t_hi);
    // The speed each update showed (its turn over its time): steady turning keeps it at the rate.
    std::vector<float> speeds;
    u32 long_dt = 0, zero = 0;
    for (size_t i = 0; i < dts.size(); ++i) {
        long_dt += dts[i] > 1.5f * dt_avg;
        zero += turns[i] < 1e-4f;
        if (dts[i] > 0.0f) {
            speeds.push_back(turns[i] / (dts[i] * 1e-3f));
        }
    }
    float s_avg = 0, s_sd = 0, s_lo = 0, s_hi = 0;
    if (!speeds.empty()) {
        stats(speeds, s_avg, s_sd, s_lo, s_hi);
    }
    LOG_INFO(Core,
             "VR test turn: {} updates in {:.1f} s ({:.1f}/s): gap avg {:.2f} sd {:.2f} max {:.1f} "
             "ms, {} over 1.5x; turn per update avg {:.3f} sd {:.3f} min {:.3f} max {:.3f} deg, {} "
             "none; speed avg {:.1f} sd {:.1f} ({:.1f}%) min {:.1f} max {:.1f} deg/s",
             dts.size(), (now - window) * 1e-9, dts.size() / ((now - window) * 1e-9), dt_avg,
             dt_sd, dt_hi, long_dt, t_avg, t_sd, t_lo, t_hi, zero, s_avg, s_sd,
             s_avg > 0 ? 100.0f * s_sd / s_avg : 0.0f, s_lo, s_hi);
    dts.clear();
    turns.clear();
    window = now;
}

CameraOverride OnCameraTick(float game_pitch, float game_yaw, float game_vfov, bool lock_on,
                            bool game_orbit_mode, float game_aspect, bool render_camera,
                            const Vec3* game_anchor) {
    auto& st = S();
    // A dead hunter may still be locked on, or using the third-person orbit.
    // Only the spectator's view is free. Leave gameplay lock-on state alone.
    if (IsBossSpectator()) {
        lock_on = false;
        game_orbit_mode = false;
    }
    // VR_TUNE_FILE cam.stall=<n> (tests): each new non-zero value stalls this camera tick once by
    // cam.stall_ms (default 300 ms): a game hitch on demand.
    if (Tune::Active()) {
        static float stall_seen = 0.0f;
        const float stall = Tune::Get("cam.stall", 0.0f);
        if (stall != stall_seen) {
            stall_seen = stall;
            if (stall != 0.0f) {
                const float ms = std::clamp(Tune::Get("cam.stall_ms", 300.0f), 0.0f, 5000.0f);
                LOG_INFO(Core, "VR: test stall of the camera tick, {:.0f} ms (cam.stall={})", ms,
                         stall);
                std::this_thread::sleep_for(std::chrono::microseconds(static_cast<s64>(ms * 1000.0f)));
            }
        }
    }
    // The render camera's own aspect sets the horizontal FOV of the projection; an implausible
    // value (not a render camera) falls back to the frame's W/H.
    const bool aspect_known = EyeFov::ValidGameAspect(game_aspect);
    if (aspect_known) {
        st.camera_aspect.store(game_aspect, std::memory_order_relaxed);
    }
    const s64 now = NowNs();
    const s64 last = st.last_tick_ns.exchange(now);
    const float dt = std::clamp(static_cast<float>(now - last) * 1e-9f, 0.0f, 0.1f);
    if (dt > 0.0f) {
        // Game frame time for input timing (the game samples the pad once per frame).
        const float previous = st.frame_seconds.load(std::memory_order_relaxed);
        const float smoothed =
            previous + (std::clamp(dt, 1.0f / 60.0f, 1.0f / 15.0f) - previous) *
                           (1.0f - std::exp(-dt / 0.5f));
        st.frame_seconds.store(smoothed, std::memory_order_relaxed);
    }
    st.locked_on.store(lock_on, std::memory_order_relaxed);
    st.pad_pitch_fast = false;
    if (FlatFirstPerson()) {
        // Tab clears the turnaround and mouse state. In third person the game reads the
        // stick directly, so don't poll the physical pad or consume mouse input here.
        if (GetDisplayMode() == DisplayMode::Auto) {
            PollFlatLook(dt, game_orbit_mode, lock_on);
        }
    } else if (IsEnabled() && st.driving && !game_orbit_mode &&
               !(lock_on && st.settings.decoupled)) {
        if (!IsFreeCamera()) PollPadTurn(dt);
    }
    const float stale_ns = st.settings.camera_stale_ms * 1e6f;
    if (static_cast<float>(now - last) > stale_ns) {
        // The camera was not updated for a while (a hitch, loading, a cutscene's own camera): the
        // takeover below resumes the view if the game camera stayed put (core/vr/camera_gap.h),
        // else takes it over again. Only a gap that interrupted driving may resume.
        st.gap_pending = st.driving;
        st.gap_ns = last != 0 ? now - last : 0;
        st.driving = false;
    }
    // The loading page ended: the first tick after a gap in which a new main player arrived (a
    // load; a cutscene or a hitch makes none). The arrival wait runs from here (ArrivalHold, and
    // the machine through Signals::load_end).
    if (const s64 arrival = g_player_arrival_ns.load(std::memory_order_acquire);
        arrival != 0 && arrival > last) {
        st.load_end_ns = now;
        st.load_end_serial.fetch_add(1, std::memory_order_release);
        LOG_INFO(Core, "VR cine: the loading page ended ({:.2f} s after the new main player): the "
                       "arrival wait runs from here",
                 static_cast<double>(now - arrival) * 1e-9);
    }
    // One head sample for the whole tick: a recenter is carried into exactly its space before
    // anything below reads it (a second read could already be in a newer one).
    const HeadState live = GetHead();
    if (KeepEyeFov())
        EyeFov::Update(st.last_valid_eye_fov, live.eye_fov);
    if (live.valid)
        st.last_eye_cant = {live.eye_pose[0].orientation, live.eye_pose[1].orientation};
    ApplySpaceShift(st, live);
    // Height: the floor of the newest sample that has it (the presenter locates it only while
    // Height is As the player or a seated eye height is set), in the space the view is now in.
    if (live.valid && live.floor_valid && live.space_serial == st.shift_applied) {
        st.floor_y = live.floor_y;
        st.floor_known = true;
    }

    CameraRecord record{};
    record.space_serial = st.shift_applied;
    CameraOverride result{};
    // Cinematic flat mode: the game's third-person camera is shown on the virtual screen, exactly
    // like a cutscene (not driven, the right stick goes to the game). Likewise just after a load,
    // while the hunter's arrival may still start (ArrivalHold).
    const bool want = IsEnabled() && GetDisplayMode() == DisplayMode::Auto && !CinematicFlat() &&
                      !ArrivalHold(st);
    HeadState sampled = want ? live : HeadState{};
    // Menu panel: the view stays where you looked when the menu opened (mono), so the game image
    // on the panel holds still while you look around the panel.
    const bool menu_hold = want && sampled.valid && MenuPanelActive();
    if (menu_hold) {
        if (!st.menu_frozen) {
            st.menu_frozen = true;
            st.menu_head = sampled;
            // Looking the way the panel faces (the presenter places it with the same clamp).
            float yaw{}, pitch{};
            YawPitchFromQuat(sampled.head.orientation, yaw, pitch);
            const float panel_pitch = std::clamp(pitch, MenuPanelPitchMinDeg * DegToRad,
                                                 MenuPanelPitchMaxDeg * DegToRad);
            st.menu_head.head.orientation = QuatFromYawPitch(yaw, panel_pitch);
            LOG_INFO(Core, "VR menu: view frozen for the menu panel (head yaw {:.1f} pitch {:.1f} "
                           "deg, view pitch {:.1f}, mono)",
                     yaw / DegToRad, pitch / DegToRad, panel_pitch / DegToRad);
        }
        State::MenuAim aim{};
        {
            std::scoped_lock lk{st.menu_aim_mutex};
            aim = st.menu_aim;
        }
        if (aim.valid && aim.space == st.menu_head.space_serial) {
            // The panel is up: look where it faces (it may have moved to where you look). An aim
            // from another tracking space (a recenter re-places the panel within the next XR
            // frame) is not taken: the frozen view keeps its last aim, moved with the space.
            st.menu_head.head.orientation = QuatFromYawPitch(aim.yaw, aim.pitch);
        }
        sampled = st.menu_head;
    } else if (st.menu_frozen) {
        st.menu_frozen = false;
        st.tick_eye = 1; // the eye pairs start again from the left eye
        st.shift_tick = 1;
        LOG_INFO(Core, "VR menu: view follows the head again");
    }

    if (want && sampled.valid) {
        if (render_camera && !menu_hold &&
            !st.first_gameplay_tick_ns.load(std::memory_order_relaxed))
            st.first_gameplay_tick_ns.store(now, std::memory_order_release);
        const auto& s = st.settings;
        const bool decoupled = s.decoupled;
        const bool takeover = !st.driving;
        if (takeover) {
            st.tick_eye = 1; // a takeover starts a new pair
            st.shift_tick = 1;
        }
        // Live stereo switch: applied only between two pairs (after the right eye), so a pair
        // never mixes modes. AER starts each pair with the left eye.
        StereoConfig stereo = UnpackStereo(st.stereo_word.load(std::memory_order_relaxed));
        const bool aer_before = stereo.stereo && stereo.mode == 1;
        const bool shift_before = stereo.stereo && stereo.mode == 0;
        if ((!aer_before || st.tick_eye == 1) && (!shift_before || st.shift_tick == 1)) {
            const u32 request = st.stereo_request.load();
            if (request != st.stereo_word.load(std::memory_order_relaxed)) {
                st.stereo_word.store(request, std::memory_order_release);
                stereo = UnpackStereo(request);
                st.tick_eye = 1;
                st.shift_tick = 1;
            }
        }
        // The menu panel shows mono frames (no eye offset).
        const bool aer = stereo.stereo && stereo.mode == 1 && !menu_hold;
        // Per-eye stereo: alternate the eye every camera update.
        const s32 eye = aer ? (st.tick_eye ^ 1) : -1;
        if (aer) {
            st.tick_eye = eye;
        }
        // stereo_mode 0 shifts alternate frames for the two eyes and shows a left frame and the
        // right frame after it together: the same pairing by update parity (the GPU boundary
        // follows it, see OnGpuFrameBoundary).
        const bool shift = stereo.stereo && stereo.mode == 0 && !menu_hold;
        const s32 shift_eye = shift ? (st.shift_tick ^ 1) : -1;
        if (shift) {
            st.shift_tick = shift_eye;
        }
        // Everything that changes the whole view advances only on the first eye of a pair
        // (every update in mono), so the two eyes of a pair share the heading and the 6DoF
        // origin: an eye pair with different headings is a uniform vergence error. The second
        // eye also renders with the first eye's head sample, like the two eyes of a real head at
        // one moment: no vertical or rotational disparity from head motion between the two
        // updates (the compositor reprojects both from that one pose).
        const bool pair_first = (aer ? eye : shift_eye) <= 0;
        // Native stereo uses the same startup environment switch as NativeStereo::Enabled.
        // Its compositor receives the render orientation from CameraRecord, but there is
        // no depth-aware positional correction: only the tiny angular band is held.
        static const bool native_stereo = std::getenv("VR_NATIVE_STEREO") != nullptr;
        const bool native_steady = native_stereo && s.native_render_steady;
        const bool steady = render_camera && stereo.stereo && stereo.mode == 2 && !menu_hold &&
                            (native_stereo ? native_steady : s.render_steady && LateWarpAvailable());
        const Steady::Config steady_cfg{
            native_stereo ? s.native_render_steady_deg : s.render_steady_deg,
            native_stereo ? 0.0f : s.render_steady_mm,
            s.render_steady_follow_deg_s, s.render_steady_follow_mm_s};
        if (steady != st.steady_on) {
            st.steady_on = steady;
            st.steady.valid = false;
            if (st.steady_switches++ < 8) {
                LOG_INFO(Core,
                         "VR steady: {} {} (band {:.2f} deg / {:.1f} mm, follow above {:.1f} "
                         "deg/s / {:.0f} mm/s; menu {}, late warp {})",
                         native_stereo ? "native angular-only" : "DIBR render camera",
                         steady ? "on" : "off", steady_cfg.band_deg, steady_cfg.band_mm,
                         steady_cfg.follow_deg_s, steady_cfg.follow_mm_s, menu_hold,
                         LateWarpAvailable());
            }
        }
        if (pair_first) {
            st.pair_head = sampled;
            if (steady) {
                if (takeover || st.recenter.load()) {
                    st.steady.valid = false; // the 6DoF origin and the heading take the true head
                }
                const Quat& o = sampled.head.orientation;
                const Vec3& hp = sampled.head.position;
                Steady::Q q_out{};
                Steady::V p_out{};
                const Steady::Q input_q{o.x, o.y, o.z, o.w};
                const Steady::V input_p{hp.x, hp.y, hp.z};
                const Steady::Step step = native_steady
                    ? Steady::UpdateRotation(st.steady, input_q, input_p, sampled.time,
                                             steady_cfg, q_out, p_out)
                    : Steady::Update(st.steady, input_q, input_p, sampled.time,
                                     steady_cfg, q_out, p_out);
                st.pair_head.head.orientation = {q_out.x, q_out.y, q_out.z, q_out.w};
                st.pair_head.head.position = {p_out.x, p_out.y, p_out.z};
                const float off_deg = Steady::AngleDeg({o.x, o.y, o.z, o.w}, q_out);
                const float off_mm = Steady::DistMm({hp.x, hp.y, hp.z}, p_out);
                ++st.steady_counts[static_cast<u32>(step)];
                st.steady_off_deg_sum += off_deg;
                st.steady_off_mm_sum += off_mm;
                st.steady_off_deg_max = std::max(st.steady_off_deg_max, off_deg);
                st.steady_off_mm_max = std::max(st.steady_off_mm_max, off_mm);
                const u64 n = st.steady_counts[0] + st.steady_counts[1] + st.steady_counts[2] +
                              st.steady_counts[3];
                if (n >= (native_steady ? 600u : 1800u)) {
                    LOG_INFO(Core,
                             "VR steady: {} camera updates: {} held, {} pulled at the band's edge, "
                             "{} followed the head, {} started; render camera vs your head mean "
                             "{:.2f} deg / {:.1f} mm, max {:.2f} deg / {:.1f} mm",
                             n, st.steady_counts[2], st.steady_counts[3], st.steady_counts[1],
                             st.steady_counts[0], st.steady_off_deg_sum / static_cast<double>(n),
                             st.steady_off_mm_sum / static_cast<double>(n), st.steady_off_deg_max,
                             st.steady_off_mm_max);
                    std::fill(std::begin(st.steady_counts), std::end(st.steady_counts), 0);
                    st.steady_off_deg_sum = st.steady_off_mm_sum = 0.0;
                    st.steady_off_deg_max = st.steady_off_mm_max = 0.0f;
                }
            } else {
                st.steady.valid = false;
            }
            if (aer) {
                ++st.pair_serial;
            }
        }
        const HeadState& head = st.pair_head;
        float head_yaw{}, head_pitch{};
        YawPitchFromQuat(head.head.orientation, head_yaw, head_pitch);
        // Only the render hook can apply roll. The fallback camera and the frozen menu stay
        // level, so their frame records must also carry zero roll.
        const float head_roll = render_camera && s.camera_roll && !menu_hold
                                    ? RollFromQuat(head.head.orientation, head_yaw, head_pitch)
                                    : 0.0f;
        head_pitch = std::clamp(head_pitch, -s.pitch_limit_down_deg * DegToRad,
                                s.pitch_limit_up_deg * DegToRad);

        if (takeover) {
            const bool resync = st.resync_to_head.exchange(false);
            // A gap in the updates where only time passed (a hitch): the view resumes with its
            // heading, orbit and 6DoF origin, so your head's offset (a duck, a lean) is still
            // measured from the recentered head. The game camera moved (a load, a teleport), the
            // first update, a cinematic's return or the bridge coming back: taken over.
            const bool from_gap = st.gap_pending;
            st.gap_pending = false;
            const CameraGap::Decision gap =
                from_gap ? CameraGap::Decide(st.gap_last, game_yaw,
                                             game_anchor != nullptr ? &game_anchor->x : nullptr,
                                             s.world_scale)
                         : CameraGap::Decision{};
            const bool resume = from_gap && gap.Resume() && s.camera_gap_resume && !resync;
            if (from_gap && st.gap_last.valid && (st.gap_count < 40 || st.gap_count % 50 == 0)) {
                LOG_INFO(Core,
                         "VR: camera updates back after a {:.0f} ms gap (camera_stale_ms={:.0f}): "
                         "{} (the game camera moved {} turned {:.1f} deg); {} (head at ({:.3f}, "
                         "{:.3f}, {:.3f}), origin ({:.3f}, {:.3f}, {:.3f}))",
                         static_cast<double>(st.gap_ns) * 1e-6, s.camera_stale_ms,
                         CameraGap::VerdictName(gap.verdict),
                         gap.moved_m >= 0.0f ? fmt::format("{:.2f} m", gap.moved_m)
                                             : std::string{"? m"},
                         gap.turned_rad / DegToRad,
                         resume              ? "heading and 6DoF origin kept"
                         : !s.camera_gap_resume ? "taken over (camera_gap_resume=0)"
                         : resync            ? "taken over (a cinematic's return)"
                                             : "taken over: heading and 6DoF origin from now",
                         head.head.position.x, head.head.position.y, head.head.position.z,
                         st.head_origin.x, st.head_origin.y, st.head_origin.z);
            }
            if (from_gap && st.gap_last.valid) {
                ++st.gap_count;
            }
            if (!resume) {
                // Keep the game's current heading (and orbit pitch) when we take over. In first
                // person (and coupled) the game camera's yaw is the view's, base - head, so the
                // head is added back: the view continues where the game camera looked instead of
                // jumping by the head's room yaw. Returning from a cinematic always re-syncs that
                // way.
                st.base_yaw = resync || !decoupled || IsFirstPerson()
                                  ? WrapAngle(game_yaw + head_yaw)
                                  : game_yaw;
                if (resync) {
                    LOG_INFO(Core, "VR cine: return base={:.3f} game={:.3f} head={:.3f}",
                             st.base_yaw, game_yaw, head_yaw);
                }
                st.orbit_pitch = game_pitch;
                st.roomscale_walk.Reset();
                st.head_origin = head.head.position; // leaning is measured from here
                st.neck_origin = NeckPivot(head.head);
            }
            st.driving = true;
            ++st.turn_serial;
            st.pair_tick_ns = now;
        }
        const float pair_dt =
            std::clamp(static_cast<float>(now - st.pair_tick_ns) * 1e-9f, 0.0f, 0.1f);
        const bool game_orbit = game_orbit_mode || (decoupled && lock_on);
        if (pair_first) {
            st.pair_tick_ns = now;
            // A recenter during a menu waits for the live head: the frozen menu sample is still
            // in the tracking space from before the recenter (the view inside the panel keeps
            // its offset meanwhile).
            const bool recentered = !menu_hold && st.recenter.exchange(false);
            if (recentered) {
                st.roomscale_walk.Reset();
                st.head_origin = head.head.position;
                st.neck_origin = NeckPivot(head.head);
                st.recenter_deferred = false;
                LOG_INFO(Core, "VR: recentered, 6DoF origin at the head ({:.3f}, {:.3f}, {:.3f})",
                         st.head_origin.x, st.head_origin.y, st.head_origin.z);
            } else if (menu_hold && !st.recenter_deferred && st.recenter.load()) {
                st.recenter_deferred = true;
                LOG_INFO(Core, "VR: recenter during a menu: applied when the menu closes");
            }
            // L3 + right stick's zoom (PollPadTurn): with the pair's first eye, as the turn.
            if (!std::isnan(st.pad_zoom_next)) {
                st.settings.tp_distance_scale = st.pad_zoom_next;
                st.pad_zoom_next = NAN;
            }
            // The turn the arms' pose copy claimed for this frame (ClaimTurnForArms); with no pose
            // copy since the last update (no first-person arms), all of the queued turn.
            float turn = st.arms_turn.exchange(0.0f);
            if (!st.arms_claimed.exchange(false)) {
                turn += st.pending_turn.exchange(0.0f) + TakeSmoothTurn(now);
            }
            TestTurnTick(now, turn);
            if (turn != 0.0f && std::isfinite(turn)) {
                st.base_yaw = WrapAngle(st.base_yaw + turn);
                // Only actual free turns count. A tracking-space change can also move base_yaw
                // on this tick, and a lock-on correction belongs to the game.
                if (!game_orbit && !menu_hold) {
                    st.facing_turn_yaw = WrapAngle(st.facing_turn_yaw + turn);
                }
                if (!takeover && !recentered && !menu_hold && !game_orbit_mode) {
                    result.hand_carry_turn = turn;
                }
                if (std::abs(turn) > 0.1f) {
                    ++st.turn_serial; // the eyes must not mix pre- and post-turn images
                }
            }
        }
        // Lock-on: the game keeps steering the orbit toward the target and the view
        // follows it; the head still looks around freely on top.
        const bool first_person_lock = lock_on && !game_orbit_mode && IsFirstPerson();
        if (!pair_first) {
            // Second eye: same heading and orbit as the first.
        } else if (game_orbit && !first_person_lock) {
            st.base_yaw = game_yaw;
            st.orbit_pitch = game_pitch;
        } else {
            // Ease back to the comfortable orbit pitch (e.g. after lock-on on a tall boss). Third
            // person with pad_pitch: to the pitch the right stick set (followed closely while you
            // move it).
            const bool stick_pitch = s.pad_pitch && !IsFirstPerson() && !std::isnan(st.pad_pitch);
            const float target = stick_pitch ? st.pad_pitch : s.orbit_pitch_deg * DegToRad;
            const float ease_s = stick_pitch && st.pad_pitch_fast ? 0.05f : 0.35f;
            st.orbit_pitch += (target - st.orbit_pitch) * (1.0f - std::exp(-pair_dt / ease_s));
        }
        // Lock-on follow (core/vr/lock_follow.h; lockon_follow): locked on in first person, the
        // view turns back to a target that moved away from where it belongs, through the turn
        // queue as a snap turn does (the arms turn with it; the turn stick switches targets
        // meanwhile, AddTurn's rule, or on a lone boss lets go and turns: LockFollow::StickLetGo);
        // looking away asks the presenter to release the lock. Bosses only
        // (lockon_follow_bosses_only): while the game shows a boss bar.
        if (pair_first) {
            LockFollow::Settings follow{s.lockon_follow, s.lockon_follow_zone_deg,
                                        s.lockon_cancel_deg, s.lockon_cancel_s,
                                        s.lockon_follow_deg_per_s};
            follow.smooth_s = s.lockon_follow_smooth_s;
            follow.max_off_deg = s.lockon_follow_max_off_deg;
            follow.near_m = s.lockon_follow_near_m;
            const int boss_bars = Bloodborne::BossBarsShown();
            const bool boss_ok = !s.lockon_follow_bosses_only || boss_bars > 0;
            const s64 target_ns = st.lock_target_ns.load(std::memory_order_acquire);
            LockFollow::Input in{};
            in.locked = first_person_lock && boss_ok && !menu_hold && !IsFreeCamera() &&
                        st.lock_target_locked.load(std::memory_order_relaxed);
            if (s.lockon_follow != LockFollow::Off && first_person_lock && !boss_ok &&
                st.lock_target_locked.load(std::memory_order_relaxed)) {
                if (!st.lock_follow_not_boss_logged) {
                    st.lock_follow_not_boss_logged = true;
                    LOG_INFO(Core, "VR lock-on follow: not a boss (no boss bar): the view stays "
                                   "yours, the turn stick switches targets "
                                   "(lockon_follow_bosses_only)");
                }
            } else if (!first_person_lock) {
                st.lock_follow_not_boss_logged = false;
            }
            in.have_target = st.lock_target_have.load(std::memory_order_relaxed) &&
                             now - target_ns < 200'000'000;
            in.target_yaw = st.lock_target_yaw.load(std::memory_order_relaxed);
            // The heading as it will be once the turns already queued are applied.
            in.base_yaw = WrapAngle(st.base_yaw + st.arms_turn.load() + st.pending_turn.load());
            in.view_yaw = WrapAngle(in.base_yaw - head_yaw);
            in.dt = pair_dt;
            in.distance = st.lock_target_dist.load(std::memory_order_relaxed);
            const bool was_active = st.lock_follow.Active();
            const bool was_turning = st.lock_follow.Turning();
            const LockFollow::Output out = st.lock_follow.Step(follow, in);
            if (out.started) {
                st.lock_follow_snaps = 0;
                st.lock_follow_turned = 0.0f;
                st.lock_follow_frames = 0;
                st.lock_follow_blind = 0;
                LOG_INFO(Core, "VR lock-on follow: on ({}; zone {:.0f} deg, release past {:.0f} "
                         "deg for {:.2f} s; {} boss bar{}{})",
                         s.lockon_follow == 1   ? "snap"
                         : s.lockon_follow == 2 ? "smooth"
                                                : "centred",
                         s.lockon_follow_zone_deg, s.lockon_cancel_deg, s.lockon_cancel_s,
                         boss_bars, boss_bars == 1 ? "" : "s",
                         boss_bars == 1 ? ": the turn stick lets go and turns" : "");
            } else if (was_active && !st.lock_follow.Active()) {
                const char* why =
                    s.lockon_follow == LockFollow::Off ? "turned off"
                    : !lock_on                         ? "the game's lock-on camera ended"
                    : !st.lock_target_locked.load(std::memory_order_relaxed)
                        ? "the game let go of the target"
                    : !first_person_lock ? "not the first-person view"
                    : !boss_ok           ? "no boss bar (lockon_follow_bosses_only)"
                    : menu_hold          ? "a menu"
                                         : "the free camera";
                LOG_INFO(Core, "VR lock-on follow: off: {} ({} snaps, {:+.0f} deg turned in all; "
                         "no target reading in {} of {} updates; the target last {:+.0f} deg off "
                         "the view, {:.1f} m away; lock camera {} target {})", why,
                         st.lock_follow_snaps, st.lock_follow_turned / DegToRad,
                         st.lock_follow_blind, st.lock_follow_frames,
                         st.lock_follow_last_off / DegToRad, st.lock_follow_last_dist,
                         lock_on ? 1 : 0,
                         st.lock_target_locked.load(std::memory_order_relaxed) ? 1 : 0);
            }
            // VR_LOCK_TRACE=1 (tests): the game's two lock flags and the follow's readings every
            // 6th update while either flag is on (and the update they drop), seconds from the
            // lock's start: what ends a lock.
            static const bool lock_trace = std::getenv("VR_LOCK_TRACE") != nullptr;
            const bool target_flag = st.lock_target_locked.load(std::memory_order_relaxed);
            if (lock_trace && (lock_on || target_flag || was_active)) {
                if (st.lock_trace_n == 0) {
                    st.lock_trace_t0 = now;
                }
                const bool edge = was_active != st.lock_follow.Active();
                if (edge || (st.lock_trace_n % 6) == 0) {
                    const float rel = LockFollow::Wrap(in.target_yaw - in.base_yaw);
                    LOG_INFO(Core, "VR lock-on trace: {:.2f} s | camera {} target {} reading {} | "
                             "head {:+.0f} deg, the target {:+.0f} deg in the play space, {:+.0f} "
                             "off the view, {:.1f} m | error {:+.0f} away {:+.0f}{}",
                             static_cast<double>(now - st.lock_trace_t0) * 1e-9, lock_on ? 1 : 0,
                             target_flag ? 1 : 0, in.have_target ? 1 : 0,
                             LockFollow::Wrap(in.view_yaw - in.base_yaw) / DegToRad,
                             rel / DegToRad,
                             LockFollow::Wrap(in.target_yaw - in.view_yaw) / DegToRad,
                             st.lock_target_dist.load(std::memory_order_relaxed),
                             out.error / DegToRad, out.away / DegToRad, edge ? " (edge)" : "");
                }
                ++st.lock_trace_n;
            } else {
                st.lock_trace_n = 0;
            }
            if (st.lock_follow.Active()) {
                ++st.lock_follow_frames;
                st.lock_follow_blind += in.have_target ? 0 : 1;
                if (in.have_target) {
                    st.lock_follow_last_off = LockFollow::Wrap(in.target_yaw - in.view_yaw);
                    st.lock_follow_last_dist = st.lock_target_dist.load(std::memory_order_relaxed);
                }
            }
            // Smooth: each turn back to the target, its start and its end.
            const bool turning = st.lock_follow.Turning();
            if (turning && !was_turning) {
                st.lock_follow_episode = 0.0f;
                LOG_INFO(Core, "VR lock-on follow: turning (the target was {:+.0f} deg off where "
                         "it belongs)", out.error / DegToRad);
            }
            if (out.turn != 0.0f) {
                float queued = st.pending_turn.load();
                while (!st.pending_turn.compare_exchange_weak(queued, queued + out.turn)) {
                }
                // The presenter takes it off a held left stick (lockon_move_commit_s).
                float given = st.lock_follow_turn_out.load();
                while (!st.lock_follow_turn_out.compare_exchange_weak(given, given + out.turn)) {
                }
                st.lock_follow_turned += out.turn;
                st.lock_follow_episode += out.turn;
            }
            if (was_turning && !turning && st.lock_follow.Active()) {
                LOG_INFO(Core, "VR lock-on follow: settled ({:+.0f} deg turned; the target {:+.0f} "
                         "deg off)", st.lock_follow_episode / DegToRad, out.error / DegToRad);
            }
            if (out.snapped) {
                ++st.lock_follow_snaps;
                LOG_INFO(Core, "VR lock-on follow: snap {:+.0f} deg (the target was {:+.0f} deg "
                         "off where it belongs)", out.turn / DegToRad, out.error / DegToRad);
            }
            // Up close (lockon_follow_near_m): the view holds still.
            const bool up_close = st.lock_follow.Active() && st.lock_follow.UpClose();
            if (up_close != st.lock_follow_up_close) {
                st.lock_follow_up_close = up_close;
                if (st.lock_follow.Active()) {
                    LOG_INFO(Core, "VR lock-on follow: {} ({:.1f} m from the target)",
                             up_close ? "up close: the view holds still" : "room again: following",
                             st.lock_target_dist.load(std::memory_order_relaxed));
                }
            }
            if (out.cancel) {
                st.lock_cancel.store(true, std::memory_order_relaxed);
                LOG_INFO(Core, "VR lock-on follow: you looked {:+.0f} deg away for {:.2f} s: "
                         "releasing the lock", -out.away / DegToRad, s.lockon_cancel_s);
            }
            if (!in.locked) {
                st.lock_cancel.store(false, std::memory_order_relaxed);
            }
            // The game's camera faces the target while the follow has it (bloodborne_camera.cpp
            // gives the game this yaw instead of the view's).
            const bool aim = st.lock_follow.Active() && in.have_target;
            if (aim) {
                st.lock_aim_yaw.store(in.target_yaw, std::memory_order_relaxed);
            }
            st.lock_aim.store(aim, std::memory_order_relaxed);
            st.lock_stick_lets_go.store(st.lock_follow.Active() && boss_bars == 1,
                                        std::memory_order_relaxed);
        }

        const float render_aspect =
            aspect_known ? game_aspect : st.main_aspect.load(std::memory_order_relaxed);
        // render_pitch_bias_deg (core/vr/render_tilt.h): the render camera looks this much lower
        // than the head, the vertical FOV covers the eyes as that render sees them. Only with
        // DIBR while the late warp shows the eyes (it undoes the bias), never on the menu panel.
        const bool dibr_mode = stereo.stereo && stereo.mode == 2;
        const float bias =
            render_camera &&
                    Tilt::BiasWanted(s.render_pitch_bias_deg, dibr_mode, menu_hold,
                                     LateWarpAvailable())
                ? s.render_pitch_bias_deg * DegToRad
                : 0.0f;
        if (bias != st.tilt_bias) {
            if (st.tilt_switches++ < 8) {
                LOG_INFO(Core,
                         "VR: render pitch bias {:.1f} deg{} (vr.ini render_pitch_bias_deg={:.1f}; "
                         "DIBR {}, menu panel {}, late warp showing the eyes {}); margin {:.1f} deg "
                         "(fov_margin_deg={:.1f}, render_pitch_min_margin_deg={:.1f} while the "
                         "bias applies)",
                         bias / DegToRad, bias != 0.0f ? ": the render looks below your head" : "",
                         s.render_pitch_bias_deg, dibr_mode ? "yes" : "no",
                         menu_hold ? "yes" : "no", LateWarpAvailable() ? "yes" : "no",
                         Tilt::MarginDeg(s.fov_margin_deg, s.render_pitch_min_margin_deg, bias),
                         s.fov_margin_deg, s.render_pitch_min_margin_deg);
            }
            st.tilt_bias = bias;
        }
        float vfov = ComputeVfov(head, render_aspect, bias);
        if (menu_hold) {
            // The menu panel is a window onto the frozen view at the world's own scale: the
            // frame's width spans the panel's menu_width_deg (instead of a 130 deg view squeezed
            // into it), so the view inside the panel lines up with the frozen view around it
            // (exactly on the flat panel; the curved one bends this flat render onto a cylinder,
            // within about 2 deg). The presenter sizes the panel from this FOV.
            vfov = 2.0f * std::atan(std::tan(0.5f * MenuPanelWidthDeg() * DegToRad) /
                                    std::max(render_aspect, 0.1f));
        }
        if (s.vfov_deg > 0.0f && vfov > s.vfov_deg * DegToRad + 1e-4f && !st.vfov_raised_logged) {
            st.vfov_raised_logged = true;
            LOG_WARNING(Core,
                        "VR: vfov_deg={} is narrower than the headset's FOV, and this runtime "
                        "always shows its own FOV (fovMutable false), which would stretch the "
                        "image; rendering {:.1f} deg instead",
                        s.vfov_deg, vfov / DegToRad);
        }
        float view_yaw = WrapAngle(st.base_yaw - head_yaw);
        float lag_test_yaw = 0.0f; // VR_LAG_TEST=2: also in the record's head yaw (below)
        if (LagTestEnabled()) {
            // Odd records look 40 degrees right, even records 40 degrees left. VR_LAG_TEST=4: four
            // headings by record id % 4 (-34, -11, +11, +34 degrees), so the image shows which
            // update it was rendered with (or a blend of two).
            static constexpr std::array<float, 4> Quarter{-0.6f, -0.2f, 0.2f, 0.6f};
            // VR_LAG_TEST_DEG: the +- offset of modes 1 and 2 in degrees (default 40).
            static const float amount = std::getenv("VR_LAG_TEST_DEG")
                                            ? std::strtof(std::getenv("VR_LAG_TEST_DEG"), nullptr) *
                                                  DegToRad
                                            : 0.7f;
            const float offset = LagTestMode() == 4 ? Quarter[st.next_record_id % 4]
                                 : (st.next_record_id & 1) ? amount
                                                           : -amount;
            view_yaw = WrapAngle(view_yaw + offset);
            lag_test_yaw = LagTestMode() >= 2 ? offset : 0.0f;
        }
        // eye_taa_jitter (DIBR): this update looks a sub-pixel step off the head, and its record
        // says so (the late warp and the compositor put the frame back exactly), so the eyes'
        // temporal AA (eye_taa) gathers samples between the render's pixels. Halton (2, 3), 8
        // steps, +-0.5 px (x eye_taa_jitter) at the centre of a 1920-high render (other sizes:
        // proportionally). Only while the TAA accumulates with the world standing still
        // (EyeTaaAccumulating): walking or turning, the history restarts every refresh (with
        // eye_taa_follow: on the body, held items and the near field) and a jitter would only add
        // shimmer.
        float jitter_yaw = 0.0f;
        // (Never with aa_mode=taa or the DIBR upscaler: they jitter the frame itself, in clip
        // space, and the upscaler's eyes get no history.)
        const bool upscaler = st.upscaler_jitter_phases.load(std::memory_order_relaxed) != 0;
        if (VR::EyeHistory::Weight(std::getenv("VR_NATIVE_STEREO") != nullptr, false,
                                  s.eye_taa, s.taa_eye_taa, s.dibr_eye_taa, upscaler) > 0.0f &&
            s.eye_taa_jitter > 0.0f && stereo.stereo && stereo.mode == 2 && !upscaler &&
            !menu_hold && EyeTaaAccumulating() && GetActiveAaMode() != Aa::Mode::Taa) {
            static constexpr std::array<std::array<float, 2>, 8> Halton{{
                {0.5f, 1.0f / 3.0f},
                {0.25f, 2.0f / 3.0f},
                {0.75f, 1.0f / 9.0f},
                {0.125f, 4.0f / 9.0f},
                {0.625f, 7.0f / 9.0f},
                {0.375f, 2.0f / 9.0f},
                {0.875f, 5.0f / 9.0f},
                {0.0625f, 8.0f / 9.0f},
            }};
            const auto& h = Halton[st.next_record_id % Halton.size()];
            const float per_px = s.eye_taa_jitter * 2.0f * std::tan(0.5f * vfov) / 1920.0f;
            jitter_yaw = (h[0] - 0.5f) * per_px;
            view_yaw = WrapAngle(view_yaw + jitter_yaw);
            head_pitch -= (h[1] - 0.5f) * per_px;
        }
        static const bool fov_test = std::getenv("VR_FOV_TEST") != nullptr;
        if (fov_test) {
            // FOV calibration: odd records look exactly 10 degrees right.
            view_yaw = WrapAngle(view_yaw + ((st.next_record_id & 1) ? 10.0f * DegToRad : 0.0f));
        }
        if (pair_first && st.shift_log_pending) {
            // A recenter's evidence: the view keeps its direction across the change of space.
            st.shift_log_pending = false;
            LOG_INFO(Core,
                     "VR: recenter: view yaw {:.2f} deg on the first update in the new space (the "
                     "last before it {:.2f}), head yaw {:.2f} deg at ({:.3f}, {:.3f}, {:.3f}), "
                     "game heading of forward {:.2f} deg",
                     view_yaw / DegToRad, st.last_view_yaw / DegToRad, head_yaw / DegToRad,
                     head.head.position.x, head.head.position.y, head.head.position.z,
                     st.base_yaw / DegToRad);
        }
        st.last_view_yaw = view_yaw;
        // render_pitch_bias_deg: the render camera's pitch, after the pitch limit (and the
        // jitter); the view (your head) keeps its own.
        const float render_head_pitch =
            bias != 0.0f ? Tilt::RenderPitch(head_pitch, bias) : head_pitch;
        result.active = true;
        result.decoupled = decoupled;
        result.view_yaw = view_yaw;
        result.game_view_yaw = st.lock_aim.load(std::memory_order_relaxed)
                                   ? st.lock_aim_yaw.load(std::memory_order_relaxed)
                                   : NAN;
        result.view_pitch = -head_pitch;
        result.render_pitch = -render_head_pitch;
        result.view_roll = head_roll;
        // Decoupled: the orbit only follows turning, so head motion never moves the camera.
        // First person: the camera sits in the head, so the orbit follows the view without
        // swinging the camera around, and the character walks where the player looks.
        result.orbit = !game_orbit;
        const bool orbit_follows_view = !decoupled || (IsFirstPerson() && !game_orbit);
        result.yaw = orbit_follows_view ? view_yaw : st.base_yaw;
        result.pitch = orbit_follows_view ? -head_pitch : st.orbit_pitch;
        // Third person: the view tilts with the orbit (tp_view_follows_pitch), so raising the
        // camera arcs it over the hunter and looks down at him, as in the flat game; your head's
        // pitch on top. Both eyes: the pair's one orbit pitch.
        if (!IsFirstPerson() && decoupled && !menu_hold && s.tp_view_follows_pitch > 0.0f) {
            const float tilt = st.orbit_pitch * s.tp_view_follows_pitch;
            constexpr float Limit = 85.0f * DegToRad;
            result.view_pitch = std::clamp(result.view_pitch + tilt, -Limit, Limit);
            result.render_pitch = std::clamp(result.render_pitch + tilt, -Limit, Limit);
        }
        // Where this update leaves the game camera (a gap's check, core/vr/camera_gap.h): the
        // yaw written into its orbit, or its own while the game steers it.
        st.gap_last.valid = true;
        st.gap_last.yaw = result.orbit ? result.yaw : game_yaw;
        st.gap_last.anchor_valid = game_anchor != nullptr;
        if (game_anchor != nullptr) {
            st.gap_last.anchor[0] = game_anchor->x;
            st.gap_last.anchor[1] = game_anchor->y;
            st.gap_last.anchor[2] = game_anchor->z;
        }
        result.vfov = vfov;
        result.pair_first = pair_first;
        st.game_owns.store(game_orbit, std::memory_order_relaxed);

        // AER: move the render camera half the IPD along the view's right axis (game right =
        // (cos y, 0, -sin y)). The presenter declares the eye poses with this same distance.
        // camera_roll: along the rolled right axis, right * cos r + up * sin r (game up =
        // (sin y sin p, cos p, cos y sin p), view pitch p + = down).
        const float ipd = EffectiveIpd(head);
        Vec3 offset{0.0f, 0.0f, 0.0f};
        if (eye >= 0) {
            const float half = (eye == 0 ? -0.5f : 0.5f) * ipd * s.world_scale;
            const float cr = std::cos(head_roll), sr = std::sin(head_roll);
            const float cy = std::cos(view_yaw), sy = std::sin(view_yaw);
            const float cp = std::cos(result.view_pitch), sp = std::sin(result.view_pitch);
            offset.x += (cy * cr + sy * sp * sr) * half;
            offset.y += cp * sr * half;
            offset.z -= (sy * cr - cy * sp * sr) * half;
        }
        record.eye_offset = offset;
        // Your height (core/vr/player_body.h; the page's General > Body: Height and Adjust
        // height). The 6DoF origin is the recenter's head (where your head was at the recenter or
        // the camera's takeover; your ducking, leaning and the room are measured from it, as in
        // every build), and the camera's eye moves by the height's eye offset, added after the
        // room's clamp below:
        //  - As the hunter: Adjust height alone (+5 = the view exactly 5 cm higher). + 0 adds
        //    nothing: the camera bit for bit as before the height rows ("game height not set").
        //  - As the player: your eye over the headset's floor at the origin minus the hunter's eye,
        //    plus Adjust height: the camera's eye over his feet is your real eye over the floor
        //    (+ the adjustment), standing or ducking, whatever your head did at the recenter. No
        //    floor known yet, or Stance: Seated: as the hunter.
        // The floor guard keeps the camera FloorMarginM over his feet from the standing eye, and
        // the late warp (which re-sees the frame by the head's change from the origin) never adds
        // the offset twice.
        const Vec3 origin = st.head_origin;
        const Vec3 neck_origin = st.neck_origin;
        const PlayerBody::HeightBase height_base =
            s.height_player ? PlayerBody::HeightBase::Player : PlayerBody::HeightBase::Hunter;
        float eye_offset = PlayerBody::EyeOffsetM(height_base, s.height_adjust_cm,
                                                  s.fp_eye_height_m, st.floor_known,
                                                  origin.y - st.floor_y, s.seated);
        int height_mode = 0;
        if (s.height_player) {
            if (s.seated) {
                height_mode = 3;
            } else if (st.floor_known) {
                height_mode = 1;
                st.player_offset_known = true;
                st.player_offset = eye_offset;
            } else if (st.player_offset_known) {
                height_mode = 1; // the floor of the last tick that had it (a recenter's sample)
                eye_offset = st.player_offset;
            } else {
                height_mode = 2;
            }
        }
        st.eye_offset_now.store(eye_offset, std::memory_order_relaxed);
        const float stand_eye = PlayerBody::StandingEyeM(eye_offset, s.fp_eye_height_m);
        // The late warp re-sees the frame from the head at display time the same way.
        record.head_origin = origin;
        record.roomscale = !IsFreeCamera() && s.roomscale_walk && s.positional && !s.seated && IsFirstPerson() &&
                           render_camera && !game_orbit_mode;
        record.head_offset_limit_m = s.positional ? std::max(s.positional_limit_m, 0.0f) : 0.0f;
        record.head_offset_down_m =
            s.positional ? HeadRoom::DownLimit(s.positional_limit_m, s.positional_limit_down_m,
                                               stand_eye)
                         : 0.0f;
        float head_dy = 0.0f; // your head's height from the origin, after the room's clamp (m)
        if (s.positional) {
            // Real head movement (LOCAL space, origin at the recentered head). Tracking -Z
            // is the game heading base_yaw: right = (cos b, 0, -sin b), fwd = (sin b, 0, cos b).
            // The room (core/vr/head_room.h): positional_limit_m up, sideways and forward, down
            // to positional_limit_down_m below the origin.
            const Vec3& h = head.head.position;
            Vec3 d{h.x - origin.x, h.y - origin.y, h.z - origin.z};
            HeadRoom::Clamp(d.x, d.y, d.z, record.head_offset_limit_m, record.head_offset_down_m,
                            record.roomscale);
            const float cb = std::cos(st.base_yaw), sb = std::sin(st.base_yaw);
            const float r = d.x * s.world_scale, f = -d.z * s.world_scale;
            offset.x += cb * r + sb * f;
            offset.y += d.y * s.world_scale;
            offset.z += -sb * r + cb * f;
            head_dy = d.y;
        }
        if (eye_offset != 0.0f) {
            offset.y += eye_offset * s.world_scale;
        }
        // The body's offset (HeightBodyOffsetM, player_body.h BodyOffsetM): As the player your head
        // above the origin raises it with you (standing up after a recenter taken bent); else the
        // eye offset itself (As the hunter bit for bit).
        st.body_offset_now.store(PlayerBody::BodyOffsetM(eye_offset, height_mode == 1, head_dy),
                                 std::memory_order_relaxed);
        st.eye_offset_set.store(true, std::memory_order_release);
        // The log: a change of the rows, of As the player's floor, or of the offset by 5 mm.
        if (pair_first && (height_mode != st.height_mode_logged ||
                           s.height_adjust_cm != st.height_adjust_logged ||
                           std::abs(eye_offset - st.eye_offset_logged) >= 0.005f)) {
            st.height_mode_logged = height_mode;
            st.height_adjust_logged = s.height_adjust_cm;
            st.eye_offset_logged = eye_offset;
            static constexpr std::array<const char*, 4> ModeText{
                "As the hunter", "As the player",
                "As the player (no floor known yet: as the hunter)",
                "As the player (Stance: Seated: as the hunter)"};
            LOG_INFO(Core,
                     "VR: height: {} {}: {}; standing straight the camera's eye is {:.3f} m over "
                     "the hunter's feet (his own eye {:.3f} m: {:+.3f} m, a {:.0f} cm person's); "
                     "now {:.3f} m (your head {:+.3f} m from the origin)",
                     ModeText[static_cast<size_t>(height_mode)],
                     PlayerBody::AdjustText(s.height_adjust_cm),
                     height_mode == 1
                         ? fmt::format("your eye {:.3f} m over the headset's floor at the 6DoF "
                                       "origin (floor at y {:.3f}, origin y {:.3f} in tracking "
                                       "space)",
                                       origin.y - st.floor_y, st.floor_y, origin.y)
                         : std::string{"standing straight = your head at the 6DoF origin (the "
                                       "recenter's)"},
                     stand_eye * s.world_scale, s.fp_eye_height_m * s.world_scale,
                     eye_offset * s.world_scale,
                     PlayerBody::StatureCm(eye_offset, s.fp_eye_height_m),
                     (stand_eye + head_dy) * s.world_scale, head_dy);
        }
        // VR_HEIGHT_AB=1 (tests): every 600 ticks, how many moved the camera by an eye offset (0
        // with As the hunter + 0 cm: the camera of the builds before the height rows, bit for bit)
        // and how many head samples had a floor, and the camera's eye over his feet now.
        static const bool height_ab = std::getenv("VR_HEIGHT_AB") != nullptr;
        if (height_ab) {
            static u32 ticks = 0, moved = 0, floors = 0;
            ++ticks;
            moved += eye_offset != 0.0f ? 1 : 0;
            floors += live.floor_valid ? 1 : 0;
            if (ticks % 600 == 0) {
                LOG_INFO(Core,
                         "VR height A/B: {} camera ticks, {} with an eye offset, {} head samples "
                         "with a floor; {} {}: the camera's eye {:.4f} m over his feet (standing "
                         "{:.4f}, your head {:+.4f})",
                         ticks, moved, floors, PlayerBody::BaseText(height_base),
                         PlayerBody::AdjustText(s.height_adjust_cm), stand_eye + head_dy,
                         stand_eye, head_dy);
            }
        }
        result.render_offset = offset;
        // Physical evasion: the neck pivot's offset from its origin in game world axes (metres),
        // so turning or nodding the head never moves the hurtboxes. From this tick's own head
        // sample: in AER the camera's pair_head only changes on a pair's first eye, which would
        // update the lean every second game frame.
        const HeadState& neck_head = sampled.valid ? sampled : head;
        result.neck_valid = s.positional && neck_head.valid;
        result.head_tracked = neck_head.valid;
        if (result.neck_valid) {
            const Vec3 neck = NeckPivot(neck_head.head);
            const Vec3 n{neck.x - neck_origin.x, neck.y - neck_origin.y, neck.z - neck_origin.z};
            const float cb = std::cos(st.base_yaw), sb = std::sin(st.base_yaw);
            const float r = n.x, f = -n.z;
            result.neck_offset = {cb * r + sb * f, n.y, -sb * r + cb * f};
        }
        result.eye_offset = record.eye_offset;
        result.head_position = head.head.position;
        result.base_yaw = st.base_yaw;
        result.facing_turn_yaw = st.facing_turn_yaw;
        result.world_scale = s.world_scale;
        result.eye = eye;
        result.aer = aer;
        record.eye = eye;
        record.shift_eye = shift_eye;
        record.pair = aer ? st.pair_serial : 0;
        // DIBR: no eye offset (eye = -1, so every update starts a "pair" like mono); the centre
        // camera's frame is warped into both eyes. Menu panel frames are never warped.
        record.dibr = stereo.stereo && stereo.mode == 2 && !menu_hold;
        record.menu = menu_hold;

        record.driven = true;
        // VR_LAG_TEST=2: the view turned right by the offset is a head turned right by it (head
        // yaw + = left), so the frame is submitted where it looks.
        record.head_yaw = WrapAngle(head_yaw - lag_test_yaw - jitter_yaw);
        // render_pitch_bias_deg: the render camera's pitch (what re-sees the frame starts from it:
        // the late warp undoes the bias), and the bias that the head's own pitch adds back.
        record.head_pitch = render_head_pitch;
        record.pitch_bias = head_pitch - render_head_pitch;
        record.head_roll = head_roll;
        record.head_position = head.head.position;
        record.head_time = head.time;
        record.space_serial = head.space_serial;
        record.vfov = vfov;
        record.ipd = ipd;
        // The eye FOVs of this head sample (seen from the head with a canted display).
        std::array<Fov, 2> located = head.eye_fov;
        record.reused_eye_geometry = head.reused_eye_geometry || !head.valid;
        if (KeepEyeFov()) {
            if (!EyeFov::Update(st.last_valid_eye_fov, head.eye_fov))
                record.reused_eye_geometry = true;
            located = st.last_valid_eye_fov;
        }
        SetRecordEyes(record, located,
                      head.valid ? std::array<Quat, 2>{head.eye_pose[0].orientation,
                                                       head.eye_pose[1].orientation}
                                 : st.last_eye_cant);
        static const bool native_asymmetric_env = std::getenv("VR_NATIVE_ASYMMETRIC") != nullptr;
        const bool native_remap = native_stereo && native_asymmetric_env && stereo.stereo && !menu_hold;
        record.aspect = EyeFov::RecordAspect(game_aspect, render_aspect, native_remap);
        if (native_remap || (!native_stereo && record.dibr)) {
            record.monocular_eye = MonocularEye(head.space_serial, now);
            if (record.monocular_eye >= 0) {
                record.monocular_zoom = MonocularZoom();
                record.monocular_strength = MonocularStrength();
                // The stabilized aim against this update's own head (the sample it renders).
                record.monocular_shift = MonocularShift(head.head.orientation);
            }
        }
        record.turn_serial = st.turn_serial;
        record.base_yaw = st.base_yaw;
        record.world_scale = s.world_scale;
        st.current_vfov.store(vfov, std::memory_order_relaxed);
    } else {
        st.driving = false;
        st.gap_pending = false; // not a gap: the bridge stopped driving (the takeover is full)
        st.pending_turn.store(0.0f);
        st.smooth_from_ns.store(0); // the turn's time starts again with the next driven update
        st.arms_turn.store(0.0f);
        st.arms_claimed.store(false);
        st.game_owns.store(true, std::memory_order_relaxed);
        // Not driving: no pair is open, so a live mode switch applies at once.
        st.stereo_word.store(st.stereo_request.load(), std::memory_order_release);
        record.vfov = game_vfov;
        record.aspect = aspect_known ? game_aspect : 0.0f;
        if (KeepEyeFov())
            SetRecordEyes(record, st.last_valid_eye_fov, st.last_eye_cant);
    }
    record.tick_ns = now;

    {
        std::scoped_lock lk{st.record_mutex};
        record.id = st.next_record_id++;
        st.records[record.id % State::RecordCount] = record;
        if (st.camera_thread.empty()) {
            st.camera_thread = Common::GetCurrentThreadName();
        }
    }
    result.record_id = record.id;
    Common::SyncLog::Line("cam rec=%llu head_t=%lld turn=%u base_yaw=%.5f head_yaw=%.5f driven=%d",
                          static_cast<unsigned long long>(record.id),
                          static_cast<long long>(record.head_time), record.turn_serial,
                          record.base_yaw, record.head_yaw, record.driven ? 1 : 0);
    return result;
}

u64 OnGameCamera(float game_vfov, float game_aspect) {
    auto& st = S();
    // The game's own camera: not driven, no eye FOVs (native stereo keeps the game's projection
    // and only splits its default eye distance, as on every flat frame), no projection reported.
    // Nothing else changes (st.driving, the gap and last_tick_ns stay as they are).
    CameraRecord record{};
    record.space_serial = st.shift_applied;
    record.vfov = game_vfov > 0.05f && game_vfov < 3.1f ? game_vfov : 0.0f;
    record.aspect = EyeFov::ValidGameAspect(game_aspect) ? game_aspect : 0.0f;
    record.tick_ns = NowNs();
    std::scoped_lock lk{st.record_mutex};
    record.id = st.next_record_id++;
    st.records[record.id % State::RecordCount] = record;
    return record.id;
}

Vec3 RoomscaleWalkInput(bool allowed, const char* why) {
    auto& st = S();
    const s64 now = NowNs();
    std::scoped_lock lk{st.roomscale_mutex};
    st.roomscale_allowed = allowed;
    st.roomscale_why = why != nullptr ? why : "";
    st.roomscale_input_ns = now;
    st.roomscale_applied = allowed && now >= st.roomscale_output_ns &&
                          now - st.roomscale_output_ns < 150'000'000 && st.roomscale_out.walking;
    if (!allowed) st.roomscale_out = {};
    return st.roomscale_applied
               ? Vec3{st.roomscale_out.right, 0.0f, st.roomscale_out.forward} : Vec3{};
}

void UpdateRoomscaleWalk(CameraOverride& camera, const Vec3& base, bool first_person) {
    auto& st = S();
    const auto& s = st.settings;
    const s64 now = NowNs();
    std::scoped_lock lk{st.roomscale_mutex};
    Body::BodyStatus body{};
    const bool body_ok = Body::LatestBodyStatus(body) && now >= body.steady_ns &&
                         now - body.steady_ns < 150'000'000 && body.roomscale_ok;
    const bool allowed = s.roomscale_walk && s.positional && !s.seated && first_person &&
                         camera.active && camera.head_tracked && !IsGameMenuOpen() &&
                         !MenuPanelActive() && !CinematicActive() && body_ok &&
                         st.roomscale_allowed && now >= st.roomscale_input_ns &&
                         now - st.roomscale_input_ns < 150'000'000;
    // Origins only advance on the first eye; the second eye already used that origin.
    if (!camera.pair_first && allowed) return;
    Roomscale::Frame f{};
    f.allowed = allowed;
    f.applied = st.roomscale_applied;
    f.time = static_cast<double>(now) * 1e-9;
    f.space = st.shift_applied;
    f.turn = st.turn_serial;
    f.scale = s.world_scale;
    f.base_yaw = camera.base_yaw;
    f.view_yaw = camera.view_yaw;
    f.base = {base.x, base.z};
    f.head = {camera.head_position.x, camera.head_position.z};
    f.offset = Roomscale::ToTracking({camera.neck_offset.x, camera.neck_offset.z}, camera.base_yaw);
    const auto& posture = Body::GetBodySettings();
    const float lean_scale = Roomscale::LeanScale(
        {camera.neck_offset.x, camera.neck_offset.z}, body.roomscale_yaw,
        posture.body_lean_side_deg, posture.body_align, posture.body_posture_lean,
        posture.body_align_max_m);
    const auto out = st.roomscale_walk.Update(
        f, {s.roomscale_start_m, s.roomscale_stop_m, s.roomscale_max_stick, lean_scale});
    if (out.walking != st.roomscale_logged_walking) {
        LOG_INFO(Core, "VR roomscale: {} (offset {:.2f} m, lean allowance x{:.2f}, allowed {})",
                 out.walking ? "walking" : "stopped", Roomscale::Length(f.offset - out.consume),
                 lean_scale, allowed);
        st.roomscale_logged_walking = out.walking;
    }
    // Out past the start for a second without walking: why (at most every 3 s).
    const float far = Roomscale::Length(f.offset);
    const float start =
        std::clamp(s.roomscale_start_m, 0.15f, 0.75f) * std::clamp(lean_scale, 0.35f, 1.75f);
    st.roomscale_far_s = !out.walking && far >= start
                             ? st.roomscale_far_s + GameFrameSeconds()
                             : 0.0f;
    if (st.roomscale_far_s >= 1.0f && now - st.roomscale_why_ns >= 3'000'000'000) {
        st.roomscale_why_ns = now;
        const bool fresh = now >= st.roomscale_input_ns && now - st.roomscale_input_ns < 150'000'000;
        const char* why = allowed               ? "allowed: the step is not continuous"
                          : !s.roomscale_walk   ? "roomscale_walk=0"
                          : !s.positional       ? "positional=0"
                          : s.seated            ? "seated"
                          : !first_person       ? "not first person"
                          : !camera.active      ? "the camera is not driven"
                          : !camera.head_tracked ? "the head is not tracked"
                          : IsGameMenuOpen()    ? "a game menu is open"
                          : MenuPanelActive()   ? "the menu panel is up"
                          : CinematicActive()   ? "a cinematic"
                          : !body_ok            ? "the body"
                          : !fresh              ? "the presenter's input is stale"
                                                : "the presenter";
        const char* detail = allowed ? ""
                             : !body_ok ? body.roomscale_why
                             : body_ok && fresh ? st.roomscale_why
                                                : "";
        LOG_INFO(Core, "VR roomscale: not walking, {:.2f} m out (starts at {:.2f}): {}{}{}", far,
                 start, why, detail[0] != '\0' ? ": " : "", detail);
    }
    st.roomscale_out = out;
    st.roomscale_output_ns = now;
    const auto delta = Roomscale::ToWorld(out.consume, camera.base_yaw);
    st.head_origin.x += out.consume.x;
    st.head_origin.z += out.consume.z;
    st.neck_origin.x += out.consume.x;
    st.neck_origin.z += out.consume.z;
    camera.render_offset.x -= delta.x * s.world_scale;
    camera.render_offset.z -= delta.z * s.world_scale;
    camera.neck_offset.x -= delta.x;
    camera.neck_offset.z -= delta.z;
    // The late warp must use the origin that placed this frame, even with frames in flight.
    std::scoped_lock record_lk{st.record_mutex};
    auto& record = st.records[camera.record_id % State::RecordCount];
    if (record.id == camera.record_id) record.head_origin = st.head_origin;
}

void SetRecordRenderPosition(u64 id, const Vec3& position) {
    auto& st = S();
    std::scoped_lock lk{st.record_mutex};
    auto& record = st.records[id % State::RecordCount];
    if (record.id == id) {
        record.render_position = position;
        record.has_render_position = true;
    }
}

void SetRecordEyeForward(u64 id, float forward_m, bool first_person) {
    auto& st = S();
    std::scoped_lock lk{st.record_mutex};
    auto& record = st.records[id % State::RecordCount];
    if (record.id == id) {
        record.eye_forward_m = forward_m;
        record.first_person = first_person;
    }
}

void SetRecordScabbardClip(u64 id, Chikage::BladeClip plane, Vec3 grip) {
    auto& st = S();
    std::scoped_lock lock{st.record_mutex};
    auto& record = st.records[id % State::RecordCount];
    if (record.id == id) {
        record.scabbard_clip = plane;
        record.scabbard_grip = grip;
    }
}

void SetRecordFloorDip(u64 id, float dip_m) {
    auto& st = S();
    std::scoped_lock lk{st.record_mutex};
    auto& record = st.records[id % State::RecordCount];
    if (record.id == id && std::isfinite(dip_m)) {
        record.floor_dip_m = dip_m;
        record.has_floor_dip = true;
    }
}

void SetRecordPlayerPosition(u64 id, const Vec3& position) {
    auto& st = S();
    std::scoped_lock lk{st.record_mutex};
    auto& record = st.records[id % State::RecordCount];
    if (record.id == id && std::isfinite(position.x) && std::isfinite(position.y) &&
        std::isfinite(position.z)) {
        record.player_position = position;
        record.has_player_position = true;
    }
}

namespace {
// His bones per camera record (SetRecordPlayerBones), apart from the records so a record copy
// stays small; the last few records' only (the renderer reads the frame's own, a frame or two
// behind).
struct PlayerBonesSlot {
    u64 id{};
    std::array<Vec3, PlayerBoneCount> bones{};
};
std::mutex g_bones_mutex;
std::array<PlayerBonesSlot, 4> g_bones{};
std::atomic<s64> g_bones_wanted_until{0};
s64 BonesNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
} // namespace

namespace {
// The game's last two updates of him (SetFlatPose); a read in between blends from the older to the
// newer (one update late, no overshoot), so he moves on every frame the screen draws.
struct FlatPoseSample {
    Vec3 hunter{}, right{}, left{}, right_model{}, left_model{};
    bool hands{false}, model{false};
    s64 ns{0};
};
std::mutex g_flat_pose_mutex;
FlatPoseSample g_flat_pose_old{}, g_flat_pose_new{};
} // namespace

void SetFlatPose(const Vec3& hunter, const Vec3* right, const Vec3* left, const Vec3* right_model,
                 const Vec3* left_model) {
    std::scoped_lock lk{g_flat_pose_mutex};
    g_flat_pose_old = g_flat_pose_new;
    g_flat_pose_new = {hunter,
                       right ? *right : Vec3{},
                       left ? *left : Vec3{},
                       right_model ? *right_model : Vec3{},
                       left_model ? *left_model : Vec3{},
                       right != nullptr && left != nullptr,
                       right_model != nullptr && left_model != nullptr,
                       BonesNowNs()};
}

bool FlatPoseNow(Vec3& hunter, Vec3* right, Vec3* left, float* hand_speed) {
    std::scoped_lock lk{g_flat_pose_mutex};
    const s64 now = BonesNowNs();
    const auto& a = g_flat_pose_old;
    const auto& b = g_flat_pose_new;
    if (b.ns == 0 || now - b.ns > 250'000'000) {
        return false;
    }
    const s64 gap = b.ns - a.ns;
    const bool blend = a.ns != 0 && gap > 0 && gap <= 100'000'000;
    const float t =
        blend ? std::clamp(static_cast<float>(now - b.ns) / static_cast<float>(gap), 0.0f, 1.0f) : 1.0f;
    const auto mix = [t, blend](const Vec3& from, const Vec3& to) {
        if (!blend) {
            return to;
        }
        return Vec3{from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t,
                    from.z + (to.z - from.z) * t};
    };
    hunter = mix(a.hunter, b.hunter);
    if (hand_speed != nullptr) {
        hand_speed[0] = hand_speed[1] = -1.0f;
        if (blend && a.model && b.model) {
            const float s = static_cast<float>(gap) * 1e-9f;
            const auto ground = [s](const Vec3& from, const Vec3& to) {
                return std::hypot(to.x - from.x, to.z - from.z) / s;
            };
            hand_speed[0] = ground(a.right_model, b.right_model);
            hand_speed[1] = ground(a.left_model, b.left_model);
        }
    }
    if (right != nullptr && left != nullptr && b.hands) {
        const bool both = blend && a.hands;
        *right = both ? mix(a.right, b.right) : b.right;
        *left = both ? mix(a.left, b.left) : b.left;
    }
    return true;
}

namespace {
std::atomic<float> g_swing_size{1.0f};
} // namespace
void SetSwingSize(float size) {
    g_swing_size.store(size, std::memory_order_relaxed);
}
float SwingSize() {
    return g_swing_size.load(std::memory_order_relaxed);
}

bool PlayerBonesWanted() {
    return BonesNowNs() < g_bones_wanted_until.load(std::memory_order_relaxed);
}

void SetRecordPlayerBones(u64 id, const std::array<Vec3, PlayerBoneCount>& bones) {
    std::scoped_lock lk{g_bones_mutex};
    auto& slot = g_bones[id % g_bones.size()];
    slot.id = id;
    slot.bones = bones;
}

namespace {
struct ShadowCastersSlot {
    u64 id{};
    ShadowCasters casters{};
};
std::mutex g_casters_mutex;
std::array<ShadowCastersSlot, 4> g_casters{};
std::atomic<s64> g_casters_wanted_until{0};
} // namespace

bool ShadowCastersWanted() {
    return BonesNowNs() < g_casters_wanted_until.load(std::memory_order_relaxed);
}

void SetRecordShadowCasters(u64 id, const ShadowCasters& casters) {
    std::scoped_lock lk{g_casters_mutex};
    auto& slot = g_casters[id % g_casters.size()];
    slot.id = id;
    slot.casters = casters;
}

bool RecordShadowCasters(u64 id, ShadowCasters& out) {
    g_casters_wanted_until.store(BonesNowNs() + 5'000'000'000, std::memory_order_relaxed);
    std::scoped_lock lk{g_casters_mutex};
    const auto& slot = g_casters[id % g_casters.size()];
    if (slot.id != id || id == 0) {
        return false;
    }
    out = slot.casters;
    return true;
}

bool RecordPlayerBones(u64 id, std::array<Vec3, PlayerBoneCount>& out) {
    // Asked for: computed from now on for the next 5 s (his own hat keeps asking while it is on).
    g_bones_wanted_until.store(BonesNowNs() + 5'000'000'000, std::memory_order_relaxed);
    std::scoped_lock lk{g_bones_mutex};
    const auto& slot = g_bones[id % g_bones.size()];
    if (slot.id != id || id == 0) {
        return false;
    }
    out = slot.bones;
    return true;
}

void SetRecordHeldProxy(u64 id, const Vec3& a, const Vec3& b, float radius) {
    auto& st = S();
    std::scoped_lock lk{st.record_mutex};
    auto& record = st.records[id % State::RecordCount];
    if (record.id == id) {
        record.held_a = a;
        record.held_b = b;
        record.held_radius = radius;
        record.has_held_proxy = true;
    }
}

void SetRecordProjection(u64 id, float vfov, float aspect, float near_z, float far_z) {
    auto& st = S();
    std::scoped_lock lk{st.record_mutex};
    auto& record = st.records[id % State::RecordCount];
    if (record.id == id) {
        record.proj_vfov = vfov;
        record.proj_aspect = aspect;
        record.near_z = near_z;
        record.far_z = far_z;
        record.has_projection = true;
    }
}

u64 OnFlipSubmitted() {
    if (!IsEnabled()) {
        return 0;
    }
    auto& st = S();
    std::scoped_lock lk{st.record_mutex};
    if (st.flip_count == State::FlipQueueSize) {
        // Never flipped (a failed submission): the oldest entry goes.
        st.flip_head = (st.flip_head + 1) % State::FlipQueueSize;
        --st.flip_count;
        ++st.flips_dropped;
    }
    const u64 ticket = st.next_flip_ticket++;
    st.flip_queue[(st.flip_head + st.flip_count) % State::FlipQueueSize] = {ticket,
                                                                            st.next_record_id - 1};
    ++st.flip_count;
    st.flip_depth_max = std::max(st.flip_depth_max, st.flip_count);
    if (st.submit_thread.empty()) {
        st.submit_thread = Common::GetCurrentThreadName();
    }
    return ticket;
}

bool LagTestEnabled() {
    return LagTestMode() != 0;
}

bool FlipTagTest() {
    static const bool flip = [] {
        const char* value = std::getenv("VR_TAG_SOURCE");
        return value != nullptr && std::string_view{value} == "flip";
    }();
    return flip;
}

s32 LagTestMode() {
    static const s32 mode = [] {
        const char* value = std::getenv("VR_LAG_TEST");
        const s32 mode = value == nullptr ? 0 : std::atoi(value);
        return value == nullptr ? 0 : (mode == 2 || mode == 4) ? mode : 1;
    }();
    return mode;
}

bool NewestCameraRecord(CameraRecord& record) {
    auto& st = S();
    std::scoped_lock lk{st.record_mutex};
    const u64 latest = st.next_record_id - 1;
    const auto& r = st.records[latest % State::RecordCount];
    if (latest == 0 || r.id != latest || !r.driven) return false;
    record = r;
    return true;
}

bool NewestHeadYaw(float& yaw) {
    auto& st = S();
    std::scoped_lock lk{st.record_mutex};
    const u64 latest = st.next_record_id - 1;
    const auto& r = st.records[latest % State::RecordCount];
    if (latest == 0 || r.id != latest || !r.driven) {
        return false;
    }
    yaw = r.head_yaw;
    return true;
}

bool GetRecord(u64 id, CameraRecord& record) {
    auto& st = S();
    std::scoped_lock lk{st.record_mutex};
    const auto& stored = st.records[id % State::RecordCount];
    if (id == 0 || stored.id != id) {
        return false;
    }
    record = stored;
    return true;
}

bool RecentNativeTurn(u64 id) {
    auto& st = S();
    std::scoped_lock lk{st.record_mutex};
    return NativeTurn::RecentTurn(st.records, id);
}

// Debug: VR_DEBUG_DRAWS=1 logs the display-buffer draws of two gameplay frames; =menu also logs
// two frames 40 frames into every menu (once it has faded in).
static int g_debug_frames = -1;
static int g_debug_menu_frames = -1; // frames since a menu opened (-1 = none, VR_DEBUG_DRAWS=menu)
static bool g_debug_menu = false;
static bool g_debug_menu_open = false;
bool DebugDrawLog() {
    return (g_debug_frames >= 300 && g_debug_frames < 302) ||
           (g_debug_menu_frames >= 40 && g_debug_menu_frames < 42);
}

FrameTag OnGpuFrameBoundary(u64 flip, void (*finish_rendering)()) {
    auto& st = S();
    // The frame's draws are done: the next draw takes the next frame's Monocular window.
    frame_boundary_thread = true;
    st.monocular_frame.fetch_add(1, std::memory_order_relaxed);
    FrameTag tag{};
    tag.aa_mode = st.aa_transition.Active();
    tag.valid = IsEnabled();
    if (!tag.valid) {
        return tag;
    }
    const StereoConfig stereo_config = GetStereo();

    bool latest_driven = false;
    {
        std::scoped_lock lk{st.record_mutex};
        const u64 latest = st.next_record_id - 1;
        latest_driven = st.records[latest % State::RecordCount].driven;
        // A hitch produces no flips, so counting flips without a camera update (instead of
        // wall time) keeps shader-compile stalls from flashing the virtual screen, while
        // cutscenes and loading screens (which keep flipping) still switch within ~4 frames.
        if (latest != st.last_boundary_record) {
            st.last_boundary_record = latest;
            st.boundaries_without_tick = 0;
        } else if (st.boundaries_without_tick < 1000) {
            ++st.boundaries_without_tick;
        }

        // Match the packet's ticket even if concurrent submitters reached the GPU in
        // a different order. Earlier tickets may still be pending, not abandoned.
        u64 frame_record = latest;
        const auto entry = TakeFlipTicket(st.flip_queue, st.flip_head, st.flip_count, flip);
        const bool matched = entry.has_value();
        if (entry) frame_record = entry->record;
        if (!matched) {
            ++st.flips_unmatched;
        } else if (frame_record != latest) {
            ++st.flips_older;
            st.flips_older_max = std::max(st.flips_older_max, latest - frame_record);
        }
        // pose_lag_frames: a constant correction on top (measured 0).
        tag.record = LaggedCameraRecord(st.records, frame_record, latest, st.settings.pose_lag_frames);
        tag.flip_record = tag.record.id;
        tag.seq = ++st.frame_seq;
        // The update the frame's draws used: the one current at its first draw (StereoForDraw).
        // The flip's is the newest when the game submitted the flip, by then often already the
        // next frame's (Game:Main places the next camera while GXRenderThread still builds this
        // frame): measured with VR_LAG_TEST=4, one too new on 0-100% of the frames depending on
        // the session, the first draw's on none. Every frame goes out with it: the DIBR capture
        // and its submitted pose, an AER frame's eye and pair (with the flip's they swap: reversed
        // stereo), a mono frame's pose. VR_TAG_SOURCE=flip keeps the flip's (tests).
        const u64 drawn = std::exchange(st.frame_first_record, 0);
        st.frame_drawn = false;
        if (drawn != 0 && drawn != tag.record.id && !FlipTagTest()) {
            const CameraRecord& record = st.records[drawn % State::RecordCount];
            if (record.id == drawn) {
                tag.record = record;
                ++st.flips_redrawn;
            }
        }
        if (++st.flips >= 600) {
            LOG_INFO(Core,
                     "VR flips: {} of the last {} used an older camera update than the newest at "
                     "the flip (by up to {}), {} had no queued update (newest used), {} queue "
                     "entries dropped, queue depth max {}, {} tagged with their first draw's "
                     "update instead of the flip's{}; flips submitted on '{}', camera updates on "
                     "'{}'",
                     st.flips_older, st.flips, st.flips_older_max, st.flips_unmatched,
                     st.flips_dropped, st.flip_depth_max, st.flips_redrawn,
                     FlipTagTest() ? " (VR_TAG_SOURCE=flip: the flip's kept)" : "",
                     st.submit_thread, st.camera_thread);
            st.flips = st.flips_older = st.flips_unmatched = st.flips_dropped = 0;
            st.flips_redrawn = 0;
            st.flips_older_max = 0;
            st.flip_depth_max = st.flip_count;
        }
    }

    // Drawn for the menu panel (not immersive, the HUD at full size), or rendered with the frozen
    // menu view (the first frame after a menu opened may still have been drawn as an immersive
    // frame; its camera says it belongs on the panel, not in the eyes).
    tag.menu = st.current_frame_menu || tag.record.menu;
    // The GPU runs about a frame behind the game, so at a menu's open and close a frame or two
    // were drawn one way (panel: full-size HUD, or immersive) with a camera placed the other way
    // (the frozen panel view, or the live wide one): squeezed into the panel or with its menu
    // shrunk. They are not shown in the headset (the last panel image or eye images stay up), at
    // most 4 in a row so a camera that stopped updating can never hold the headset's image.
    if (tag.record.driven && st.current_frame_menu != tag.record.menu &&
        st.menu_held_frames < 4) {
        ++st.menu_held_frames;
        tag.hold = true;
        LOG_INFO(Core, "VR menu: frame not shown in the headset (drawn for the {}, camera placed "
                       "for the {})",
                 st.current_frame_menu ? "panel" : "eyes", tag.record.menu ? "panel" : "eyes");
    } else {
        st.menu_held_frames = 0;
    }
    tag.immersive = st.current_frame_immersive && tag.record.driven && !tag.menu;
    tag.ui_layer = tag.immersive ? static_cast<u8>(st.current_frame_ui) : 0;
    tag.ui_class = st.current_frame_ui_class;
    // DIBR: the frame was rendered with the centre camera in stereo_mode 2 (the record says so,
    // whatever the mode is now), so its eyes are synthesised; tag.eye stays -1.
    tag.dibr = tag.immersive && tag.record.dibr;
    if (tag.record.eye >= 0) {
        // stereo_mode 1: the eye was chosen when the camera was placed for this frame.
        tag.eye = tag.immersive ? tag.record.eye : -1;
        tag.pair = tag.record.pair;
        tag.stereo_shift = 0.0f;
    } else {
        tag.eye = (tag.immersive && st.current_draw_shift != 0.0f) ? st.current_eye : -1;
        tag.stereo_shift = tag.eye >= 0 ? st.current_draw_shift : 0.0f;
        // stereo_mode 0: a pair is a left frame and the right frame after it.
        if (tag.eye == 0) {
            ++st.shift_pair;
        }
        tag.pair = tag.eye >= 0 ? st.shift_pair : 0;
    }
    if (tag.record.eye >= 0 && tag.eye >= 0 && tag.eye == st.last_tag_eye) {
        ++st.eye_repeats; // two frames in a row for one eye: camera ticks != frames
    }
    st.last_tag_eye = tag.record.eye >= 0 ? tag.eye : -1;
    if (++st.boundary_count % 600 == 0) {
        if (st.eye_repeats != 0) {
            LOG_WARNING(Core, "VR: {} repeated-eye frames in the last 600", st.eye_repeats);
            st.eye_repeats = 0;
        }
        if (st.shift_realigns != 0) {
            LOG_INFO(Core,
                     "VR: stereo_mode 0 repeated an eye {} times in the last 600 frames to stay in "
                     "step with the camera updates' pairs",
                     st.shift_realigns);
            st.shift_realigns = 0;
        }
    }

    if (g_debug_frames == -1) {
        const char* draws = std::getenv("VR_DEBUG_DRAWS");
        g_debug_frames = draws ? 0 : -2;
        g_debug_menu = draws != nullptr && std::string_view{draws} == "menu";
    }
    if (g_debug_frames >= 0 && IsCameraActive() && ++g_debug_frames > 400) {
        g_debug_frames = -2;
    }
    if (g_debug_menu) {
        const bool open = IsGameMenuOpen();
        if (open && !g_debug_menu_open) {
            g_debug_menu_frames = 0;
            LOG_INFO(Core, "VR draws: a menu opened ({}); its draws are logged in 40 frames",
                     UiClassName(GameMenuClass()));
        } else if (g_debug_menu_frames >= 0 && ++g_debug_menu_frames > 60) {
            g_debug_menu_frames = -1;
        }
        g_debug_menu_open = open;
    }

    // The finished frame keeps its old AA tag. Publish the requested mode only after all
    // its rendering work has completed, before selecting the next frame's jitter/draws.
    if (st.aa_transition.AtBoundary(finish_rendering)) {
        LOG_INFO(Core, "VR aa transition: {} -> {} at frame {} (rendering completed)",
                 Aa::Name(tag.aa_mode), Aa::Name(st.aa_transition.Active()), tag.seq);
    }

    // Prepare the next frame's draws: the other eye. stereo_mode 0 keeps the eye in step with the
    // camera updates' parity (only a left frame's update moves the whole view, so a pair is a left
    // frame and the right frame after it): when they disagree, the next frame repeats this eye,
    // at most every other frame.
    st.hud_phase = false;
    s32 next_eye = st.current_eye ^ 1;
    if (tag.record.driven && tag.record.shift_eye >= 0) {
        const s32 follow = tag.record.shift_eye ^ 1; // the next update's
        if (follow != next_eye && !st.shift_realigned) {
            next_eye = follow;
            st.shift_realigned = true;
            ++st.shift_realigns;
        } else {
            st.shift_realigned = false;
        }
    }
    st.current_eye = next_eye;
    const s64 last_tick = st.last_tick_ns.load(std::memory_order_relaxed);
    const bool ticking = st.boundaries_without_tick < 4 && last_tick != 0 &&
                         NowNs() - last_tick < 1'000'000'000; // wall-clock backstop
    // A menu on the panel: the next frame is mono with its HUD and menus at full size.
    st.current_frame_menu = MenuPanelActive();
    st.current_frame_immersive = GetDisplayMode() == DisplayMode::Auto && ticking &&
                                 latest_driven && !st.current_frame_menu;
    st.immersive_now.store(st.current_frame_immersive, std::memory_order_relaxed);
    const float vfov = st.current_vfov.load(std::memory_order_relaxed);
    // Only stereo_mode 0 shifts geometry in clip space; stereo_mode 1 moves the camera and
    // stereo_mode 2 renders the centre (the HUD gets its disparity in the DIBR warp).
    const bool shift_mode = stereo_config.mode == 0;
    const bool stereo = st.current_frame_immersive && stereo_config.stereo && vfov > 0.0f;
    st.current_draw_shift = (stereo && shift_mode) ? ComputeShift(st.current_eye, vfov) : 0.0f;
    st.current_hud = 0.0f;
    if (st.current_frame_immersive && !FlatFirstPerson()) { // (the flat screen: the game's own HUD)
        // stereo_mode 1 refines the eye when the HUD phase starts (see StereoForDraw).
        st.current_hud = HudValue(stereo && shift_mode ? st.current_eye : -1, vfov);
    }
    st.current_frame_dibr =
        st.current_frame_immersive && stereo_config.stereo && stereo_config.mode == 2;
    // aa_mode=taa: the next frame's sub-pixel jitter (Halton 2, 3) while the resolve keeps
    // running (a jittered frame it did not resolve counts; 8 in a row stop the jitter until a
    // resolve comes again). Its NDC step is made for the last resolve's render size.
    {
        const auto& ts = st.settings;
        if (st.current_taa_jitter.on) {
            st.taa_unresolved = st.taa_resolved_frame ? 0 : st.taa_unresolved + 1;
        }
        st.taa_resolved_frame = false;
        st.current_taa_jitter = {};
        // The DIBR upscaler: its own cycle at full strength (DLSS and FSR need the whole
        // sub-pixel range); else aa_mode=taa's.
        const u32 upscaler_phases = st.upscaler_jitter_phases.load(std::memory_order_relaxed);
        const bool taa = GetActiveAaMode() == Aa::Mode::Taa && ts.taa_jitter > 0.0f;
        if (st.current_frame_dibr && (upscaler_phases != 0 || taa) && st.taa_width > 0 &&
            st.taa_height > 0 && st.taa_unresolved < 8) {
            RenderTaa::Jitter px =
                upscaler_phases != 0
                    ? RenderTaa::UpscalerHalton(++st.taa_phase, upscaler_phases)
                    : RenderTaa::Halton(++st.taa_phase, static_cast<std::uint32_t>(ts.taa_phases));
            const float strength = upscaler_phases != 0 ? 1.0f : ts.taa_jitter;
            px.x *= strength;
            px.y *= strength;
            const RenderTaa::Jitter ndc = RenderTaa::JitterNdc(
                px, static_cast<float>(st.taa_width), static_cast<float>(st.taa_height));
            st.current_taa_jitter = {
                .on = true,
                .ndc_x = ndc.x,
                .ndc_y = ndc.y,
                .px_x = px.x,
                .px_y = px.y,
                .phase = st.taa_phase,
                .width = st.taa_width,
                .height = st.taa_height,
                .viewport = upscaler_phases != 0,
            };
        }
    }
    // The UI layer: immersive frames in DIBR, AER and mono (the clip-shift mode keeps the HUD
    // panel); check mode needs no presenter layer.
    const s32 ui = st.settings.ui_layer;
    st.current_frame_ui = st.current_frame_immersive &&
                                  (!stereo_config.stereo || stereo_config.mode != 0) &&
                                  (ui == 2 || (ui == 1 && UiLayerAvailable()))
                              ? ui
                              : 0;
    st.current_frame_ui_class = static_cast<u8>(GameMenuClass());
    return tag;
}

DrawStereo StereoForDraw(u32 target_width, u32 target_height, bool has_depth,
                         u64 vertex_shader_hash) {
    auto& st = S();
    if (!st.frame_drawn && IsEnabled()) {
        // The frame's first draw: the camera update it is built with, which it is tagged with at
        // its flip (OnGpuFrameBoundary) and the DIBR capture uses (Rasterizer::VrTrackTargets).
        st.frame_drawn = true;
        std::scoped_lock lk{st.record_mutex};
        st.frame_first_record = DrawFrameRecordLocked(st).id;
    }
    if (!st.current_frame_immersive || target_height == 0) {
        return {};
    }
    const bool hud = st.hud_phase;
    if (vertex_shader_hash == st.settings.hud_after_vs) {
        st.hud_phase = true; // the following draws are HUD and menus
        // stereo_mode 1: the HUD depth follows the eye of the frame being drawn: the camera
        // update of its first draw, which the frame is tagged with (pose_lag_frames included),
        // so the HUD disparity is always for the eye whose image it ends up in. (The update
        // current here, at the composite, is already the next frame's on 8-34% of the frames.)
        s32 eye = -1;
        float frame_vfov = 0.0f;
        float frame_aspect = 0.0f;
        {
            std::scoped_lock lk{st.record_mutex};
            const CameraRecord* record = &FrameRecordForDrawsLocked(st);
            const CameraRecord& first = st.records[st.frame_first_record % State::RecordCount];
            if (st.frame_first_record != 0 && first.id == st.frame_first_record &&
                !FlipTagTest()) {
                record = &first;
            }
            eye = record->eye;
            frame_vfov = record->vfov;
            frame_aspect = record->aspect;
        }
        if (eye >= 0) {
            st.current_hud = HudValue(eye, frame_vfov, frame_aspect);
        }
    }
    const float aspect = static_cast<float>(target_width) / static_cast<float>(target_height);
    const float main = st.main_aspect.load(std::memory_order_relaxed);
    if (std::abs(aspect - main) > 0.02f * main) {
        return {}; // shadow maps, reflection probes, atlases
    }
    if (hud) {
        return {st.current_draw_shift, st.current_hud};
    }
    if (st.current_taa_jitter.on && !st.current_taa_jitter.viewport) {
        // aa_mode=taa (DIBR frames only, so there is no stereo shift): the scene's jitter.
        const auto push = RenderTaa::EncodePush(
            {st.current_taa_jitter.ndc_x, st.current_taa_jitter.ndc_y});
        return {push.shift, push.hud};
    }
    return {has_depth ? st.current_draw_shift : 0.0f, 0.0f};
}

void SetMainAspect(float aspect) {
    if (aspect > 0.1f && aspect < 10.0f) {
        S().main_aspect.store(aspect, std::memory_order_relaxed);
    }
}

float MainAspect() {
    return S().main_aspect.load(std::memory_order_relaxed);
}

bool DibrFrameActive() {
    return S().current_frame_dibr;
}

TaaJitter FrameTaaJitter() {
    return S().current_taa_jitter;
}

void SetUpscalerJitter(u32 phases) {
    S().upscaler_jitter_phases.store(phases, std::memory_order_relaxed);
}

void NoteTaaResolve(u32 width, u32 height, bool resolved) {
    auto& st = S();
    if (width > 0 && height > 0) {
        st.taa_width = width;
        st.taa_height = height;
    }
    if (resolved) {
        st.taa_resolved_frame = true;
        st.taa_unresolved = 0;
    }
}

DrawCameraScope::DrawCameraScope(const CameraRecord* record) : previous(draw_camera_override) {
    if (record)
        draw_camera_override = record;
}
DrawCameraScope::~DrawCameraScope() {
    draw_camera_override = previous;
}
const CameraRecord* DrawCameraOverride() {
    return draw_camera_override; // DrawFrameRecordLocked returns *draw_camera_override when set
}
void LatchNextDrawResolution() {
    if (producer_flip_drop >= 0)
        producer_previous_drop = static_cast<u8>(producer_flip_drop);
    producer_flip_drop = -1;
    const unsigned level = S1Drs::requested.load(std::memory_order_acquire);
    producer_resolution_drop = 0;
    if (level) {
        const auto config = Graphics::Accepted();
        producer_native_resolution = config.upscaler == Graphics::Upscaler::Off;
        const bool native_ready = S1Drs::native_ready.load(std::memory_order_acquire);
        if ((producer_native_resolution && native_ready) ||
            (!native_ready && !producer_native_resolution && !Graphics::Neural(config)))
            producer_resolution_drop = static_cast<u8>(100 - S1Drs::Percent(level));
    }
}

CameraRecord DrawFrameRecord() {
    // The thread's own draw camera needs no shared state (and no record_mutex round trip).
    if (draw_camera_override)
        return *draw_camera_override;
    auto& st = S();
    std::scoped_lock lk{st.record_mutex};
    CameraRecord record = DrawFrameRecordLocked(st);
    // One Monocular window for all of the frame's draws (monocular.h FrameWindow).
    const Monocular::Window window = st.frame_monocular.Get(
        st.monocular_frame.load(std::memory_order_relaxed), frame_boundary_thread,
        {record.monocular_eye, record.monocular_zoom, record.monocular_strength,
         record.monocular_shift});
    record.monocular_eye = window.eye;
    record.monocular_zoom = window.zoom;
    record.monocular_strength = window.strength;
    record.monocular_shift = window.shift;
    if (S1Drs::enabled && producer_resolution_drop && record.driven && record.monocular_eye < 0 &&
        !record.menu && S1Drs::ProjectionSettingsAllow(st.settings.late_warp, st.settings.xr_depth,
                                                       st.settings.ui_layer) &&
        S1Drs::ParallelEyes(record.eye_cant)) {
        // All of a flip's draw packets inherit the same projection, even if Game:Main
        // publishes another pose halfway through Stage A. Preserve the headset FOV in
        // the original record and the full-resolution OpenXR submission.
        record.s1_render_drop = producer_resolution_drop;
        for (unsigned eye = 0; eye < 2; ++eye)
            record.eye_fov[eye] = S1Drs::Expanded(record.eye_fov[eye], producer_resolution_drop, eye);
    }
    if (S1Drs::enabled) {
        producer_flip_drop = std::max<int>(producer_flip_drop, record.s1_render_drop);
        record.s1_previous_drop = producer_previous_drop;
    }
    return record;
}

u64 FirstDrawRecord() {
    return S().frame_first_record;
}

void SetFrameRecord(u64 id) {
    auto& st = S();
    if (id != 0 && !FlipTagTest()) {
        st.frame_first_record = id;
        st.frame_drawn = true;
    }
}

bool IsCameraActive() {
    auto& st = S();
    const s64 last = st.last_tick_ns.load(std::memory_order_relaxed);
    return last != 0 && static_cast<float>(NowNs() - last) < st.settings.camera_stale_ms * 1e6f;
}

bool IsImmersive() {
    return S().immersive_now.load(std::memory_order_relaxed);
}

namespace {
std::atomic<bool> xr_presenter_active{false};
} // namespace

void SetXrPresenterActive(bool active) {
    xr_presenter_active.store(active, std::memory_order_relaxed);
}

bool XrPresenterActive() {
    return xr_presenter_active.load(std::memory_order_relaxed);
}

bool GameOwnsCamera() {
    auto& st = S();
    return st.game_owns.load(std::memory_order_relaxed) || !IsImmersive();
}

namespace {
std::atomic<bool> y_menu_active{false};
std::atomic<bool> menu_runtime_owned{false};
} // namespace

void SetYMenu(bool y_menu, bool menu_runtime) {
    y_menu_active.store(y_menu, std::memory_order_relaxed);
    menu_runtime_owned.store(menu_runtime, std::memory_order_relaxed);
}

bool YMenuActive() {
    return y_menu_active.load(std::memory_order_relaxed);
}

bool MenuOwnedByRuntime() {
    return menu_runtime_owned.load(std::memory_order_relaxed);
}

float CurrentVfov() {
    return S().current_vfov.load(std::memory_order_relaxed);
}

namespace {
std::atomic<bool> g_eye_taa_accumulating{false};
} // namespace

void SetEyeTaaAccumulating(bool on) {
    g_eye_taa_accumulating.store(on, std::memory_order_relaxed);
}

bool EyeTaaAccumulating() {
    return g_eye_taa_accumulating.load(std::memory_order_relaxed);
}

namespace {
std::atomic<bool> g_late_warp_available{false};
} // namespace

void SetLateWarpAvailable(bool on) {
    g_late_warp_available.store(on, std::memory_order_relaxed);
}

bool LateWarpAvailable() {
    return g_late_warp_available.load(std::memory_order_relaxed);
}

float GameFrameSeconds() {
    // frame_hooks: the game's own frame time (the camera-update interval stays clamped at 1/60,
    // so above 60 fps it would read 60).
    if (VR::Bloodborne::FrameHooksActive()) {
        return VR::Bloodborne::GameStepSeconds();
    }
    return S().frame_seconds.load(std::memory_order_relaxed);
}

u32 GameFramesAt60(u32 frames_at_60) {
    const float frame = std::max(GameFrameSeconds(), 1.0f / 480.0f);
    const auto scaled = static_cast<u32>(std::lround(frames_at_60 * (1.0f / 60.0f) / frame));
    return std::max(frames_at_60, scaled);
}

float HeightEyeOffsetM() {
    auto& st = S();
    if (st.eye_offset_set.load(std::memory_order_acquire)) {
        return st.eye_offset_now.load(std::memory_order_relaxed);
    }
    return PlayerBody::AdjustM(st.settings.height_adjust_cm); // As the hunter's until a tick
}

float HeightBodyOffsetM() {
    auto& st = S();
    if (st.eye_offset_set.load(std::memory_order_acquire)) {
        return st.body_offset_now.load(std::memory_order_relaxed);
    }
    return PlayerBody::AdjustM(st.settings.height_adjust_cm); // As the hunter's until a tick
}

float EffectiveIpd(const HeadState& head) {
    const auto& s = S().settings;
    return EyeDistance::Effective(head.ipd, s.ipd_mm, s.ipd_scale);
}

namespace {
// The vr.ini writer (core/vr/vr_ini.h): one worker thread, edits debounced 0.5 s, written through
// <vr.ini>.tmp + rename under <vr.ini>.lock. Never destroyed (it may outlive the logger at exit);
// the VR page flushes it when it closes.
Ini::Writer& SettingsWriter() {
    static Ini::Writer* writer = new Ini::Writer(
        [] { return SettingsPath(); },
        [](const std::string& line) { LOG_INFO(Core, "{}", line); });
    return *writer;
}
} // Anonymous namespace

void SaveSetting(const std::string& key, const std::string& value) {
    if (PlayStyleForces(key)) {
        return; // the play style's, not the player's: vr.ini keeps theirs
    }
    SettingsWriter().Set(key, value);
}

void RemoveSetting(const std::string& key) {
    if (PlayStyleForces(key)) {
        return;
    }
    SettingsWriter().Remove(key);
}

void FlushSettings() {
    SettingsWriter().Flush();
}

bool SaveGraphicsForRestart() {
    auto& writer = SettingsWriter();
    const auto record = Graphics::Saved();
    const auto dropped = writer.GetStats().dropped;
    writer.Set("graphics_config", Graphics::Serialize(record));
    writer.Flush();
    return writer.WaitIdle(5000) && writer.GetStats().dropped == dropped &&
           Graphics::Saved() == record;
}

bool ApplySetting(const std::string& key, const std::string& value) {
    if (Ini::Trim(key) == "aa_mode") {
        if (const auto mode = Aa::ParseMode(value)) {
            S().aa_transition.Request(*mode);
            return true;
        }
        return false;
    }
    if (PlayStyleForces(key)) {
        LOG_INFO(Core, "VR: {} is set by the play style ({}); unchanged", key,
                 PlayStyle::Name(CurrentPlayStyle()));
        return false;
    }
    if (Ini::Trim(key) == "play_style") {
        // At the start only (the launcher): switched live, the style's settings would stay in
        // memory with nothing locking them, and a later save would write them to vr.ini.
        LOG_INFO(Core, "VR: play_style changes at the next start (the launcher); unchanged");
        return false;
    }
    if (Ini::Trim(key) == "ui_look_down_hud") {
        return false; // Launcher only, read at startup.
    }
    if (Ini::Trim(key) == "truthful_soulslike") {
        // The launcher's only (the user, 2026-12-21: "within in-game VR settings there should be no
        // option to toggle, only in the launcher").
        LOG_INFO(Core, "VR: truthful_soulslike changes in the launcher; unchanged");
        return false;
    }
    try {
        const auto name = Ini::Trim(key);
        if (name == "empty_vial_refill") {
            S().empty_vial_refill.store(ParseVialRefillCount(std::string{Ini::Trim(value)}),
                                        std::memory_order_relaxed);
            return true;
        }
        if (name == "low_bullet_refill") {
            S().low_bullet_refill.store(ParseBulletRefillCount(std::string{Ini::Trim(value)}),
                                        std::memory_order_relaxed);
            return true;
        }
        if (name == "light_shadows") {
            const auto setting = Ini::Trim(value);
            PublishLampShadowRequest(setting == "1" || setting == "true", std::nullopt);
            return true;
        }
        if (name == "light_shadow_detail") {
            if (const auto tier = ParseLampShadowTier(Ini::Trim(value))) {
                PublishLampShadowRequest(std::nullopt, tier);
            }
            return true;
        }
        ParseSettingsLine(S().settings, std::string{Ini::Trim(key)}, std::string{Ini::Trim(value)});
        if (Ini::Trim(key) == "controls") {
            UpdateArcade(S().settings); // (Buttons play Truthful; back on Motion, the choice again)
        }
        if (name == "native_turn_warp") {
            LOG_INFO(Core, "VR native turn: Smooth stick turning {} (live)",
                     S().settings.native_turn_warp.Load() ? "on" : "off");
        }
        LoadingTips::PublishControls();
        if (Ini::Trim(key) == "fog_banks") {
            PublishGraphicsAsked(AskFogBanks, S().settings.fog_banks);
        } else if (Ini::Trim(key) == "moon_shafts") {
            PublishGraphicsAsked(AskMoonShafts, S().settings.moon_shafts);
        }
        if (Ini::Trim(key) == "lod_bias") {
            // Distant detail at once: the running game's LOD code rewritten (memory_patcher).
            if (!MemoryPatcher::SetLodBiasLive(S().settings.lod_bias)) {
                LOG_INFO(Core, "VR: distant detail {} saved; it applies at the next start",
                         S().settings.lod_bias);
            }
        }
        return true;
    } catch (const std::exception& e) {
        LOG_WARNING(Core, "VR: setting {}={} refused ({})", key, value, e.what());
        return false;
    }
}

std::string SettingsFilePath() {
    // UTF-8 (path::string() throws for characters outside the ANSI code page).
    return Common::FS::PathToUTF8String(SettingsPath());
}

float AdjustIpd(float delta_mm) {
    auto& s = S().settings;
    if (delta_mm == 0.0f) {
        s.ipd_mm = 0.0f;
    } else {
        const float current = s.ipd_mm > 0.0f ? s.ipd_mm : GetHead().ipd * s.ipd_scale * 1000.0f;
        s.ipd_mm = std::clamp(std::round(current + delta_mm), 40.0f, 120.0f);
    }
    const float now_mm = EffectiveIpd(GetHead()) * 1000.0f;
    LOG_INFO(Core, "VR: eye distance {:.0f} mm{}", now_mm,
             s.ipd_mm > 0.0f ? "" : " (headset IPD)");
    SaveSetting("ipd_mm", fmt::format("{:.0f}", s.ipd_mm));
    return now_mm;
}

void RecenterPosition() {
    S().recenter.store(true);
}

u32 ShiftTrackingSpace(const Space::Shift& shift) {
    auto& st = S();
    std::scoped_lock lk{st.shift_mutex};
    const u32 serial = st.space_serial.load() + 1;
    st.shift_log.Add(serial, shift);
    st.space_serial.store(serial, std::memory_order_release);
    return serial;
}

bool SpaceShiftBetween(u32 from, u32 to, Space::Shift& shift) {
    auto& st = S();
    std::scoped_lock lk{st.shift_mutex};
    return st.shift_log.Between(from, to, shift);
}

bool SpaceShiftApplied(u32 serial, u64& first_record) {
    auto& st = S();
    const u32 applied = st.shift_applied_serial.load(std::memory_order_acquire);
    // Serials only grow (wrap-safe difference).
    if (static_cast<s32>(applied - serial) < 0) {
        return false;
    }
    first_record = st.shift_first_record.load(std::memory_order_relaxed);
    return true;
}

bool IsLockedOn() {
    // A cinematic keeps the state (no lost / gained tick on entry and return).
    return S().locked_on.load(std::memory_order_relaxed) && (IsImmersive() || CinematicActive());
}

void NoteLockTarget(bool locked, bool have_yaw, float target_yaw, float distance,
                    float target_pitch) {
    auto& st = S();
    st.lock_target_locked.store(locked, std::memory_order_relaxed);
    st.lock_target_have.store(locked && have_yaw, std::memory_order_relaxed);
    st.lock_target_yaw.store(target_yaw, std::memory_order_relaxed);
    st.lock_target_dist.store(distance, std::memory_order_relaxed);
    st.lock_target_pitch.store(target_pitch, std::memory_order_relaxed);
    st.lock_target_ns.store(NowNs(), std::memory_order_release);
}

bool TakeLockCancel() {
    return S().lock_cancel.exchange(false, std::memory_order_relaxed);
}

bool LockAimYaw(float& yaw) {
    auto& st = S();
    if (!st.lock_aim.load(std::memory_order_relaxed)) {
        return false;
    }
    yaw = st.lock_aim_yaw.load(std::memory_order_relaxed);
    return true;
}

float TakeLockFollowTurn() {
    return S().lock_follow_turn_out.exchange(0.0f, std::memory_order_relaxed);
}

bool LockStickLetsGo() {
    return S().lock_stick_lets_go.load(std::memory_order_relaxed);
}

namespace {
// The paced vblank (frame cap): the frame thread produces a tick every K refreshes, the present
// thread consumes them (a backlog is dropped, never a burst of vblanks).
struct VblankPacer {
    std::mutex mutex;
    std::condition_variable cv;
    u64 produced{0};
    u64 consumed{0};
    u32 refreshes{0}; // K (0 = not pacing)
    u32 count{0};     // refreshes since the last tick
};
VblankPacer& Pacer() {
    static VblankPacer pacer;
    return pacer;
}
} // Anonymous namespace

void PaceVblank(u32 refreshes_per_vblank, u32 refreshes_elapsed) {
    auto& p = Pacer();
    {
        std::scoped_lock lk{p.mutex};
        if (refreshes_per_vblank != p.refreshes) {
            p.refreshes = refreshes_per_vblank;
            p.count = 0;
        }
        if (p.refreshes == 0) {
            p.cv.notify_all(); // a waiting present thread goes back to its timer
            return;
        }
        // Counted in display refreshes, not calls: a refresh the headset loop missed (or a loop
        // the runtime throttles to every other refresh) still counts, so the vblank stays on the
        // same refreshes (the one for a missed refresh comes late, never the ones after it).
        p.count += std::min(refreshes_elapsed, 64u);
        if (p.count < p.refreshes) {
            return;
        }
        p.count %= p.refreshes;
        ++p.produced;
    }
    p.cv.notify_all();
}

bool WaitPacedVblank(s64 timeout_ns) {
    auto& p = Pacer();
    std::unique_lock lk{p.mutex};
    if (p.refreshes == 0) {
        return false;
    }
    const bool ticked = p.cv.wait_for(lk, std::chrono::nanoseconds(timeout_ns), [&p] {
        return p.produced != p.consumed || p.refreshes == 0;
    });
    if (!ticked || p.produced == p.consumed) {
        return false;
    }
    p.consumed = p.produced;
    return true;
}

u32 PacedVblankRefreshes() {
    auto& p = Pacer();
    std::scoped_lock lk{p.mutex};
    return p.refreshes;
}

void SetPadRumble(u8 small_motor, u8 large_motor) {
    S().rumble.store((static_cast<u32>(small_motor) << 8) | large_motor, std::memory_order_relaxed);
}

void GetPadRumble(float& small_motor, float& large_motor) {
    const u32 value = S().rumble.load(std::memory_order_relaxed);
    small_motor = static_cast<float>((value >> 8) & 0xFF) / 255.0f;
    large_motor = static_cast<float>(value & 0xFF) / 255.0f;
}

void SetFirstPersonDetected(bool detected) {
    S().first_person_detected.store(detected);
}

bool IsFirstPerson() {
    auto& st = S();
    const s32 mode = st.settings.first_person;
    return mode < 0 || mode != 0;
}

namespace {
// Left-handed play: the OpenXR presenter's decision (LatchMirrorWorld); false until it is made.
std::atomic<bool> mirror_world_latched{false};
} // namespace

bool LatchMirrorWorld() {
    // Once (the presenter's constructor, before the controllers' bindings) from the settings
    // loaded at the start, then fixed all session: a function-local static (C++11 makes its one
    // initialisation thread-safe).
    static const bool on = [] {
        const Settings& s = S().settings;
        if (!s.left_handed) {
            return false;
        }
        const bool stereo = s.stereo && s.stereo_mode == 2;
        const bool ui = s.ui_layer == 1;
        const bool result =
            Mirror::Wanted(s.left_handed, s.play_style, IsFirstPerson(), stereo, ui);
        LOG_INFO(Core, "VR: left-handed play {}",
                 result    ? "on: the world is mirrored, the weapon in your left hand"
                 : !stereo ? "off: it needs stereo=1 and stereo_mode=2 (native or DIBR eyes; "
                             "mono and AER are not mirrored)"
                 : !ui     ? "off: it needs ui_layer=1 (the game's UI on its own layer; drawn "
                             "into the eyes it would be mirrored)"
                           : "off: it needs motion controls in first person");
        return result;
    }();
    mirror_world_latched.store(on, std::memory_order_release);
    return on;
}

void ClearMirrorWorld() {
    mirror_world_latched.store(false, std::memory_order_release);
}

bool MirrorWorld() {
    // (XrPresenterActive: set once that presenter is ready, before the game starts; never with the
    // simulated head or when OpenXR could not start.)
    return mirror_world_latched.load(std::memory_order_acquire) && XrPresenterActive();
}

float FirstPersonAheadM(float view_pitch) {
    constexpr float Start = 25.0f * 0.0174532925f;
    constexpr float Full = 60.0f * 0.0174532925f;
    const Settings& settings = S().settings;
    const float always = Tune::Get("fp.ahead_m", settings.fp_ahead_m);
    const float down = Tune::Get("fp.ahead_down_m", settings.fp_ahead_down_m);
    const float t = std::clamp((view_pitch - Start) / (Full - Start), 0.0f, 1.0f);
    const float ahead = always + down * t * t * (3.0f - 2.0f * t);
    return std::isfinite(ahead) ? std::clamp(ahead, 0.0f, 0.4f) : 0.0f;
}

const char* InjectResultName(InjectResult result) {
    switch (result) {
    case InjectResult::Pending:
        return "pending";
    case InjectResult::Healed:
        return "healed";
    case InjectResult::DryRun:
        return "dry run";
    case InjectResult::FullHp:
        return "denied (full HP)";
    case InjectResult::NoVials:
        return "denied (no Blood Vials)";
    case InjectResult::Dead:
        return "denied (dead)";
    case InjectResult::Blocked:
        return "denied (item use blocked)";
    case InjectResult::NoPlayer:
        return "denied (no player)";
    case InjectResult::Expired:
        return "expired (the game did not take it)";
    case InjectResult::Busy:
        return "busy";
    case InjectResult::Disabled:
        return "denied (instant injection disabled)";
    }
    return "unknown";
}

bool RequestInject(u64 partner_token) {
    auto& st = S();
    u64 current = st.inject_request.load(std::memory_order_acquire);
    if ((current & InjectPhaseMask) != InjectIdle) {
        return false;
    }
    const u32 sequence = st.inject_sequence.fetch_add(1, std::memory_order_relaxed) % 0xFFFF + 1;
    const u64 word = (static_cast<u64>(sequence) << 48) | (InjectNowMs() << 2) | InjectPending;
    // Reserve the request before publishing its recipient. A Busy return must
    // never retarget the injection already waiting on the player update.
    if (!st.inject_request.compare_exchange_strong(current, InjectPreparing, std::memory_order_acq_rel)) {
        return false;
    }
    st.inject_partner = partner_token;
    st.inject_awaited.store(word, std::memory_order_release);
    st.inject_request.store(word, std::memory_order_release);
    return true;
}

InjectResult PollInjectResult() {
    auto& st = S();
    u64 awaited = st.inject_awaited.load(std::memory_order_acquire);
    if (awaited == 0) {
        return InjectResult::Pending;
    }
    const u32 result = st.inject_result.load(std::memory_order_acquire);
    if ((result >> 8) == (awaited >> 48) && (result & 0xFF) != 0) {
        st.inject_awaited.store(0, std::memory_order_relaxed);
        st.inject_dead_expiries = 0;
        return static_cast<InjectResult>(result & 0xFF);
    }
    if (InjectAgeMs(awaited) <= InjectTimeoutMs) {
        return InjectResult::Pending;
    }
    // Not taken in time: withdraw it. If the game thread took it meanwhile the exchange
    // fails and its answer arrives with that update.
    if (!st.inject_request.compare_exchange_strong(awaited, InjectIdle,
                                                   std::memory_order_acq_rel)) {
        return InjectResult::Pending;
    }
    st.inject_awaited.store(0, std::memory_order_relaxed);
    const s64 alive = st.player_alive_ns.load(std::memory_order_relaxed);
    if (IsImmersive() && NowNs() - alive > InjectHookDeadNs) {
        // Gameplay is running but the player update hook is not: the site or the player
        // pointer is wrong. After a few tries stabs are refused (never the game's animated vial).
        if (++st.inject_dead_expiries >= 3 && st.inject_available.exchange(false)) {
            LOG_WARNING(Core, "VR heal: DISABLED (no player update seen during gameplay); stabs "
                              "are now refused (inject=0: X is the game's vial button)");
        }
    } else {
        st.inject_dead_expiries = 0;
    }
    return InjectResult::Expired;
}

bool InstantInjectAvailable() {
    return S().inject_available.load(std::memory_order_relaxed);
}

void SetInstantInjectAvailable(bool available) {
    S().inject_available.store(available, std::memory_order_relaxed);
}

void NotePlayerUpdate() {
    S().player_alive_ns.store(NowNs(), std::memory_order_relaxed);
}

s64 LastPlayerUpdateNs() {
    return S().player_alive_ns.load(std::memory_order_relaxed);
}

namespace {
std::atomic<bool> g_remo_cutscene{false};
} // namespace

void SetRemoCutscene(bool playing) {
    g_remo_cutscene.store(playing, std::memory_order_release);
}

bool RemoCutscenePlaying() {
    return g_remo_cutscene.load(std::memory_order_acquire);
}

bool TakeInjectRequest(bool& expired, u64& partner_token) {
    auto& st = S();
    u64 current = st.inject_request.load(std::memory_order_acquire);
    if ((current & InjectPhaseMask) != InjectPending) {
        return false;
    }
    const u64 taken = (current & ~InjectPhaseMask) | InjectTaken;
    if (!st.inject_request.compare_exchange_strong(current, taken, std::memory_order_acq_rel)) {
        return false; // withdrawn by the input thread
    }
    partner_token = st.inject_partner;
    expired = InjectAgeMs(current) > InjectTimeoutMs;
    return true;
}

void NoteItemHeal() {
    S().item_heals.fetch_add(1, std::memory_order_relaxed);
}

u32 ItemHealCount() {
    return S().item_heals.load(std::memory_order_relaxed);
}

void NoteHitTaken(float fraction_of_max_hp) {
    auto& st = S();
    st.hit_fraction.store(std::clamp(fraction_of_max_hp, 0.0f, 1.0f), std::memory_order_relaxed);
    st.hits_taken.fetch_add(1, std::memory_order_release);
}

u32 HitTakenCount() {
    return S().hits_taken.load(std::memory_order_acquire);
}

float LastHitFraction() {
    return S().hit_fraction.load(std::memory_order_relaxed);
}

void PublishHeldRequest(u64 word) {
    S().held_request.store(word, std::memory_order_release);
}

u64 LatestHeldRequest() {
    return S().held_request.load(std::memory_order_acquire);
}

void PublishVialDrain(u64 word) {
    S().vial_drain.store(word, std::memory_order_release);
}

u64 LatestVialDrain() {
    return S().vial_drain.load(std::memory_order_acquire);
}

void PublishHeldStatus(const HeldStatus& status) {
    S().held_status.Store(status);
}

bool LatestHeldStatus(HeldStatus& out) {
    return S().held_status.Load(out);
}

void FinishInjectRequest(InjectResult result) {
    auto& st = S();
    const u64 current = st.inject_request.load(std::memory_order_acquire);
    if ((current & InjectPhaseMask) != InjectTaken) {
        return;
    }
    const u32 sequence = static_cast<u32>(current >> 48);
    st.inject_result.store((sequence << 8) | (static_cast<u32>(result) & 0xFF),
                           std::memory_order_release);
    st.inject_request.store(InjectIdle, std::memory_order_release);
}

namespace {

s64 MsToNs(float ms) {
    return static_cast<s64>(std::max(ms, 0.0f) * 1e6f);
}

Cinematic::Config CinematicConfig(const Settings& s) {
    Cinematic::Config cfg{};
    cfg.enabled = s.cinematic;
    cfg.vr_grab_attacks = s.vr_grab_attacks;
    // The interactive visceral (visceral_pull, its hold installed) plays the hunter's throws in
    // first person.
    cfg.categories = {false,
                      s.cinematic_visceral &&
                          !S().visceral_first_person.load(std::memory_order_relaxed),
                      s.cinematic_grabbed && !s.vr_grab_attacks,
                      s.cinematic_objects,
                      s.cinematic_lamps,
                      s.cinematic_pickup,
                      s.cinematic_scripted,
                      s.cinematic_ladder,
                      s.cinematic_item,
                      s.cinematic_levelup,
                      s.cinematic_foggate,
                      s.cinematic_lamps};
    cfg.fade_ns = MsToNs(s.cinematic_fade_ms);
    cfg.return_fade_ns =
        s.cinematic_return_fade_ms < 0.0f ? -1 : MsToNs(s.cinematic_return_fade_ms);
    cfg.exit_ns = MsToNs(s.cinematic_exit_ms);
    cfg.min_ns = MsToNs(s.cinematic_min_ms);
    cfg.release = s.cinematic_release;
    cfg.death_hold = s.cinematic_death_hold;
    cfg.throw_timeout_ns = MsToNs(s.cinematic_throw_timeout_s * 1000.0f);
    cfg.ladder.combat_exit = s.cinematic_ladder_combat_exit;
    cfg.ladder.damage_pct = s.cinematic_ladder_damage_pct;
    cfg.ladder.enter_delay_ns = MsToNs(s.cinematic_ladder_enter_delay_ms);
    cfg.ladder.min_flat_ns = MsToNs(s.cinematic_ladder_min_flat_ms);
    cfg.ladder.exit_lead_ns = MsToNs(s.cinematic_ladder_exit_lead_ms);
    cfg.ladder.reenter_ns = MsToNs(s.cinematic_ladder_reenter_ms);
    cfg.ladder.fade_ns = MsToNs(s.cinematic_ladder_fade_ms);
    return cfg;
}

// The published phase word: start time in ms << 20 | the phase's fade in ms << 8 | phase.
constexpr u64 CinematicFadeMask = 0xFFF;

// The published phase; Off once the main player's updates have stopped for good (loading, a hook
// that no longer runs), so a stale phase never holds the camera or the fade. A shorter gap (a
// shader-compile hitch) keeps it, as the machine does: the controls and the screen do not switch
// during a hitch in a flat period.
Cinematic::Phase LoadCinematic(s64 now, s64& start_ns, s64* fade_ns = nullptr) {
    auto& st = S();
    const u64 word = st.cinematic_word.load(std::memory_order_acquire);
    start_ns = static_cast<s64>(word >> 20) * Cinematic::Millis;
    if (fade_ns != nullptr) {
        *fade_ns = static_cast<s64>((word >> 8) & CinematicFadeMask) * Cinematic::Millis;
    }
    const auto phase = static_cast<Cinematic::Phase>(word & 0xFF);
    if (phase == Cinematic::Phase::Off ||
        now - st.player_alive_ns.load(std::memory_order_relaxed) > Cinematic::LongGapNs) {
        return Cinematic::Phase::Off;
    }
    return phase;
}

// Debug (VR_CINE_TEST=1): a synthetic 3 s scripted event every 10 s (mock runtime tests; needs
// the player update hook, i.e. in game).
bool CinematicTest(s64 now, Cinematic::Signals& signals) {
    static const bool enabled = std::getenv("VR_CINE_TEST") != nullptr;
    if (!enabled) {
        return false;
    }
    static const s64 epoch = now;
    constexpr s64 Period = 10'000 * Cinematic::Millis;
    if ((now - epoch) % Period < 7'000 * Cinematic::Millis) {
        return false;
    }
    if (!(signals.event_valid && signals.event)) {
        signals.event_valid = true;
        signals.event = true;
        signals.ids_valid = true;
        signals.event_id = 103000; // a scripted event animation
    }
    return true;
}

} // Anonymous namespace

Cinematic::Step UpdateCinematic(const Cinematic::Signals& signals) {
    auto& st = S();
    const s64 now = NowNs();
    Cinematic::Signals in = signals;
    CinematicTest(now, in);
    // The loading page ended since the last update (the camera tick saw it): the arrival window.
    if (const u64 load_end = st.load_end_serial.load(std::memory_order_acquire);
        load_end != st.load_end_taken) {
        st.load_end_taken = load_end;
        in.load_end = true;
    }
    const bool allowed = IsEnabled() && GetDisplayMode() == DisplayMode::Auto;
    // A flat period only starts from first-person VR that is being shown. With the virtual
    // screen already up (no head pose, no camera bridge, a camera the headset does not drive) it
    // would only dim the screen and black it out on the way back.
    const bool can_enter = IsImmersive();
    const Cinematic::Step step =
        st.cinematic.Update(in, now, CinematicConfig(st.settings), allowed,
                            st.cinematic_suppress.exchange(false, std::memory_order_acq_rel),
                            can_enter, st.cinematic_projection_ns.load(std::memory_order_acquire));
    st.arrival_hold_until.store(allowed ? st.cinematic.ArrivalHoldUntil() : 0,
                                std::memory_order_release);
    // cinematic_ladder_skip: a ladder's flat period black, the climb going on behind it.
    if (step.ladder.event == Cinematic::LadderEvent::Exit) {
        st.ladder_lead_ns = std::string_view{step.ladder.reason} == "lead" ? now : 0;
    } else if (step.ladder.event == Cinematic::LadderEvent::Enter) {
        st.ladder_lead_ns = 0;
    }
    const bool lead =
        st.ladder_lead_ns > 0 && now - st.ladder_lead_ns <= Cinematic::LadderSkipLeadNs;
    const auto skip = Cinematic::LadderSkipOf(
        allowed && st.settings.cinematic_ladder_skip, st.settings.cinematic_ladder_skip_speed,
        st.cinematic.GetPhase(), st.cinematic.Source(), step.ladder, lead);
    const bool was_black = st.ladder_skip_black.exchange(skip.black, std::memory_order_relaxed);
    const s8 was_climb = st.ladder_skip_climb.exchange(skip.climb, std::memory_order_relaxed);
    st.ladder_skip_rate.store(skip.rate, std::memory_order_relaxed);
    st.ladder_skip_ns.store(now, std::memory_order_release);
    if (skip.black != was_black || skip.climb != was_climb) {
        LOG_INFO(Core, "VR cine: ladder skip: {}, {} (x{:.1f}; {} steps left, {} climbed; {})",
                 skip.black ? "black" : "shown",
                 skip.climb > 0 ? "climbing up" : skip.climb < 0 ? "climbing down" : "your stick",
                 skip.rate, step.ladder.steps_left, step.ladder.steps,
                 step.ladder.event == Cinematic::LadderEvent::Exit ? step.ladder.reason
                                                                    : "on");
    }
    if (step.changed) {
        if (step.resync) {
            st.resync_to_head.store(true);
        } else if (step.to == Cinematic::Phase::Off) {
            st.resync_to_head.store(false); // no camera takeover consumed it
        }
        const u64 start_ms = static_cast<u64>(st.cinematic.PhaseStart() / Cinematic::Millis);
        const u64 fade_ms = std::min(
            static_cast<u64>(st.cinematic.PhaseFade() / Cinematic::Millis), CinematicFadeMask);
        st.cinematic_word.store((start_ms << 20) | (fade_ms << 8) | static_cast<u64>(step.to),
                                std::memory_order_release);
    }
    return step;
}

bool CinematicFlat() {
    s64 start{};
    const auto phase = LoadCinematic(NowNs(), start);
    return phase == Cinematic::Phase::Flat || phase == Cinematic::Phase::FadeBack;
}

bool CinematicActive() {
    s64 start{};
    return LoadCinematic(NowNs(), start) != Cinematic::Phase::Off;
}

float CinematicBrightness(bool content_immersive, s64 layer_switch_ns) {
    auto& st = S();
    if (!IsEnabled() || GetDisplayMode() == DisplayMode::Screen) {
        st.cinematic_fader.Reset();
        return 1.0f; // the screen chosen by hand is never dimmed
    }
    const s64 now = NowNs();
    s64 start{};
    s64 fade{};
    const auto phase = LoadCinematic(now, start, &fade);
    // Returning: first-person VR can only come back while the camera is updated and the head is
    // tracked; otherwise the screen is brought back up instead of staying black.
    const bool projection_expected =
        phase != Cinematic::Phase::Returning || (IsCameraActive() && GetHead().valid);
    // Each phase with its own fade (a ladder period has a shorter one); a skipped ladder's black.
    return st.cinematic_fader.Update(phase, start, now, fade, content_immersive,
                                     now - layer_switch_ns, projection_expected,
                                     LadderSkipNow().black);
}

Cinematic::LadderSkip LadderSkipNow() {
    auto& st = S();
    constexpr s64 FreshNs = 250 * Cinematic::Millis;
    const s64 at = st.ladder_skip_ns.load(std::memory_order_acquire);
    if (at == 0 || NowNs() - at > FreshNs) {
        return {};
    }
    return {st.ladder_skip_black.load(std::memory_order_relaxed),
            st.ladder_skip_climb.load(std::memory_order_relaxed),
            st.ladder_skip_rate.load(std::memory_order_relaxed)};
}

Cinematic::Phase CinematicPhase(s64* age_ms) {
    const s64 now = NowNs();
    s64 start{};
    const auto phase = LoadCinematic(now, start);
    if (age_ms != nullptr) {
        *age_ms = (now - start) / Cinematic::Millis;
    }
    return phase;
}

void NoteCinematicLayer(bool immersive, s64 switch_ns) {
    S().cinematic_projection_ns.store(immersive ? switch_ns : -1, std::memory_order_release);
}

Quat QuatFromYawPitch(float yaw, float pitch) {
    // q = yaw about +Y, then pitch about +X (local).
    const float cy = std::cos(yaw * 0.5f), sy = std::sin(yaw * 0.5f);
    const float cp = std::cos(pitch * 0.5f), sp = std::sin(pitch * 0.5f);
    // q_yaw = (0, sy, 0, cy), q_pitch = (sp, 0, 0, cp); q = q_yaw * q_pitch
    return Quat{cy * sp, sy * cp, -sy * sp, cy * cp};
}

Quat QuatFromYawPitchRoll(float yaw, float pitch, float roll) {
    const Quat q = QuatFromYawPitch(yaw, pitch);
    if (roll == 0.0f) {
        return q; // exactly the level frame
    }
    // q * q_roll, q_roll = (0, 0, sr, cr) about +Z (the view looks down -Z): + turns +X toward +Y.
    const float cr = std::cos(roll * 0.5f), sr = std::sin(roll * 0.5f);
    return Quat{q.x * cr + q.y * sr, q.y * cr - q.x * sr, q.z * cr + q.w * sr, q.w * cr - q.z * sr};
}

Vec3 Rotate(const Quat& q, const Vec3& v) {
    // v' = q * v * q^-1
    const Vec3 u{q.x, q.y, q.z};
    const float s = q.w;
    const float dot_uv = u.x * v.x + u.y * v.y + u.z * v.z;
    const float dot_uu = u.x * u.x + u.y * u.y + u.z * u.z;
    const Vec3 cross{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
    return Vec3{2.0f * dot_uv * u.x + (s * s - dot_uu) * v.x + 2.0f * s * cross.x,
                2.0f * dot_uv * u.y + (s * s - dot_uu) * v.y + 2.0f * s * cross.y,
                2.0f * dot_uv * u.z + (s * s - dot_uu) * v.z + 2.0f * s * cross.z};
}

void YawPitchFromQuat(const Quat& q, float& yaw, float& pitch) {
    const Vec3 f = Rotate(q, Vec3{0.0f, 0.0f, -1.0f});
    yaw = std::atan2(-f.x, -f.z);
    pitch = std::asin(std::clamp(f.y, -1.0f, 1.0f));
}

float RollFromQuat(const Quat& q, float yaw, float pitch) {
    // The head's right axis in the level frame of the same view direction.
    const Quat level = QuatFromYawPitch(yaw, pitch);
    const Vec3 right = Rotate(q, Vec3{1.0f, 0.0f, 0.0f});
    const Vec3 level_right = Rotate(level, Vec3{1.0f, 0.0f, 0.0f});
    const Vec3 level_up = Rotate(level, Vec3{0.0f, 1.0f, 0.0f});
    const float x = right.x * level_right.x + right.y * level_right.y + right.z * level_right.z;
    const float y = right.x * level_up.x + right.y * level_up.y + right.z * level_up.z;
    return std::atan2(y, x);
}

} // namespace VR
