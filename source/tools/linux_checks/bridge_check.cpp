// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later OR LicenseRef-GPTL-1.0
// bridge_check <package>: the packaged upscaler libraries load as the emulator loads them, with the
// entry points it asks for. Draws nothing.
#include <array>
#include <filesystem>
#include <string>
#include "check.h"
#include "video_core/renderer_vulkan/vr_provider_module.h"
namespace fs = std::filesystem;
using Vulkan::ProviderModule::Open;
using Vulkan::ProviderModule::Symbol;
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const fs::path package = fs::absolute(argv[1]);
    struct Provider {
        const char *folder, *file, *entry;
    };
    for (const auto& p : {Provider{"dlss", VR::ProviderFiles::Dlss, "VrDlssGetStereoApi"},
                          Provider{"fsr4", VR::ProviderFiles::Fsr4, "VrFsr4GetStereoApi"},
                          Provider{"fsr31", VR::ProviderFiles::Fsr31, "VrFsr4GetStereoApi"}}) {
        void* const module = Open(package / p.folder / p.file);
        if (!module) std::printf("%s: %s\n", p.folder, dlerror());
        CHECK(module != nullptr);
        if (!module) continue;
        const auto get = reinterpret_cast<const void* (*)()>(Symbol(module, p.entry));
        CHECK(get != nullptr);
        const void* const api = get ? get() : nullptr;
        CHECK(api != nullptr);
        std::printf("%s: %s, interface %u\n", p.folder, api ? "ok" : "no interface",
                    api ? *static_cast<const unsigned*>(api) : 0);
    }
    CHECK(fs::is_regular_file(package / "dlss" / VR::ProviderFiles::Ngx));
    CHECK(fs::is_regular_file(package / "fsr4/fsr4_shaders/LICENSE-FSR4-v07.txt"));
    return Finish("upscalers");
}
