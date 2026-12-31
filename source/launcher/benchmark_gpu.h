// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once

#include "benchmark.h"
#include "core/vr/native_views.h"
#include <stdexcept>
#include <string_view>

namespace Launcher::Benchmark {
inline bool ValidGpuUuid(std::string_view uuid) {
    return uuid.size() == 32 && uuid.find_first_not_of("0123456789abcdef") == uuid.npos &&
           uuid.find_first_not_of('0') != uuid.npos;
}

// Absent fields are expected with older runtimes. Never pass arbitrary probe
// strings through to the benchmark child's environment.
inline void ReadHeadsetGpu(const Json& probe, Headset& headset) {
    if (!probe.contains("gpu") && !probe.contains("gpu_uuid")) return;
    const auto& g = probe.at("gpu");
    auto& adapter = headset.adapter;
    adapter.gpu_uuid = probe.value("gpu_uuid", std::string{});
    adapter.gpu = g.at("name").get<std::string>();
    if (adapter.gpu.empty() || (!adapter.gpu_uuid.empty() && !ValidGpuUuid(adapter.gpu_uuid)))
        throw std::runtime_error("Invalid OpenXR graphics adapter. Detect the headset again.");
    const auto vendor = g.at("vendor").get<uint32_t>();
    const auto device = g.at("device").get<uint32_t>();
    adapter.nvidia = vendor == 0x10de;
    adapter.amd = vendor == 0x1002;
    adapter.driver = std::to_string(g.at("driver").get<uint32_t>()); // Vulkan driverVersion
    adapter.vram = g.at("vram").get<uint64_t>();
    adapter.integrated = g.at("integrated").get<bool>();
    adapter.multiview_known = true;
    adapter.multiview_limited = g.at("multiview_limited").get<bool>();
    adapter.auto_layers = VR::NativeViews::LayersByDefault(vendor, device, adapter.gpu);
    adapter.auto_dibr = VR::NativeViews::DibrByDefault(vendor, device, adapter.gpu);
    headset.discrete_available = g.at("discrete_available").get<bool>();
}

// Flat launches have no OpenXR device. An incomplete probe must never change
// the active graphics controls or prevent Play from using its desktop fallback.
inline const SystemInfo* HeadsetGpu(const Profile& profile, const std::optional<Headset>& headset) {
    if (profile.flat_screen || !headset || headset->adapter.gpu_uuid.empty()) return nullptr;
    return &headset->adapter;
}

inline bool NeedsLaunchProbe(const Profile& profile, const SystemInfo& desktop) {
    return !profile.flat_screen && (profile.follow_headset || desktop.mixed_vr_lighting ||
           (desktop.multiple_gpus && profile.stereo == StereoChoice::Auto));
}

inline const char* ScanGpuError(const Headset& headset, const SystemInfo& desktop) {
    if (headset.adapter.gpu_uuid.empty() &&
        (desktop.gpu.empty() || desktop.multiple_gpus || headset.discrete_available ||
         (!headset.adapter.gpu.empty() && headset.adapter.gpu != desktop.gpu)))
        return "Cannot identify the headset GPU. Check the active OpenXR runtime and detect again.";
    return nullptr;
}

inline SystemInfo ScanSystem(const Headset& headset, const SystemInfo& desktop) {
    if (const auto* error = ScanGpuError(headset, desktop)) throw std::runtime_error(error);
    if (headset.adapter.gpu_uuid.empty()) return desktop;
    auto selected = headset.adapter;
    selected.ram = desktop.ram;
    selected.multiple_gpus = desktop.multiple_gpus;
    return selected;
}

inline bool MatchesScanGpu(const Json& hardware, const Headset& current, const SystemInfo& desktop) {
    const auto uuid = hardware.value("gpu_uuid", std::string{});
    if (uuid.empty()) {
        // Old reports use DXGI driver versions. Preserve those on unambiguous single-GPU PCs.
        return !desktop.gpu.empty() && !desktop.multiple_gpus && !current.discrete_available &&
               (current.adapter.gpu.empty() || current.adapter.gpu == desktop.gpu) &&
               hardware.at("gpu") == desktop.gpu && hardware.at("driver") == desktop.driver;
    }
    return uuid == current.adapter.gpu_uuid && hardware.at("gpu") == current.adapter.gpu &&
           hardware.at("driver") == current.adapter.driver;
}

// Check evidence from the renderer, even if an older benchmark DLL ignored the request.
inline bool MeasuredGpuMatches(std::string_view log, const SystemInfo& gpu) {
    const bool pinned = !gpu.gpu_uuid.empty();
    const std::string_view key = pinned ? "GPU_UUID: " : "GPU_Model: ";
    const std::string_view expected = pinned ? gpu.gpu_uuid : gpu.gpu;
    if (expected.empty()) return false;
    bool seen = false;
    for (auto pos = log.find(key); pos != log.npos; pos = log.find(key)) {
        log.remove_prefix(pos + key.size());
        const auto value = log.substr(0, log.find_first_of("\r\n"));
        if (value != expected) return false;
        seen = true;
        log.remove_prefix(value.size());
    }
    return seen;
}
} // namespace Launcher::Benchmark
