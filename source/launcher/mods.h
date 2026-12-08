// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once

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
struct Report {
    size_t files{};
    std::vector<std::string> conflicts, overrides, shared;
    bool has_file_list{};
};
fs::path GameRoot(const fs::path& executable);
std::vector<Package> List(const fs::path& game);
Package Import(const fs::path& game, const fs::path& zip);
Report Scan(const fs::path& game, const Package& package);
Package Toggle(const fs::path& game, const Package& package, const Report& reviewed);
void Remove(const fs::path& game, const Package& package);
void CheckForLaunch(const fs::path& game, const fs::path& runtime);
} // namespace Launcher::Mods
