// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0

#include "core/vr/card_memory.h"

#include <algorithm>
#include <cstdlib>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <cstring>
#include <dxgi.h>
#include "common/scope_exit.h"
#include "common/string_util.h"
#pragma comment(lib, "dxgi.lib")
#endif

namespace VR {

namespace {
u64 Ask() {
    if (const char* const env = std::getenv("VR_CARD_GB"); env != nullptr && env[0] != 0) {
        const double gib = std::clamp(std::atof(env), 0.0, 1024.0);
        return static_cast<u64>(gib * 1073741824.0);
    }
#ifdef _WIN32
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) ||
        factory == nullptr) {
        return 0;
    }
    u64 most = 0;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        if (adapter == nullptr) {
            break;
        }
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
            most = std::max<u64>(most, desc.DedicatedVideoMemory);
        }
        adapter->Release();
        adapter = nullptr;
    }
    factory->Release();
    return most;
#else
    return 0;
#endif
}
} // namespace

u64 CardMemoryBytes() {
    static const u64 bytes = Ask();
    return bytes;
}

#ifdef _WIN32
DesktopOutput DesktopOutputInfo(void* window, const u8* render_luid) {
    constexpr auto unknown = "GPU=unknown same_as_renderer=unknown";
    // Match the monitor containing the most window area, including on secondary displays.
    const auto monitor = window ? MonitorFromWindow(static_cast<HWND>(window),
                                                    MONITOR_DEFAULTTONEAREST) : nullptr;
    if (!monitor) {
        return {unknown};
    }

    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) {
        return {unknown};
    }
    SCOPE_EXIT { factory->Release(); };
    for (UINT i = 0;; ++i) {
        IDXGIAdapter1* adapter = nullptr;
        if (FAILED(factory->EnumAdapters1(i, &adapter)) || !adapter) {
            break;
        }
        SCOPE_EXIT { adapter->Release(); };
        for (UINT j = 0;; ++j) {
            IDXGIOutput* output = nullptr;
            if (FAILED(adapter->EnumOutputs(j, &output)) || !output) {
                break;
            }
            SCOPE_EXIT { output->Release(); };
            DXGI_OUTPUT_DESC display{};
            if (FAILED(output->GetDesc(&display)) || !display.AttachedToDesktop ||
                display.Monitor != monitor) {
                continue;
            }

            DXGI_ADAPTER_DESC1 gpu{};
            if (FAILED(adapter->GetDesc1(&gpu))) {
                return {unknown};
            }
            // Adapter indices and model names cannot distinguish two identical cards.
            static_assert(sizeof(gpu.AdapterLuid) == 8);
            const bool different =
                render_luid && std::memcmp(&gpu.AdapterLuid, render_luid, sizeof(gpu.AdapterLuid)) != 0;
            const char* same = !render_luid ? "unknown" : different ? "no" : "yes";
            const auto name = Common::UTF16ToUTF8(gpu.Description);
            return {"GPU=" + (name.empty() ? std::string{"unknown"} : name) +
                        " same_as_renderer=" + same, different};
        }
    }
    return {unknown};
}
#endif

} // namespace VR
