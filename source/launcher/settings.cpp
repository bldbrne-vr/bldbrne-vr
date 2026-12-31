// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#include "core.h"
#include "common/addon_content.h"
#include "core/libraries/np/friends/friends_password.h"
#include "core/vr/game_reflections.h"
#include "core/vr/aa_mode.h"
#include "core/vr/blade_sounds.h"
#include "core/vr/body_settings.h"
#include "core/vr/gun_settings.h"
#include "core/vr/melee_settings.h"
#include "core/vr/mirror_world.h"
#include "core/vr/native_views.h"
#include "core/vr/quick_settings.h"
#include "core/vr/trick_weapons.h"
#include "core/vr/two_hand_grip.h"
#include "core/vr/vr_page.h"
#include "core/vr/vr_session.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cctype>
#include <random>
#include <sstream>

namespace Launcher {
StereoPreset Profile::SelectedStereo(const SystemInfo &system) const {
    if (stereo == StereoChoice::Auto)
        return StartupStereo(system);
    return SelectedStereo(system.vram);
}
StereoPreset Profile::SelectedStereo(uint64_t dedicated_bytes) const {
    if (stereo == StereoChoice::Dibr)
        return StereoPreset::Dibr;
    if (stereo == StereoChoice::Native)
        return StereoPreset::Native;
    return StartupStereo(dedicated_bytes);
}

// The four-digit model after `series` in a card's name ("NVIDIA GeForce RTX 4070 Ti" -> 4070,
// `rest` " Ti"); 0 without one.
static int ModelNumber(std::string_view name, std::string_view series, std::string_view &rest) {
    for (size_t at = name.find(series); at != std::string_view::npos;
         at = name.find(series, at + 1)) {
        size_t i = at + series.size();
        while (i < name.size() && name[i] == ' ')
            ++i;
        size_t j = i;
        while (j < name.size() && j - i < 5 && std::isdigit(static_cast<unsigned char>(name[j])))
            ++j;
        int n = 0;
        if (j - i == 4 && std::from_chars(name.data() + i, name.data() + j, n).ec == std::errc{}) {
            rest = name.substr(j);
            return n;
        }
    }
    rest = {};
    return 0;
}
bool BaseVrLighting(const SystemInfo& system) {
    // Includes Ti and Max-Q. The Ti's 11 GB would normally enable AO and lamp glow.
    std::string_view rest;
    return system.nvidia && !system.mixed_vr_lighting &&
           ModelNumber(system.gpu, "GTX", rest) == 1080;
}
StartupUpscale StartupUpscaler(const SystemInfo &system) {
    constexpr uint64_t GiB = 1ull << 30;
    // A "10 GB" card reports a little under 10 GiB of dedicated memory.
    if (system.integrated || system.vram < 10 * GiB - GiB / 2)
        return {};
    const std::string_view name = system.gpu;
    const bool laptop = name.find("Laptop") != std::string_view::npos ||
                        name.find("Max-Q") != std::string_view::npos;
    std::string_view rest;
    if (system.nvidia) {
        const int n = ModelNumber(name, "RTX", rest);
        if (n < 3000 || n >= 6000)
            return {};
        const int tier = (n / 10) % 10; // 5090 -> 9
        if (!laptop && n / 1000 == 5 && tier == 9)
            return {1, 4}; // Ultra Quality
        // Quality: RTX 5070 / 5080 and the RTX 4090. The RTX 4080 is on Balanced by choice.
        if (!laptop && ((n / 1000 == 5 && (tier == 7 || tier == 8)) || (n / 1000 == 4 && tier == 9)))
            return {1, 2};
        return {1, 1}; // Balanced
    }
    if (system.amd) {
        const int n = ModelNumber(name, "RX", rest);
        // A mobile chip: "RX 7600M XT", "RX 6800S".
        if (laptop || (!rest.empty() && (rest.front() == 'M' || rest.front() == 'S')))
            return {};
        const int series = n / 1000, hundreds = (n / 100) % 10, tens = (n / 10) % 10;
        // A GRE (RX 9070 GRE, 7900 GRE: about an RTX 4070's speed) gets Quality, not Ultra
        // Quality: FSR's Ultra Quality renders 75%, more than DLSS Quality's 67%.
        const StartupUpscale top =
            rest.find("GRE") != std::string_view::npos ? StartupUpscale{3, 2} : StartupUpscale{3, 4};
        if (series == 9 && hundreds == 0)
            return tens == 7 ? top : tens == 6 ? StartupUpscale{3, 5} : StartupUpscale{};
        if (series == 7)
            return hundreds == 9   ? top
                   : hundreds == 8 ? StartupUpscale{3, 2}
                   : hundreds == 7 ? StartupUpscale{3, 5}
                                   : StartupUpscale{};
        if (series == 6)
            return hundreds >= 8 ? StartupUpscale{3, 2}
                   : hundreds == 7 ? StartupUpscale{3, 5}
                                   : StartupUpscale{};
    }
    return {};
}
GraphicsFields StartupGraphics(const SystemInfo &system) {
    auto out = DefaultGraphics;
    const auto pick = StartupUpscaler(system);
    out[2] = pick.upscaler;
    if (pick.upscaler == 1)
        out[3] = pick.preset;
    else if (pick.upscaler == 3)
        out[4] = pick.preset;
    return out;
}
int StartupFoveation(const SystemInfo &system) {
    const auto pick = StartupUpscaler(system);
    return pick.upscaler != 0 && (pick.preset == 2 || pick.preset == 4) ? 3 : -1;
}
bool StartupReducedShadows(const SystemInfo &system) {
    constexpr uint64_t GiB = 1ull << 30;
    // Below 9.5 GiB is 8 GB or less; unknown memory: nothing written.
    return system.vram != 0 && (system.integrated || system.vram < 10 * GiB - GiB / 2);
}
StereoPreset StartupStereo(uint64_t) {
    return StereoPreset::Native;
}
StereoPreset StartupStereo(const SystemInfo &system) {
    return system.multiview_limited || system.auto_dibr ? StereoPreset::Dibr
                                                        : StartupStereo(system.vram);
}

GraphicsFields ParseGraphics(const std::optional<std::string> &value) {
    if (!value)
        return DefaultGraphics;
    GraphicsFields out{};
    size_t at = 0;
    for (size_t i = 0; i < out.size(); ++i) {
        const auto end = i + 1 < out.size() ? value->find(',', at) : value->size();
        if (end == std::string::npos)
            return DefaultGraphics;
        const auto *first = value->data() + at, *last = value->data() + end;
        if (std::from_chars(first, last, out[i]).ptr != last || first == last)
            return DefaultGraphics;
        at = end + 1;
    }
    // The game's own limits (graphics_settings.h Parse).
    const bool valid = out[0] == 1 && out[1] >= -50 && out[1] <= 50 &&
                       out[2] >= 0 && out[2] <= 4 && out[3] >= 0 && out[3] <= 5 && out[4] >= 0 &&
                       out[4] <= 5 && out[5] >= 0 && out[5] <= 1 && out[6] >= 0 && out[6] <= 2 &&
                       std::all_of(out.begin() + 7, out.end(),
                                   [](int v) { return v >= 0 && v <= 100; });
    return valid ? out : DefaultGraphics;
}
const char *PresetName(int preset) {
    switch (preset) {
    case 0: return "Performance";
    case 1: return "Balanced";
    case 2: return "Quality";
    case 3: return "Ultra Performance";
    case 4: return "Ultra Quality";
    case 5: return "Balanced Plus";
    default: return "Unknown";
    }
}
std::string GraphicsText(const GraphicsFields &fields) {
    std::string out;
    for (const int v : fields)
        out += (out.empty() ? "" : ",") + std::to_string(v);
    return out;
}

std::string SaveDataFolder(const fs::path &param_sfo) {
    auto id = Common::Addons::SfoText(param_sfo, "INSTALL_DIR_SAVEDATA");
    if (!id)
        id = Common::Addons::SfoText(param_sfo, "TITLE_ID");
    const auto plain = [](const std::string &s) {
        return s.size() == 9 &&
               std::all_of(s.begin(), s.begin() + 4, [](char c) { return c >= 'A' && c <= 'Z'; }) &&
               std::all_of(s.begin() + 4, s.end(), [](char c) { return c >= '0' && c <= '9'; });
    };
    if (!id || !plain(*id))
        throw std::runtime_error("The game's save folder (param.sfo INSTALL_DIR_SAVEDATA or "
                                 "TITLE_ID) cannot be read. Select the complete game folder.");
    return *id;
}
// The in-game tabs the launcher leaves to the game: Upscaling (its Graphics tab has it all),
// Save (the soft save's buttons) and Co-op (the launcher has its own Online tab).
static bool GameOnlyTab(std::string_view name) {
    return name == "Upscaling" || name == "Save" || name == "Co-op";
}
const std::vector<const char *> &Categories() {
    static const std::vector<const char *> all = [] {
        std::vector<const char *> out;
        for (const auto &tab : VR::Page::Tabs())
            if (!GameOnlyTab(tab.name))
                out.push_back(tab.name);
        out.push_back("Graphics");
        out.push_back("Extras");
        out.push_back("Online");
        return out;
    }();
    return all;
}
std::optional<std::string> ChoiceOverride(std::string_view key, std::optional<std::string> value) {
    if (value && key == "light_shadow_detail") {
        // Older generated files wrote "low" even when the card still chose shadow enablement, and
        // the old Low (four sharp lamps) is today's Medium: both read as the default. An explicit
        // Game's or Low selection also sets light_shadows, which remains an override. (2026-11-20:
        // Low is "lite", Medium "medium", High "high": light_shadow.h TierOf.)
        if (*value == "low") return std::nullopt;
        if (*value == "0") return "medium";
        if (*value == "1") return "high";
    }
    if (value && key == "water_reflections")
        return VR::WaterReflectionsEnabled(*value) ? "1" : "0";
    return value;
}

std::optional<std::string> CardDefault(std::string_view key, uint64_t dedicated_bytes) {
    const auto card = VR::CardTier::For(VR::CardTier::Of(dedicated_bytes));
    if (key == "light_shadows") return card.lamp_shadows ? "1" : "0";
    if (key == "light_shadow_detail") return VR::CardTier::LampShadowDetail(dedicated_bytes);
    if (key == "fog_banks") return card.fog_banks ? "1" : "0";
    if (key == "moon_shafts") return card.moon_glow ? "1" : "0";
    if (key == "ambient_occlusion") return card.ambient_occlusion ? "1" : "0";
    if (key == "bounce_light") return card.bounce_light ? "1" : "0";
    if (key == "water_reflections") return card.water_reflections ? "1" : "0";
    if (key == "wet_streets") return card.wet_streets ? "1" : "0";
    return std::nullopt;
}

bool FogEnabled(const std::optional<std::string> &choice, uint64_t dedicated_bytes) {
    if (choice)
        return *choice == "1" || *choice == "true";
    return VR::CardTier::For(VR::CardTier::Of(dedicated_bytes)).fog_banks;
}

bool ParallaxEnabled(const std::optional<std::string> &choice) {
    return !choice || *choice == "1" || *choice == "true";
}

std::optional<std::string> CodeDefault(const std::string &key) {
    // core/vr/vr_session.h, two_hand_grip.h, body_settings.h and quick_settings.h (2026-10-31);
    // foveation: core/vr/graphics_settings.h (-1, Auto: on where the card supports it).
    static const std::map<std::string, std::string, std::less<>> defaults = [] {
        std::map<std::string, std::string, std::less<>> d{
            {"foveation", "-1"},             {"upscale_focus", "2"},
            {"dynamic_resolution", "1"},
            {"snap_turn_deg", "30"},         {"smooth_turn_deg_per_s", "120"},
            {"vitals_heartbeat", "1"},       {"vitals_edge", "1"},
            {"health_color", "1"},           {"health_color_strength", "0.5"},
            {"stamina_color", "1"},          {"stamina_color_strength", "0.7"},
            {"ui_enemy_hp_bars", "0"},       {"ui_boss_bar", "1"},
            {"melee_kill_ragdoll", "1"},     {"melee_ragdoll_impulse", "1"},
            {"two_hand_optimized_controls", "0"}, {"two_hand_trigger_hold", "1"},
            {"body_align", "1"},             {"body_posture", "lean"},
            {"quick_arc_pick", "fan"},       {"quick_fan_style", "lancet"},
            {"x_button", "fan"},
            {"native_turn_warp", "0"},       {"canted_eyes", "1"},
            {"cinematic_ladder_skip", "1"},
            {"vr_interactions", "1"}};
        // Every other choice row's (the user, 2026-11-25: "Game default" names the value it
        // stands for): read from the game's own settings, in vr.ini's words as the VR page's
        // Defaults write them (vr_page_runtime.cpp ValueIn on default settings), so the name
        // follows the code.
        const VR::Settings s{};
        const VR::Body::BodySettings b{};
        const VR::Quick::QuickSettings q{};
        const VR::Tricks::Settings t{};
        const auto flag = [](bool on) { return std::string(on ? "1" : "0"); };
        const auto number = [](double v) {
            char text[32];
            snprintf(text, sizeof(text), "%g", v);
            return std::string(text);
        };
        using Mode = VR::Body::BodyMode;
        const std::pair<const char *, std::string> read[]{
            // Combat
            {"blade_sounds", flag(VR::BladeSound::Settings{}.on)},
            {"gun_wrist_reload", flag(VR::Gun::GunSettings{}.wrist_reload)},
            {"two_hand_guide", flag(VR::TwoHand::Settings{}.guide)},
            {"riposte_style", flag(s.riposte_style)},
            {"weapon_wall", !t.weapon_wall ? "0" : t.weapon_wall_map ? "1" : "2"},
            {"vr_grab_attacks", flag(s.vr_grab_attacks)},
            {"lockon_follow", std::to_string(s.lockon_follow)},
            {"weighted_weapons",
             s.weighted_weapons == 2 ? "2" : flag(s.WeaponWeightStrength() > 0.0f)},
            // Controls
            {"inject", flag(s.inject)},
            {"controls", s.controls_classic ? "classic" : "motion"},
            {"grip_adjust", flag(b.grip_adjust)},
            {"laser", flag(s.laser)},
            {"gun_controller_aligned", flag(VR::Gun::GunSettings{}.controller_aligned)},
            {"gun_angle_deg", number(VR::Gun::GunSettings{}.angle_deg.Load())},
            {"left_handed", flag(s.left_handed)},
            {"swap_sticks", flag(s.swap_sticks)},
            {"seated", flag(s.seated)},
            // Difficulty
            {"player_hp_bonus_pct", std::to_string(s.player_hp_bonus_pct)},
            // Online, Flat Screen
            {"coop_boss_hp_pct", std::to_string(s.coop_boss_hp_pct)},
            {"coop_enemy_hp_pct", std::to_string(s.coop_enemy_hp_pct)},
            {"coop_difficulty", std::to_string(s.coop_difficulty)},
            {"coop_independent_drops", flag(s.coop_independent_drops)},
            {"coop_personal_treasures", flag(s.coop_personal_treasures)},
            {"coop_shared_boss_progression", flag(s.coop_shared_boss_progression)},
            {"coop_seamless", flag(s.coop_seamless)},
            {"coop_allow_joins", flag(s.coop_allow_joins)},
            {"flat_fps", std::to_string(s.flat_fps)},
            {"melee_stamina_pct", std::to_string(VR::Melee::MeleeSettings{}.stamina_pct)},
            {"dodge_iframes_extra", std::to_string(s.dodge_iframes_extra)},
            {"truthful_soulslike", flag(s.truthful_soulslike)},
            // Extras
            {"first_person", std::to_string(s.first_person)},
            {"cinematic", flag(s.cinematic)},
            // HUD & feedback
            {"ui_look_down_hud", flag(s.ui_look_down_hud)},
            {"ui_counters", s.ui_counters == 1   ? "always"
                            : s.ui_counters == 2 ? "hidden"
                                                 : "look_down"},
            {"ui_hud_scale_deg", number(s.ui_hud_scale_deg)},
            {"hud_vitals", s.hud_vitals == 1 ? "wrist" : "classic"},
            {"hit_vignette", flag(s.hit_vignette)},
            {"dodge_glow", flag(s.dodge_glow)},
            // Items & world (the lamp page, the summon bell and the levers are on in code: ValueIn)
            {"doll_respec", flag(s.doll_respec)},
            {"holster_mode", std::to_string(q.holster_mode)},
            {"lamp_travel", "1"},
            {"physical_levers", "1"},
            {"physical_summon_bell", "1"},
            {"holster_haptics", flag(q.holster_haptics)},
            {"shoulder_vial", flag(q.shoulder_vial)},
            {"shoulder_switch", flag(s.shoulder_switch)},
            // Picture and Graphics
            {"aa_mode", VR::Aa::Name(VR::Aa::DefaultMode)},
            {"lod_bias", std::to_string(s.lod_bias)},
            {"eye_adaptation", flag(s.eye_adaptation)},
            {"shadows_far", s.shadows_far_reduced ? "reduced" : "full"},
            {"shadows_busy", flag(s.shadows_busy.Load())},
            {"skip_hidden", flag(s.skip_hidden.Load())},
            {"raised_bricks", flag(s.raised_bricks)},
            {"stone_detail", flag(s.stone_detail.Load())},
            {"frame_overlap", flag(s.frame_overlap)},
            {"gpu_batching", flag(s.gpu_batching)},
            // You
            {"body_cutaway", flag(b.body_cutaway)},
            {"tp_view_follows_pitch", number(s.tp_view_follows_pitch)},
            {"body_comfort", flag(b.body_comfort)},
            {"height_base", s.height_player ? "player" : "hunter"},
            {"body_mode", b.mode == Mode::ArmsOnly    ? "arms_only"
                          : b.mode == Mode::HandsOnly ? "hands_only"
                          : b.mode == Mode::Full      ? "full"
                                                      : "no_head"},
        };
        for (const auto &[k, v] : read)
            d.emplace(k, v);
        return d;
    }();
    const auto it = defaults.find(key);
    return it == defaults.end() ? std::nullopt : std::optional<std::string>(it->second);
}
// melee_settings.cpp Flag: "1" or "true" only.
static bool StaminaSwitchOn(const std::vector<std::string> &lines) {
    return std::ranges::any_of(lines, [](const std::string &v) { return v == "1" || v == "true"; });
}
std::optional<std::string> StaminaPctAsRead(const std::vector<std::string> &pct_lines,
                                            const std::vector<std::string> &old_switch_lines) {
    // Each pct line as the game's std::stoi reads it (a sign, then digits; anything after them is
    // left; nothing to read, or out of range, refuses the line), the last read one winning. A read
    // one wins over the old switch in either order: before it, the switch is ignored; after it, it
    // sets the value again.
    std::optional<int> pct;
    for (const std::string &line : pct_lines) {
        try {
            pct = std::clamp(std::stoi(line), 0, 100);
        } catch (const std::exception &) {
        }
    }
    if (pct)
        return std::to_string(*pct);
    if (StaminaSwitchOn(old_switch_lines))
        return "100";
    return std::nullopt;
}
std::vector<std::string> ResetAlsoRemoves(std::string_view key,
                                          const std::vector<std::string> &old_switch_lines) {
    if (key == "melee_stamina_pct" && StaminaSwitchOn(old_switch_lines))
        return {"melee_stamina"};
    return {};
}
static Setting Choice(const char *category, const char *label, const char *help,
                      std::vector<std::string> keys, std::vector<Option> options,
                      const char *details) {
    return {category, label, help, std::move(keys), std::move(options), details};
}
static Setting Number(const char *category, const char *label, const char *help,
                      const char *key, int min, int max, int step, double scale, int fallback,
                      const char *unit, bool sign, const char *details,
                      const char *zero = nullptr) {
    Setting row{category, label, help, {key}, {}, details};
    row.min = min;
    row.max = max;
    row.step = step;
    row.scale = scale;
    row.fallback = fallback;
    row.unit = unit;
    row.sign = sign;
    row.zero = zero;
    return row;
}
// vr_page.h SameValue: `a` the file's value, `b` an option's.
bool SameValue(const std::string &a, const std::string &b) {
    auto number = [](const std::string &v, double &out) {
        return !v.empty() && std::from_chars(v.data(), v.data() + v.size(), out).ptr ==
                                 v.data() + v.size();
    };
    double x{}, y{};
    if (number(a, x) && number(b, y))
        return std::abs(x - y) < 1e-4 * std::max(1.0, std::abs(y));
    if ((a == "true" && b == "1") || (a == "false" && b == "0"))
        return true;
    return a == b;
}
std::optional<std::string> ResetValue(const std::string &key) {
    if (key == "weighted_weapons")
        return "1";
    return std::nullopt;
}
std::string FriendsPassword() {
    return Libraries::Np::Friends::MakePassword(); // (shared with the in-game keyboard)
}
std::string FriendsName(std::string_view typed) {
    std::string out;
    for (const char c : typed)
        if (out.size() < 16 && (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_'))
            out += c;
    return out;
}
std::string NumberValue(const Setting &row, int shown) {
    const double value = shown * row.scale;
    if (value == std::floor(value))
        return std::to_string(static_cast<long long>(value));
    char text[32];
    snprintf(text, sizeof(text), "%.4g", value);
    return text;
}
std::optional<int> NumberShown(const Setting &row, const std::string &value) {
    double parsed{};
    const auto *first = value.data(), *last = value.data() + value.size();
    // Signed sliders display a leading plus, which from_chars does not accept.
    if (row.sign && first != last && *first == '+') {
        ++first;
        if (first == last || *first == '-')
            return std::nullopt;
    }
    const auto result = std::from_chars(first, last, parsed);
    if (result.ec != std::errc{} || result.ptr != last || !std::isfinite(parsed))
        return std::nullopt;
    const auto shown = static_cast<int>(std::lround(parsed / row.scale));
    if (row.zero && shown == 0)
        return 0;
    // Outside the slider (set by hand, or in game beyond the page's range): shown as Custom.
    if (shown < row.min || shown > row.max)
        return std::nullopt;
    return shown;
}
namespace {
// What the launcher adds to an in-game row (vr_page.h Rows): its tooltip, from what the game code
// does; more words the search finds it by; a number row's shown code default; and the launcher's
// own text for a number's 0 (nullptr: the page's).
struct RowNote {
    const char *id;
    const char *details;
    const char *words = "";
    int fallback = 0;
    const char *zero = nullptr;
};
const RowNote Notes[]{
    // You
    {"height",
     "As the hunter: standing straight, your eyes are at the hunter's eye height. As the player: "
     "your real height, measured from the headset's floor. Seated play always uses the hunter's "
     "height.",
     "tall short eye level standing floor"},
    {"height_adjust", "Moves your eyes up or down from the height choice, in centimetres.",
     "taller shorter floor offset cm", 0},
    {"ipd",
     "Headset: your headset's own eye distance. A smaller value makes the world look larger, a "
     "larger one smaller.",
     "ipd eye distance world scale size big small", 0},
    {"body_mode",
     "Full: everything but the head. The hunter's shadow always shows the whole body.",
     "arms hands full body visible avatar"},
    {"cutaway",
     "Full body only: parts of the body closer than about 20 cm to your eyes fade out, so you can "
     "look down past the collar and chest.",
     "collar chest coat fade clipping look down"},
    {"body_follow",
     "How the hunter's body follows your head. Lean keeps the spine's length; Legacy shift is the "
     "older behaviour.",
     "posture lean spine body follow"},
    {"camera_distance",
     "Third person: how far the camera sits behind the hunter, from 50% to 100% of the game's "
     "distance. Closer only, so the camera never goes through walls. With a gamepad: hold the "
     "left stick click and push the right stick up (closer) or down.",
     "third person camera distance zoom closer orbit", 100},
    {"camera_tilt",
     "Third person: how much the view tilts down as a gamepad's right stick raises the camera. "
     "Off keeps the view level, which is easiest on the stomach; Full looks down at the hunter "
     "like the flat game.",
     "third person camera tilt pitch gamepad right stick orbit"},
    {"ladder_skip",
     "On (the default): on a long ladder, where the climb would switch to the flat view, the "
     "screen goes dark while the hunter climbs on by himself, faster, and you're back in VR near "
     "the top or bottom. A hit or a fall gives you control back at once. Off: the flat climb. "
     "Only with Scenes on a screen on (otherwise ladders stay in first person).",
     "ladder climb skip fade dark black stairs"},
    {"lean_side", "The furthest the hunter leans sideways before he takes a step.",
     "lean step sideways posture body", 20},
    {"lean_response", "How long the body takes to follow your posture, in milliseconds.",
     "smoothing posture delay latency body", 50},
    {"body_comfort",
     "On: extra protection against the body clipping into your view on sideways leans, and a "
     "staged return of the body after a roll or hit.",
     "clipping comfort roll hit body"},
    // Controls
    {"move_with",
     "Right stick: the right stick walks and the left stick turns. The stick clicks and face "
     "buttons change hands too.",
     "left handed swap sticks locomotion walk thumbstick"},
    {"turning",
     "Snap turns jump by the chosen angle. Smooth turning rotates at 90 (slow), 120, 180 (fast) "
     "or 240 (very fast) degrees per second.",
     "snap smooth turn rotate rotation comfort degrees"},
    {"controls", "Motion: swing the controller to attack. Buttons: attack with buttons only.",
     "motion buttons classic gestures swing attack scheme"},
    {"stance",
     "Seated: smaller strong swings and throws, your lap counts as a place for Blood Vials, and "
     "walking around your room does not move the hunter.",
     "seated sitting standing chair"},
    {"vibration", "Scales every controller vibration. 7 is the game's normal strength.",
     "haptics rumble vibration strength", 7},
    {"inject",
     "Stab: take a vial from the pouch at your hip or over your right shoulder (or with X button: "
     "Vial, press X), then touch it to your wrist or body to inject it. Button: X uses a vial, as "
     "in the original game.",
     "blood vial heal healing stab wrist"},
    {"x_button",
     "Fan menu: X opens and closes the quick-item fan, the Blood Vial comes from the pouch at your "
     "hip or over your right shoulder. Vial: X readies a vial to stab, as before; the pouch and "
     "the shoulder still work. With Blood Vial: Button, X always uses a vial.",
     "x button fan menu quick items vial heal"},
    {"laser", "A thin line along the gun barrel while you raise your gun hand to aim.",
     "gun aim sight pointer"},
    {"gun_angle",
     "Point your controller comfortably. If the gun aims high, try -10 degrees. If it aims "
     "low, try +10. Zero uses your chosen gun alignment. The barrel, laser and shots tilt "
     "together. This only affects guns. You can also adjust it live in VR.",
     "gun angle tilt wrist aim barrel pistol rifle cannon comfort bend straight"},
    {"grip_adjust",
     "On: hold the grip-adjust buttons 1.2 s standing still to change how the weapon sits in your "
     "hand.",
     "weapon hold angle grip offset"},
    // Combat
    {"weighted_weapons",
     "On (Regular, the default): weight, gravity and air resistance; the weapon's shape and one- "
     "or two-handed support affect handling. On (Light): the same, softened. Off: direct "
     "handling. Whip forms are excluded.",
     "weight momentum heavy inertia physics floaty light regular"},
    {"weapon_wall",
     "On (the default): weapons stop at walls and at each other. Weapons only: they only stop at "
     "each other.",
     "collision walls clash solid clip"},
    {"blade_sounds",
     "On: weapons ring when they touch, and drawing one along the other makes a sharpening sound.",
     "sharpen ring clink sound audio"},
    {"riposte_style",
     "Visceral attacks briefly turn the scene black, red and white with ink outlines. Beast Roar "
     "briefly turns the scene deep crimson.",
     "visceral beast roar flash effect"},
    {"ragdoll",
     "Off: an enemy your blade kills plays its death animation. Limp: it goes limp at once. The "
     "pushes throw the body as hard as your swing, from light to strongest (Normal is the game "
     "default).",
     "ragdoll physics death corpse body push throw"},
    {"two_handed",
     "With Motion controls, Original uses the right grip to transform and B / Y to slide. "
     "In Optimized, click the turn stick to transform. Grab with the left trigger, or the left "
     "grip for the Burial Blade and Holy Moonlight Sword. Hold to stay attached. In Toggle, "
     "press once to grab and again to release.",
     "two hand two-handed grip trigger attach transform optimized burial blade moonlight"},
    {"two_hand_guide",
     "Shows where your left hand can grab the handle. In Original motion controls, hold the "
     "right grip to reveal it. In Optimized, the guide appears when a two-handed handle is available.",
     "two hand left hand guide marker"},
    {"gun_wrist_reload",
     "After a shot, release the trigger. Snap the muzzle up and lower it slightly, or flick it "
     "down more sharply and let it rebound. Choose Off/Original to fire again without a gesture.",
     "reload gun flick wrist pistol"},
    {"vr_grab_attacks",
     "On: enemy grab attacks stay in VR, with the view following the hunter. Off (the default): "
     "the existing behaviour.",
     "grab enemy grab camera cutscene"},
    {"lockon_follow",
     "Smooth (the default): in first person, locked on to a boss, the view keeps it in the "
     "middle (a big jump, like rolling past it, is one quick snap), and the left stick moves you "
     "round it as the flat game's lock-on does. Snap: the boss may drift a little off the "
     "middle, then one quick turn puts it back. Your own head never turns the view. Push the "
     "turn stick left or right to let go and turn, or look away for a moment. Other enemies lock "
     "on as before. Off: the view stays yours.",
     "lock on lock-on target targeting follow camera turn boss"},
    {"two_hand_swing_hum", "Vibration strength during fast two-handed swings.",
     "vibration haptics two hand swing", 100},
    // Items & world
    {"holster_mode",
     "Grip + Body: grip opens the menu and body slots are available. No Grip: disables only "
     "grip-to-open-menu, including on SteamVR; grabbing and holding still work. No Body: "
     "disables body slots. Menu button shortcuts remain available.",
     "inventory pouch belt holster quick items slots"},
    {"quick_arc_pick",
     "Fan A and Fan B: the items you carry on a fan round your left hand (Fan A gothic panes of "
     "candle-lit glass, Fan B an engraved brass rim); move the hand a little toward one to light "
     "it, and pull the hand away to close the menu. Boxes: the arc of cards above your left hand; "
     "put your fist on an item.",
     "quick items menu fan boxes inventory"},
    {"shoulder_vial",
     "On: reach over your right shoulder with the left hand and squeeze the grip to draw a Blood "
     "Vial, as from the pouch. Waits while the right grip is held (a two-handed grip). Needs Item "
     "access: No Grip or Grip + Body.",
     "blood vial shoulder heal"},
    {"shoulder_switch",
     "On: reach over a shoulder and press B (right) or Y (left) to switch that hand's weapon; hold "
     "for about 0.4 seconds to go unarmed.",
     "weapon switch shoulder unarmed swap"},
    {"upscale_focus",
     "Quality, Medium (the default), Performance: DLSS or FSR reconstructs only the middle of "
     "each eye (90%, 85%, 75% of its width and height), around the lens centre; the rest is the "
     "game's image enlarged and smoothed by a TAA, where the lenses blur anyway. Performance is "
     "the fastest. Off: DLSS or FSR reconstructs the whole of each eye. Requires native stereo "
     "and regular DLSS or FSR (DLSS 5 keeps its own neural centre). Perf Scan uses Medium "
     "for supported configurations. The in-game setting applies while playing.",
     "foveated upscale dlss fsr taa performance middle centre lens"},
    {"vr_interactions",
     "Immersive (the default): in first person, doors, gates, chests and coffins open in front of "
     "you without the hunter's animation, a lamp lights at once, and a knock on a resident's door "
     "is answered without the knocking animation, while you keep moving. In third person the "
     "hunter knocks in VR. Flat: the hunter's own animations, shown on the virtual screen. "
     "Resting and travelling at a lamp stay on the screen either way. Lamps and knocks change at "
     "the next start.",
     "door gate chest coffin lamp light open knock resident immersive flat animation interaction"},
    {"physical_levers",
     "On: grip a lever with either hand and pull it. Off: the game's original interaction.",
     "lever pull elevator gate"},
    {"lamp_travel",
     "When playing alone, online or offline, rest and refill at a lit lamp or travel to another. "
     "In seamless co-op with friends, the host can travel with the party. Rest is disabled. "
     "Experimental.",
     "lamp lantern rest travel teleport fast travel"},
    {"physical_summon_bell",
     "On (the default): in first person, B draws the summon bell into your hand; shake it to "
     "summon. B again cancels. Off: the game's own bell.",
     "bell summon beckoning help helper co-op"},
    {"doll_respec",
     "On (the default): the Doll's list offers Rechannel Blood Echoes: her Level Up on your own "
     "build, using the lowest starting value of each stat across all origins "
     "(7/8/9/9/5/6). Redistribute for free at the same level; your origin stays unchanged. "
     "Leave to cancel. Normal levelling uses Channel Blood Echoes.",
     "respec rebirth reallocate stats attributes doll level up"},
    {"holster_haptics", "On: a small vibration when your hand reaches a pouch.",
     "vibration haptics pouch"},
    // HUD & feedback
    {"hud_vitals",
     "Wrist gauge puts a watch on your left wrist with health, stamina, Blood Vials and bullets. "
     "Classic keeps the game's health display visible.",
     "health stamina bar wrist gauge watch hud blood vials quicksilver bullets"},
    {"low_hp",
     "With Wrist gauge, low health darkens the edges of your view and you feel a heartbeat "
     "in your watch hand. Below 15% health, the watch face pulses too.",
     "heartbeat low health warning watch pulse"},
    {"counters",
     "The Look down option requires Look-down HUD. Menus and dialogs always show the counters.",
     "blood echoes insight currency"},
    {"hit_flash", "On: the edges of your view flash red when you take a hit.",
     "damage red flash vignette"},
    {"dodge_glow",
     "On: the edge of your view glows blue on the side you dodged to, from the moment you reach "
     "a full lean or duck and for as long as it protects you. The short protection at the very "
     "start of a lean shows no glow. Off: only the split Blade of Mercy and Rakuyo show it. "
     "Either way you hear one whoosh when you reach a full lean or duck.",
     "lean duck dodge blue glow vignette invincible whoosh sound"},
    {"hud_size",
     "The size of the health bars, item icons and prompts. Medium is the game default.",
     "ui scale size hud"},
    {"low_hp_edges",
     "A red edge around your view below 30% health, in three strengths (Medium is the game "
     "default). It takes priority over the exhaustion color.",
     "red vignette low health color edge"},
    {"exhaustion_color",
     "Colors soften briefly when your stamina runs out, then return, in three strengths (Medium "
     "is the game default).",
     "stamina desaturation grey gray color"},
    {"health_bars",
     "Bosses only (the default): the boss's bar near the top. All: also the bars and damage "
     "numbers over enemies you hit or lock on to. The lock-on dot and your own HUD always show.",
     "boss bar enemy hp bar damage numbers"},
    // The strengths in steps of 10, as the launcher had them before Low-health edges and
    // Exhaustion color (their three steps) replaced the rows.
    {"health_color_strength",
     "The red edge's exact strength. Low-health edges picks 30, 50 (the game default) or 80%; any "
     "other strength shows there as Custom.",
     "red vignette low health color edge strength intensity", 50},
    {"stamina_color_strength",
     "The exhaustion effect's exact strength. Exhaustion color picks 40, 70 (the game default) or "
     "100%; any other strength shows there as Custom.",
     "stamina desaturation grey gray color strength intensity", 70},
    // Picture
    {"aa",
     "SMAA: dual-eye SMAA replaces the game's FXAA (the default). Game FXAA: the game's own. "
     "None: no extra edge smoothing. Off while DLSS or FSR is on.",
     "anti aliasing jaggies smaa fxaa edges"},
    {"lod",
     "Performance (the default): the game's own simpler models far away, the best frame rate. "
     "Balanced: a little more detail at a distance. Quality: every object's full model at any "
     "distance, the slowest.",
     "lod draw distance detail pop-in fps"},
    {"color_contrast", "Separation between light and dark areas.", "brightness picture color", 0},
    {"color_saturation", "Colour intensity. -100 % is black and white.",
     "black white monochrome picture color", 0},
    {"color_gamma", "Brightness of the midtones; higher is brighter.",
     "brightness dark picture color", 0},
    // Difficulty
    {"hp_bonus",
     "Raises the hunter's maximum health (+10 % by default). Your save file is not changed.",
     "easy health hp difficulty"},
    {"empty_vial_refill",
     "When playing alone, online or offline, you get this many Blood Vials (3 by default) "
     "after death, rest or lamp travel if you have none on you and none in storage.",
     "blood vials free refill death respawn heal empty farm difficulty",
     VR::Lamps::DefaultVialsWhenOut},
    {"low_bullet_refill",
     "After death, rest or lamp travel, Quicksilver Bullets refill from storage first. When "
     "playing alone, online or offline, you get enough free bullets to reach this minimum "
     "(5 by default) if storage runs out. Set to 0 to disable free bullets.",
     "quicksilver bullets ammo free refill death respawn lamp rest empty farm difficulty off",
     VR::Lamps::DefaultBulletsWhenLow},
    {"iframes",
     "Extra invincibility after a quickstep or roll, in 1/30 s frames. New players start "
     "with +1 frame. Reset selects Off. Backsteps get none.",
     "dodge roll quickstep invincibility frames iframes"},
    {"attack_stamina",
     "Light swings cost this share of the game's stamina (80% by default). Strong swings always "
     "cost the full amount; with too little stamina a strong swing becomes a light one. Dodges, "
     "sprinting and guns are unchanged.",
     "stamina cost attack swing"},
    {"outgoing_damage",
     "Your attacks' damage to enemies, from -60% to +30% in steps of 5. 0% is the game's normal "
     "damage.",
     "damage harder easier difficulty attack", 0},
    // Picture > Performance (foveation), Graphics > Performance (frame overlap)
    {"foveation",
     "Less detail toward the lens edges, which the lenses blur anyway, for more frames. Auto (the "
     "default): on where the graphics card supports it (NVIDIA RTX 20, AMD RX 6000, Intel Arc and "
     "newer); a new player with a fast card starts on Light. Light: a wider sharp centre and never "
     "the coarsest steps. Performance: coarser "
     "still. In the game it changes at once (the VR page's Picture > Performance).",
     "foveated ffr fixed foveated performance fps lens edges light"},
    {"frame_overlap",
     "On (the default): the game prepares its next frame while the graphics card finishes this "
     "one, which removes the look-around hitches in busy areas such as the sewers and Old "
     "Yharnam. Off: each frame waits until the graphics card is done; try it if the headset shows "
     "doubled or stuttering images while the graphics card runs near its limit.",
     "stutter hitch fps smooth performance"},
    {"native_turn_warp",
     "Experimental. Uses extra GPU time and memory to turn the scenery between game frames "
     "while keeping hands and weapons steady. Toggle it in the headset under Picture > Performance. "
     "Works with smooth turning only: locked while a snap turn is chosen. Requires Smooth "
     "motion and the standard eye handoff. "
     "Supports angled-screen correction. "
     "Unavailable with mirrored eyes.",
     "turning ghosting motion reprojection native warp"},
    {"canted_eyes",
     "For headsets whose screens are angled outward (Pimax); the game finds them itself. "
     "On (the default): the game turns each eye to its screen itself, which looks right whatever "
     "the headset's software does. Off: each eye is drawn facing straight ahead over its whole "
     "view, and the headset's software turns it to the screen. It costs a little GPU time, and "
     "only on such a headset: headsets with straight screens are never affected.",
     "pimax canted angled screens cross eyed parallel projections double vision"},
    {"shadows_far",
     "Reduced (the default): the farthest band of shadows is left out, which gives more FPS in big "
     "open areas with little visible change. Full: every shadow at every distance, as the game "
     "draws them. A new player whose graphics card has 8 GB or less is set to Reduced.",
     "shadow shadows distance performance fps"},
    {"reflections",
     "Off: no mirrored scene. Water: water mirrors the scene around it, as the game draws it (a "
     "second drawing of the scene, which costs FPS where there is water, such as Old Yharnam and "
     "the sewers; applies at once). Wet streets and water: puddles, wet stones and polished floors "
     "mirror what is round them too (the game's own screen-space reflections, which it never turns "
     "on, found by LanternEngine, traced by the mod's own code that looks the same in both eyes; "
     "it costs FPS everywhere; applies at the next start). Not set: by your graphics card's "
     "memory (water from 12 GB, wet streets from 13.8 GiB).",
     "water reflection reflections mirror ssr wet puddles wetness performance fps"},
    {"shadows_busy",
     "Skip hidden (the default for native stereo and the flat screen) avoids drawing scenery behind walls. "
     "Scenery may appear a few frames late around corners. Choose Fewer shadows to reduce distant "
     "shadows in busy views, Both to use both options, or Off to disable them.",
     "shadow shadows busy hidden occlusion culling scenery draws performance fps"},
    // New graphics (2026-11-10): the lighting the mod adds; with DLSS or FSR or without (since
    // 2026-11-19, the user: "we need to make these work with upscaling off as well").
    {"new_shadows",
     "Game's: only the game's own shadows. Low, Medium and High: the lights near you (your "
     "lantern, a torch, a gun's flash, the lamps of the street) cast real shadows, and the lamps "
     "that matter most get sharp, detailed shadow edges near you. Low: 2 lamps sharp up to about "
     "2 m, and lighter shadows from a torch in your hand; the cheapest. Medium: 3 lamps sharp up "
     "to about 4 m. High: 5 lamps sharp up to about 5 m. A torch or lantern in your hand costs "
     "the most, since it lights nearly everything you see. In the game's VR menu it applies at "
     "once (the first time in a session it takes a moment to show). Not set: by your graphics "
     "card's memory (Low on a 12 GB card, Medium on 16 GB and up).",
     "shadow shadows lantern torch lamp lamps detail sharp high low dynamic lighting performance fps"},
    {"new_fog",
     "On: the fog banks that linger over the ground, and the ground mist of the Forbidden Woods, "
     "are drawn by the mod's own fog: it stays where it is in the world, lamps and the moon light "
     "it, and it has its own color. Game's: the game's fog as it draws it. The fog needs the "
     "moon's glow, so Moon glow is on while Fog is on. In the game's VR menu it changes when you "
     "travel to another area (the area you are in keeps its fog until then; a death does not "
     "change it). Not set: by your graphics card's memory (on from 12 GB).",
     "fog mist banks volumetric volumetrics ground haze performance fps"},
    {"moon_glow",
     "On: moonlight in the air: a soft glow towards the moon, haze, and rays through trees and "
     "windows. It is always on while Fog is on. In the game's VR menu it applies at once. "
     "Not set: by your graphics card's memory (on from 12 GB).",
     "moon glow haze god rays godrays shafts beams moonlight air performance fps"},
    {"new_ambient",
     "AO: deeper, more grounded shading in corners, under ledges and where things meet, in place "
     "of the game's; with it blood looks wet and fine detail shimmers less. AO and bounce: also "
     "light reflected off lit walls and floors onto what is near them, the most expensive of the "
     "new graphics. In the game's VR menu it applies at once (the first time in a session it "
     "takes a moment to show). Not set: by your graphics card's memory (AO from 10 GB, bounce "
     "from 13.8 GiB).",
     "ambient occlusion ao gtao bounce gi global illumination lighting"},
    {"stone_detail",
     "Adds fine surface grain to nearby stonework and fades it with distance. Requires "
     "Parallax. May add shimmer on wet paving. Off by default. Applies immediately.",
     "stone detail grain stonework bricks masonry texture"},
    {"raised_bricks",
     "On: brick walls, big stone blocks and roof tiles get real depth. Their joints sink and "
     "darken, and each eye sees them from its own side, so they look built rather than painted. "
     "Every other surface is drawn exactly as the game draws it. In the game's VR menu it applies "
     "at once.",
     "parallax bricks brick stones walls tiles roof depth relief bump raised joints"},
    {"cinematic_look",
     "A film-like color curve on the game's final image: deeper blacks and calmer shadows. 0 is "
     "the game's own look. Applies at once.",
     "cinematic grade color contrast film look blacks",
     30}, // (the game's default: vr_session.h cinematic_look; unset showed "0% (default)" until 2026-11-17)
    {"eye_adaptation",
     "On: stepping from bright light into a dark place, the view starts darker and opens up "
     "over a couple of seconds as your eyes adjust; stepping back out, it starts too bright and "
     "settles. Once adjusted, it is the game's own brightness. Costs nothing measurable. "
     "Applies at once.",
     "eye adaptation auto exposure adaptive eyes brightness dark bright hdr"},
};
const RowNote *NoteOf(std::string_view id) {
    for (const auto &note : Notes)
        if (id == note.id)
            return &note;
    return nullptr;
}
// The page's rows its tabs leave out (vr.ini tuning since 2026-10-30), at the end of their tab.
constexpr std::pair<const char *, const char *> LauncherOnly[]{
    {"You", "lean_side"},
    {"You", "lean_response"},
    {"You", "body_comfort"},
    {"Combat", "two_hand_swing_hum"},
    {"Items & world", "holster_haptics"},
    {"HUD & feedback", "health_color_strength"},
    {"HUD & feedback", "stamina_color_strength"},
    {"Difficulty", "low_bullet_refill"},
};
// A game row as a launcher row: its keys, choices (an empty value leaves that key, Keep) or
// number range, and the launcher's note.
Setting FromPage(const VR::Page::Row &row, const char *category, const char *group) {
    Setting s{category, row.label, row.help};
    for (const char *key : row.keys)
        if (key)
            s.keys.emplace_back(key);
    if (row.widget == VR::Page::Widget::Choice) {
        for (const auto &o : row.options) {
            Option option{o.text, {}, o.ini_only};
            for (size_t j = 0; j < s.keys.size(); ++j)
                option.values.emplace_back(o.values[j] ? o.values[j] : Keep);
            s.options.push_back(std::move(option));
        }
    } else {
        s.min = row.min;
        s.max = row.max;
        s.step = row.step;
        s.unit = row.unit;
        s.sign = row.signed_value;
        if (row.widget == VR::Page::Widget::Slider) {
            // A float 1/7 or 1/100 as the exact fraction (0.5 is 3.5 sevenths, shown as 4).
            const double inverse = 1.0 / row.ini_scale;
            s.scale = std::abs(inverse - std::round(inverse)) < 1e-3 ? 1.0 / std::round(inverse)
                                                                     : row.ini_scale;
        } else {
            s.zero = row.zero_text;
        }
    }
    s.id = row.id;
    s.group = group;
    if (const auto *note = NoteOf(row.id)) {
        s.details = note->details;
        s.words = note->words;
        s.fallback = note->fallback;
        if (note->zero)
            s.zero = note->zero;
    }
    return s;
}
} // namespace
// Left-handed (the user, 2026-11-22: "it needs to be a setting in Launcher", "only for first
// person + motion controls"): the world mirrored, so the trick weapon is in your left hand.
static Setting LeftHandedRow() {
    Setting row = Choice(
        "Controls", "Left-handed", "The weapon in your left hand, the gun in your right.",
        {"left_handed"}, {{"Off", {"0"}}, {"On", {"1"}}},
        "On: the whole game is mirrored, so you hold the trick weapon in your left hand and the "
        "gun in your right. The controllers trade jobs (your left trigger and grip are the "
        "weapon's, your right stick walks), and the world, the hunter and the sound are mirrored "
        "to match. Text and menus stay readable. Only with motion controls in first person; a "
        "gamepad or third person stays right-handed. Applies at the next start. Off (the "
        "default): right-handed, as the game was made.");
    row.group = LauncherOnlyGroup;
    row.words = "left handed lefty mirror mirrored swap hands weapon hand off hand";
    return row;
}
// Left-handed play: the tooltips that name your hands, for the other side. Those with bare button
// letters have their own words ("A" is also a word); the rest trade left and right (SideWords).
std::string LeftHandedDetails(const Setting &row) {
    if (row.id == nullptr || row.details == nullptr) {
        return {};
    }
    const std::string_view id = row.id;
    if (id == "inject") {
        return "Stab: take a vial from the pouch at your hip or over your left shoulder (or with A "
               "button: Vial, press A), then touch it to your wrist or body to inject it. Button: A "
               "uses a vial, as in the original game.";
    }
    if (id == "x_button") {
        return "Fan menu: A opens and closes the quick-item fan, the Blood Vial comes from the pouch "
               "at your hip or over your left shoulder. Vial: A readies a vial to stab, as before; "
               "the pouch and the shoulder still work. With Blood Vial: Button, A always uses a "
               "vial.";
    }
    if (id == "shoulder_switch") {
        return "On: reach over a shoulder and press Y (left) or B (right) to switch that hand's "
               "weapon; hold for about 0.4 seconds to go unarmed.";
    }
    if (id == "physical_summon_bell") {
        return "On (the default): in first person, Y draws the summon bell into your hand; shake it "
               "to summon. Y again cancels. Off: the game's own bell.";
    }
    if (id == "move_with" || id == "two_hand_guide" || id == "quick_arc_pick" ||
        id == "two_handed" || id == "shoulder_vial" || id == "hud_vitals") {
        return VR::Mirror::SideWords(row.details);
    }
    return {};
}

// Built from the in-game VR page (vr_page.h Tabs and Rows). The native
// turn warp has a separate launcher choice. Upscaling uses graphics_config.
const std::vector<Setting> &Settings() {
    static const std::vector<Setting> all = [] {
        std::vector<Setting> out;
        const auto &rows = VR::Page::Rows();
        const auto add = [&](const char *id, const char *category, const char *group) {
            if (const int at = VR::Page::RowIndex(id); at >= 0)
                out.push_back(FromPage(rows[size_t(at)], category, group));
        };
        for (const auto &tab : VR::Page::Tabs()) {
            if (GameOnlyTab(tab.name))
                continue;
            // A tab with pages: each page's name is the heading of its rows.
            for (int page = 0; page < tab.Pages(); ++page)
                for (const int r : tab.RowsOf(page))
                    if (r >= 0 && std::string_view(rows[size_t(r)].id) != "smooth_motion" &&
                        std::string_view(rows[size_t(r)].id) != "native_turn_warp")
                        out.push_back(FromPage(rows[size_t(r)], tab.name,
                                               tab.Pages() > 1 ? tab.PageName(page) : nullptr));
            for (const auto &[in, id] : LauncherOnly)
                if (std::string_view(in) == tab.name)
                    add(id, tab.name, LauncherOnlyGroup);
            // Left-handed play (core/vr/mirror_world.h): launcher only, read at the start (the
            // controllers' bindings are made then); the page has no row for it.
            if (std::string_view(tab.name) == "Controls") {
                out.push_back(LeftHandedRow());
                auto aim = Choice(
                    tab.name, "Gun alignment", "Choose how guns point when you hold your controller.",
                    {"gun_controller_aligned"}, {{"Original", {"0"}}, {"Controller-aligned", {"1"}}},
                    "Original keeps each weapon's grip. Controller-aligned points the barrel along "
                    "your controller's aiming direction when available. Start with Gun angle at "
                    "zero, then fine-tune it in VR. Applies next launch.");
                aim.group = LauncherOnlyGroup;
                aim.words = "gun aim angle wrist pitch laser pistol rifle cannon calibration";
                out.push_back(std::move(aim));
            }
            if (std::string_view(tab.name) == "HUD & feedback") {
                auto look_down = Choice(
                    tab.name, "Look-down HUD", "Show the HUD when you look down.",
                    {"ui_look_down_hud"}, {{"On", {"1"}}, {"Off", {"0"}}},
                    "Off hides the pop-up and keeps the wrist gauge. Applies next launch.");
                look_down.group = LauncherOnlyGroup;
                look_down.words = "hide tray glance down wrist health items vials counters echoes insight";
                out.push_back(std::move(look_down));
            }
        }
        // The performance choice that needs a restart; the live ones (foveated rendering among
        // them since 2026-11-01) are on the page's Picture tab (its Performance page).
        add("frame_overlap", "Graphics", "Performance");
        auto dynamic_resolution = Choice(
            "Graphics", "Dynamic Resolution", "Lower scene resolution when the GPU is under sustained load.",
            {"dynamic_resolution"}, {{"On", {"1"}}, {"Off", {"0"}}},
            "On (default) lets both eyes drop up to 30% per dimension and return to full resolution "
            "when GPU time allows. It drops at once when the game gets heavy or pictures keep reaching "
            "the headset late (Air Link uses the graphics card too), then stays there for at "
            "least 15 seconds so the picture doesn't keep changing. The shorter side stays at or "
            "above 1,024 pixels. Smaller inputs keep their chosen size. Applies next launch in "
            "native stereo with the upscaler off, with regular DLSS or with FSR, Foveated upscale "
            "included.");
        dynamic_resolution.group = "Performance";
        dynamic_resolution.words = "adaptive resolution scale gpu frame time fps performance";
        out.push_back(std::move(dynamic_resolution));
        // Launcher only (read once at the start): vk_rasterizer.cpp HoldGuestFlush.
        auto batching = Choice(
            "Graphics", "GPU Batching", "Send the graphics card fewer, larger batches of work.",
            {"gpu_batching"}, {{"On", {"1"}}, {"Off", {"0"}}},
            "On (default) gives a little more FPS when the graphics card is the limit. The picture "
            "stays the same. It only works on processors with 12 or more threads and turns itself "
            "off on smaller ones. Try Off if you notice stutter. Applies next launch.");
        batching.group = "Performance";
        batching.words = "fps performance gpu batches submissions idle stutter";
        out.push_back(std::move(batching));
        add("upscale_focus", "Graphics", "Upscaling"); // the in-game Upscaling tab's own row
        add("native_turn_warp", "Graphics", "Headset");
        add("canted_eyes", "Graphics", "Headset");
        // Launcher only: the page has no row for them.
        auto camera = Choice("Extras", "Camera", "Choose the initial perspective.",
                             {"first_person"}, {{"First person", {"1"}}, {"Third person", {"0"}}},
                             "Third person turns the VR body off. Launcher only: the in-game VR "
                             "page has no row for it.");
        camera.words = "third person first person view perspective";
        out.push_back(std::move(camera));
        auto scenes =
            Choice("Extras", "Scenes on a screen",
                   "Show grabs, viscerals, doors and ladders on a virtual screen.", {"cinematic"},
                   {{"On", {"1"}}, {"Off", {"0"}}},
                   "On: viscerals, grabs, levers and ladders play from the game's own camera on "
                   "a virtual screen, and so do doors, chests and lamps with VR interactions on "
                   "Flat. Off: they stay in first person. Resting and travelling at a lamp stay "
                   "on the screen either way. Launcher only: the in-game VR page has no row for "
                   "it.");
        scenes.words = "cinematic cutscene screen visceral door ladder lamp";
        out.push_back(std::move(scenes));
        return out;
    }();
    return all;
}
} // namespace Launcher
