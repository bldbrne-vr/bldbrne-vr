// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
#pragma once
#include <filesystem>
#include "core/vr/provider_files.h"
#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <dlfcn.h>
#endif
namespace Vulkan::ProviderModule {
#if defined(_WIN32) || defined(__linux__)
inline void* Open(const std::filesystem::path& path) {
#ifdef _WIN32
    return LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
#else
    return dlopen(path.c_str(), RTLD_LOCAL | RTLD_NOW);
#endif
}
inline auto Symbol(void* module, const char* name) {
#ifdef _WIN32
    return GetProcAddress(static_cast<HMODULE>(module), name);
#else
    return dlsym(module, name);
#endif
}
#endif
inline std::wstring WidePath(const std::filesystem::path& path) {
#ifdef __linux__
    const auto unicode = path.u32string();
    return {unicode.begin(), unicode.end()};
#else
    return path.wstring();
#endif
}
}
