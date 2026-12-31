// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#include "launch_settings.h"
#include "game_image.h"
#include "mods.h"
#include "core/vr/vr_ini.h"
#include "common/addon_content.h"
#include <nlohmann/json.hpp>
#include <pugixml.hpp>
#include <array>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace Launcher {
using Json = nlohmann::json;
std::string MigrateIni(const std::string &text, const std::vector<VR::Ini::Edit> &choices) {
    // Merely opening the launcher on a fresh install must leave the file for the game to create.
    if (choices.empty() && VR::Ini::Trim(text).empty())
        return text;
    std::vector<VR::Ini::Edit> edits;
    if (VR::Ini::ValueOf(text, "quick_fan_seen") != "1") {
        const auto pick = VR::Ini::ValueOf(text, "quick_arc_pick").value_or("");
        const auto style = VR::Ini::ValueOf(text, "quick_fan_style").value_or("");
        if (pick != "fan" && pick != "2" && pick != "sector" && pick != "1")
            edits.push_back({"quick_arc_pick", "fan"});
        edits.push_back({"quick_fan_style", style == "brass" || style == "1" ? "brass" : "lancet"});
        edits.push_back({"quick_fan_seen", "1"});
    }
    const auto graphics_seen = VR::Ini::ValueOf(text, "newgfx_096_seen");
    if (graphics_seen != "1" && graphics_seen != "true") {
        // The runtime retires the old water override once. A Wetness pick sets both keys,
        // but the launcher only queues values that differ from disk. Keep the water half
        // of an explicit pick even if only its wet-streets half needed writing.
        const bool picked_wetness = std::any_of(choices.begin(), choices.end(), [](const auto &edit) {
            return (edit.key == "water_reflections" || edit.key == "wet_streets") && edit.value;
        });
        if (!picked_wetness)
            edits.push_back({"water_reflections", std::nullopt});
        edits.push_back({"newgfx_096_seen", "1"});
    }
    if (edits.empty() && choices.empty())
        return text;
    edits.insert(edits.end(), choices.begin(), choices.end());
    return VR::Ini::ApplyEdits(text, edits);
}

bool SearchFinds(const std::string &needle, const std::string &text) {
    // A word counts where a word of the text starts with it: "turn" finds turning, not return.
    const auto starts_word = [&](const std::string &word) {
        for (auto at = text.find(word); at != std::string::npos; at = text.find(word, at + 1))
            if (at == 0 || !std::isalnum(static_cast<unsigned char>(text[at - 1])))
                return true;
        return false;
    };
    std::istringstream words(needle);
    std::string word;
    bool any = false;
    while (words >> word) {
        if (!starts_word(word))
            return false;
        any = true;
    }
    return any;
}

static const std::vector<VR::Ini::Edit> &RendererIni() {
    static const std::vector<VR::Ini::Edit> edits{
        {"stereo_mode", "2"},         {"dibr_seen", "1"},
        {"vfov_deg", "0"},            {"render_pitch_bias_deg", "0"},
        {"fov_margin_deg", "6"},
        {"frame_cap", "auto"},        {"ui_layer", "1"},
        {"menu_present", "layer"},    {"vr_menu", "1"},
        {"late_warp", "0"},           {"eye_size", "auto"},
        {"eye_sharpen", "0"},
        // The DLSS model follows the preset (K, or M for Ultra Quality and Balanced Plus). A scan
        // applied by 0.5.0 or 0.5.1 pinned K here, and nothing in the menus can change it back.
        {"dlss_model", "builtin"}};
    return edits;
}
std::string PatchFrameRate(const std::string &xml, int hz) {
    if(hz<30 || hz>360)throw std::runtime_error("Invalid frame-rate target.");
    pugi::xml_document doc;
    if (!doc.load_string(xml.c_str()))
        throw std::runtime_error("Invalid game patch.");
    const std::array<unsigned, 4> sites{0x02434840, 0x0243485A, 0x0243487E, 0x024348B3};
    std::array<int, 4> seen{};
    const float deadline = 1.f / float(hz);
    const auto bytes = reinterpret_cast<const unsigned char *>(&deadline);
    const char *hex = "0123456789ABCDEF";
    std::string value = "41C7442418";
    for (unsigned i = 0; i < 4; ++i) {
        value += hex[bytes[i] >> 4];
        value += hex[bytes[i] & 15];
    }
    for (auto meta : doc.child("Patch").children("Metadata"))
        if (std::string(meta.attribute("isEnabled").value()) == "true")
            for (auto line : meta.child("PatchList").children("Line")) {
                unsigned addr = std::stoul(line.attribute("Address").value(), nullptr, 16);
                for (size_t i = 0; i < sites.size(); ++i)
                    if (addr == sites[i]) {
                        if (++seen[i] != 1 ||
                            (std::string(line.attribute("Value").value()) != "41C74424188988883C" &&
                             std::string(line.attribute("Value").value()) != "41C7442418610B363C"))
                            throw std::runtime_error("Frame-deadline patch no "
                                                     "longer matches the audited template.");
                        line.attribute("Value").set_value(value.c_str());
                    }
            }
    if (std::any_of(seen.begin(), seen.end(), [](int x) { return x != 1; }))
        throw std::runtime_error("Missing frame-deadline patches.");
    std::ostringstream out;
    doc.save(out);
    return out.str();
}
std::string LaunchConfig(const std::string &text, const fs::path &home, int refresh_hz,
                         const std::optional<fs::path>& addons) {
    const auto path_text = [](const fs::path& path) {
        const auto text = path.u8string();
        return std::string(text.begin(), text.end());
    };
    auto json = text.empty() ? Json::object() : Json::parse(text);
    if (!json.is_object())
        throw std::runtime_error("config.json must contain an object.");
    for (const char *section : {"General", "GPU", "Vulkan"})
        if (json.contains(section) && !json[section].is_object())
            throw std::runtime_error(std::string("config.json has an invalid ") + section +
                                     " section.");
    auto &general = json["General"];
    general["home_dir"] = path_text(home);
    if (addons) general["addon_install_dir"] = path_text(*addons);
    // The VR resolution template allocates its eye targets from this. Its graphics heaps
    // (4080 + 2304 MiB) and the game's other startup allocations (1416 MiB) take 7800 of the
    // 8620 MiB this gives; 512 MiB more are the render resource cache's
    // (core/vr/bloodborne_render_jobs.cpp: with less free it keeps the game's 160 MiB, which
    // Laurence's opening cinematic overflows).
    general["extra_dmem_in_mbytes"] = 4012;
    general["show_splash"] = false;
    general["discord_rpc_enabled"] = false;
    auto &gpu = json["GPU"];
    if(!ValidGameRefreshHz(refresh_hz))throw std::runtime_error("Invalid launch refresh rate.");
    gpu["vblank_frequency"] = refresh_hz;
    gpu["dump_shaders"] = false;
    // Learned pipelines are kept and preloaded, so later launches compile less.
    auto &vulkan = json["Vulkan"];
    vulkan["pipeline_cache_enabled"] = true;
    vulkan["pipeline_cache_archived"] = false;
    vulkan["vkvalidation_enabled"] = false;
    vulkan["vkvalidation_sync_enabled"] = false;
    vulkan["vkvalidation_gpu_enabled"] = false;
    vulkan["vkcrash_diagnostic_enabled"] = false;
    vulkan["renderdoc_enabled"] = false;
    vulkan["vkguest_markers"] = false;
    vulkan["vkhost_markers"] = false;
    return json.dump(2) + "\n";
}
std::string LaunchIni(const std::string &text, StereoPreset preset, int refresh_hz, bool follow_headset,
                      bool stream_mirror) {
    if(!ValidGameRefreshHz(refresh_hz))throw std::runtime_error("Invalid launch refresh rate.");
    auto edits = RendererIni();
    edits.push_back({"coop_shared_items", std::nullopt}); // retired host-forwarded pickups
    // Zero means keep the runtime's display rate. Gameplay's cap is still set in
    // config.json and the private game patch using the resolved numeric rate.
    edits.push_back({"refresh_hz",follow_headset ? "0" : std::to_string(refresh_hz)});
    // The frame-rate hooks' cap: following the headset, game_fps=0 holds the game at the
    // headset's own refresh and follows a change made mid-game (the rate the session reports,
    // else the shortest frame period seen: never a runtime's throttled period, 60d6d78f1);
    // otherwise the chosen rate.
    edits.push_back({"game_fps", follow_headset ? "0" : std::to_string(refresh_hz)});
    edits.push_back({"stereo", "1"});
    if (preset == StereoPreset::Dibr)
        edits.push_back({"late_warp", "1"});
    // The streaming mirror (Profile::stream_mirror): every frame, both eyes in one wide picture.
    // Off takes back only its own values, so a desktop_mirror_view set by hand (left, game) stays.
    if (stream_mirror) {
        edits.push_back({"desktop_mirror", "1"});
        edits.push_back({"desktop_mirror_view", "wide"});
    } else if (const auto view = VR::Ini::ValueOf(text, "desktop_mirror_view").value_or("");
               view == "wide" || view == "3") {
        edits.push_back({"desktop_mirror_view", std::nullopt});
        if (VR::Ini::ValueOf(text, "desktop_mirror").value_or("") == "1")
            edits.push_back({"desktop_mirror", std::nullopt});
    }
    return VR::Ini::ApplyEdits(text, edits);
}
bool MirrorOff(const std::string &value) {
    char *end{};
    const float every = std::strtof(value.c_str(), &end);
    return end != value.c_str() && std::lround(every) <= 0;
}
std::optional<std::string> AppVersion(const fs::path &param_sfo) {
    return Common::Addons::SfoText(param_sfo, "APP_VER");
}
namespace {
enum class LimiterCheck { Original, Unreadable, Incomplete, Patched, Unknown };

LimiterCheck CheckLimiter(const fs::path& eboot) {
    // Same five required signatures as run_probe.py. The optional replacement bytes
    // identify known edits from bbvr_patch.xml solely to explain a rejection.
    struct Site {
        std::uint32_t address;
        std::array<std::uint8_t, 6> original;
        std::size_t length;
        std::optional<std::array<std::uint8_t, 6>> patched;
    };
    static constexpr Site sites[]{
        {0x02434ADA, {0x0f, 0x84, 0x9a, 0x00, 0x00, 0x00}, 6, {{0xe9, 0x9b, 0x00, 0x00, 0x00, 0x90}}},
        {0x02434BAC, {0xe4, 0x47, 0x8f, 0x02}, 4, {{0xe0, 0x47, 0x8f, 0x02}}},
        {0x02434BB6, {0xde, 0x47, 0x8f, 0x02}, 4, {{0x9e, 0x49, 0x8f, 0x02}}},
        {0x04D29390, {0x6f, 0x12, 0x83, 0x3a}, 4, std::nullopt},
        {0x04D29558, {0x6f, 0x12, 0x83, 0xba}, 4, std::nullopt}};
    GameImage image(eboot);
    auto result = LimiterCheck::Original;
    for (const auto& site : sites) {
        std::array<std::uint8_t, 6> bytes{};
        if (!image.Read(site.address, bytes.data(), site.length)) {
            if (image.State() == GameImage::Status::Unreadable)
                return LimiterCheck::Unreadable;
            if (image.State() == GameImage::Status::Incomplete)
                return LimiterCheck::Incomplete;
            return LimiterCheck::Unknown;
        }
        if (bytes == site.original)
            continue;
        if (!site.patched || bytes != *site.patched)
            result = LimiterCheck::Unknown;
        else if (result == LimiterCheck::Original)
            result = LimiterCheck::Patched;
    }
    return result;
}

bool SupportedMetadata(const std::optional<std::string>& version) {
    return version == "01.00" || version == "01.09";
}

// A directory hides the lower layer only for files it actually supplies.
bool Supplies(const fs::path& file) {
    std::error_code ec;
    const auto status = fs::status(file, ec);
    if (status.type() == fs::file_type::not_found || fs::is_directory(status))
        return false;
    if (ec || !fs::is_regular_file(status))
        throw std::runtime_error("Cannot read a game file in an update or mods folder.");
    return true;
}
// HostFsBackend tries the exact path first, then matches individual components on Linux.
// Only look inside a mounted layer this way. The layer names themselves are case-sensitive.
fs::path LoosePath(const fs::path& layer, const fs::path& relative) {
    const auto direct = layer / relative;
#ifndef _WIN32
    if (!fs::exists(direct)) {
        auto current = layer;
        for (const auto& part : relative) {
            if (fs::exists(current / part)) {
                current /= part;
                continue;
            }
            if (!fs::is_directory(current))
                return direct;
            const auto matches = [](unsigned char a, unsigned char b) {
                return std::tolower(a) == std::tolower(b);
            };
            bool found = false;
            for (const auto& entry : fs::directory_iterator(current)) {
                const auto name = entry.path().filename();
                if (std::equal(name.native().begin(), name.native().end(),
                               part.native().begin(), part.native().end(), matches)) {
                    current = entry.path();
                    found = true;
                    break;
                }
            }
            if (!found)
                return direct;
        }
        return current;
    }
#endif
    return direct;
}

// Match MntPoints::Mount. An installed -UPDATE suppresses -patch even for missing files.
// Stop once the caller has found everything it needs, or at an opaque archive.
template <class Visit>
bool VisitGameLayers(const fs::path& root, Visit visit) {
    bool have_update = false;
    for (const std::string_view suffix : {"-mods", "-UPDATE", "-patch", ""}) {
        if (have_update && suffix == "-patch")
            continue;
        auto layer = root;
        layer += suffix;
        if (!fs::is_directory(layer)) {
            layer += ".zar";
            if (fs::is_regular_file(layer) && fs::file_size(layer) != 0)
                return false;
            continue;
        }
        if (suffix == "-UPDATE")
            have_update = true;
        if (visit(layer, suffix))
            break;
    }
    return true;
}
} // namespace

GameFiles ResolveGameFiles(const fs::path& selected) {
    const auto root = Mods::GameRoot(selected);
    const auto sfo = fs::path("sce_sys") / "param.sfo";
    const auto base_metadata = LoosePath(root, sfo);
    GameFiles files{{}, {}, base_metadata, {}};
    // Managed packages can only supply dvdroot_ps4. Other layers can override either file.
    const bool resolved = VisitGameLayers(root, [&](const fs::path& layer, std::string_view suffix) {
        if (files.executable.empty()) {
            const auto exe = LoosePath(layer, selected.filename());
            if (Supplies(exe)) {
                files.executable = exe;
                files.source = suffix;
            }
        }
        if (files.metadata.empty()) {
            const auto meta = suffix.empty() ? base_metadata : LoosePath(layer, sfo);
            if (Supplies(meta))
                files.metadata = meta;
        }
        return !files.executable.empty() && !files.metadata.empty();
    });
    if (!resolved)
        throw std::runtime_error("A .zar archive may override eboot.bin or param.sfo. "
                                 "Extract that layer before checking the game version.");
    // A shadowed -patch must never become the fallback, even if selected directly.
    if (files.executable.empty())
        files.executable = root / selected.filename();
    if (files.metadata.empty())
        files.metadata = base_metadata;
    return files;
}

bool BundledOldHunters(const fs::path& game) try {
    constexpr std::array areas{"m34_00_00_00", "m35_00_00_00", "m36_00_00_00"};
    std::array<bool, areas.size()> folders{}, maps{};
    bool complete = false;
    VisitGameLayers(Mods::GameRoot(game / "eboot.bin"), [&](const fs::path& layer, std::string_view) {
        const auto map = LoosePath(layer, "dvdroot_ps4/map");
        if (!fs::is_directory(map))
            return false;
        complete = true;
        for (std::size_t i = 0; i < areas.size(); ++i) {
            folders[i] = folders[i] || fs::is_directory(LoosePath(map, areas[i]));
            const auto msb = fs::path("MapStudio") / (std::string(areas[i]) + ".msb.dcx");
            maps[i] = maps[i] || fs::is_regular_file(LoosePath(map, msb));
            complete = complete && folders[i] && maps[i];
        }
        return complete;
    });
    return complete;
} catch (const fs::filesystem_error&) {
    return false; // Optional map discovery must never block launch.
}

std::string CheckGameBuild(const fs::path& selected) {
    return CheckGameBuild(ResolveGameFiles(selected));
}

std::string CheckGameBuild(const GameFiles& files) {
    const auto& eboot = files.executable;
    const auto& sfo = files.metadata;
    std::error_code ec;
    const auto version = fs::is_regular_file(sfo, ec) ? AppVersion(sfo) : std::nullopt;
    if (sfo != files.base_metadata && fs::is_regular_file(files.base_metadata)) {
        const auto title = Common::Addons::SfoText(files.base_metadata, "TITLE_ID");
        if (!title || !Common::Addons::TitleId(*title) ||
            title != Common::Addons::SfoText(sfo, "TITLE_ID"))
            throw std::runtime_error("The base game and its update or mods folder need matching TITLE_IDs.");
    }
    std::string reason, advice;
    switch (CheckLimiter(eboot)) {
    case LimiterCheck::Original:
        // Updated installations can retain 01.00 metadata. Keep it for the launch-time patches.
        if (SupportedMetadata(version))
            return *version;
        reason = "The executable passed, but the game metadata is missing or unsupported.";
        advice = "Choose a complete 1.09 installation with 01.00 or 01.09 metadata.";
        break;
    case LimiterCheck::Unreadable:
        reason = "Cannot read eboot.bin.";
        advice = "Check file access and make sure the copy is available locally.";
        break;
    case LimiterCheck::Incomplete:
        reason = "eboot.bin is too short for the 1.09 checks.";
        advice = "Check that the transfer finished.";
        break;
    case LimiterCheck::Patched:
        reason = "eboot.bin contains a known frame limiter patch.";
        advice = "Use the unmodified eboot.bin from your 1.09 update.";
        break;
    case LimiterCheck::Unknown:
        reason = "eboot.bin does not match the supported 1.09 executable.";
        advice = "Check for an older or modified copy.";
        break;
    }
    if (!files.source.empty())
        reason = "Using " + files.source + "/eboot.bin. " + reason;
    const auto size = fs::file_size(eboot, ec);
    throw std::runtime_error(reason + " " + advice + "\nAPP_VER " + version.value_or("unknown") +
                             " / eboot.bin " + (ec ? "size unavailable" : std::to_string(size) + " bytes"));
}
std::string PatchForVersion(const std::string &xml, const std::string &version) {
    if (version != "01.00" && version != "01.09")
        throw std::runtime_error("Unsupported game metadata for Bldbrne-VR patches.");
    pugi::xml_document document;
    if (!document.load_buffer(xml.data(), xml.size(), pugi::parse_full) ||
        !document.child("Patch"))
        throw std::runtime_error("bbvr_patch.xml is invalid. Use a complete Bldbrne-VR package.");
    size_t count = 0;
    for (auto metadata : document.child("Patch").children("Metadata")) {
        auto app_version = metadata.attribute("AppVer");
        const std::string_view original = app_version.value();
        if (original != "01.00" && original != "01.09")
            throw std::runtime_error("bbvr_patch.xml contains unsupported version metadata. "
                                     "Use the patch file included with Bldbrne-VR.");
        app_version.set_value(version.c_str());
        ++count;
    }
    if (count == 0)
        throw std::runtime_error("bbvr_patch.xml contains no patches. Use a complete Bldbrne-VR package.");
    std::ostringstream output;
    document.save(output, "    ", pugi::format_default, pugi::encoding_utf8);
    return output.str();
}
std::string PatchIntelSfx(const std::string &xml, const fs::path &eboot, bool enabled) {
    pugi::xml_document document;
    if (!document.load_buffer(xml.data(), xml.size(), pugi::parse_full))
        throw std::runtime_error("Invalid game patch file.");
    auto metadata = document.child("Patch").find_child_by_attribute(
        "Metadata", "Name", "Intel 12th Gen+ SFX workaround");
    if (!metadata) {
        if (enabled)
            throw std::runtime_error("This package does not include the Intel SFX workaround.");
        return xml;
    }
    // The signature below is meaningful only for this exact patch. Reject a damaged
    // or ambiguous package instead of reporting protection that was not applied.
    const auto line = metadata.child("PatchList").child("Line");
    size_t matching_entries = 0;
    for (const auto entry : document.child("Patch").children("Metadata"))
        if (std::string_view(entry.attribute("Name").value()) == "Intel 12th Gen+ SFX workaround")
            ++matching_entries;
    if (matching_entries != 1 || !metadata.attribute("isEnabled") ||
        std::string_view(metadata.attribute("AppElf").value()) != "eboot.bin" ||
        !line || line.next_sibling("Line") ||
        std::string_view(line.attribute("Type").value()) != "bytes" ||
        std::string_view(line.attribute("Address").value()) != "0x02CF83E0" ||
        std::string_view(line.attribute("Value").value()) != "c3")
        throw std::runtime_error("The Intel SFX patch is invalid. Use a complete Bldbrne-VR package.");
    if (enabled) {
        // Bloodborne 1.09: emoose's workaround returns before this function's prologue.
        // Check the exact site in addition to CheckGameBuild's frame-limiter signatures.
        constexpr unsigned char expected[]{0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56,
                                           0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x81, 0xec,
                                           0xc8, 0x00, 0x00, 0x00};
        unsigned char actual[sizeof(expected)]{};
        GameImage image(eboot);
        if (!image.Read(0x02cf83e0, actual, sizeof(actual)) ||
            !std::equal(std::begin(expected), std::end(expected), actual))
            throw std::runtime_error("The Intel SFX workaround does not match this game executable. "
                                     "Use the unmodified Bloodborne 1.09 executable.");
    }
    metadata.attribute("isEnabled").set_value(enabled ? "true" : "false");
    std::ostringstream output;
    document.save(output, "    ", pugi::format_default, pugi::encoding_utf8);
    return output.str();
}
std::string PatchFlatScreen(const std::string &xml, bool flat) {
    if (!flat)
        return xml;
    pugi::xml_document document;
    if (!document.load_buffer(xml.data(), xml.size(), pugi::parse_full))
        throw std::runtime_error("Invalid game patch file.");
    size_t found = 0;
    for (auto entry : document.child("Patch").children("Metadata")) {
        const std::string_view name = entry.attribute("Name").value();
        const bool size = name.starts_with("Resolution Patch ") && name.ends_with(" VR");
        if ((size || name.starts_with("VR Light Grid ")) && entry.attribute("isEnabled")) {
            entry.attribute("isEnabled").set_value("false");
            found += size;
        }
    }
    if (found == 0)
        throw std::runtime_error("This package has no headset resolution patch to switch off.");
    std::ostringstream output;
    document.save(output, "    ", pugi::format_default, pugi::encoding_utf8);
    return output.str();
}
std::string PatchNonAggro(const std::string &xml, bool enabled) {
    pugi::xml_document document;
    if (!document.load_buffer(xml.data(), xml.size(), pugi::parse_full))
        throw std::runtime_error("Invalid game patch file.");
    auto metadata =
        document.child("Patch").find_child_by_attribute("Metadata", "Name", "Non-aggro mode");
    if (!metadata) {
        if (enabled)
            throw std::runtime_error("This package does not include Non-aggro mode.");
        return xml;
    }
    // Exactly the one-byte flag write: a damaged package must not write anything else.
    const auto line = metadata.child("PatchList").child("Line");
    size_t entries = 0;
    for (const auto entry : document.child("Patch").children("Metadata"))
        if (std::string_view(entry.attribute("Name").value()) == "Non-aggro mode")
            ++entries;
    if (entries != 1 || !metadata.attribute("isEnabled") ||
        std::string_view(metadata.attribute("AppElf").value()) != "eboot.bin" || !line ||
        line.next_sibling("Line") || std::string_view(line.attribute("Type").value()) != "bytes" ||
        std::string_view(line.attribute("Address").value()) != "0x0593E88E" ||
        std::string_view(line.attribute("Value").value()) != "01")
        throw std::runtime_error("The Non-aggro patch is invalid. Use a complete Bldbrne-VR package.");
    metadata.attribute("isEnabled").set_value(enabled ? "true" : "false");
    std::ostringstream output;
    document.save(output, "    ", pugi::format_default, pugi::encoding_utf8);
    return output.str();
}
} // namespace Launcher
