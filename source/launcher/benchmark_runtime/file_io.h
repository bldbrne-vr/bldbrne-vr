// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef _WIN32
#include <windows.h>
#else
#include <cstdlib>
#endif
#include <cstdio>
#include <filesystem>
#include <string>
namespace BenchmarkFiles {
#ifdef _WIN32
inline std::string EnvironmentUtf8(const wchar_t* name) {
    const auto n = GetEnvironmentVariableW(name, nullptr, 0);
    if (!n) return {};
    std::wstring value(n, L'\0');
    const auto got = GetEnvironmentVariableW(name, value.data(), n);
    if (!got || got >= n) return {};
    value.resize(got);
    const auto bytes = WideCharToMultiByte(CP_UTF8, 0, value.data(), int(value.size()), nullptr, 0, nullptr, nullptr);
    std::string text(bytes, '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), int(value.size()), text.data(), bytes, nullptr, nullptr);
    return text;
}
inline const char* DumpDirectory() {
    static const auto path = EnvironmentUtf8(L"MOCKXR_DUMP_DIR");
    return path.empty() ? nullptr : path.c_str();
}
inline FILE* Open(const std::string& path, const char* mode) {
    const std::wstring wide_mode(mode, mode + std::char_traits<char>::length(mode));
    return _wfopen(std::filesystem::u8path(path).c_str(), wide_mode.c_str());
}
inline int Remove(const std::string& path) {
    return _wremove(std::filesystem::u8path(path).c_str());
}
#else
inline const char* DumpDirectory() {
    const auto* path = std::getenv("MOCKXR_DUMP_DIR");
    return path && *path ? path : nullptr;
}
inline FILE* Open(const std::string& path, const char* mode) {
    return std::fopen(path.c_str(), mode);
}
inline int Remove(const std::string& path) {
    return std::remove(path.c_str());
}
#endif
}
