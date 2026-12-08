// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
namespace VR::ProviderFiles {
#ifdef __linux__
inline constexpr auto Dlss = "libvr_dlss_stereo.so";
inline constexpr auto Ngx = "libnvidia-ngx-dlss.so.310.9.1";
inline constexpr auto Fsr31 = "libvr_fsr31_stereo.so";
inline constexpr auto Fsr4 = "libvr_fsr4_stereo.so";
#else
inline constexpr auto Dlss = "vr_dlss_stereo.dll";
inline constexpr auto Ngx = "nvngx_dlss.dll";
inline constexpr auto Fsr31 = "vr_fsr31_stereo.dll";
inline constexpr auto Fsr4 = "vr_fsr4_stereo.dll";
#endif
}
