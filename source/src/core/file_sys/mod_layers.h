// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace GameMods {
namespace fs = std::filesystem;
inline constexpr std::string_view Owner = "Bldbrne-VR imported loose assets v1";

inline bool PlainDirectory(const fs::path& path) {
#ifdef _WIN32
    const auto flags = GetFileAttributesW(path.c_str());
    return flags != INVALID_FILE_ATTRIBUTES &&
           (flags & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == FILE_ATTRIBUTE_DIRECTORY;
#else
    std::error_code ec;
    return fs::is_directory(fs::symlink_status(path, ec));
#endif
}

inline bool Owned(const fs::path& package, const char* filename = "bbvr-package") {
    const auto marker = package / filename;
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(marker, ec)) || fs::file_size(marker, ec) != Owner.size())
        return false;
    char text[Owner.size()]{};
    std::ifstream in(marker, std::ios::binary);
    return in.read(text, sizeof(text)) && std::string_view(text, sizeof(text)) == Owner;
}

inline fs::path Library(fs::path game) {
    if (game.extension() == ".zar") game.replace_extension();
    return game += "-bbvr-mods";
}

// A plan contains labels, never filesystem paths. Resolve labels only against packages
// discovered below. The optional compatibility layer is published with the same plan.
inline constexpr auto PlanName = "bbvr-load-v2.json";
inline constexpr auto CacheMarker = "bbvr-generated-v2";
inline fs::path Cache(const fs::path& library, int slot) {
    return library / (slot == 0 ? "bbvr-cache-a" : "bbvr-cache-b");
}
inline std::string Label(const fs::path& package) {
    const auto name = package.stem().u8string();
    return {name.begin(), name.end()};
}
struct Plan {
    std::string mode{"smart"};
    std::vector<std::string> order, active;
    std::string inputs, output;
    size_t merged{}, overrides{};
    int slot{-1};
    bool valid{true};
    template<class List, class Path>
    void Sort(List& list, Path path) const {
        std::map<std::string, size_t> rank;
        for (size_t i = 0; i < order.size(); ++i) rank.emplace(order[i], i);
        const auto priority = [&](const fs::path& p) {
            auto it = rank.find(Label(p));
            return it == rank.end() ? order.size() : it->second;
        };
        std::sort(list.begin(), list.end(), [&](const auto& a, const auto& b) {
            const auto x = priority(path(a)), y = priority(path(b));
            return x != y ? x < y : path(a) < path(b);
        });
    }
};
inline Plan ReadPlan(const fs::path& library) {
    Plan p;
    const auto file = library / PlanName;
    std::error_code ec;
    const auto status = fs::symlink_status(file, ec);
    if (status.type() == fs::file_type::not_found) return p;
    p.valid = false;
    if (ec || !fs::is_regular_file(status) || fs::file_size(file, ec) > 4 * 1024 * 1024 || ec)
        return p;
    std::ifstream in(file, std::ios::binary);
    if (!in) return p;
    using Json = nlohmann::json;
    const auto j = Json::parse(in, nullptr, false);
    if (!j.is_object() || !j.contains("version") || j["version"] != 2 ||
        !j.contains("mode") || !(j["mode"] == "smart" || j["mode"] == "strict" || j["mode"] == "priority") ||
        !j.contains("slot") || !(j["slot"] == -1 || j["slot"] == 0 || j["slot"] == 1) ||
        !j.contains("inputs") || !j["inputs"].is_string() ||
        !j.contains("output") || !j["output"].is_string()) return p;
    for (const auto* key : {"order", "active"}) {
        if (!j.contains(key) || !j[key].is_array()) return p;
        for (const auto& item : j[key]) if (!item.is_string()) return p;
    }
    if ((j["slot"] == -1) != j["output"].get_ref<const std::string&>().empty() ||
        (j["slot"] != -1 && (j["mode"] != "smart" || j["active"].size() < 2 ||
                             j["inputs"].get_ref<const std::string&>().empty()))) return p;
    j["order"].get_to(p.order);
    j["active"].get_to(p.active);
    j["mode"].get_to(p.mode);
    j["inputs"].get_to(p.inputs);
    j["output"].get_to(p.output);
    j["slot"].get_to(p.slot);
    if (j.contains("merged") && j["merged"].is_number_unsigned()) j["merged"].get_to(p.merged);
    if (j.contains("overrides") && j["overrides"].is_number_unsigned()) j["overrides"].get_to(p.overrides);
    p.valid = true;
    return p;
}

// A complete, staged package becomes visible with one directory rename.
// This list is collected at mount time. The game's unchanged asset reads use its normal backends.
inline std::vector<fs::path> Active(const fs::path& game, bool bypass = false,
                                   Plan* mounted = nullptr) {
    std::vector<fs::path> out;
    if (bypass) return out;
    const auto library = Library(game);
    std::error_code ec;
    if (!PlainDirectory(library)) return out;
    for (fs::directory_iterator it(library, ec), end; !ec && it != end; it.increment(ec)) {
        const auto& p = it->path();
        if (p.extension() == ".on" && PlainDirectory(p) && Owned(p) &&
            PlainDirectory(p / "content") && PlainDirectory(p / "content" / "dvdroot_ps4"))
            out.push_back(p);
    }
    if (out.empty()) return out;
    auto plan = ReadPlan(library);
    plan.Sort(out, [](const auto& path) -> const auto& { return path; });
    if (plan.slot >= 0 && plan.active.size() == out.size() &&
        std::equal(out.begin(), out.end(), plan.active.begin(),
                   [](const auto& path, const auto& name) { return Label(path) == name; })) {
        const auto cache = Cache(library, plan.slot);
        if (PlainDirectory(cache) && PlainDirectory(cache / "content") &&
            PlainDirectory(cache / "content" / "dvdroot_ps4") &&
            Owned(cache, CacheMarker))
            out.insert(out.begin(), cache);
    }
    if (mounted) *mounted = std::move(plan);
    return out;
}

// Diagnostic identity of the import and load order, not an integrity check.
// Read at most one tiny import record per package. Never hash game assets at mount.
inline std::string Summary(const Plan& plan, const std::vector<fs::path>& layers, bool bypass) {
    if (bypass) return "Imported mods skipped for this session";
    std::uint64_t id = 14695981039346656037ull;
    auto mix = [&](std::string_view s) {
        for (unsigned char c : s) id = (id ^ c) * 1099511628211ull;
        id = (id ^ 255u) * 1099511628211ull;
    };
    mix(plan.mode);
    size_t count = 0;
    std::string names;
    bool match = plan.valid, truncated = false, partial = false;
    for (const auto& path : layers) {
        if (path.extension() != ".on") {
            mix(plan.output);
            continue;
        }
        auto name = Label(path);
        match &= count < plan.active.size() && name == plan.active[count];
        ++count;
        mix(name);
        const auto metadata = path / "bbvr-import-v1";
        const auto record = metadata / "content.id";
        std::error_code ec;
        char data[64];
        bool known = false;
        if (PlainDirectory(metadata) && fs::is_regular_file(fs::symlink_status(record, ec))) {
            std::ifstream file(record, std::ios::binary);
            file.read(data, sizeof(data));
            if (file.eof() && file.gcount() > 0) {
                mix({data, static_cast<size_t>(file.gcount())});
                known = true;
            }
        }
        partial |= !known;
        if (truncated || names.size() + name.size() > 420) {
            truncated = true;
            continue;
        }
        for (char& c : name) if (static_cast<unsigned char>(c) < 32) c = '?';
        if (!names.empty()) names += " > ";
        names += name;
    }
    std::string line = "Imported mods " + std::to_string(count) + " mode=" + plan.mode;
    if (match && count == plan.active.size()) {
        line += " merged_tables=" + std::to_string(plan.merged) +
                " overrides=" + std::to_string(plan.overrides);
    }
    return line + " id=" + std::to_string(id) + (partial ? " (partial)" : "") +
           " order=" + names + (truncated ? " ..." : "");
}
} // namespace GameMods
