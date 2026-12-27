// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#pragma once

#include <string_view>

// The folder of compiled shaders of one kind of session (user/cache/<title ID><suffix>): native
// stereo's keeps the title ID alone, as every install has it. Each kind has its own since
// 2026-12-24: a program's draws look its permutations up by the resources of the first one loaded,
// so in one folder the lamps' shaders were built again in play after each switch between the
// headset and the flat screen (15 of them and their pipelines at one place).
// Shared by the runtime (video_core/cache_storage.cpp) and the launcher.
namespace VR::ShaderCacheName {

inline constexpr std::string_view Native = "";
inline constexpr std::string_view Dibr = "-dibr";
inline constexpr std::string_view Flat = "-flat";

constexpr std::string_view Suffix(bool native_stereo, bool headset) {
    return native_stereo ? Native : headset ? Dibr : Flat;
}

/// A folder's kind: true when `folder` is a title ID (four capitals, five digits) and `suffix`.
constexpr bool IsFolder(std::string_view folder, std::string_view suffix) {
    if (folder.size() < 9 || folder.substr(9) != suffix) {
        return false;
    }
    for (size_t i = 0; i < 9; ++i) {
        const char c = folder[i];
        if (i < 4 ? c < 'A' || c > 'Z' : c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}
constexpr bool IsFolder(std::string_view folder) {
    return IsFolder(folder, Native) || IsFolder(folder, Dibr) || IsFolder(folder, Flat);
}

} // namespace VR::ShaderCacheName
