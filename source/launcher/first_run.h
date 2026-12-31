// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once

#include "core/vr/vr_ini.h"
#include <filesystem>
#include <system_error>
#include <vector>

namespace Launcher {
// Both launchers create user/ before checking first-run defaults. A missing
// launcher.json alone can also mean a reset. Any prior data or read error
// keeps the player's gameplay settings, even if vr.ini lacks newer keys.
inline bool FreshPlayerData(const std::filesystem::path &root) {
    namespace fs = std::filesystem;
    std::error_code error;
    const auto user = root / "user";
    if (!fs::is_directory(fs::symlink_status(user, error)) || error ||
        !fs::is_empty(user, error) || error)
        return false;
    for (fs::directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        if (it->path() == user)
            continue;
        // The Linux launcher holds this lock during its first-run check.
        if (it->path().filename() == "play.lock" &&
            fs::is_regular_file(it->symlink_status(error)) && !error)
            continue;
        return false;
    }
    return !error;
}

// Keep the runtime's missing-key defaults for older profiles. In particular,
// existing players may already have calibrated Gun angle for the original grip.
inline std::vector<VR::Ini::Edit> NewPlayerAssists() {
    // Leave dodge timing at the runtime default. Arcade adds its own frame.
    return {{"gun_controller_aligned", "1"}};
}
} // namespace Launcher
