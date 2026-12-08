// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once
#include <filesystem>
#include <iterator>

// The launcher's pictures are files in assets\ beside it, never inside an exe (2026-11-29:
// nothing goes inside an exe that trips an antivirus). Velopack copies every resource of the launcher into
// the install folder's starter, and 1.4 MB of pictures in a small program got it flagged as a
// dropper (31 of 63 engines on VirusTotal by 0.9.78); compiled into the code they were still a large
// block of compressed data. The exes now carry only their program, the small icon, the manifest
// and the publisher block (package.ps1 checks). The build copies these files beside the launcher
// and its tests (CMakeLists.txt BBVR_LAUNCHER_ASSETS); packages ship them in the same place.
#define IDR_CONTROLLER_QUEST_LEFT 201
#define IDR_CONTROLLER_QUEST_RIGHT 202
#define IDR_CONTROLLER_PSVR2_LEFT 203
#define IDR_CONTROLLER_PSVR2_RIGHT 204
#define IDR_CONTROLLER_FRAME_LEFT 205
#define IDR_CONTROLLER_FRAME_RIGHT 206
#define IDR_CONTROLLER_INDEX_LEFT 207
#define IDR_CONTROLLER_INDEX_RIGHT 208

#define IDR_THEME_YHARNAM 220
#define IDR_THEME_LEATHER 221
#define IDR_THEME_FRAME 222
#define IDR_THEME_BUTTON_FRAME 223
#define IDR_THEME_LAUNCH_PLAQUE 224
#define IDR_THEME_CABINET_FRAME 225
#define IDR_THEME_HARDWARE 226
#define IDR_THEME_SCROLLBAR 227

namespace Launcher {
struct AssetFile {
    int id;
    const wchar_t* path; // under assets\, as in the source tree's launcher/assets
};
inline constexpr AssetFile kAssetFiles[]{
    {IDR_CONTROLLER_QUEST_LEFT, L"controllers/quest-left.png"},
    {IDR_CONTROLLER_QUEST_RIGHT, L"controllers/quest-right.png"},
    {IDR_CONTROLLER_PSVR2_LEFT, L"controllers/psvr2-left.png"},
    {IDR_CONTROLLER_PSVR2_RIGHT, L"controllers/psvr2-right.png"},
    {IDR_CONTROLLER_FRAME_LEFT, L"controllers/frame-left.png"},
    {IDR_CONTROLLER_FRAME_RIGHT, L"controllers/frame-right.png"},
    {IDR_CONTROLLER_INDEX_LEFT, L"controllers/index-left.png"},
    {IDR_CONTROLLER_INDEX_RIGHT, L"controllers/index-right.png"},
    {IDR_THEME_YHARNAM, L"theme/yharnam.jpg"},
    {IDR_THEME_LEATHER, L"theme/leather.png"},
    {IDR_THEME_FRAME, L"theme/frame.png"},
    {IDR_THEME_BUTTON_FRAME, L"theme/button-frame.png"},
    {IDR_THEME_LAUNCH_PLAQUE, L"theme/launch-plaque.png"},
    {IDR_THEME_CABINET_FRAME, L"theme/cabinet-frame.png"},
    {IDR_THEME_HARDWARE, L"theme/hardware.png"},
    {IDR_THEME_SCROLLBAR, L"theme/scrollbar-eye.png"},
};

// The picture's file under `assets` (the folder beside the exe), or an empty path for an unknown id.
inline std::filesystem::path AssetFilePath(const std::filesystem::path& assets, int id) {
    for (const auto& file : kAssetFiles)
        if (file.id == id)
            return (assets / file.path).lexically_normal();
    return {};
}
} // namespace Launcher
