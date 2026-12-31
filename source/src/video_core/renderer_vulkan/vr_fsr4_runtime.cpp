// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the GNU Affero General Public License v3.0 or later (LICENSES/AGPL-3.0-or-later.txt).
// You may copy, modify and redistribute this file, in source or compiled form, ONLY under that licence:
// keep every copyright notice, credit Bldbrne-VR, and publish your complete source under the same
// licence. Any other use is copyright infringement and terminates your rights under it (AGPL-3.0 s. 8).
#include <cstdlib>
#include "common/logging/log.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vr_dibr_upscale.h"
#include "video_core/renderer_vulkan/vr_fsr4_runtime.h"
#include "video_core/renderer_vulkan/vr_provider_module.h"
namespace Vulkan {
VrFsr4Runtime::~VrFsr4Runtime() {
    // The recording owner must Shutdown with real GPU completion before destruction.
    session.reset();
#ifdef _WIN32
    if (module)
        FreeLibrary(static_cast<HMODULE>(module));
#elif defined(__linux__)
    if (module) dlclose(module);
#endif
}
bool VrFsr4Runtime::Load() {
    // Native stereo's pair, or the DIBR centre (vr_dibr_upscale.h; VR_DIBR_UPSCALE=0 never loads).
    if (!std::getenv("VR_NATIVE_STEREO") && !DibrUpscale::Requested()) {
        problem = "Disabled in DIBR mode (VR_DIBR_UPSCALE=0)";
        return false;
    }
    if (attempted)
        return api != nullptr;
    attempted = true;
#if defined(_WIN32) || defined(__linux__)
    const bool fsr31_provider = provider == VR::Graphics::Upscaler::Fsr31;
    // FSR 4.1: its bridge and AMD's DLLs in fsr41 (the bridge runs the fsr31 one beside it where
    // AMD offers no 4.1, and needs nothing more from here).
    const bool fsr41_provider = provider == VR::Graphics::Upscaler::Fsr41;
    const char* const env = fsr41_provider ? "VR_FSR41_DIR"
                            : fsr31_provider ? "VR_FSR31_DIR"
                                             : "VR_FSR4_DIR";
    const char* const folder = fsr41_provider ? "fsr41" : fsr31_provider ? "fsr31" : "fsr4";
    std::filesystem::path directory;
    if (const char* p = std::getenv(env); p && *p)
        directory = std::filesystem::absolute(p);
    else {
#ifdef __linux__
        std::error_code ec;
        const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
        if (ec) { problem = "Cannot locate FSR runtime directory"; return false; }
        directory = exe.parent_path() / folder;
#else
        std::wstring path(32768, L'\0');
        const DWORD n = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
        if (!n || n >= path.size()) {
            problem = "Cannot locate FSR runtime directory";
            return false;
        }
        path.resize(n);
        directory = std::filesystem::path(path).parent_path() / folder;
#endif
    }
    // Explicit diagnostic override: never packaged or selected by the launcher.
    const char* fsr31 = std::getenv("VR_FSR31_PROBE_DLL");
    const bool probe31 = !fsr31_provider && !fsr41_provider && fsr31 && *fsr31;
    const auto library = probe31          ? std::filesystem::absolute(fsr31)
                         : fsr41_provider ? directory / "vr_fsr41_stereo.dll"
                         : fsr31_provider ? directory / VR::ProviderFiles::Fsr31
                                          : directory / VR::ProviderFiles::Fsr4;
    assets = fsr31_provider || fsr41_provider ? directory : directory / "fsr4_shaders";
    std::error_code error;
    if (!std::filesystem::is_regular_file(library, error) ||
        (!fsr31_provider && !fsr41_provider && !probe31 &&
         !std::filesystem::is_regular_file(assets / "LICENSE-FSR4-v07.txt", error))) {
        problem = fsr41_provider   ? "FSR 4.1 bridge missing (fsr41 folder or VR_FSR41_DIR)"
                  : fsr31_provider ? "FSR 3.1.5 bridge missing (fsr31 folder or VR_FSR31_DIR)"
                                   : "FSR 4 bridge/assets missing (fsr4 folder or VR_FSR4_DIR)";
        return false;
    }
    module = ProviderModule::Open(library);
    const auto get = module ? reinterpret_cast<VrFsr4GetApiFn>(ProviderModule::Symbol(module, "VrFsr4GetStereoApi"))
                            : nullptr;
    const auto* candidate = get ? get() : nullptr;
    // ABI 1 bridges (before provider flags) keep working; they never get the optimized post.
    if (!candidate || (candidate->abi != VR_FSR4_ABI && candidate->abi != VR_FSR4_ABI_V1) ||
        !candidate->Create || !candidate->Evaluate || !candidate->Completed ||
        !candidate->Release || !candidate->Problem) {
        problem = "FSR stereo bridge ABI mismatch/incomplete API";
        return false;
    }
    if (probe31) LOG_INFO(Render_Vulkan, "FSR diagnostic override: FSR 3.1.5 provider (no frame generation); FSR4 settings select its input ratio");
    VrFsr41PrepareViewsFn prepare_views{};
    if (fsr41_provider) {
        status = reinterpret_cast<const char* (*)()>(
            ProviderModule::Symbol(module, "VrFsr41GetStatus"));
        prepare_views = reinterpret_cast<VrFsr41PrepareViewsFn>(
            ProviderModule::Symbol(module, VR_FSR41_PREPARE_EXPORT));
        if (!prepare_views || !status) {
            problem = "FSR 4.1 bridge needs updating (stereo preparation/status exports missing)";
            return false;
        }
        const auto supports_drs = reinterpret_cast<VrFsr41SupportsDynamicResolutionFn>(
            ProviderModule::Symbol(module, VR_FSR41_DRS_EXPORT));
        fsr41_dynamic_resolution = supports_drs && supports_drs() != 0;
        if (!supports_drs)
            LOG_INFO(Render_Vulkan, "Older FSR 4.1 bridge: keeping a fixed render size");
    }
    api = candidate;
    // ABI 2 bridges accept the optimized post; newer ones list further flags in an export.
    uint32_t bridge_flags = api->abi >= 2 ? VR_FSR4_FLAG_OPTIMIZED_POST : 0u;
    if (const auto get_flags = reinterpret_cast<VrFsr4GetFlagsFn>(
            ProviderModule::Symbol(module, "VrFsr4GetStereoFlags"));
        get_flags && api->abi >= 2)
        bridge_flags |= get_flags();
    // FAST bit 45: the lockstep pair entry is an optional export. A bridge without it (or with
    // another pair ABI) keeps the per-eye Evaluate.
    const auto get_pair = reinterpret_cast<VrFsr4GetPairApiFn>(
        ProviderModule::Symbol(module, VR_FSR4_PAIR_EXPORT));
    const auto* pair = get_pair ? get_pair() : nullptr;
    session = std::make_unique<VrFsr4Session>(
        api, bridge_flags,
        pair && pair->abi == VR_FSR4_PAIR_ABI && pair->EvaluatePair ? pair : nullptr,
        prepare_views);
    // The FSR 3.1.5 bridge's Problem reads a context: never asked without one.
    session->SetContextFreeProblem(!fsr31_provider && !probe31);
    // FAST bit 37 uses bbport's post passes only when their manifest was packaged, and the
    // fenced SPD auto-exposure pass (packaged with that manifest) only when the bridge takes
    // its flag. The bridge loads either only for a context whose flags request it.
    optimized_post = !fsr31_provider && !probe31 && api->abi >= 2 &&
                     std::filesystem::is_regular_file(assets / "opt" / "post-lds.json", error);
    fenced_spd = optimized_post && (bridge_flags & VR_FSR4_FLAG_FENCED_SPD) != 0 &&
                 std::filesystem::is_regular_file(assets / "opt" / "spd_auto_exposure.spv", error);
    LOG_INFO(Render_Vulkan, "{} runtime: bridge flags {:#x}, optimized post {}, fenced SPD {}",
             VR::Graphics::UpscalerName(provider), bridge_flags, optimized_post ? "installed" : "absent",
             fenced_spd ? "installed" : "absent");
    return true;
#else
    problem = "FSR stereo runtime loader is currently implemented for Windows only";
    return false;
#endif
}
VrFsr4Session* VrFsr4Runtime::Activate(const VR::Graphics::Config& accepted,
                                       const Instance& instance) {
    if (accepted.upscaler != provider) {
        if (session)
            session->Disable();
        return nullptr;
    }
    // FSR 4.1 needs what its FSR 3.1.5 fallback needs; AMD's own checks pick 4.1 or not.
    if (provider == VR::Graphics::Upscaler::Fsr31 || provider == VR::Graphics::Upscaler::Fsr41
            ? !instance.IsVrFsr31Supported()
            : !instance.IsVrFsr4Supported()) {
        problem = std::string(VR::Graphics::UpscalerName(provider)) +
                  " required device features are unavailable";
        return nullptr;
    }
    if (!Load())
        return nullptr;
    if (session->Activate(accepted, true) != VrFsr4Session::Result::Ready) {
        problem = session->Problem();
        return nullptr;
    }
    problem.clear();
    return session.get();
}
std::string VrFsr4Runtime::BridgeStatus() const {
    const char* text = status ? status() : nullptr;
    return text ? std::string(text) : std::string{};
}
bool VrFsr4Runtime::Shutdown(uint64_t completed) {
    if (!session)
        return true;
    session->Disable();
    session->Completed(completed);
    return session->Retire();
}
} // namespace Vulkan
