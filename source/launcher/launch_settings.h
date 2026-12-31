// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once
#include <filesystem>
#include <optional>
#include <string>

namespace Launcher {
namespace fs = std::filesystem;
inline constexpr int MinGameRefreshHz = 30, MaxGameRefreshHz = 240;
constexpr bool ValidGameRefreshHz(int hz) { return hz >= MinGameRefreshHz && hz <= MaxGameRefreshHz; }
std::string LaunchConfig(const std::string &text, const fs::path &home, int refresh_hz = 90,
                         const std::optional<fs::path>& addons = std::nullopt);
bool BundledOldHunters(const fs::path &game);
bool SearchFinds(const std::string &needle, const std::string &text);
enum class StereoPreset { Native, Dibr };
// vr.ini desktop_mirror: the value shows no headset frame in the window (vr_session.cpp reads it as
// a number, rounded and never below 0).
bool MirrorOff(const std::string &value);
std::string LaunchIni(const std::string &text, StereoPreset preset = StereoPreset::Native, int refresh_hz = 90, bool follow_headset = false, bool stream_mirror = false);
// The selected path stays unchanged. These are the files the runtime will see under /app0.
struct GameFiles {
    fs::path executable, metadata, base_metadata;
    std::string source;
    bool operator==(const GameFiles&) const = default;
};
GameFiles ResolveGameFiles(const fs::path& selected);
std::string CheckGameBuild(const GameFiles& files);
std::string CheckGameBuild(const fs::path& selected);
// Adapt only the launch-time patch copy to the validated game metadata.
std::string PatchFrameRate(const std::string& xml,int hz);
std::string PatchForVersion(const std::string &xml, const std::string &version);
// Optional effects workaround; verifies the supported function before enabling the launch copy.
std::string PatchIntelSfx(const std::string &xml, const fs::path &eboot, bool enabled);
// Non-aggro mode (the launcher only, off by default): Kyo's Player Stealth, one byte of the game's
// own debug flags (zero-initialised data), so enemies do not see you until you attack them.
std::string PatchNonAggro(const std::string &xml, bool enabled);
// The flat screen: the headset's render size and its light grid (the patches named "Resolution
// Patch ... VR" and "VR Light Grid ...") are switched off, so the game renders its own 16:9. Off:
// the text as it is.
std::string PatchFlatScreen(const std::string &xml, bool flat);
// param.sfo's APP_VER ("01.00" or "01.09"), nullopt when it cannot be read.
std::optional<std::string> AppVersion(const fs::path &param_sfo);

// The measured 90 Hz native headset preset (native asymmetric eyes at 90 Hz), without its diagnostics. FAST_TOGGLES is left to the build's
// own default mask, which is the preset's.
inline constexpr const wchar_t *RendererEnvironment[]{
    L"VR_NATIVE_STEREO=1",
    // Each eye renders exactly its lens frustum (and the headset-size resolution template).
    L"VR_NATIVE_ASYMMETRIC=1",
    // The stream buffer's shadow in VR, cached memory in a flat run (buffer.cpp).
    L"VR_STREAM_MEM=auto",
    L"VR_NATIVE_REUSE_DESCRIPTORS=1",
    L"VR_NATIVE_REUSE_CAMERA=1",
    L"VR_NATIVE_COALESCE_COPIES=1",
    L"VR_STEREO_MIN_HOLD_ONE=1",
    L"VR_REUSE_SLEEP_TIMER=1",
    L"VR_FAST_MUTEX=1",
    L"VR_NATIVE_BATCH_REGISTRY=1",
    L"VR_LARGE_BIND_MEMO=1",
    L"VR_EXTRA_LARGE_BIND_MEMO=1",
    L"VR_RETIRED_UPLOAD_PREFLIGHT=1",
    L"VR_REUSE_READONLY_LOOKUP=1",
    L"VR_REUSE_FETCH_STORAGE=1",
    L"VR_PREFLIGHT_PROJECTION=1",
    L"VR_MOVE_FETCH_METADATA=1",
    L"VR_BATCH_SMALL_UPLOADS=1",
    L"VR_SPARSE_RANGE_CACHE=1",
    L"VR_NATIVE_PUSH_DESCRIPTORS=1",
    L"VR_NATIVE_SWAP_WRITES=1",
    L"VR_NATIVE_DIRECT_IMAGE_BUFFER=1",
    L"VR_SERIAL_INPUT_FASTPATH=1",
    L"VR_NATIVE_HLE_OUTER_BARRIERS=1",
    L"VR_COPY_MERGE_KB=16",
    L"VR_DIRECT_BUFFER_METADATA=0",
};
} // namespace Launcher
