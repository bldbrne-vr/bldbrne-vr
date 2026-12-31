// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#include "benchmark.h"
#include <algorithm>

namespace Launcher::Benchmark {
bool MatchesScanResolution(const Json &hardware, const Headset &current) {
    // Above 100%, a lower swapchain limit can clamp the output even at the same eye size.
    return hardware.at("eye_width") == current.width && hardware.at("eye_height") == current.height &&
           hardware.at("max_eye_width") == current.max_width && hardware.at("max_eye_height") == current.max_height;
}

Profile AppliedProfile(Profile profile, const Candidate &candidate, int target_hz) {
    profile.stereo =
        candidate.stereo == StereoPreset::Native ? StereoChoice::Native : StereoChoice::Dibr;
    profile.refresh_hz = target_hz;
    profile.follow_headset = false; // Pin the recommendation to the measured target.
    return profile;
}
// A key's value in the game: vr.ini's line, else the game's default (CodeDefault; for the DLSS
// model, the preset's own: core/vr/dlss_model.h); nullopt when neither is known.
static std::optional<std::string> InGame(const std::string &ini, const std::string &key) {
    if (auto value = VR::Ini::ValueOf(ini, key))
        return value;
    return key == "dlss_model" ? std::optional<std::string>("builtin") : CodeDefault(key);
}
bool SettingsInUse(const Profile &profile, const std::string &ini, const Candidate &candidate,
                   int target_hz) {
    const auto next = AppliedProfile(profile, candidate, target_hz);
    if (next.stereo != profile.stereo || next.refresh_hz != profile.refresh_hz ||
        next.follow_headset != profile.follow_headset)
        return false;
    for (const auto &edit : SettingEdits(candidate, target_hz)) {
        if (edit.key == "graphics_config") {
            // As the game reads it: a line it refuses, or none, is its default.
            if (ParseGraphics(VR::Ini::ValueOf(ini, edit.key)) != candidate.graphics)
                return false;
            continue;
        }
        const auto now = InGame(ini, edit.key);
        if (!now || !SameValue(*now, *edit.value))
            return false;
    }
    return true;
}
// The upscaler and its preset as the Graphics tab names them ("DLSS Quality"); "Off" without one.
static std::string UpscalerText(const GraphicsFields &f) {
    const char *name = f[2] == 1 ? "DLSS" : f[2] == 2 ? "FSR 4" : f[2] == 3 ? "FSR 3.1.5"
                     : f[2] == 4 ? "FSR 4.1.2" : nullptr;
    return name ? std::string(name) + " " + PresetName(f[f[2] == 1 ? 3 : 4]) : "Off";
}
static std::string StereoText(StereoChoice choice) {
    return choice == StereoChoice::Auto ? "Auto"
           : StereoLabel(choice == StereoChoice::Dibr ? StereoPreset::Dibr : StereoPreset::Native);
}
static std::string FrameCapText(const Profile &profile) {
    return profile.follow_headset ? "Follow headset" : std::to_string(profile.refresh_hz) + " FPS";
}
// What the launcher's choice row for `key` shows for a value: the label of the option it picks
// ("Medium"), else the value itself.
static std::string ShownChoice(const std::string &key, const std::optional<std::string> &value) {
    if (!value)
        return "Game default";
    for (const auto &row : Settings())
        if (row.keys.size() == 1 && row.keys[0] == key)
            for (const auto &option : row.options)
                if (SameValue(*value, option.values[0]))
                    return option.label;
    return *value;
}
std::vector<AppliedSetting> AppliedSettings(const Profile &before, const std::string &before_ini,
                                            const Candidate &candidate, int target_hz) {
    std::vector<AppliedSetting> out;
    const auto add = [&](const char *name, std::string value, std::string was) {
        out.push_back({name, value, was == value ? std::string{} : std::move(was)});
    };
    const auto after = AppliedProfile(before, candidate, target_hz);
    add("Stereo rendering", StereoText(after.stereo), StereoText(before.stereo));
    const auto &now = candidate.graphics;
    const auto was = ParseGraphics(VR::Ini::ValueOf(before_ini, "graphics_config"));
    add("Upscaler", UpscalerText(now), UpscalerText(was));
    add("Output scale", std::to_string(100 + now[1]) + "%", std::to_string(100 + was[1]) + "%");
    if (candidate.reduced_effects)
        out.push_back({"Shadows, fog and lighting", "Game defaults", {}});
    const auto dlss5 = [](const GraphicsFields &f) { return f[2] == 1 && f[5]; };
    if (dlss5(now) || dlss5(was))
        add("DLSS 5", dlss5(now) ? "On" : "Off", dlss5(was) ? "On" : "Off");
    for (const auto &edit : SettingEdits(candidate, target_hz)) {
        const auto old = InGame(before_ini, edit.key);
        if (edit.key == "upscale_focus")
            add("Foveated upscale", ShownChoice(edit.key, edit.value),
                ShownChoice(edit.key, old));
        else if (edit.key == "foveation")
            add("Foveated rendering", ShownChoice(edit.key, edit.value), ShownChoice(edit.key, old));
        // The preset's own model, named only when a pinned one is replaced.
        else if (edit.key == "dlss_model" && old && !SameValue(*old, *edit.value))
            add("DLSS model", "The preset's own", *old);
    }
    add("Game frame-rate cap", FrameCapText(after), FrameCapText(before));
    return out;
}
} // namespace Launcher::Benchmark
