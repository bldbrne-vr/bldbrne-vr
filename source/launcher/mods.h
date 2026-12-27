// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace Launcher::Mods {
namespace fs = std::filesystem;
struct Package {
    fs::path path;
    bool enabled{};
    bool Interrupted() const { return path.extension() == ".removing" || path.extension() == ".importing"; }
};
struct ZipPreview {
    fs::path zip;
    std::string token;
    std::vector<std::string> folders;
    std::vector<size_t> bbhost_folders;
    size_t skipped{};
    bool NeedsChoice() const { return skipped || folders.size() > 1; }
    bool HasBbhostExtras(size_t index) const {
        return std::find(bbhost_folders.begin(), bbhost_folders.end(), index) != bbhost_folders.end();
    }
};
struct Options {
    std::string mode; // empty = current mode for this game
    int position{-1}; // selected mod's zero-based priority, -1 = unchanged
};
struct Report {
    Options options;
    std::string reviewed;
    size_t positions{};
    bool pending{};
    bool priority_changed{}; // User preview, distinct from a compatibility cache needing a rebuild.
    std::vector<std::string> warnings, resolved, cautions;
    size_t files{};
    std::vector<std::string> conflicts, overrides, shared;
    bool has_file_list{};
    bool bbhost_extras{};
};
inline fs::path GameRoot(const fs::path& exe) {
    auto p = fs::absolute(exe).parent_path();
    auto name = p.filename().native();
    for (const fs::path suffix : {"-mods", "-patch", "-UPDATE"}) {
        if (name.size() > suffix.native().size() && name.ends_with(suffix.native())) {
            auto base = p.parent_path() / name.substr(0, name.size() - suffix.native().size());
            auto archive = base;
            archive += ".zar";
            if (fs::is_directory(base) || fs::is_regular_file(archive)) return base;
        }
    }
    return p;
}
std::vector<Package> List(const fs::path& game);
int EnabledCount(const fs::path& game);
ZipPreview PreviewZip(const fs::path& zip);
Package Import(const fs::path& game, const fs::path& zip, const std::string& token = {}, size_t folder = 0);
Report Scan(const fs::path& game, const Package& package, const Options& options = {});
void Apply(const fs::path& game, const Package& package, const Report& reviewed);
Package Toggle(const fs::path& game, const Package& package, const Report& reviewed);
void Remove(const fs::path& game, const Package& package);
void CheckForLaunch(const fs::path& game, const fs::path& runtime, bool bypass = false);
} // namespace Launcher::Mods
