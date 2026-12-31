// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the GNU Affero General Public License v3.0 or later (LICENSES/AGPL-3.0-or-later.txt).
// You may copy, modify and redistribute this file, in source or compiled form, ONLY under that licence:
// keep every copyright notice, credit Bldbrne-VR, and publish your complete source under the same
// licence. Any other use is copyright infringement and terminates your rights under it (AGPL-3.0 s. 8).

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "core/vr/card_tier.h"
#include "core/vr/mirror_world.h"
#include "core/vr/play_style.h"
#include "core/vr/graphics_settings.h"
#include "core/vr/gun_settings.h"

#include "core/vr/thumb_layout.h"
#include "core/vr/vial_refill.h"

// The VR settings page (Options > VR, vr.ini vr_menu=1): its tabs, rows and navigation, header-only
// and pure (unit tested in tests/test_vr_page.cpp). The values live behind a Store: the emulator's
// store (vr_page_store.cpp) reads the live settings structs, applies a change at once (the same
// parser as vr.ini) and queues the file write; the tests use a map.
//
// Layout: the game's Environment settings page (two groups of 2 + 3 rows, a button row), one tab
// per page, the grips switch tabs (right: next, left: previous; the game's own menus keep L1 / R1
// on the triggers). Navigation as in the game's own settings pages: up / down picks a row
// (wrapping, the button row last), left / right changes the value (or picks a button), and so do
// the triggers (right: next value, left: previous, as the stick pushed right / left), A confirms
// (a button), B goes back.
namespace VR::Page {

enum class Widget : unsigned char {
    ReadOnly,
    Action, // lamp action: full-width label, no setting/value controls
    Choice, // ◄ value ►, one of `options`
    Slider, // the game's slider and number box, min..max
    Number, // ◄ value ►, min..max in `step`s; 0 = `zero_text` (World size) when it has one
    Text,   // a typed value (the co-op password): A opens the headset keyboard (keyboard_view.h);
            // empty shows `zero_text`
};

// One choice of a Choice row: what the row shows and the vr.ini value of each of its keys.
// ini_only: shown when vr.ini picks it (instead of "Custom"), but ◄ / ► never step to it (a value
// kept for experiments, e.g. Anti-aliasing's "TAA only"); stepping off it goes to the first (►) or
// last (◄) offered option, as from "Custom".
struct Option {
    const char* text;
    std::array<const char*, 2> values{nullptr, nullptr};
    bool ini_only{false};
};

struct Row {
    const char* id;    // for logs and tests
    const char* label; // the row's text (the game's voice)
    const char* help;  // the one-line help
    Widget widget{Widget::Choice};
    std::array<const char*, 2> keys{nullptr, nullptr}; // vr.ini keys (keys[1]: Choice only)
    std::vector<Option> options{};
    int min{0};
    int max{10};
    int step{1};
    const char* zero_text{nullptr}; // Number: shown for 0 (the code default: "not set")
    const char* unit{""};           // Number: after the value
    int first{0};                   // Number: the value ◄ / ► starts from when it is 0
    float ini_scale{1.0f};          // Slider: vr.ini value = slider value * ini_scale
    bool restart{false};            // applies after a restart (the help line says so)
    bool placeholder{false};        // stored, applied by a later build (the help line says so)
    // Show a plus sign for positive numbers and slider values.
    bool signed_value{false};
    bool next_load{false};          // applies at the next load of an area (the help line says so)
};

enum class ButtonAction : unsigned char { None, ShowControls, Defaults, AcceptGraphics, RestartGraphics, SoftSave, ClearSoftSave, Regroup, FreeCamera };

struct Button {
    const char* label{nullptr}; // nullptr = no button there
    const char* help{""};
    ButtonAction action{ButtonAction::None};
};

inline constexpr int Slots = 5;             // rows per tab (the Environment page's)
inline constexpr int FocusLeftButton = 5;   // focus index of the left button
inline constexpr int FocusRightButton = 6;  // ... the right one
inline constexpr int FocusStrip = 7;        // the sub-tab strip of a tab with pages

// A tab's further page: its own two group headers and five rows (2026-10-30, the user: a tab longer
// than five rows pages by five, each page keeping the game's two groups and their headers).
struct TabPage {
    std::array<const char*, 2> headers;
    std::array<int, Slots> rows;
};

struct Tab {
    const char* name;
    std::array<const char*, 2> headers; // page 1: above slots 0 and 2
    std::array<int, Slots> rows;        // page 1: index into Rows(), -1 = empty slot
    Button left;
    Button right;
    std::vector<TabPage> more{}; // pages 2.. (the sub-tab strip picks the page)
    std::vector<const char*> page_names{}; // the strip's names, one a page (else its first header)

    int Pages() const {
        return 1 + static_cast<int>(more.size());
    }
    const std::array<const char*, 2>& HeadersOf(int page) const {
        return page <= 0 || page > static_cast<int>(more.size())
                   ? headers
                   : more[static_cast<size_t>(page - 1)].headers;
    }
    const std::array<int, Slots>& RowsOf(int page) const {
        return page <= 0 || page > static_cast<int>(more.size())
                   ? rows
                   : more[static_cast<size_t>(page - 1)].rows;
    }
    const char* PageName(int page) const {
        if (page >= 0 && page < static_cast<int>(page_names.size()) &&
            page_names[static_cast<size_t>(page)] != nullptr) {
            return page_names[static_cast<size_t>(page)];
        }
        const char* header = HeadersOf(page)[0];
        return header != nullptr ? header : "";
    }
    // Every row of every page, in order (Defaults, the launcher's list).
    std::vector<int> AllRows() const {
        std::vector<int> all;
        for (int p = 0; p < Pages(); ++p) {
            for (const int r : RowsOf(p)) {
                if (r >= 0) {
                    all.push_back(r);
                }
            }
        }
        return all;
    }
};

// ---- The rows (design.md section 3, with the design choices of 2026-10-05) ----------------------

inline const std::vector<Row>& Rows() {
    static const std::vector<Row> rows = [] {
        std::vector<Row> r;
        // General > Body (core/vr/player_body.h, the tester's design of 2026-10-09: "2 settings.
        // First option has 2 options 'As the player -- As the hunter' toggling between the two sets
        // the base height. The rest is adjustment, that goes -10+10"). Both live.
        r.push_back({"height", "Height",
                     "As the hunter: his eye height. As the player: your real height (from the "
                     "headset's floor).",
                     Widget::Choice, {"height_base", nullptr},
                     {{"As the hunter", {"hunter", nullptr}},
                      {"As the player", {"player", nullptr}}}});
        {
            // -10..+10 cm from the choice above: your eye exactly that much higher or lower.
            Row adjust{"height_adjust", "Adjust height",
                       "Taller or shorter, from the choice above. Also corrects a floor that is a "
                       "few cm off.",
                       Widget::Number, {"height_adjust_cm", nullptr}, {}, -10, 10, 1, nullptr,
                       " cm"};
            adjust.signed_value = true;
            r.push_back(adjust);
        }
        r.push_back({"stance", "Stance", "Seated: smaller swings and throws, the lap counts for the vial.",
                     Widget::Choice, {"seated", nullptr},
                     {{"Standing", {"0", nullptr}}, {"Seated", {"1", nullptr}}}});
        // Live (core/vr/thumb_layout.h): the sticks, their clicks and the face buttons trade hands.
        r.push_back({"move_with", "Move with",
                     "Which thumb walks. Your right hand still holds the blade.", Widget::Choice,
                     {"swap_sticks", nullptr},
                     {{"Left stick", {"0", nullptr}}, {"Right stick", {"1", nullptr}}}});
        // {entry:turn}: the control the scheme table binds to turning (RowLabel / RowHelp).
        r.push_back({"turning", "Turning", "How the {entry:turn} turns you.", Widget::Choice,
                     {"snap_turn_deg", "smooth_turn_deg_per_s"},
                     {{"Snap 15°", {"15", nullptr}},
                      {"Snap 30°", {"30", nullptr}},
                      {"Snap 45°", {"45", nullptr}},
                      {"Snap 90°", {"90", nullptr}},
                      {"Smooth, slow", {"0", "90"}},
                      {"Smooth", {"0", "120"}},
                      {"Smooth, fast", {"0", "180"}},
                      {"Smooth, very fast", {"0", "240"}}}});
        // Lock-on follow (core/vr/lock_follow.h; the tester, 2026-11-27: "making the targeting
        // work again ... it could be behind an option in settings", then "put it in settings
        // under ON/OFF (on = this new smooth/follow target lock)", then 2026-11-28: "let's turn
        // on the new logic ... 2 modes. One for snap and one for smooth"): Smooth is Centred (3),
        // the default; Snap (1); the zone smooth (2) is vr.ini only (the page shows it as Custom).
        // Bosses only (lockon_follow_bosses_only; the user, 2026-11-28). Live.
        r.push_back({"lockon_follow", "Lock-on follow",
                     "Locked on to a boss, the view keeps it in front: Smooth glides, Snap "
                     "steps. Turn stick or look away to let go.",
                     Widget::Choice, {"lockon_follow", nullptr},
                     {{"Off", {"0", nullptr}}, {"Snap", {"1", nullptr}}, {"Smooth", {"3", nullptr}}}});
        r.push_back({"vibration", "Vibration", "Strength of every vibration. 0 turns it off.",
                     Widget::Slider, {"haptic_gain", nullptr}, {}, 0, 10, 1, nullptr, "", 0,
                     1.0f / 7.0f});
        r.push_back({"lamp_travel",
                     "Lamp rest & travel",
                     "Rest and travel solo. Seamless co-op hosts can travel with friends.",
                     Widget::Choice,
                     {"lamp_travel", nullptr},
                     {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        r.push_back({"physical_summon_bell", "Physical summon bell",
                     "First person: {B} draws the bell; shake to summon. {B} again cancels.",
                     Widget::Choice, {"physical_summon_bell", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        // cinematic_ladder_skip (core/vr/cinematic_state.h LadderSkipOf; the tester, 2026-11-06:
        // "does it have an option in the launcher and in the in-game VR settings (skip ladder
        // animation)?").
        r.push_back({"ladder_skip", "Skip ladder climbs",
                     "Long ladders: the screen goes dark while he climbs to the end.",
                     Widget::Choice, {"cinematic_ladder_skip", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        // vr_interactions, one setting for doors, chests and lamps (2026-11-06: "There
        // should be a single setting in settings to control all flat vs immersive vr interactions
        // (doors, lamps, chests)"): live for doors and chests, lamps from the next start.
        r.push_back({"vr_interactions", "VR interactions",
                     "Immersive: doors and chests open, lamps light, knocks answer, as you move. "
                     "Lamps and knocks after a restart.",
                     Widget::Choice, {"vr_interactions", nullptr},
                     {{"Immersive", {"1", nullptr}}, {"Flat", {"0", nullptr}}}});
        // Co-op with friends (core/libraries/np/friends/friends_coop.h; the user, 2026-12-10: "We
        // can use it for changing the password coop if that can happen in game"). Read at the
        // start; a new password also moves a co-op run to its room at once. The launcher has its
        // own Online tab, so this tab is the game's only (launcher/settings.cpp GameOnlyTab).
        r.push_back({"friends_coop", "Co-op with friends",
                     "Play with up to three friends who type the same password. No server, no account.",
                     Widget::Choice, {"friends_coop", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}},
                     0, 10, 1, nullptr, "", 0, 1.0f, true});
        r.push_back({"friends_password", "Password",
                     "Any length works. Up to 8 letters or digits also syncs to Network.",
                     Widget::Text, {"friends_password", nullptr}, {}, 0, 10, 1, "Not set"});
        // core/vr/bloodborne_seamless.cpp AllowJoinsTick (the user, 2026-12-13: "a checkbox that
        // says 'allow connections' and then ON any player using their bell + password can join").
        r.push_back({"coop_allow_joins", "Allow connections",
                     "Friends ringing a Small Resonant Bell join you. Bell-Ringing Women appear.",
                     Widget::Choice, {"coop_allow_joins", nullptr},
                     {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        // The Doll's respec (core/vr/doll_respec.h; the user, 2026-11-06).
        r.push_back({"doll_respec", "Doll respec",
                     "Redistribute at the same level. Minimums: 7/8/9/9/5/6. Origin unchanged.",
                     Widget::Choice, {"doll_respec", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        r.push_back({"physical_levers", "Physical levers",
                     "Grip a lever with either hand and pull. Off: original interaction.",
                     Widget::Choice, {"physical_levers", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        // Controls
        r.push_back({"controls", "Control style",
                     "Motion: swing to attack. Buttons: the classic layout.", Widget::Choice,
                     {"controls", nullptr},
                     {{"Motion", {"motion", nullptr}}, {"Buttons", {"classic", nullptr}}}});
        // Stab switched on here when the game started with Button: the stab works at once with
        // the game's own drinking (the instant injection is installed at the start), hence the
        // restart. 870 of the frame's 916 stage px (the earlier 993-px line was drawn at 91%).
        r.push_back({"inject", "Blood Vial",
                     "Stab the vial into your wrist, or use a button. Restart after picking Stab.",
                     Widget::Choice, {"inject", nullptr},
                     {{"Stab to inject", {"1", nullptr}}, {"Button", {"0", nullptr}}}});
        // X opens the quick-item fan (the default since 2026-11-01) or readies a Blood Vial as
        // before (2026-11-03: "X button -- Fan menu // Vial (default Fan Menu)"). Only
        // with the stab and the default left hand (the presenter's x_fan).
        r.push_back({"x_button", "{X} button",
                     "Fan menu: opens and closes your quick items. Vial: readies a Blood Vial to "
                     "stab.",
                     Widget::Choice, {"x_button", nullptr},
                     {{"Fan menu", {"fan", nullptr}}, {"Vial", {"vial", nullptr}}}});
        r.push_back({"laser", "Gun laser", "A thin line from the gun's barrel.", Widget::Choice,
                     {"laser", nullptr}, {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        r.push_back({"gun_angle", "Gun angle",
                     "Degrees. Negative lowers the barrel, positive raises it. 0 resets.",
                     Widget::Slider, {"gun_angle_deg", nullptr}, {},
                     -Gun::GunAngleMaxDeg, Gun::GunAngleMaxDeg, 1, nullptr, " deg"});
        r.back().signed_value = true;
        // {entry:grip_adjust}: the controls the scheme table binds to it (RowLabel).
        r.push_back({"grip_adjust", "Grip adjust ({entry:grip_adjust})",
                     "Hold {entry:grip_adjust} 1.2 s standing still to set how the weapon sits in "
                     "your hand.",
                     Widget::Choice, {"grip_adjust", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        r.push_back({"vr_grab_attacks", "VR Grab attacks",
                     "Stay in VR during enemy grabs. The view follows the hunter. Off: existing behavior.",
                     Widget::Choice, {"vr_grab_attacks", nullptr},
                     {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        // Comfort
        // Scene presentation remains configurable in vr.ini, not on the settings page.
        r.push_back({"smooth_motion", "Smooth motion",
                     "Walking and turning move on between the game's frames.", Widget::Choice,
                     {"late_warp_motion", nullptr}, {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        r.push_back({"cutaway", "Body near your eyes",
                     "Full body only: fade his coat where it comes close to your eyes.",
                     Widget::Choice, {"body_cutaway", nullptr},
                     {{"Fade", {"1", nullptr}}, {"Show", {"0", nullptr}}}});
        r.push_back({"body_mode", "Hunter's body",
                     "See the hunter's whole body, only his hands and forearms, or only his hands.",
                     Widget::Choice, {"body_mode", nullptr},
                     {{"Full", {"no_head", nullptr}},
                      {"Arms only", {"arms_only", nullptr}},
                      {"Hands only", {"hands_only", nullptr}}}});
        r.push_back({"ipd", "World size (eye distance)",
                     "A smaller eye distance makes the world look larger.", Widget::Number,
                     {"ipd_mm", nullptr}, {}, 40, 80, 1, "Headset", " mm", 63});
        // HUD
        r.push_back({"hud_vitals", "Health & stamina",
                     "On your wrist, or in the corner like the game.", Widget::Choice,
                     {"hud_vitals", nullptr},
                     {{"Wrist gauge", {"wrist", nullptr}}, {"Classic", {"classic", nullptr}}}});
        r.push_back({"low_hp", "Low-health warning",
                     "With Wrist gauge, low health darkens the edges of your view and triggers a heartbeat in your watch hand. The face pulses below 15%.",
                     Widget::Choice, {"vitals_heartbeat", "vitals_edge"},
                     {{"On", {"1", "1"}}, {"Off", {"0", "0"}}}});
        r.push_back({"counters", "Echoes & Insight",
                     "Look down: they show when you look down at your feet.", Widget::Choice,
                     {"ui_counters", nullptr},
                     {{"Look down", {"look_down", nullptr}},
                      {"Always", {"always", nullptr}},
                      {"Hidden", {"hidden", nullptr}}}});
        r.push_back({"hit_flash", "Hit flash", "The edges of your view flash red when you are hit.",
                     Widget::Choice, {"hit_vignette", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        r.push_back({"dodge_glow", "Dodge glow",
                     "A blue glow shows the direction of a full lean or duck while it protects you.",
                     Widget::Choice, {"dodge_glow", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        r.push_back({"hud_size", "HUD size", "The size of the health bars, items and prompts.",
                     Widget::Choice, {"ui_hud_scale_deg", nullptr},
                     {{"Small", {"0.035", nullptr}},
                      {"Medium", {"0.042", nullptr}},
                      {"Large", {"0.05", nullptr}}}});
        // Assists
        r.push_back({"attack_stamina", "Light attack stamina",
                     "Light swing cost. Strong swings cost 100%; low stamina makes them light.",
                     Widget::Choice, {"melee_stamina_pct", nullptr},
                     {{"Original", {"100", nullptr}}, {"80%", {"80", nullptr}},
                      {"50%", {"50", nullptr}}, {"10%", {"10", nullptr}}}});
        // Third person (core/vr/bloodborne_camera.cpp; after ID-Gamer's patch): how far the camera
        // sits from the hunter, as a share of the game's own distance, and how much the view tilts
        // as a gamepad's right stick raises or lowers the camera. Both apply at once.
        r.push_back({"camera_distance", "Camera distance",
                     "Third person: how far the camera sits from the hunter. 100% is the game's. "
                     "Gamepad: hold the left stick click and push the right stick.",
                     Widget::Number, {"tp_distance_pct", nullptr}, {}, 50, 100, 5, nullptr, "%"});
        r.push_back({"camera_tilt", "Camera tilt",
                     "Third person: the view tilts as the gamepad's right stick raises the camera.",
                     Widget::Choice, {"tp_view_follows_pitch", nullptr},
                     {{"Off", {"0", nullptr}},
                      {"Quarter", {"0.25", nullptr}},
                      {"Half", {"0.5", nullptr}},
                      {"Three quarters", {"0.75", nullptr}},
                      {"Full", {"1", nullptr}}}});
        r.push_back({"outgoing_damage", "Damage dealt",
                     "Your attack damage: -60% to +30%. 0% is normal. Applies immediately.",
                     Widget::Number, {"outgoing_damage_pct", nullptr}, {},
                     -60, 30, 5, nullptr, "%"});
        r.back().signed_value = true;
        r.push_back({"riposte_style",
                     "Riposte burst",
                     "Visceral attacks briefly turn the scene black, red and white with ink outlines. "
                     "Beast Roar briefly turns the scene deep crimson.",
                     Widget::Choice,
                     {"riposte_style", nullptr},
                     {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        r.push_back({"hp_bonus", "Extra health",
                     "More maximum health for the hunter. Applies while playing.",
                     Widget::Choice, {"player_hp_bonus_pct", nullptr},
                     {{"Off", {"0", nullptr}},
                      {"+10 %", {"10", nullptr}},
                      {"+20 %", {"20", nullptr}},
                      {"+30 %", {"30", nullptr}},
                      {"+50 %", {"50", nullptr}}},
                     0, 10, 1, nullptr, "", 0, 1.0f, false});
        // Free vials when out (core/vr/vial_refill.h; the tester, 2026-11-23: "configurable", 1..8,
        // 3 the default): the game's own refill at a death or a lamp adds this many when it
        // leaves none carried and none stored. Read at each refill.
        r.push_back({"empty_vial_refill", "Free vials when out",
                     "Solo only. Free vials when your bag and storage are both empty.",
                     Widget::Number, {"empty_vial_refill", nullptr}, {},
                     Lamps::MinVialsWhenOut, Lamps::MaxVialsWhenOut, 1});
        // Free bullets when low (core/vr/vial_refill.h; 5 by default): a
        // refill at a death or a lamp tops the carried Quicksilver Bullets up to this many when
        // it leaves fewer carried and none stored. On no tab (Difficulty's five slots are taken):
        // vr.ini and the launcher. Read at each refill.
        r.push_back({"low_bullet_refill", "Free bullets when low",
                     "Solo only. Top up to this many if storage runs out. Set 0 for off.",
                     Widget::Number, {"low_bullet_refill", nullptr}, {},
                     Lamps::MinBulletsWhenLow, Lamps::MaxBulletsWhenLow, 1});
        r.push_back({"iframes", "Longer dodge invincibility",
                     "Extra frames of invincibility in a dodge. Changes apply to your next dodge.",
                     Widget::Choice, {"dodge_iframes_extra", nullptr},
                     {{"Off", {"0", nullptr}},
                      {"+1 frame", {"1", nullptr}},
                      {"+2 frames", {"2", nullptr}},
                      {"+3 frames", {"3", nullptr}},
                      {"+4 frames", {"4", nullptr}}},
                     0, 10, 1, nullptr, "", 0, 1.0f, false});
        // Blade kills (core/vr/bloodborne_ragdoll.h, 2026-10-08): the instant ragdoll on a
        // right-hand melee kill and its push, live: the damage detour reads melee_kill_ragdoll at
        // every hit and the push reads melee_ragdoll_impulse when it is applied. On, a kill still
        // keeps the game's own death with vr.ini melee_ragdoll_vanilla_pct's chance (13%; no row).
        r.push_back({"kill_ragdoll", "Instant ragdoll",
                     // 70 characters (69 measured 844 of the line's 900 stage px).
                     "An enemy your blade kills goes limp at once. Off: its death animation.",
                     Widget::Choice, {"melee_kill_ragdoll", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        r.push_back({"ragdoll_push", "Ragdoll push",
                     "How hard your swing throws the body. None: it just falls.", Widget::Choice,
                     {"melee_ragdoll_impulse", nullptr},
                     {{"None", {"0", nullptr}},
                      {"Light", {"0.5", nullptr}},
                      {"Normal", {"1", nullptr}},
                      {"Strong", {"2", nullptr}},
                      {"Strongest", {"3", nullptr}}}});
        for (const auto& row : std::array<Row, 3>{{
                 {"color_contrast", "Contrast", "Light and dark separation. 0 is unchanged.",
                  Widget::Number, {"color_contrast"}, {}, -50, 50, 5, nullptr, "%"},
                 {"color_saturation", "Saturation", "Color intensity. -100 is monochrome; 0 is unchanged.",
                  Widget::Number, {"color_saturation"}, {}, -100, 100, 5, nullptr, "%"},
                 {"color_gamma", "Gamma", "Midtone brightness. Higher is brighter; 0 is unchanged.",
                  Widget::Number, {"color_gamma"}, {}, -50, 50, 5, nullptr, "%"}}}) {
            r.push_back(row);
            r.back().signed_value = true;
        }
        // Graphics (core/vr/aa_mode.h): the game frame's anti-aliasing, live from the next frame.
        // Spatial AA preference is preserved while an accepted upscaler bypasses it.
        r.push_back({"aa", "Anti-aliasing",
                     // About 870 of the frame's 900 stage px at 24 px (the menu font; a line of
                     // 69 characters measured 844). A wider line shrinks to fit.
                     "Game FXAA, dual-eye SMAA, or None. Off while DLSS, DLSS 5 or FSR is on.",
                     Widget::Choice, {"aa_mode", nullptr},
                     {{"Game FXAA", {"fxaa", nullptr}},
                      {"SMAA", {"smaa", nullptr}},
                      {"None", {"off", nullptr}}}});
        // Graphics > Display (vr.ini lod_bias, 2026-10-17): the Model LOD patch's bias, read as
        // the game starts.
        r.push_back({"lod", "Distant detail",
                     "Performance: the game's simpler distant models, fastest. {lod_apply}",
                     Widget::Choice, {"lod_bias", nullptr},
                     {{"Performance", {"0", nullptr}},
                      {"Balanced", {"-1", nullptr}},
                      {"Quality", {"-2", nullptr}}}});
        // Graphics > Display (core/vr/bloodborne_enemy_bars.h, 2026-10-08): the bars over the
        // enemies you hit or lock on to, with their damage numbers, live (the EnemyTag visibility
        // hook reads ui_enemy_hp_bars at every tag update). The HUD tab's five slots are taken.
        r.push_back({"enemy_bars", "Show enemy health bars",
                     "The bars over enemies you hit or lock on to.",
                     Widget::Choice, {"ui_enemy_hp_bars", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        // Graphics > Display (2026-10-15): the boss's bar, shown by default (2026-10-18); shown,
        // it moves near the top of the view (bloodborne_enemy_bars.h), live.
        r.push_back({"boss_bar", "Show boss health bar",
                     "The boss's bar, shown near the top of the view.",
                     Widget::Choice, {"ui_boss_bar", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        r.push_back({"graphics_resolution",
                     "Headset resolution",
                     "Recommended per-eye resolution reported by OpenXR.",
                     Widget::ReadOnly,
                     {"graphics_resolution"}});
        Row scale{"graphics_scale",
                  "Scaling",
                  "Relative to headset resolution. ACCEPT saves it; restart the game to resize scene and output.",
                  Widget::Number,
                  {"graphics_scale"},
                  {},
                  -50,
                  50,
                  10,
                  nullptr,
                  "%"};
        scale.signed_value = true;
        r.push_back(scale);
        r.push_back({"graphics_dlss",
                     "DLSS",
                     "Render smaller and reconstruct both eyes. DLSS turns FSR and DLSS 5 off.",
                     Widget::Choice,
                     {"graphics_dlss"},
                     {{"Off", {"0"}}, {"On", {"1"}}}});
        // Graphics (video_core/renderer_vulkan/vr_foveation.h, 2026-10-22): fixed foveated
        // rendering, live since 2026-11-01 (Picture > Performance; Light the user's). Auto: on
        // where the card supports it (measured at 2000x2160 per eye on an RTX 5080: +25% FPS
        // without upscaling, +8-9% with DLSS/FSR 4).
        r.push_back({"foveation",
                     "Foveated rendering",
                     "Less detail toward the lens edges for more FPS. Light: a little less.",
                     Widget::Choice,
                     {"foveation", nullptr},
                     {{"Auto", {"-1", nullptr}},
                      {"Off", {"0", nullptr}},
                      {"Light", {"3", nullptr}},
                      {"On", {"1", nullptr}},
                      {"Performance", {"2", nullptr}}}});
        r.push_back({"native_turn_warp", "Smooth stick turning",
                     "Reduce double images during smooth stick turns in native stereo.",
                     Widget::Choice, {"native_turn_warp", nullptr},
                     {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        // Graphics (2026-10-24): the shadow atlas's farthest cascade, live (shadows_far).
        r.push_back({"shadows_far",
                     "Far shadows",
                     "Reduced skips the farthest shadows for more FPS in big areas.",
                     Widget::Choice,
                     {"shadows_far", nullptr},
                     {{"Reduced", {"reduced", nullptr}}, {"Full", {"full", nullptr}}}});
        // Picture > New graphics (2026-11-11, the user: water reflections off by default, "the
        // wetness should be a flag in settings, and reflections in the new graphics (OFF by
        // default)"): the game's planar water reflection (water_reflections, live; was Picture >
        // Performance's Water reflections since 2026-11-01) and the game's unused screen-space
        // reflections on wet streets (wet_streets, from the next start; core/vr/game_reflections.h;
        // off by default again since 2026-11-11 until they are made cheaper).
        // (0.9.6, the user: "wetness : off / water / wet streets & water": wet streets alone is no
        // choice of the row any more; a vr.ini that has it shows as Custom and keeps it.)
        r.push_back({"reflections",
                     "Wetness",
                     "Water reflections change at once. Street and puddle reflections change after restart.",
                     Widget::Choice,
                     {"water_reflections", "wet_streets"},
                     {{"Off", {"0", "0"}}, {"Water", {"1", "0"}}, {"Wet streets and water", {"1", "1"}}}});
        // Graphics (2026-10-24): the game prepares its next frame early (frame_overlap).
        r.push_back({"frame_overlap",
                     "Frame overlap",
                     "Starts the next frame early: smoother in busy areas. Applies at the next start.",
                     Widget::Choice,
                     {"frame_overlap", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        // Graphics (2026-11-01): turn each eye to an angled screen's own view (canted_eyes).
        r.push_back({"canted_eyes",
                     "Angled screens",
                     "Pimax: turns each eye to its screen. Straight-screen headsets: no change.",
                     Widget::Choice,
                     {"canted_eyes", nullptr},
                     {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        // Two ways to draw less, live. Graphics (2026-10-24): the next cascade too while frames are
        // busy (shadows_busy; its own row until 2026-12-23). Skip hidden (2026-12-23, the user:
        // "bundle it as an optimization like the one we have where we cap the number of draws ...
        // add another value in that dropdown"): scenery behind walls (skip_hidden).
        r.push_back({"shadows_busy",
                     "Draw less",
                     "Skip hidden: scenery you can't see. Fewer shadows: far ones, in busy views.",
                     Widget::Choice,
                     {"shadows_busy", "skip_hidden"},
                     {{"Off", {"0", "0"}},
                      {"Skip hidden", {"0", "1"}},
                      {"Fewer shadows", {"1", "0"}},
                      {"Both", {"1", "1"}}}});
        // Picture > Performance > Shadows (2026-11-17, the user: "I want to add a high setting
        // available in settings"): the lamp shadows' detail (light_shadow.h High), in the light
        // shaders.
        // New graphics (2026-11-10: "a new tab in in game vr settings called 'new
        // graphics' under picture"): the lighting this mod adds to the game's, with DLSS or FSR
        // or without (since 2026-11-19). The shader rows build the game's shaders anew: since
        // 2026-11-21 they apply at once (the tester: "change the graphics and see and feel the
        // difference without requiring to reboot the game"; the shaders of the new choice are
        // made at the switch, a moment before they show the first time in a session: the draws
        // keep the game's own meanwhile, nothing waits). The Fog row at the next load of an
        // area: the game's fog is in each area's map file, read as it loads.
        {
            // (0.9.6, the tester, 2026-11-17: the rows regrouped: "Dynamic shadows: game's / low /
            // high; fog: game's / on; Moon glow: off / on (has moon glow/haze/godrays); Lighting:
            // game's / AO / AO & bounce; wetness: off / water / wet streets & water", and on the
            // other page "tone mapping: value; parallax: on / off (remove filmic, it's on for
            // everyone)". The moon's shadows, the lamps' glow in the air and the filmic highlights
            // have no row: vr.ini's moon_shadows, fog_light and filmic_highlights. A row not set is
            // by the graphics card's memory: core/vr/card_tier.h.)
            Row shadows{"new_shadows",
                        "Lamp & torch shadows",
                        "Your lantern, torches and lamps cast shadows, sharp near you: Low 2 lamps, "
                        "Medium 3, High 5 and further. Costs FPS.",
                        Widget::Choice,
                        {"light_shadows", "light_shadow_detail"},
                        {{"Game's", {"0", "medium"}},
                         {"Low", {"1", "lite"}},
                         {"Medium", {"1", "medium"}},
                         {"High", {"1", "high"}}}};
            // (Live since 2026-11-21: the lamp programs of the new level are made at the switch,
            // a moment before they show the first time in a session: the draws keep the game's
            // own meanwhile, nothing waits.)
            r.push_back(shadows);
            // (At the next load of an area since 2026-11-21: bloodborne_woods_shadows.cpp
            // FogStateTick. Until then the area keeps the fog it was loaded with: never the game's
            // and ours at once, nor neither. A lamp's travel within the same area and a death there
            // reload nothing: only another area, the mock showed.)
            Row fog{"new_fog",
                    "Fog",
                    "On: the mod's fog banks and ground mist, lit by lamps and the moon. Costs FPS. "
                    "Changes when you travel to another area.",
                    Widget::Choice,
                    {"fog_banks", nullptr},
                    {{"Game's", {"0", nullptr}}, {"On", {"1", nullptr}}}};
            fog.next_load = true;
            r.push_back(fog);
            Row glow{"moon_glow",
                     "Moon glow",
                     "The moon's glow, haze and rays in the air. Always on while Fog is on.",
                     Widget::Choice,
                     {"moon_shafts", nullptr},
                     {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}};
            r.push_back(glow);
            Row ambient{"new_ambient",
                        "Lighting",
                        "AO: deep corners, wet blood, less shimmer. Bounce: light off walls. Costs FPS.",
                        Widget::Choice,
                        {"ambient_occlusion", "bounce_light"},
                        {{"Game's", {"0", "0"}}, {"AO", {"1", "0"}}, {"AO and bounce", {"1", "1"}}}};
            r.push_back(ambient);
            // Parallax (parallax.h BumpGaps; its own setting since 2026-11-12, the user: parallax
            // "is changing how textures are applied and looks wrong": now only on the textures
            // that carry a real height map).
            Row bricks{"raised_bricks",
                       "Parallax",
                       "Brick walls, stone blocks and roof tiles get real depth in their joints.",
                       Widget::Choice,
                       {"raised_bricks", nullptr},
                       {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}};
            r.push_back(bricks);
            r.push_back({"stone_detail", "Stone detail",
                         "Adds fine grain to nearby masonry. Requires Parallax. Off by default.",
                         Widget::Choice, {"stone_detail", nullptr},
                         {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        }
        r.push_back({"cinematic_look", "Tone mapping",
                     "Deeper blacks and a film curve on the game's colors. 0 is the game's look.",
                     Widget::Number, {"cinematic_look"}, {}, 0, 100, 5, nullptr, "%"});
        // Eye adaptation (cinematic_look.h; the tester, 2026-11-11: "add adaptive eyes control in
        // settings ... where it says filmic"). Live: the tone map's strength (a new tone map
        // permutation the first time it is turned on in a session).
        r.push_back({"eye_adaptation",
                     "Eye adaptation",
                     "On: step from light into a dark place and it starts darker, then your eyes adjust in a couple of seconds (and the other way round).",
                     Widget::Choice,
                     {"eye_adaptation", nullptr},
                     {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        r.push_back({"graphics_upscaler",
                     "Upscaler",
                     "Render smaller, then reconstruct both eyes. FSR 4.1.2: AMD's own, RX 6000 and newer. DLSS 5: experimental (RTX 50, your own file).",
                     Widget::Choice,
                     {"graphics_upscaler"},
                     // FSR 4.1 (2026-10-31): 5, after DLSS 5's 4; offered on AMD cards only
                     // (graphics_fsr41_available, UpscalerChoiceMissing).
                     {{"Off", {"0"}},
                      {"DLSS", {"1"}},
                      {"FSR 4", {"2"}},
                      {"FSR 4.1.2", {"5"}},
                      {"FSR 3.1.5", {"3"}},
                      {"DLSS 5", {"4"}}}});
        r.push_back({"upscale_focus",
                     "Foveated upscale",
                     "Change live with DLSS or FSR active. Quality upscales the widest centre; "
                     "Performance the smallest.",
                     Widget::Choice,
                     {"upscale_focus", nullptr},
                     {{"Off", {"0", nullptr}},
                      {"Quality", {"1", nullptr}},
                      {"Medium", {"2", nullptr}},
                      {"Performance", {"3", nullptr}}}});
        r.push_back({"graphics_fsr4",
                     "FSR",
                     "Choose FSR 4 or FSR 3.1.5 to reconstruct both eyes. Turns DLSS off.",
                     Widget::Choice,
                     {"graphics_fsr4"},
                     {{"Off", {"0"}}, {"FSR 4", {"1"}}, {"FSR 3.1.5", {"2"}}}});
        const std::vector<Option> profiles{
            {"Ultra Performance", {"3"}}, {"Performance", {"0"}}, {"Balanced", {"1"}},
            {"Balanced Plus", {"5"}}, {"Quality", {"2"}}, {"Ultra Quality", {"4"}}};
        r.push_back({"graphics_mode",
                     "Profile",
                     "Render size before upscaling: Ultra Performance 40%, Performance 50%, "
                     "Balanced 58%, Balanced Plus 58% (62% with FSR), Quality 67%, Ultra Quality "
                     "67% (75% with FSR). Balanced Plus and Ultra Quality use DLSS's best model. "
                     "Requires DLSS or FSR; each remembers its profile.",
                     Widget::Choice,
                     {"graphics_mode"},
                     profiles});
        // DLSS 5 (2026-10-27): one setting. On runs the model at full strength on the
        // centre of each eye, then DLSS Super Resolution (dlss5_bridge's default chain); its
        // strengths and profile are fixed (Set below, VrDlssRuntime::Activate).
        {
            Row neural{"graphics_neural",
                       "DLSS 5",
                       "Experimental neural rendering at full strength, then DLSS upscaling. Turns DLSS and FSR off.",
                       Widget::Choice,
                       {"graphics_neural"},
                       {{"Off", {"0"}}, {"On", {"1"}}}};
            neural.restart = true;
            r.push_back(neural);
        }
        r.push_back({"graphics_neural_note",
                     "Status",
                     "An experiment. Needs an RTX 50 GPU and your own NVIDIA DLSS 5 file, added in the launcher.",
                     Widget::ReadOnly,
                     {"graphics_neural_note"}});
        r.push_back({"graphics_neural_mode",
                     "Profile",
                     "Controls render and neural resolution together. Balanced is the default.",
                     Widget::Choice,
                     {"graphics_neural_mode"},
                     {{"Performance", {"0"}}, {"Balanced", {"1"}}}});
        r.push_back({"graphics_intensity",
                     "Enhancement",
                     "Strength of the neural treatment. Zero keeps the original look.",
                     Widget::Number,
                     {"graphics_intensity"},
                     {},
                     0,
                     100,
                     5,
                     nullptr,
                     "%"});
        r.push_back({"graphics_detail",
                     "Preserve detail",
                     "Preserve the structure of the hunter, weapons and architecture.",
                     Widget::Number,
                     {"graphics_detail"},
                     {},
                     0,
                     100,
                     5,
                     nullptr,
                     "%"});
        r.push_back({"graphics_lighting",
                     "Lighting treatment",
                     "Strength of the neural lighting treatment. Requires DLSS 5.",
                     Widget::Number,
                     {"graphics_lighting"},
                     {},
                     0,
                     100,
                     5,
                     nullptr,
                     "%"});
        r.push_back(
            {"body_follow",
             "Tracked posture",
             "Lean keeps the spine's length as you move your head.",
             Widget::Choice,
             {"body_align", "body_posture"},
             {{"Lean", {"1", "lean"}}, {"Legacy shift", {"1", "shift"}}, {"Off", {"0", "lean"}}}});
        r.push_back({"lean_side",
                     "Side lean limit",
                     "How far the hunter leans sideways. More lean lets you move farther "
                     "before he steps.",
                     Widget::Slider,
                     {"body_lean_side_deg", nullptr},
                     {},
                     0,
                     35,
                     1,
                     nullptr,
                     " deg"});
        r.push_back({"lean_response",
                     "Posture smoothing",
                     "Less smoothing follows faster; more softens small movements.",
                     Widget::Slider,
                     {"body_align_ms", nullptr},
                     {},
                     0,
                     500,
                     25,
                     nullptr,
                     " ms"});
        r.push_back({"body_comfort",
                     "Extra clipping protection",
                     "Protect sideways leans and restore the body in stages after a roll or hit.",
                     Widget::Choice,
                     {"body_comfort", nullptr},
                     {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        r.push_back(
            {"holster_mode",
             "Item Access",
             "No Grip disables grip-to-open-menu only; grabbing and holding still work. "
             "No Body disables body slots. Menu button shortcuts remain available.",
             Widget::Choice,
             {"holster_mode", nullptr},
             {{"Grip + Body", {"2", nullptr}}, {"No Grip", {"1", nullptr}}, {"No Body", {"0", nullptr}}}});
        r.push_back({"holster_haptics",
                     "Pouch touch feedback",
                     "A small vibration when your hand finds a pouch.",
                     Widget::Choice,
                     {"holster_haptics", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        r.push_back({"shoulder_vial",
                     "Shoulder vial",
                     "Reach over your right shoulder with the left hand and squeeze the grip to draw a vial.",
                     Widget::Choice,
                     {"shoulder_vial", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        r.push_back({"quick_arc_pick",
                     "Quick item menu",
                     "Fan A (gothic panes) or B (brass): reach toward an item from where the menu opened; pull away to close. Boxes: your fist on an item picks it.",
                     Widget::Choice,
                     {"quick_arc_pick", "quick_fan_style"},
                     {{"Fan A", {"fan", "lancet"}},
                      {"Fan B", {"fan", "brass"}},
                      {"Boxes", {"hover", nullptr}}}});
        r.push_back({"shoulder_switch",
                     "Shoulder weapon switch",
                     "{B} at right shoulder / {Y} at left: tap to switch, hold about 0.4 seconds for unarmed. Tap unarmed to restore the remembered weapon.",
                     Widget::Choice,
                     {"shoulder_switch", nullptr},
                     {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        r.push_back(
            {"health_color",
             "Low-health red edges",
             "A restrained red edge below 30% health. Takes priority over stamina color feedback.",
             Widget::Choice,
             {"health_color", nullptr},
             {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        r.push_back({"health_color_strength",
                     "Health intensity",
                     "Strength of the low-health red edge.",
                     Widget::Slider,
                     {"health_color_strength", nullptr},
                     {},
                     0,
                     100,
                     10,
                     nullptr,
                     "%",
                     0,
                     .01f});
        r.push_back(
            {"stamina_color",
             "Exhaustion desaturation",
             "Briefly soften colors at exhausted stamina, then fade back. Never full grayscale.",
             Widget::Choice,
             {"stamina_color", nullptr},
             {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        r.push_back({"stamina_color_strength",
                     "Stamina intensity",
                     "Strength of the brief exhaustion effect.",
                     Widget::Slider,
                     {"stamina_color_strength", nullptr},
                     {},
                     0,
                     100,
                     10,
                     nullptr,
                     "%",
                     0,
                     .01f});
        // Merged rows (2026-10-30, the user: fewer, clearer rows): each sets the two vr.ini keys of
        // the rows it replaces, which stay defined for vr.ini (and Custom shows any other pair).
        r.push_back({"low_hp_edges", "Low-health edges",
                     "A red edge below 30% health; it takes priority over the exhaustion color.",
                     Widget::Choice, {"health_color", "health_color_strength"},
                     {{"Off", {"0", nullptr}},
                      {"Low", {"1", "0.3"}},
                      {"Medium", {"1", "0.5"}}, // the default
                      {"High", {"1", "0.8"}}}});
        r.push_back({"exhaustion_color", "Exhaustion color",
                     "Colors soften briefly at exhausted stamina, then fade back.",
                     Widget::Choice, {"stamina_color", "stamina_color_strength"},
                     {{"Off", {"0", nullptr}},
                      {"Low", {"1", "0.4"}},
                      {"Medium", {"1", "0.7"}}, // the default
                      {"High", {"1", "1"}}}});
        r.push_back({"health_bars", "Health bars",
                     "Bosses only: the boss's bar near the top. All: also over enemies you hit.",
                     Widget::Choice, {"ui_enemy_hp_bars", "ui_boss_bar"},
                     {{"Off", {"0", "0"}},
                      {"Bosses only", {"0", "1"}}, // the default
                      {"All", {"1", "1"}},
                      {"Enemies only", {"1", "0"}, true}}});
        r.push_back({"ragdoll", "Ragdoll",
                     "An enemy your blade kills goes limp at once, thrown by your swing.",
                     Widget::Choice, {"melee_kill_ragdoll", "melee_ragdoll_impulse"},
                     {{"Off", {"0", nullptr}},
                      {"Limp", {"1", "0"}},
                      {"Light push", {"1", "0.5"}},
                      {"Normal", {"1", "1"}}, // the default
                      {"Strong", {"1", "2"}},
                      {"Strongest", {"1", "3"}}}});
        r.push_back({"two_handed", "Two-handed controls",
                     "In Optimized mode, transform with {turn_click}. Grab with the left trigger. For the Burial Blade and Holy Moonlight Sword, use the left grip instead.",
                     Widget::Choice, {"two_hand_optimized_controls", "two_hand_trigger_hold"},
                     {{"Original", {"0", nullptr}}, // the default
                      {"Optimized, hold", {"1", "1"}},
                      {"Optimized, toggle", {"1", "0"}}}});
        r.push_back({"gun_wrist_reload", "Flick to reload",
                     "Wrist flick: release the trigger and snap the muzzle up (or flick it down sharply), then lower it a little. Off/Original: fire again without a flick.",
                     Widget::Choice, {"gun_wrist_reload", nullptr},
                     {{"Wrist flick", {"1", nullptr}}, {"Off/Original", {"0", nullptr}}}});
        r.push_back({"weighted_weapons", "Weighted weapons",
                     "Weight, gravity and air resistance for rigid weapons. Light softens these effects. Whip forms are excluded.",
                     Widget::Choice, {"weighted_weapons", nullptr},
                     {{"Off", {"0", nullptr}}, {"On (Light)", {"2", nullptr}},
                      {"On (Regular)", {"1", nullptr}}}}); // regular by default
        // vr.ini weapon_wall: defaults to 1 (0.7.0), weapons stopping at the walls and at
        // each other. 2: only at each other, through walls; 0 disables solid weapons.
        r.push_back({"weapon_wall", "Solid weapons",
                     "Stop at walls and each other. Weapons only: just each other.",
                     Widget::Choice, {"weapon_wall", nullptr},
                     {{"Off", {"0", nullptr}},
                      {"On", {"1", nullptr}},
                      {"Weapons only", {"2", nullptr}}}});
        // vr.ini blade_sounds (core/vr/blade_sounds.h; 2026-10-13).
        r.push_back({"blade_sounds", "Blade sounds",
                     "Your weapons ring when they meet; draw one along the other to sharpen it.",
                     Widget::Choice, {"blade_sounds", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        r.push_back({"two_hand_guide", "Grip guide",
                     "Hold the right grip to show where your left hand can grab.",
                     Widget::Choice, {"two_hand_guide", nullptr},
                     {{"On", {"1", nullptr}}, {"Off", {"0", nullptr}}}});
        r.push_back({"two_hand_optimized_controls", "Two-handed optimized controls",
                     "Transform with {turn_click}. Grab with the left trigger and slide with the grips. Grab the Burial Blade and Holy Moonlight Sword with the left grip to keep the trigger free.",
                     Widget::Choice, {"two_hand_optimized_controls", nullptr},
                     {{"Off", {"0", nullptr}}, {"On", {"1", nullptr}}}});
        r.push_back({"two_hand_trigger_hold", "Two-hand attachment",
                     "Optimized controls only. Hold to grab and release to let go. In Toggle mode, press once to grab and again to release.",
                     Widget::Choice, {"two_hand_trigger_hold", nullptr},
                     {{"Hold", {"1", nullptr}}, {"Toggle", {"0", nullptr}}}});
        r.push_back({"two_hand_swing_hum", "Swing feel",
                     "Faint feedback during fast swings with both hands on one weapon.",
                     Widget::Slider, {"two_hand_swing_hum", nullptr}, {},
                     0, 100, 10, nullptr, "%", 0, .01f});
        return r;
    }();
    return rows;
}

inline int RowIndex(const char* id) {
    const auto& rows = Rows();
    for (size_t i = 0; i < rows.size(); ++i) {
        if (std::string{rows[i].id} == id) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

inline const std::vector<Tab>& Tabs() {
    static const std::vector<Tab> tabs = [] {
        const Button controls{"Show VR controls", "See what each control does.",
                              ButtonAction::ShowControls};
        const Button defaults{"Defaults", "Return this page to its defaults.",
                              ButtonAction::Defaults};
        std::vector<Tab> t;
        const Button accept{"ACCEPT", "Save all pending Graphics and DLSS 5 choices together.",
                            ButtonAction::AcceptGraphics};
        const Button restart{"SAVE AND RESTART", "Save graphics settings and restart. Progress since the last autosave may be lost.",
                             ButtonAction::RestartGraphics};
        // The tabs (2026-10-30, the user: the menus had become long and confusing): 9 themes
        // instead of 17; a tab longer than five rows pages by five (Tab::more). Upscaling holds
        // only what needs ACCEPT / SAVE AND RESTART, in one page. Not on the page (vr.ini and the
        // launcher): the posture tuning (side lean, posture smoothing, clipping protection), the
        // pouch and two-handed swing vibrations, and the rows merged into Low-health edges,
        // Exhaustion color, Health bars, Ragdoll, Two-handed controls and Upscaler.
        t.push_back({"You",
                     {"Body", "View"},
                     {RowIndex("height"), RowIndex("height_adjust"), RowIndex("ipd"),
                      RowIndex("body_mode"), RowIndex("cutaway")},
                     // Free camera (core/vr/free_camera.h): the view flies, the hunter stays and
                     // enemies ignore him; Y brings you back (2026-10-30, the user).
                     {"Free camera",
                      "Fly the view; the hunter stays and enemies ignore him. Off: here again, or Y.",
                      ButtonAction::FreeCamera},
                     defaults,
                     // Skip ladder climbs: a comfort choice (2026-11-06).
                     {{{"Comfort", nullptr},
                       {RowIndex("smooth_motion"), RowIndex("body_follow"),
                        RowIndex("ladder_skip"), RowIndex("camera_distance"),
                        RowIndex("camera_tilt")}}},
                     {"Body & view", "Comfort"}});
        t.push_back({"Controls",
                     {"Movement", "Style"},
                     {RowIndex("move_with"), RowIndex("turning"), RowIndex("controls"),
                      RowIndex("stance"), RowIndex("vibration")},
                     controls,
                     defaults,
                     {{{"Aids", "Hands"},
                       {RowIndex("inject"), RowIndex("x_button"), RowIndex("laser"),
                        RowIndex("gun_angle"), RowIndex("grip_adjust")}}},
                     {"Movement & style", "Aids & hands"}});
        t.push_back({"Combat",
                     {"Weapons", "Feel"},
                     {RowIndex("weighted_weapons"), RowIndex("weapon_wall"),
                      RowIndex("blade_sounds"), RowIndex("riposte_style"), RowIndex("ragdoll")},
                     {},
                     defaults,
                     {{{"Two hands", "Guns & enemies"},
                       {RowIndex("two_handed"), RowIndex("two_hand_guide"),
                        RowIndex("gun_wrist_reload"), RowIndex("vr_grab_attacks"),
                        RowIndex("lockon_follow")}}},
                     {"Weapons & feel", "Two hands & guns"}});
        t.push_back({"Items & world",
                     {"Items", "Quick draws"},
                     {RowIndex("holster_mode"), RowIndex("quick_arc_pick"),
                      RowIndex("shoulder_vial"), RowIndex("shoulder_switch"), -1},
                     {},
                     defaults,
                     {{{"World", "Summons"},
                       {RowIndex("vr_interactions"), RowIndex("physical_levers"),
                        RowIndex("lamp_travel"), RowIndex("physical_summon_bell"),
                        RowIndex("doll_respec")}}},
                     {"Items & quick draws", "World & summons"}});
        t.push_back({"HUD & feedback",
                     {"Vitals", "Display"},
                     {RowIndex("hud_vitals"), RowIndex("low_hp"), RowIndex("counters"),
                      RowIndex("hit_flash"), RowIndex("hud_size")},
                     {},
                     defaults,
                     {{{"Color feedback", "Bars & dodge"},
                       {RowIndex("low_hp_edges"), RowIndex("exhaustion_color"),
                        RowIndex("health_bars"), RowIndex("dodge_glow"), -1}}},
                     {"Vitals & display", "Colors & bars"}});
        // Frame overlap needs a restart and stays in vr.ini and the launcher.
        t.push_back({"Picture",
                     {"Image", "Color"},
                     {RowIndex("aa"), RowIndex("lod"), RowIndex("color_contrast"),
                      RowIndex("color_saturation"), RowIndex("color_gamma")},
                     {},
                     defaults,
                     {{{"Rendering", "Shadows"},
                       {RowIndex("foveation"), RowIndex("native_turn_warp"), RowIndex("shadows_far"),
                        RowIndex("shadows_busy"), -1}},
                      // New graphics has five slots. Wetness sits beside Parallax on Film look.
                      {{"Shadows & fog", "Light & stone"},
                       {RowIndex("new_shadows"), RowIndex("new_fog"), RowIndex("moon_glow"),
                        RowIndex("new_ambient"), RowIndex("stone_detail")}},
                      // Film look (2026-11-11, the user's polish list): the grade and the tone
                      // map's highlights, both live. Eye adaptation is exposure, so it sits under
                      // Tone; each header names only the rows below it.
                      {{"Tone", "Depth & wetness"},
                       {RowIndex("cinematic_look"), RowIndex("eye_adaptation"),
                        RowIndex("raised_bricks"), RowIndex("reflections"), -1}}},
                     {"Image & color", "Performance", "New graphics", "Film look"}});
        // Upscaling: pending until ACCEPT, applied by SAVE AND RESTART; one page, never more.
        t.push_back({"Upscaling",
                     {"Headset", "Upscaling"},
                     {RowIndex("graphics_resolution"), RowIndex("graphics_scale"),
                      RowIndex("graphics_upscaler"), RowIndex("graphics_mode"),
                      RowIndex("upscale_focus")},
                     restart,
                     accept});
        // (2026-11-23: Free vials when out joined Survival, so the dodge moved down to the attacks.)
        t.push_back({"Difficulty",
                     {"Survival", "Dodge & attacks"},
                     {RowIndex("hp_bonus"), RowIndex("empty_vial_refill"), RowIndex("iframes"),
                      RowIndex("attack_stamina"), RowIndex("outgoing_damage")},
                     {},
                     defaults});
        // (Allow connections, coop_allow_joins: hidden and off for now, the user, 2026-12-13: "let's
        // hide that and deactivate it for now". Its row stays defined for a later build.)
        t.push_back({"Co-op",
                     {"Friends", nullptr},
                     {RowIndex("friends_coop"), RowIndex("friends_password"), -1, -1, -1},
                     {"Regroup with host", "Guests only. Retry failed travel or move beside your host in this area. Both hunters need clear ground away from other characters.", ButtonAction::Regroup},
                     defaults});
        t.push_back({"Save", {"Soft save", nullptr}, {-1, -1, -1, -1, -1},
                     {"Soft save", "Solo only. Replace your soft save. Using a lantern clears it.", ButtonAction::SoftSave},
                     {"Clear soft save", "Forget this soft save. Your next death returns to the lantern.", ButtonAction::ClearSoftSave}});
        return t;
    }();
    return tabs;
}

// Tabs shown on the page now (the user, 2026-12-13: the Co-op tab, when the game plays offline,
// "should not be there at all"). The emulator's page sets the rule; the launcher shows them all.
inline bool (*g_tab_shown)(const Tab&) = nullptr;
inline bool TabShown(int tab) {
    return tab >= 0 && tab < static_cast<int>(Tabs().size()) &&
           (g_tab_shown == nullptr || g_tab_shown(Tabs()[static_cast<size_t>(tab)]));
}
// A tab's place among the shown ones (the strip's index), and back.
inline int ShownPosition(int tab) {
    int position = 0;
    for (int i = 0; i < tab; ++i) {
        position += TabShown(i) ? 1 : 0;
    }
    return position;
}
inline int TabAtShown(int position) {
    for (int i = 0, p = 0; i < static_cast<int>(Tabs().size()); ++i) {
        if (TabShown(i) && p++ == position) {
            return i;
        }
    }
    return -1;
}

// ---- Values -------------------------------------------------------------------------------------

// Where the values live. The emulator's store applies a Set at once (live) and saves it; Remove
// returns the key to its code default (live) and takes it out of vr.ini.
class Store {
public:
    virtual ~Store() = default;
    virtual std::string ControlName(Thumbs::Control physical) {
        return Thumbs::Label(physical);
    }
    virtual std::string Get(const std::string& key) = 0;
    virtual void Set(const std::string& key, const std::string& value) = 0;
    virtual void SetChoice(const Row& row, const Option& option) {
        for (size_t i = 0; i < row.keys.size(); ++i) {
            if (row.keys[i] != nullptr && option.values[i] != nullptr) {
                Set(row.keys[i], option.values[i]);
            }
        }
    }
    virtual void Remove(const std::string& key) = 0;
    virtual void ResetRow(const Row& row) {
        for (const char* key : row.keys) {
            if (key != nullptr) {
                Remove(key);
            }
        }
    }
};

// Only graphics edits are staged. Existing gameplay/Display settings retain their behavior.
class GraphicsDraftStore final : public Store {
    Store& source;
    std::optional<Graphics::Config> pending;
    Graphics::Config Current() {
        if (pending)
            return *pending;
        return Graphics::Parse(source.Get("graphics_config")).value_or(Graphics::Config{});
    }

public:
    explicit GraphicsDraftStore(Store& s) : source(s) {}
    std::string ControlName(Thumbs::Control physical) override {
        return source.ControlName(physical);
    }
    bool Pending() const {
        return pending && *pending != Graphics::Parse(source.Get("graphics_config")).value_or(Graphics::Config{});
    }
    void Discard() {
        pending.reset();
    }
    bool Accept() {
        if (!Pending()) {
            pending.reset();
            return false;
        }
        source.Set("graphics_config", Graphics::Serialize(*pending));
        pending.reset();
        return true;
    }
    std::string Get(const std::string& key) override {
        if (!key.starts_with("graphics_") || key == "graphics_resolution" ||
            key == "graphics_config" || key == "graphics_status" ||
            key == "graphics_fsr4_available" || key == "graphics_fsr31_available" ||
            key == "graphics_fsr41_available" || key == "graphics_neural_available" ||
            key == "graphics_native_stereo" || key == "graphics_dibr_upscale")
            return source.Get(key);
        const auto c = Current();
        if (key == "graphics_scale")
            return std::to_string(c.scale_percent);
        if (key == "graphics_dlss")
            return c.upscaler == Graphics::Upscaler::Dlss && !c.dlss5 ? "1" : "0";
        if (key == "graphics_fsr4")
            return c.upscaler == Graphics::Upscaler::Fsr4 ? "1" :
                   c.upscaler == Graphics::Upscaler::Fsr31 ? "2" : "0";
        if (key == "graphics_fsr31")
            return c.upscaler == Graphics::Upscaler::Fsr31 ? "1" : "0";
        if (key == "graphics_mode")
            return std::to_string(int(Graphics::IsFsr(c.upscaler) ? c.fsr4 : c.dlss));
        if (key == "graphics_neural")
            return c.upscaler == Graphics::Upscaler::Dlss && c.dlss5 ? "1" : "0";
        if (key == "graphics_upscaler")
            return c.upscaler == Graphics::Upscaler::Dlss    ? (c.dlss5 ? "4" : "1")
                   : c.upscaler == Graphics::Upscaler::Fsr4  ? "2"
                   : c.upscaler == Graphics::Upscaler::Fsr31 ? "3"
                   : c.upscaler == Graphics::Upscaler::Fsr41 ? "5"
                                                             : "0";
        if (key == "graphics_neural_note") {
            // The runtime says why DLSS 5 is greyed (vr_page_runtime.cpp); a store that does not
            // know shows the experiment note.
            const auto note = source.Get(key);
            return note.empty() ? "Experimental" : note;
        }
        if (key == "graphics_neural_mode")
            return std::to_string(int(c.neural));
        if (key == "graphics_intensity")
            return std::to_string(c.intensity);
        if (key == "graphics_detail")
            return std::to_string(c.detail);
        if (key == "graphics_lighting")
            return std::to_string(c.lighting);
        return {};
    }
    void Set(const std::string& key, const std::string& value) override {
        if (!key.starts_with("graphics_")) {
            source.Set(key, value);
            return;
        }
        auto c = Current();
        const int n = std::atoi(value.c_str());
        if (key == "graphics_scale")
            c.scale_percent = std::clamp(n, -50, 50);
        else if (key == "graphics_dlss") {
            if (n) {
                c.upscaler = Graphics::Upscaler::Dlss;
                c.dlss5 = false;
            } else if (c.upscaler == Graphics::Upscaler::Dlss && !c.dlss5)
                c.upscaler = Graphics::Upscaler::Off;
        } else if (key == "graphics_fsr4") {
            if ((n == 1 && source.Get("graphics_fsr4_available") == "0") ||
                (n == 2 && source.Get("graphics_fsr31_available") == "0")) return;
            if (n) {
                c.upscaler = n == 2 ? Graphics::Upscaler::Fsr31 : Graphics::Upscaler::Fsr4;
                c.dlss5 = false;
            } else if (Graphics::IsFsr(c.upscaler))
                c.upscaler = Graphics::Upscaler::Off;
        } else if (key == "graphics_fsr31") {
            if (n) {
                c.upscaler = Graphics::Upscaler::Fsr31;
                c.dlss5 = false;
            } else if (c.upscaler == Graphics::Upscaler::Fsr31)
                c.upscaler = Graphics::Upscaler::Off;
        } else if (key == "graphics_mode") {
            if (c.upscaler == Graphics::Upscaler::Off || c.dlss5)
                return;
            (c.upscaler == Graphics::Upscaler::Dlss ? c.dlss : c.fsr4) =
                Graphics::Profile(std::clamp(n, 0, Graphics::ProfileCount - 1));
        } else if (key == "graphics_neural") {
            // DLSS 5 owns its reconstruction internally; the three menu choices are exclusive.
            if (n) {
                // One setting: the Balanced size the chain was measured at, full strength.
                c.upscaler = Graphics::Upscaler::Dlss;
                Graphics::SetNeuralProfile(c, Graphics::Profile::Balanced);
                c.intensity = c.detail = c.lighting = 100;
            } else if (c.dlss5 && c.upscaler == Graphics::Upscaler::Dlss)
                c.upscaler = Graphics::Upscaler::Off;
            c.dlss5 = n != 0;
        } else if (key == "graphics_upscaler") {
            // The Upscaler row: the DLSS, FSR and DLSS 5 rows' exclusive choices as one.
            switch (n) {
            case 1:
                Set("graphics_dlss", "1");
                return;
            case 2:
                Set("graphics_fsr4", "1");
                return;
            case 3:
                Set("graphics_fsr4", "2");
                return;
            case 4:
                Set("graphics_neural", "1");
                return;
            case 5:
                // AMD cards only: a store that does not say it is available never sets it.
                if (source.Get("graphics_fsr41_available") != "1")
                    return;
                c.upscaler = Graphics::Upscaler::Fsr41;
                c.dlss5 = false;
                break;
            default:
                c.upscaler = Graphics::Upscaler::Off;
                c.dlss5 = false;
                break;
            }
        } else if (key == "graphics_neural_mode")
            Graphics::SetNeuralProfile(c, Graphics::Profile(std::clamp(n, 0, 2)));
        else if (key == "graphics_intensity")
            c.intensity = std::clamp(n, 0, 100);
        else if (key == "graphics_detail")
            c.detail = std::clamp(n, 0, 100);
        else if (key == "graphics_lighting")
            c.lighting = std::clamp(n, 0, 100);
        else
            return;
        pending = c;
    }
    void SetChoice(const Row& row, const Option& option) override {
        if (std::string_view(row.id) == "new_shadows") {
            source.SetChoice(row, option);
        } else {
            Store::SetChoice(row, option);
        }
    }
    void ResetRow(const Row& row) override {
        if (std::string_view(row.id) == "new_shadows") {
            source.ResetRow(row);
        } else {
            Store::ResetRow(row);
        }
    }
    void Remove(const std::string& key) override {
        if (!key.starts_with("graphics_")) {
            source.Remove(key);
            return;
        }
        if (key == "graphics_resolution")
            return;
        if (key == "graphics_mode") {
            auto c = Current();
            c.dlss = c.fsr4 = Graphics::Profile::Balanced;
            pending = c;
        } else if (key == "graphics_neural_mode")
            Set(key, "1");
        else if (key == "graphics_intensity")
            Set(key, "65");
        else if (key == "graphics_detail")
            Set(key, "85");
        else if (key == "graphics_lighting")
            Set(key, "60");
        else
            Set(key, "0");
    }
};
inline bool FogRequiresMoonGlow(const Row& row, Store& store) {
    return std::string_view(row.id) == "moon_glow" && store.Get("fog_banks") == "1";
}
// The Fog row switched off while the area keeps the fog it was loaded with (until you travel to
// another area: core/vr/bloodborne_woods_shadows.cpp FogStateTick), and with it the moon glow,
// whatever this row says: shown so where the row says Off (the 2026-11-21 review). The row stays
// open; the store's fog_banks_loaded is the area's fog, not a setting (a store without it: off).
inline bool AreaFogKeepsMoonGlow(const Row& row, Store& store) {
    return std::string_view(row.id) == "moon_glow" && store.Get("fog_banks") != "1" &&
           store.Get("moon_shafts") != "1" && store.Get("fog_banks_loaded") == "1";
}

inline bool Enabled(const Row& row, Store& store) {
    const std::string_view id = row.id;
    // (With a snap turn chosen it has nothing to do: locked, the saved choice kept for the
    // next time a Smooth speed is picked.)
    if (id == "native_turn_warp")
        return store.Get("native_turn_available") != "0" && store.Get("snap_turn_deg") == "0" &&
               (store.Get("late_warp_motion") != "0" || store.Get("native_turn_motion_forced") == "1");
    if (id == "stone_detail" && store.Get("raised_bricks") == "0")
        return false;
    if (row.widget == Widget::ReadOnly || FogRequiresMoonGlow(row, store))
        return false;
    // A gamepad play style sets it (core/vr/play_style.h): shown, locked. A row of two settings
    // of which the style sets one stays the player's for the other (Turning in gamepad third
    // person: always smooth, the speed theirs; Step offers the choices that agree with the style).
    if (const auto style = PlayStyle::Parse(store.Get("play_style"))) {
        int forced = 0, free = 0;
        for (const char* key : row.keys) {
            if (key != nullptr)
                ++(PlayStyle::IsForced(*style, key) ? forced : free);
        }
        if (forced != 0 && (free == 0 || row.widget != Widget::Choice))
            return false;
    }
    // DIBR: DLSS, FSR 4 and FSR 3.1.5 reconstruct its centre view (graphics_dibr_upscale "1",
    // renderer_vulkan/vr_dibr_upscale.h); DLSS 5 needs native stereo's paired images. Without
    // the DIBR upscaler (VR_DIBR_UPSCALE=0) the saved preference is preserved and DIBR's
    // spatial AA stays accessible.
    if (store.Get("graphics_native_stereo") == "0") {
        if (id == "graphics_scale") return true;
        if (id == "upscale_focus") return false; // native stereo's upscaler only
        const bool upscale = store.Get("graphics_dibr_upscale") == "1";
        if (id == "aa") {
            const auto accepted = Graphics::Parse(store.Get("graphics_config"));
            return !upscale || !accepted || !Graphics::DibrUpscaleSupports(*accepted);
        }
        if (!upscale && id.starts_with("graphics_")) return false;
        if (id == "graphics_neural" || id == "graphics_neural_mode" || id == "graphics_intensity" ||
            id == "graphics_detail" || id == "graphics_lighting")
            return false;
    }
    if (id == "aa") {
        const auto accepted = Graphics::Parse(store.Get("graphics_config"));
        return !accepted || accepted->upscaler == Graphics::Upscaler::Off;
    }
    // A release without FSR 4 or DLSS 5 (their files absent): those choices are greyed. A store
    // that does not know (empty) leaves them on.
    if (id == "graphics_fsr31")
        return store.Get("graphics_fsr31_available") != "0";
    if (id == "graphics_fsr4")
        return store.Get("graphics_fsr4_available") != "0" || store.Get("graphics_fsr31_available") == "1";
    if (id == "graphics_neural")
        return store.Get("graphics_neural_available") != "0";
    // (graphics_upscaler: its unavailable choices are skipped by Step, UpscalerChoiceMissing.)
    // Foveated upscale as Profile: with DLSS (not DLSS 5) or FSR.
    if (id == "graphics_mode" || id == "upscale_focus")
        return store.Get("graphics_dlss") == "1" || store.Get("graphics_fsr4") == "1" ||
               store.Get("graphics_fsr31") == "1" || store.Get("graphics_upscaler") == "5";
    if (id == "graphics_neural_mode" || id == "graphics_intensity" || id == "graphics_detail" ||
        id == "graphics_lighting")
        return store.Get("graphics_neural") == "1";
    return true;
}

inline bool ParseNumber(const std::string& s, double& out) {
    if (s.empty()) {
        return false;
    }
    char* end = nullptr;
    out = std::strtod(s.c_str(), &end);
    return end != nullptr && *end == '\0';
}

inline bool SameValue(const std::string& a, const char* b) {
    if (b == nullptr) {
        return true;
    }
    double x{}, y{};
    if (ParseNumber(a, x) && ParseNumber(b, y)) {
        return std::abs(x - y) < 1e-4 * std::max(1.0, std::abs(y));
    }
    if ((a == "true" && std::string{b} == "1") || (a == "false" && std::string{b} == "0")) {
        return true;
    }
    return a == b;
}

// Move with the right stick (swap_sticks) as the store has it now.
inline bool SticksSwapped(Store& store) {
    const std::string v = store.Get("swap_sticks");
    return v == "1" || v == "true";
}

// Left-handed play as the store has it (core/vr/mirror_world.h Wanted): left_handed=1 with motion
// controls in first person (play_style and first_person unset: motion, first person). The game's
// session decides it once at its start; the words follow the file (the launcher's too).
inline bool PageMirror(Store& store) {
    const std::string left = store.Get("left_handed");
    if (!Mirror::OnWord(left)) {
        return false;
    }
    const std::string style = store.Get("play_style");
    const std::string first = store.Get("first_person");
    // (Stereo: stereo=1 and stereo_mode=2, the defaults; mono and AER are never mirrored.)
    const std::string stereo = store.Get("stereo");
    const std::string mode = store.Get("stereo_mode");
    const std::string ui = store.Get("ui_layer"); // the UI on its own layer (the default)
    return (style.empty() || style == "motion" || style == "0") && !Mirror::ThirdPersonWord(first) &&
           stereo != "0" && stereo != "false" && (mode.empty() || mode == "2") &&
           (ui.empty() || ui == "1");
}

// The rows whose help speaks of your hands and body ("{B} at right shoulder"): left-handed play
// trades their left and right (core/vr/mirror_world.h SideWords; their buttons' names come mirrored
// from Expand). Every other row keeps its words (a gamepad's, the game's own).
inline bool SidedRow(const Row& row) {
    constexpr std::array<std::string_view, 7> Ids{
        "move_with",      "shoulder_vial",
        "shoulder_switch", "two_handed",
        "two_hand_guide", "two_hand_optimized_controls",
        "two_hand_trigger_hold",
    };
    return row.id != nullptr &&
           std::find(Ids.begin(), Ids.end(), std::string_view{row.id}) != Ids.end();
}

// The layout the store has now (left_scheme, the control style, Move with, the vial), for the
// scheme table (core/vr/thumb_layout.h Entries).
inline VR::Thumbs::Layout PageLayout(Store& store) {
    VR::Thumbs::Layout l{};
    double scheme{};
    l.left_scheme = ParseNumber(store.Get("left_scheme"), scheme) ? static_cast<int>(scheme) : 2;
    l.classic = store.Get("controls") == "classic";
    l.swap = SticksSwapped(store);
    l.mirror = PageMirror(store);
    const std::string inject = store.Get("inject");
    l.inject = inject != "0" && inject != "false";
    return l;
}

// "{entry:<id>}": the controls the scheme table binds to that entry in the current layout ("A+B"
// for a chord, "hold X + Y" for a combo), so a row names what the table says.
inline std::string ExpandEntries(std::string text, Store& store) {
    static constexpr std::string_view Open = "{entry:";
    size_t at = text.find(Open);
    if (at == std::string::npos) {
        return text;
    }
    const VR::Thumbs::Layout layout = PageLayout(store);
    while (at != std::string::npos) {
        const size_t close = text.find('}', at);
        if (close == std::string::npos) {
            break;
        }
        const std::string id = text.substr(at + Open.size(), close - at - Open.size());
        const VR::Thumbs::Bound b = VR::Thumbs::Find(layout, id);
        std::string what = "?";
        if (b.first != VR::Thumbs::Control::None) {
            what = store.ControlName(b.first);
            if (b.second != VR::Thumbs::Control::None) {
                const bool chord = b.entry.how == VR::Thumbs::How::Chord;
                what = chord ? VR::Thumbs::Chord(what, store.ControlName(b.second))
                             : "hold " + what + " + " + store.ControlName(b.second);
            }
        }
        text.replace(at, close + 1 - at, what);
        at = text.find(Open, at + what.size());
    }
    return text;
}

// A row's label and help line with the controls of the current layout: "{turn}" and "{A}" name
// the stick and buttons the player presses (core/vr/thumb_layout.h Expand), "{entry:<id>}" the
// controls of a scheme-table entry, so Move with and the scheme rename them at once.
inline std::string RowLabel(const Row& row, Store& store) {
    return VR::Thumbs::Expand(
        ExpandEntries(row.label != nullptr ? row.label : "", store), SticksSwapped(store),
        [&](Thumbs::Control physical) { return store.ControlName(physical); }, PageMirror(store));
}
inline std::string RowHelp(const Row& row, Store& store) {
    std::string help = row.help != nullptr ? row.help : "";
    // (A row made on the spot has no id: tests, a caller's own line.)
    const std::string_view id = row.id != nullptr ? row.id : "";
    if (id == "upscale_focus" && store.Get("upscale_focus_live_path") == "0")
        help = "Your choice is saved. Live preview needs native stereo with whole-frame DLSS or FSR active.";
    if (id == "stone_detail" && store.Get("raised_bricks") == "0")
        help = "Enable Parallax under Film look to use Stone detail. Your preference is saved.";
    if (id == "native_turn_warp" && !Enabled(row, store)) {
        if (store.Get("native_turn_available") == "0")
            help = "Unavailable in this session. Requires native stereo with unmirrored eyes.";
        else if (store.Get("late_warp_motion") == "0" && store.Get("native_turn_motion_forced") != "1")
            help = "Enable Smooth motion in You > Comfort to use smooth stick turning.";
        else
            help = "Works with smooth turning only. Choose a Smooth speed under Turning to use it.";
    }
    if (id == "foveation") {
        const auto feedback = store.Get("foveation_feedback");
        if (!feedback.empty()) help += " " + feedback;
    }
    // Distant detail: live when the LOD patch reads its bias from a slot (memory_patcher), else
    // saved for the next start (store key lod_bias_live: "0" only when it cannot be live).
    if (const auto at = help.find("{lod_apply}"); at != std::string::npos) {
        help.replace(at, 11, store.Get("lod_bias_live") == "0" ? "Applies at the next start."
                                                                : "Applies at once.");
    }
    if (SidedRow(row) && PageMirror(store)) {
        help = Mirror::SideWords(help); // left-handed play: your sides
    }
    return VR::Thumbs::Expand(
        ExpandEntries(help, store), SticksSwapped(store),
        [&](Thumbs::Control physical) { return store.ControlName(physical); }, PageMirror(store));
}

// A Choice row's current option (-1: a value the page does not offer, "Custom").
inline int CurrentOption(const Row& row, Store& store) {
    std::array<std::string, 2> now{};
    const auto style = PlayStyle::Parse(store.Get("play_style"));
    for (int k = 0; k < 2; ++k) {
        if (row.keys[k] != nullptr) {
            now[k] = store.Get(row.keys[k]);
            // (What a gamepad play style sets is what plays, whatever the file holds.)
            if (const auto forced = style ? PlayStyle::ForcedValue(*style, row.keys[k])
                                          : std::nullopt) {
                now[k] = std::string(*forced);
            }
        }
    }
    // Turning: a snap angle above 0 is a snap option whatever the smooth speed.
    for (size_t i = 0; i < row.options.size(); ++i) {
        const Option& o = row.options[i];
        bool match = SameValue(now[0], o.values[0]);
        if (match && row.keys[1] != nullptr && o.values[1] != nullptr) {
            match = SameValue(now[1], o.values[1]);
        }
        if (match) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// The small slider box has room for a sign and two digits. Units go in the help.
inline std::string SliderText(const Row& row, int n) {
    return (row.signed_value && n > 0 ? "+" : "") + std::to_string(n);
}

inline int CurrentNumber(const Row& row, Store& store) {
    double v{};
    if (!ParseNumber(store.Get(row.keys[0]), v)) {
        return 0;
    }
    if (row.widget == Widget::Slider) {
        return std::clamp(static_cast<int>(std::lround(v / row.ini_scale)), row.min, row.max);
    }
    return static_cast<int>(std::lround(v));
}

inline std::string FormatIni(double v) {
    if (std::abs(v - std::round(v)) < 1e-6) {
        return std::to_string(static_cast<long long>(std::llround(v)));
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.4g", v);
    return buffer;
}

// A Number row's text for `n`: its `zero_text` for 0 when it has one, else the number and the unit
// ("+3 cm" with signed_value).
inline std::string NumberText(const Row& row, int n) {
    if (n == 0 && row.zero_text != nullptr) {
        return row.zero_text;
    }
    return (row.signed_value && n > 0 ? "+" : "") + std::to_string(n) + row.unit;
}

inline std::string ValueText(const Row& row, Store& store) {
    if (FogRequiresMoonGlow(row, store))
        return CardTier::MoonGlowRequired;
    if (AreaFogKeepsMoonGlow(row, store))
        return CardTier::MoonGlowUntilTravel;
    switch (row.widget) {
    case Widget::Action:
        return {};
    case Widget::ReadOnly:
        return store.Get(row.keys[0]);
    case Widget::Text: {
        const std::string v = store.Get(row.keys[0]);
        return v.empty() ? std::string{row.zero_text != nullptr ? row.zero_text : ""} : v;
    }
    case Widget::Choice: {
        const int o = CurrentOption(row, store);
        if (o < 0) {
            return "Custom";
        }
        // Left-handed play: Move with names your thumb, the controllers having traded hands.
        if (row.id != nullptr && std::string_view{row.id} == "move_with" && PageMirror(store)) {
            return Mirror::SideWords(row.options[static_cast<size_t>(o)].text);
        }
        return row.options[static_cast<size_t>(o)].text;
    }
    case Widget::Slider:
        return SliderText(row, CurrentNumber(row, store));
    case Widget::Number:
        return NumberText(row, CurrentNumber(row, store));
    }
    return {};
}

// What one change did (for the log and the tests).
struct Change {
    std::string row;
    std::string text;                                   // the new value as shown
    std::vector<std::pair<std::string, std::string>> set; // key, value
    std::vector<std::string> removed;
    bool restart{false};
    bool placeholder{false};
    bool next_load{false}; // at the next load of an area (Row::next_load)
};

// Steps `row` by `delta` (Choice: the next / previous option, wrapping like the game's combo boxes;
// Slider / Number: by `step`, clamped; a Number with a `zero_text` starts at `first` from 0 and
// goes back to 0 below its range). Applies through the store. A Choice steps through its offered
// options only: an ini_only one is skipped.
// The Upscaler row's choices this release or mode cannot run: FSR 4 / FSR 3.1.5 without their
// files, DLSS 5 without its file or in DIBR (it needs native stereo's paired images), FSR 4.1
// unless the store says it is available (its files and an AMD card).
inline bool UpscalerChoiceMissing(const Row& row, const Option& option, Store& store) {
    if (std::string_view(row.id) != "graphics_upscaler" || option.values[0] == nullptr)
        return false;
    const std::string_view v = option.values[0];
    return (v == "2" && store.Get("graphics_fsr4_available") == "0") ||
           (v == "3" && store.Get("graphics_fsr31_available") == "0") ||
           (v == "4" && (store.Get("graphics_neural_available") == "0" ||
                         store.Get("graphics_native_stereo") == "0")) ||
           (v == "5" && store.Get("graphics_fsr41_available") != "1");
}

inline Change Step(const Row& row, Store& store, int delta) {
    Change c{row.id, {}, {}, {}, row.restart, row.placeholder, row.next_load};
    if (delta == 0 || !Enabled(row, store)) {
        c.text = ValueText(row, store);
        return c;
    }
    switch (row.widget) {
    case Widget::Action:
    case Widget::ReadOnly:
    case Widget::Text:
        break;
    case Widget::Choice: {
        std::vector<int> offered;
        for (size_t i = 0; i < row.options.size(); ++i) {
            const auto& option = row.options[i];
            const bool missing_fsr = (std::string_view(row.id) == "graphics_fsr4" &&
                ((SameValue("1", option.values[0]) && store.Get("graphics_fsr4_available") == "0") ||
                 (SameValue("2", option.values[0]) && store.Get("graphics_fsr31_available") == "0"))) ||
                UpscalerChoiceMissing(row, option, store);
            // A choice that sets a setting otherwise than the play style does is not offered.
            bool against_style = false;
            if (const auto style = PlayStyle::Parse(store.Get("play_style"))) {
                for (int k = 0; k < 2; ++k) {
                    if (row.keys[k] == nullptr || option.values[k] == nullptr)
                        continue;
                    const auto forced = PlayStyle::ForcedValue(*style, row.keys[k]);
                    against_style |= forced && !SameValue(std::string(*forced), option.values[k]);
                }
            }
            if (!option.ini_only && !missing_fsr && !against_style) {
                offered.push_back(static_cast<int>(i));
            }
        }
        const int count = static_cast<int>(offered.size());
        if (count == 0) {
            c.text = ValueText(row, store);
            break;
        }
        const int now = CurrentOption(row, store);
        int p = -1; // the current option's place among the offered ones
        for (int i = 0; i < count; ++i) {
            if (offered[static_cast<size_t>(i)] == now) {
                p = i;
            }
        }
        p = p < 0 ? (delta > 0 ? 0 : count - 1) : ((p + delta) % count + count) % count;
        const Option& opt = row.options[static_cast<size_t>(offered[static_cast<size_t>(p)])];
        // Water applies live. Only changing the wet-streets half of Wetness needs a restart.
        if (std::string_view(row.id) == "reflections")
            c.restart = !SameValue(store.Get("wet_streets"), opt.values[1]);
        store.SetChoice(row, opt);
        const auto style = PlayStyle::Parse(store.Get("play_style"));
        for (int k = 0; k < 2; ++k) {
            // (Never what the play style sets: that stays the player's own value in the file.)
            if (row.keys[k] != nullptr && opt.values[k] != nullptr &&
                !(style && PlayStyle::IsForced(*style, row.keys[k]))) {
                c.set.emplace_back(row.keys[k], opt.values[k]);
            }
        }
        c.text = opt.text;
        break;
    }
    case Widget::Slider: {
        const int now = CurrentNumber(row, store);
        const int next = std::clamp(now + delta * row.step, row.min, row.max);
        const std::string v = FormatIni(next * static_cast<double>(row.ini_scale));
        store.Set(row.keys[0], v);
        c.set.emplace_back(row.keys[0], v);
        c.text = SliderText(row, next);
        break;
    }
    case Widget::Number: {
        const int now = CurrentNumber(row, store);
        int next = now + delta * row.step;
        // A value off the row's grid (an exact one from vr.ini or the launcher's panel fit, e.g.
        // Scaling -23%): the first step lands on the grid in its direction (-23: right -20, left
        // -30), the next ones along it.
        if (const int step = std::max(row.step, 1), off = ((now - row.min) % step + step) % step;
            off != 0 && delta != 0) {
            next = now - off + (delta > 0 ? delta : delta + 1) * step;
        }
        if (row.zero_text == nullptr) {
            // 0 is a value like any other (Adjust height): the range clamps.
            next = std::clamp(next, row.min, row.max);
        } else if (now == 0) {
            next = row.first; // from "Headset" (World size)
        } else if (next < row.min) {
            next = 0; // below the range: back to "Headset"
        } else if (next > row.max) {
            next = std::clamp(next, row.min, row.max);
        }
        const std::string v = std::to_string(next);
        store.Set(row.keys[0], v);
        c.set.emplace_back(row.keys[0], v);
        c.text = NumberText(row, next);
        break;
    }
    }
    return c;
}

// Slider: set by a fraction 0..1 of the bar (pointer drag).
inline Change SetFraction(const Row& row, Store& store, float fraction) {
    Change c{row.id, {}, {}, {}, row.restart, row.placeholder, row.next_load};
    const int value = std::clamp(
        static_cast<int>(std::lround(row.min + std::clamp(fraction, 0.0f, 1.0f) * (row.max - row.min))),
        row.min, row.max);
    if (value == CurrentNumber(row, store)) {
        c.text = SliderText(row, value);
        return c;
    }
    const std::string v = FormatIni(value * static_cast<double>(row.ini_scale));
    store.Set(row.keys[0], v);
    c.set.emplace_back(row.keys[0], v);
    c.text = SliderText(row, value);
    return c;
}

// Defaults: every key of the tab's enabled rows goes back to its code default (removed from vr.ini;
// General: As the hunter, 0 cm).
inline Change Defaults(const Tab& tab, Store& store) {
    Change c{std::string{"defaults:"} + tab.name, "Defaults", {}, {}, false, false};
    // Snapshot enabled rows first: resetting a provider changes the enabled state
    // of dependent profile rows. Defaults must not depend on row order.
    std::vector<int> enabled;
    for (const int r : tab.AllRows()) { // every page's
        const Row& row = Rows()[static_cast<size_t>(r)];
        // A full Picture reset also restores the Moon glow preference hidden by Fog, and takes
        // a locked Smooth stick turning choice back to Off (else a saved On would wake up the
        // next time a Smooth speed is picked, after a reset).
        const std::string_view id = row.id;
        if (id == "moon_glow" || id == "native_turn_warp" || id == "stone_detail" ||
            Enabled(row, store))
            enabled.push_back(r);
    }
    for (const int r : enabled) {
        const Row& row = Rows()[static_cast<size_t>(r)];
        store.ResetRow(row);
        for (const char* key : row.keys) {
            if (key != nullptr) {
                c.removed.emplace_back(key);
                c.restart = c.restart || row.restart;
            }
        }
    }
    return c;
}

// ---- Navigation ---------------------------------------------------------------------------------

enum class Dir : unsigned char { Up, Down, Left, Right };

// ---- The pace of a held button (the presenter, every input frame) ----------------------------
//
// The stick's: a step at the push, then, held, a repeat after 0.4 s about 8 a second. The
// triggers' value steps use it as it is; the grips' tab steps only take the press (`repeat`
// false). The latches before it (the presenter's press / release thresholds) debounce the analog
// value as the stick's arm / fire thresholds do.
inline constexpr float RepeatDelayS = 0.4f;
inline constexpr float RepeatIntervalS = 0.12f;

struct PressRepeat {
    bool down{false};
    bool blocked{false}; // held through something else (the pointer's click): waits for a release
    float hold{0.0f};
    float next{RepeatDelayS};
    // One input frame: true at the press and, held (`repeat`), at each repeat.
    bool Step(bool pressed, float dt, bool repeat = true) {
        if (!pressed) {
            down = blocked = false;
            return false;
        }
        if (blocked) {
            return false;
        }
        if (!down) {
            down = true;
            hold = 0.0f;
            next = RepeatDelayS;
            return true;
        }
        if (!repeat) {
            return false;
        }
        hold += std::max(dt, 0.0f);
        if (hold >= next) {
            next = hold + RepeatIntervalS;
            return true;
        }
        return false;
    }
    // The button acts elsewhere this frame (the pointing trigger clicks): no step from this press.
    void Block(bool pressed) {
        down = pressed;
        blocked = pressed;
    }
};

// What the pointer is on (the right controller's ray on the page).
enum class Target : unsigned char {
    None,
    Page,       // on the page, not on anything that reacts
    Tab,        // index = tab
    TabPrev,    // the left grip's badge (LG)
    TabNext,    // the right grip's badge (RG)
    Row,        // index = slot: the row's label or value
    RowLeft,    // index = slot: its ◄
    RowRight,   // index = slot: its ►
    SliderBar,  // index = slot
    ButtonLeft,
    ButtonRight,
    PageTab,    // index = a page in the tab's sub-tab strip
};

struct Hover {
    Target target{Target::None};
    int index{-1};
    bool operator==(const Hover&) const = default;
};

// What the page asks of its owner.
// EditText: A (or the pointer) on a text row: the owner opens the keyboard for it (TextRow()).
enum class Action : unsigned char { None, Close, ShowControls, RestartGraphics, SoftSave, ClearSoftSave, Regroup, FreeCamera, EditText };

struct State {
    int tab{0};
    int page{0};             // the tab's page shown (Tab::Pages(); its sub-tab strip picks it)
    int focus{0};            // 0..4 a row slot of that page, FocusLeftButton / FocusRightButton,
                             // FocusStrip
    bool confirm{false};     // the Defaults question is up (the buttons read YES / NO)
    bool confirm_restart{false};
    int confirm_yes{0};      // 1 = YES selected (NO is preselected, as in the game)
    Hover hover{};
    int dragging{-1};        // the slot whose slider the trigger drags
    // A one-off help line from the owner, until the next move or change.
    std::string notice;
};

class Model {
public:
    using Log = std::function<void(const std::string&)>;

    explicit Model(Store& store_, Log log_ = {}) : store{store_}, log{std::move(log_)} {}

    const State& GetState() const {
        return state;
    }
    const Tab& CurrentTab() const {
        return Tabs()[static_cast<size_t>(state.tab)];
    }
    // The row in a slot of the current tab's page shown (nullptr when empty).
    const Row* RowAt(int slot) const {
        return RowAtPage(state.page, slot);
    }
    const Row* RowAtPage(int page, int slot) const {
        if (slot < 0 || slot >= Slots || page < 0 || page >= CurrentTab().Pages()) {
            return nullptr;
        }
        const int r = CurrentTab().RowsOf(page)[static_cast<size_t>(slot)];
        return r >= 0 ? &Rows()[static_cast<size_t>(r)] : nullptr;
    }
    bool HasButton(int focus) const {
        if (state.confirm) {
            return focus == FocusLeftButton || focus == FocusRightButton;
        }
        const Tab& t = CurrentTab();
        return focus == FocusLeftButton    ? t.left.label != nullptr
               : focus == FocusRightButton ? t.right.label != nullptr
                                           : false;
    }
    bool Focusable(int focus) const {
        if (focus == FocusStrip) {
            return CurrentTab().Pages() > 1 && !state.confirm;
        }
        return focus < Slots ? FocusableAt(state.page, focus) : HasButton(focus);
    }
    bool FocusableAt(int page, int slot) const {
        const Row* row = RowAtPage(page, slot);
        return row != nullptr && Enabled(*row, store);
    }

    // Opening: the first tab, its sub-tab strip when it has pages, else its first row (as the
    // game's pages open on their first row).
    void Reset() {
        store.Discard();
        state = State{};
        state.focus = FirstFocus();
    }

    // Changes made since the last call (the owner logs them, the tests check them).
    std::vector<Change> TakeChanges() {
        std::vector<Change> out;
        out.swap(changes);
        return out;
    }
    // Something on the page changed (the owner redraws).
    bool TakeDirty() {
        const bool d = dirty;
        dirty = false;
        return d;
    }
    void MarkDirty() {
        dirty = true;
    }

    // A help line shown until the next move or change.
    void SetNotice(const std::string& text) {
        state.notice = text;
        dirty = true;
    }

    Action Move(Dir dir) {
        if (!state.notice.empty()) {
            state.notice.clear();
            dirty = true;
        }
        if (state.confirm) {
            if (dir == Dir::Left || dir == Dir::Right) {
                state.confirm_yes = 1 - state.confirm_yes;
                dirty = true;
            }
            return Action::None;
        }
        if (dir == Dir::Up || dir == Dir::Down) {
            const int step = dir == Dir::Down ? 1 : -1;
            // The order: the sub-tab strip (a tab with pages), the page's slots 0..4, then the
            // button row (left, else right); it wraps. Pages change only on the strip (2026-10-30,
            // the user: a strip, flicked left / right, not down past the last row).
            std::vector<int> order;
            if (Focusable(FocusStrip)) {
                order.push_back(FocusStrip);
            }
            for (int s = 0; s < Slots; ++s) {
                if (Focusable(s)) {
                    order.push_back(s);
                }
            }
            const bool on_buttons = state.focus == FocusLeftButton || state.focus == FocusRightButton;
            const int button = Focusable(FocusLeftButton) ? FocusLeftButton : FocusRightButton;
            if (Focusable(button)) {
                order.push_back(on_buttons ? state.focus : button);
            }
            if (order.empty()) {
                return Action::None;
            }
            auto it = std::find(order.begin(), order.end(), state.focus);
            int i = it == order.end() ? 0 : static_cast<int>(it - order.begin());
            i = ((i + step) % static_cast<int>(order.size()) + static_cast<int>(order.size())) %
                static_cast<int>(order.size());
            if (order[static_cast<size_t>(i)] != state.focus) {
                state.focus = order[static_cast<size_t>(i)];
                dirty = true;
            }
            return Action::None;
        }
        // On the strip: left / right (and the triggers) pick the page.
        if (state.focus == FocusStrip) {
            PageTo(state.page + (dir == Dir::Right ? 1 : -1));
            return Action::None;
        }
        const int delta = dir == Dir::Right ? 1 : -1;
        if (state.focus == FocusLeftButton || state.focus == FocusRightButton) {
            const int other = state.focus == FocusLeftButton ? FocusRightButton : FocusLeftButton;
            if (Focusable(other) && ((delta > 0) == (other == FocusRightButton))) {
                state.focus = other;
                dirty = true;
            }
            return Action::None;
        }
        if (const Row* row = RowAt(state.focus)) {
            Apply(Step(*row, store, delta));
        }
        return Action::None;
    }

    // A trigger: the highlighted row's next (+1, the right trigger) or previous value, exactly as
    // the stick pushed right / left (on the button row: the other button; in the Defaults
    // question: YES / NO).
    Action Value(int delta) {
        return delta == 0 ? Action::None : Move(delta > 0 ? Dir::Right : Dir::Left);
    }

    Action Confirm() {
        const auto button = state.focus == FocusLeftButton    ? CurrentTab().left.action
                            : state.focus == FocusRightButton ? CurrentTab().right.action
                                                              : ButtonAction::None;
        // The runtime replaces the notice only when it accepts a new request.
        if (!state.notice.empty() && (state.confirm || button != ButtonAction::Regroup)) {
            state.notice.clear();
            dirty = true;
        }
        if (state.confirm) {
            const bool yes = state.confirm_yes == 1;
            state.confirm = false;
            state.focus = FocusRightButton;
            dirty = true;
            if (yes && state.confirm_restart) {
                state.confirm_restart = false;
                store.Accept();
                return Action::RestartGraphics;
            }
            if (yes) {
                Apply(Defaults(CurrentTab(), store));
            } else if (log) {
                log("VR page: Defaults: NO (nothing changed)");
            }
            return Action::None;
        }
        if (state.focus == FocusLeftButton || state.focus == FocusRightButton) {
            switch (button) {
            case ButtonAction::Regroup:
                return Action::Regroup;
            case ButtonAction::SoftSave:
                return Action::SoftSave;
            case ButtonAction::ClearSoftSave:
                return Action::ClearSoftSave;
            case ButtonAction::FreeCamera:
                // It flies with the VR controllers' sticks and Y brings you back: not in a gamepad
                // play style (core/vr/play_style.h), where nothing would steer it or end it.
                if (const auto style = PlayStyle::Parse(store.Get("play_style"));
                    style && *style != PlayStyle::Style::Motion) {
                    SetNotice("The free camera flies with the motion controllers: not in a "
                              "gamepad play style.");
                    return Action::None;
                }
                return Action::FreeCamera;
            case ButtonAction::ShowControls:
                return Action::ShowControls;
            case ButtonAction::RestartGraphics:
                state.confirm = true;
                state.confirm_restart = true;
                state.confirm_yes = 0;
                dirty = true;
                return Action::None;
            case ButtonAction::Defaults:
                state.confirm_restart = false;
                state.confirm = true;
                state.confirm_yes = 0;
                dirty = true;
                return Action::None;
            case ButtonAction::AcceptGraphics:
                if (store.Accept()) {
                    if (log)
                        log("VR page: graphics preferences accepted.");
                    SetNotice("Graphics saved. Upscaler and resolution changes take effect after SAVE AND RESTART.");
                } else
                    SetNotice("No pending graphics changes.");
                return Action::None;
            case ButtonAction::None:
                return Action::None;
            }
        }
        // A on a text row: its keyboard. On any other row: nothing (left / right change it).
        if (const Row* row = RowAt(state.focus);
            row != nullptr && row->widget == Widget::Text && Enabled(*row, store)) {
            return Action::EditText;
        }
        return Action::None;
    }

    // The text row the keyboard is for (the selected one), or nullptr.
    const Row* TextRow() const {
        const Row* row = RowAt(state.focus);
        return row != nullptr && row->widget == Widget::Text ? row : nullptr;
    }
    // The keyboard's Done on a text row: its new value, applied and saved through the store.
    void SetText(const Row& row, const std::string& value) {
        Change c{row.id, {}, {}, {}, row.restart, row.placeholder, row.next_load};
        store.Set(row.keys[0], value);
        c.set.emplace_back(row.keys[0], value);
        c.text = ValueText(row, store);
        Apply(std::move(c));
    }

    // B: closes the Defaults question, else the page.
    Action Back() {
        if (state.confirm) {
            state.confirm = false;
            state.focus = FocusRightButton;
            dirty = true;
            return Action::None;
        }
        store.Discard();
        return Action::Close;
    }

    // The tab's page `page` (wrapping; the sub-tab strip). The strip keeps the selection while it
    // has it; else the new page's first row is selected.
    void PageTo(int page) {
        const int pages = CurrentTab().Pages();
        if (pages <= 1 || state.confirm) {
            return;
        }
        page = ((page % pages) + pages) % pages;
        if (page == state.page) {
            return;
        }
        state.page = page;
        state.dragging = -1;
        if (state.focus != FocusStrip) {
            state.focus = FirstRowFocus();
        }
        dirty = true;
    }
    void PageStep(int delta) {
        PageTo(state.page + delta);
    }

    void TabStep(int delta) {
        const int count = static_cast<int>(Tabs().size());
        int tab = state.tab;
        for (int k = 0; k < count; ++k) { // (past the tabs not shown now)
            tab = ((tab + delta) % count + count) % count;
            if (TabShown(tab)) {
                break;
            }
        }
        SetTab(tab);
    }
    void SetTab(int tab) {
        if (tab == state.tab || tab < 0 ||
            tab >= static_cast<int>(Tabs().size()) || !TabShown(tab)) {
            return;
        }
        state.tab = tab;
        state.page = 0;
        state.notice.clear();
        state.confirm = false;
        state.focus = FirstFocus();
        state.dragging = -1;
        dirty = true;
    }

    // ---- The pointer ----
    void SetHover(Hover h) {
        if (h != state.hover) {
            state.hover = h;
            // Hovering moves the selection glow (rows and buttons).
            if (h.target == Target::Row || h.target == Target::RowLeft ||
                h.target == Target::RowRight || h.target == Target::SliderBar) {
                if (Focusable(h.index) && !state.confirm) {
                    state.focus = h.index;
                }
            } else if (h.target == Target::PageTab && Focusable(FocusStrip)) {
                state.focus = FocusStrip;
            } else if (h.target == Target::ButtonLeft && Focusable(FocusLeftButton)) {
                state.focus = FocusLeftButton;
                state.confirm_yes = 1;
            } else if (h.target == Target::ButtonRight && Focusable(FocusRightButton)) {
                state.focus = FocusRightButton;
                state.confirm_yes = 0;
            }
            dirty = true;
        }
    }
    // The trigger pressed with the ray on the page (`fraction`: along a slider's bar).
    Action Click(float fraction = 0.0f) {
        const Hover h = state.hover;
        // Button clicks go through Confirm(), just like gamepad presses.
        if (!state.notice.empty() && h.target != Target::ButtonLeft && h.target != Target::ButtonRight) {
            state.notice.clear();
            dirty = true;
        }
        switch (h.target) {
        case Target::Tab:
            SetTab(TabAtShown(h.index)); // (the strip has the shown tabs only)
            return Action::None;
        case Target::TabPrev:
            TabStep(-1);
            return Action::None;
        case Target::TabNext:
            TabStep(1);
            return Action::None;
        case Target::PageTab:
            if (!state.confirm) {
                state.focus = FocusStrip;
                PageTo(h.index);
                dirty = true;
            }
            return Action::None;
        case Target::RowLeft:
        case Target::RowRight:
            if (const Row* row = RowAt(h.index);
                row != nullptr && !state.confirm && Enabled(*row, store)) {
                state.focus = h.index;
                Apply(Step(*row, store, h.target == Target::RowRight ? 1 : -1));
            }
            return Action::None;
        case Target::Row:
            if (const Row* row = RowAt(h.index);
                row != nullptr && !state.confirm && Enabled(*row, store)) {
                state.focus = h.index;
                if (row->widget == Widget::Choice) {
                    Apply(Step(*row, store, 1));
                } else if (row->widget == Widget::Text) {
                    return Action::EditText;
                }
            }
            return Action::None;
        case Target::SliderBar:
            if (const Row* row = RowAt(h.index);
                row != nullptr && !state.confirm && Enabled(*row, store)) {
                state.focus = h.index;
                state.dragging = h.index;
                Apply(SetFraction(*row, store, fraction));
            }
            return Action::None;
        case Target::ButtonLeft:
        case Target::ButtonRight:
            if (state.confirm) {
                state.confirm_yes = h.target == Target::ButtonLeft ? 1 : 0;
            } else {
                state.focus = h.target == Target::ButtonLeft ? FocusLeftButton : FocusRightButton;
            }
            return Confirm();
        default:
            return Action::None;
        }
    }
    // The trigger held after a click on a slider's bar.
    void Drag(float fraction) {
        if (state.dragging < 0) {
            return;
        }
        if (const Row* row = RowAt(state.dragging)) {
            Apply(SetFraction(*row, store, fraction));
        }
    }
    void Release() {
        state.dragging = -1;
    }

    bool GraphicsPending() const {
        return store.Pending();
    }
    void DiscardGraphics() {
        store.Discard();
        dirty = true;
    }

    Store& GetStore() {
        return store;
    }

private:
    // Opening the page and changing tab: a tab with pages selects its sub-tab strip, so left /
    // right pick the page at once (2026-10-30, the user); else the first row.
    int FirstFocus() const {
        return Focusable(FocusStrip) ? FocusStrip : FirstRowFocus();
    }
    int FirstRowFocus() const {
        for (int s = 0; s < Slots; ++s) {
            if (Focusable(s)) {
                return s;
            }
        }
        return Focusable(FocusLeftButton) ? FocusLeftButton : FocusRightButton;
    }

    void Apply(Change c) {
        if (c.set.empty() && c.removed.empty()) {
            return;
        }
        dirty = true;
        if (log) {
            std::string what;
            for (const auto& [k, v] : c.set) {
                what += (what.empty() ? "" : ", ") + k + "=" + v;
            }
            for (const auto& k : c.removed) {
                what += (what.empty() ? "" : ", ") + k + " (default)";
            }
            log("VR page: " + c.row + " = " + c.text + " (" + what + ")" +
                ((std::any_of(c.set.begin(), c.set.end(),
                              [](const auto& kv) { return kv.first.starts_with("graphics_"); }) ||
                  std::any_of(c.removed.begin(), c.removed.end(),
                              [](const auto& k) { return k.starts_with("graphics_"); }))
                     ? " [pending ACCEPT]"
                 : c.placeholder ? " [stored; applied by a later build]"
                 : c.restart     ? " [after a restart]"
                 : c.next_load   ? " [when an area next loads]"
                                 : " [live]"));
        }
        changes.push_back(std::move(c));
    }

    mutable GraphicsDraftStore store;
    Log log;
    State state{};
    std::vector<Change> changes;
    bool dirty{true};
};

} // namespace VR::Page
