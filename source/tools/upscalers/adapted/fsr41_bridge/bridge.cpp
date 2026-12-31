// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later
// AMD FSR Upscaling 4.1 behind the FSR stereo bridge ABI (vr_fsr4_bridge.h): AMD's signed Vulkan
// loader and upscaler from FSR SDK 2.4.0 (amd_fidelityfx_loader_vk.dll and
// amd_fidelityfx_upscaler_vk.dll, beside this DLL), one AMD context per eye on the game's own
// device, recorded into the game's command buffer. Same single-eye ownership and timeline
// contract as the FSR 4 and FSR 3.1.5 bridges; upscaling only, no submits or waits.
//
// AMD runs 4.1 on Radeon RX 6000 and newer only, and its loader then picks FSR 3.1.6 by itself.
// This bridge never accepts that: where the loader offers no 4.x version for the device, the
// AMD DLLs are missing or unsigned, or an AMD context cannot be created, all views run the FSR
// 3.1.5 bridge (../fsr31) instead. PrepareViews chooses before any dispatch. Status() says which
// runs and why. VR_FSR41_ACCEPT_FALLBACK=1 (tests on other cards) runs AMD's own choice, so the
// whole integration can be exercised through AMD's DLLs on any card.
#ifndef VR_FSR41_BRIDGE_TEST
#include <windows.h>
#include <softpub.h>
#include <wintrust.h>
#endif
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "ffx_api.h"
#include "ffx_upscale.h"
#include "vk/ffx_api_vk.h"
#include "video_core/renderer_vulkan/vr_fsr4_bridge.h"

namespace {
namespace fs = std::filesystem;

// Dispatches one context may have in flight: AMD's Vulkan backend cycles its per-dispatch
// descriptors and constants through a ring of four effect calls, so a fourth unretired dispatch
// waits (Evaluate returns 2) rather than overwrite what the GPU may still read.
constexpr size_t MaxInFlight = 3;

// The contract test supplies DLL loading, GPU identity and text conversion. The AMD adapter is
// compiled unchanged against the pinned SDK headers, without a Windows machine or GPU.
PFN_vkGetDeviceProcAddr DeviceProcAddr();
uint32_t VendorId(VkPhysicalDevice physical);
std::string Utf8(const std::wstring &text);
#ifndef VR_FSR41_BRIDGE_TEST
fs::path ModuleFile(HMODULE module) {
    std::wstring path(32768, L'\0');
    const DWORD n = GetModuleFileNameW(module, path.data(), DWORD(path.size()));
    if (!n || n >= path.size())
        return {};
    path.resize(n);
    return fs::path(path);
}
fs::path ThisFolder() {
    HMODULE self{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&ThisFolder), &self))
        return {};
    return ModuleFile(self).parent_path();
}
bool SameModule(HMODULE module, const fs::path &file) {
    std::error_code error;
    return module && fs::equivalent(ModuleFile(module), file, error) && !error;
}
// The game's Vulkan loader (already in the process): AMD's backend loads its device functions
// through it, as the game's device was made with it.
PFN_vkGetDeviceProcAddr DeviceProcAddr() {
    static const auto get = [] {
        const HMODULE vulkan = GetModuleHandleW(L"vulkan-1.dll");
        return vulkan ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(
                            GetProcAddress(vulkan, "vkGetDeviceProcAddr"))
                      : nullptr;
    }();
    return get;
}
uint32_t VendorId(VkPhysicalDevice physical) {
    // Physical-device commands come from the loader, not vkGetDeviceProcAddr.
    const HMODULE vulkan = GetModuleHandleW(L"vulkan-1.dll");
    const auto get = vulkan ? reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
                                  GetProcAddress(vulkan, "vkGetPhysicalDeviceProperties"))
                            : nullptr;
    VkPhysicalDeviceProperties properties{};
    if (get)
        get(physical, &properties);
    return properties.vendorID;
}
// A file Windows trusts as Authenticode-signed (catalogue lookups and revocation checks off: no
// network at startup). The packaging checks the AMD signer and each file's SHA-256.
bool Signed(const fs::path &file) {
    WINTRUST_FILE_INFO info{sizeof(info)};
    info.pcwszFilePath = file.c_str();
    WINTRUST_DATA data{sizeof(data)};
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &info;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
    return status == ERROR_SUCCESS;
}
std::string Utf8(const std::wstring &text) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1)
        return {};
    std::string result(size_t(n), '\0');
    if (!WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, result.data(), n, nullptr, nullptr))
        return {};
    result.pop_back();
    return result;
}
#endif
bool Flag(const char *name) {
    const char *v = std::getenv(name);
    return v && *v && std::strcmp(v, "0") != 0;
}

// AMD's loader, loaded once with its upscaler beside it.
struct Amd {
    void *module{};
    PfnFfxCreateContext create{};
    PfnFfxDestroyContext destroy{};
    PfnFfxQuery query{};
    PfnFfxDispatch dispatch{};
    std::string problem;
    void *upscaler_module{};
    bool Ready() const { return create && destroy && query && dispatch; }
};
Amd &AmdLoader();
#ifndef VR_FSR41_BRIDGE_TEST
Amd &AmdLoader() {
    static Amd amd;
    static std::once_flag once;
    std::call_once(once, [] {
        const auto folder = ThisFolder();
        const auto loader = folder / L"amd_fidelityfx_loader_vk.dll";
        const auto upscaler = folder / L"amd_fidelityfx_upscaler_vk.dll";
        std::error_code error;
        if (folder.empty() || !fs::is_regular_file(loader, error) ||
            !fs::is_regular_file(upscaler, error)) {
            amd.problem = "AMD's FSR 4.1 files are missing";
            return;
        }
        if (!Signed(loader) || !Signed(upscaler)) {
            amd.problem = "AMD's FSR 4.1 files are not signed";
            return;
        }
        // AMD reuses an already-loaded upscaler before searching beside the executable or
        // loader. Pin the file we verified, rather than accidentally using another mod's DLL.
        if (const auto existing = GetModuleHandleW(L"amd_fidelityfx_upscaler_vk.dll");
            existing && !SameModule(existing, upscaler)) {
            amd.problem = "AMD's FSR upscaler is already loaded from another folder";
            return;
        }
        const DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
        const auto effect_module = LoadLibraryExW(upscaler.c_str(), nullptr, flags);
        if (!effect_module || !SameModule(effect_module, upscaler)) {
            if (effect_module) FreeLibrary(effect_module);
            amd.problem = "AMD's verified FSR upscaler did not load";
            return;
        }
        const auto module = LoadLibraryExW(loader.c_str(), nullptr, flags);
        if (!module || !SameModule(module, loader)) {
            if (module) FreeLibrary(module);
            FreeLibrary(effect_module);
            amd.problem = "AMD's FSR 4.1 loader did not load";
            return;
        }
        Amd loaded{module,
            reinterpret_cast<PfnFfxCreateContext>(GetProcAddress(module, "ffxCreateContext")),
            reinterpret_cast<PfnFfxDestroyContext>(GetProcAddress(module, "ffxDestroyContext")),
            reinterpret_cast<PfnFfxQuery>(GetProcAddress(module, "ffxQuery")),
            reinterpret_cast<PfnFfxDispatch>(GetProcAddress(module, "ffxDispatch")), {}, effect_module};
        if (!loaded.Ready()) {
            FreeLibrary(module);
            FreeLibrary(effect_module);
            amd.problem = "AMD's FSR 4.1 loader lacks its entry points";
            return;
        }
        // Keep the runtimes loaded for the bridge's callbacks; never FreeLibrary from DLL detach.
        amd = std::move(loaded);
    });
    return amd;
}
#endif

// The FSR 3.1.5 bridge, beside this one's folder (runtime/fsr31): what runs where 4.1 cannot.
struct Fallback {
    void *module{};
    const VrFsr4Api *api{};
    std::wstring assets;
    std::string problem;
};
Fallback &Fsr31();
#ifndef VR_FSR41_BRIDGE_TEST
Fallback &Fsr31() {
    static Fallback f;
    static std::once_flag once;
    std::call_once(once, [] {
        const auto folder = ThisFolder();
        const auto fsr31 = folder.parent_path() / L"fsr31";
        std::wstring dir(32768, L'\0');
        if (const DWORD n = GetEnvironmentVariableW(L"VR_FSR31_DIR", dir.data(), DWORD(dir.size()));
            n && n < dir.size()) {
            dir.resize(n);
            f.assets = fs::absolute(dir).wstring();
        } else
            f.assets = fsr31.wstring();
        const auto library = fs::path(f.assets) / L"vr_fsr31_stereo.dll";
        f.module = LoadLibraryExW(library.c_str(), nullptr,
                                  LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                      LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        const auto get = f.module ? reinterpret_cast<VrFsr4GetApiFn>(
                                        GetProcAddress(static_cast<HMODULE>(f.module), "VrFsr4GetStereoApi"))
                                  : nullptr;
        const auto *api = get ? get() : nullptr;
        if (api && (api->abi == VR_FSR4_ABI || api->abi == VR_FSR4_ABI_V1) && api->Create &&
            api->Evaluate && api->Completed && api->Release && api->Problem)
            f.api = api;
        else {
            if (f.module) FreeLibrary(static_cast<HMODULE>(f.module));
            f.module = nullptr;
            f.problem = "the FSR 3.1.5 bridge is missing or incomplete";
        }
    });
    return f;
}
#endif

std::mutex status_mutex;
std::string status = "not started";
void SetStatus(std::string text) {
    std::scoped_lock lock(status_mutex);
    status = std::move(text);
}

// The first number in a version name ("4.1.2", "FSR 4.1.2 *"): its major version, -1 for none.
int Major(const char *name) {
    if (!name)
        return -1;
    for (const char *p = name; *p; ++p)
        if (std::isdigit(static_cast<unsigned char>(*p)))
            return std::atoi(p);
    return -1;
}
struct Choice {
    uint64_t id{};
    std::string name;
    std::string offered; // every version the loader offers, for the status
};
// AMD's versions for this device: an offered 4.x (0 id when none), or with `accept_any` the
// loader's own default (the first listed).
Choice Pick(const Amd &amd, VkDeviceContext &device, bool accept_any) {
    Choice c;
    ffxQueryDescGetVersions q{};
    q.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    q.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    q.device = &device;
    uint64_t count = 0;
    q.outputCount = &count;
    if (amd.query(nullptr, &q.header) != FFX_API_RETURN_OK || !count || count > 64)
        return c;
    std::vector<uint64_t> ids(count);
    std::vector<const char *> names(count);
    q.versionIds = ids.data();
    q.versionNames = names.data();
    if (amd.query(nullptr, &q.header) != FFX_API_RETURN_OK)
        return c;
    count = std::min<uint64_t>(count, ids.size());
    int best = -1;
    for (uint64_t i = 0; i < count; ++i) {
        c.offered += (i ? ", " : "") + std::string(names[i] ? names[i] : "?");
        if (Major(names[i]) >= 4 && best < 0)
            best = int(i);
    }
    if (best < 0 && accept_any && count)
        best = 0;
    if (best >= 0) {
        c.id = ids[size_t(best)];
        c.name = names[size_t(best)] ? names[size_t(best)] : "?";
    }
    return c;
}

std::mutex message_mutex;
std::array<wchar_t, 512> message_text{};
void Message(uint32_t type, const wchar_t *message) {
    if (type == FFX_API_MESSAGE_TYPE_ERROR && message) {
        std::scoped_lock lock(message_mutex); // the SDK owns its callback's calling thread
        // Error callbacks can run during allocation failure: capture without allocating.
        size_t n = 0;
        for (; n + 1 < message_text.size() && message[n]; ++n)
            message_text[n] = message[n];
        message_text[n] = L'\0';
    }
}
void ClearMessage() {
    std::scoped_lock lock(message_mutex);
    message_text[0] = L'\0';
}
std::wstring LastMessage() {
    std::scoped_lock lock(message_mutex);
    return message_text.data();
}

struct Context {
    VkDevice device{};
    VkPhysicalDevice physical{};
    VrFsr4Desc desc{};
    // AMD's upscaler, or the FSR 3.1.5 bridge's context in its place.
    ffxContext amd{};
    PFN_vkCmdPipelineBarrier2 input_barrier{};
    void *fsr31{};
    // ffxCreateContext's contract retains pointers in the descriptor chain until destroy.
    // Each eye owns the chain; none of its pNext pointers may refer to Open's stack.
    ffxCreateContextDescUpscale create_desc{};
    ffxCreateBackendVKDesc backend_desc{};
    ffxCreateContextDescUpscaleVersion api_version{};
    ffxOverrideVersion version_override{};
    uint64_t version{};
    std::string version_name;
    uint32_t render_width{}, render_height{};
    std::array<uint64_t, MaxInFlight> flight{}; // at most three unretired dispatches
    size_t flight_count{};
    uint64_t submitted{}, completed{};
    bool failed{}, prepared{}, reset{true};
    std::string problem, fallback_reason;
    // Deleted only by Release once nothing is in flight (or before anything was recorded).
    ~Context() {
        if (amd)
            AmdLoader().destroy(&amd, nullptr);
    }
};
// Hand the eye to the FSR 3.1.5 bridge, saying why.
bool UseFsr31(Context &c, const std::string &why) {
    auto &f = Fsr31();
    if (!f.api) {
        c.problem = why + "; " + f.problem;
        SetStatus("FSR 4.1 failed: " + c.problem);
        return false;
    }
    c.fsr31 = f.api->Create(c.device, c.physical, f.assets.c_str(), &c.desc);
    if (!c.fsr31) {
        c.problem = why + "; the FSR 3.1.5 bridge refused the eye";
        SetStatus("FSR 4.1 failed: " + c.problem);
        return false;
    }
    c.fallback_reason = why;
    SetStatus("FSR 3.1.5 in place of FSR 4.1: " + why);
    return true;
}

void *Create(VkDevice device, VkPhysicalDevice physical, const wchar_t *, const VrFsr4Desc *desc) {
    if (!device || !physical || !desc || desc->profile > 3 || !desc->width || !desc->height ||
        desc->width > 16384 || desc->height > 16384)
        return nullptr;
    auto c = std::make_unique<Context>();
    c->device = device;
    c->physical = physical;
    c->desc = {desc->width, desc->height, desc->profile, desc->depth_inverted, 0}; // ABI 1
    auto &amd = AmdLoader();
    if (!amd.Ready())
        return UseFsr31(*c, amd.problem) ? c.release() : nullptr;
    if (!DeviceProcAddr())
        return UseFsr31(*c, "the game's Vulkan loader is not in the process") ? c.release() : nullptr;
    VkDeviceContext dc{device, physical, DeviceProcAddr()};
    const auto choice = Pick(amd, dc, Flag("VR_FSR41_ACCEPT_FALLBACK"));
    if (!choice.id)
        return UseFsr31(*c, "AMD offers no FSR 4.1 for this graphics card (" +
                                (choice.offered.empty() ? std::string("none") : choice.offered) + ")")
                   ? c.release()
                   : nullptr;
    // PrepareViews receives the actual render sizes for every eye before the first dispatch.
    c->version = choice.id;
    c->version_name = choice.name;
    return c.release();
}
bool DynamicResolutionEnabled() {
    const char *drs = std::getenv("VR_S1_DRS");
    return !drs || *drs != '0';
}
// AMD's context for the planned render size; on failure the FSR 3.1.5 bridge.
bool Open(Context &c, uint32_t w, uint32_t h, bool stereo) {
    auto &amd = AmdLoader();
    auto &up = c.create_desc;
    up = {};
    up.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    // S1 and DIBR feed the tonemapped frame's sRGB-encoded values, copied to RGBA16F without
    // decoding. A floating-point texture does not make those values linear HDR.
    up.flags = FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE | FFX_UPSCALE_ENABLE_AUTO_EXPOSURE;
    if (c.desc.depth_inverted)
        up.flags |= FFX_UPSCALE_ENABLE_DEPTH_INVERTED;
    // Native stereo renders smaller than maxRenderSize under load (core/vr/s1_dynamic_resolution.h).
    if (stereo && DynamicResolutionEnabled())
        up.flags |= FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION;
    if (Flag("VR_FSR41_DEBUG_CHECKING"))
        up.flags |= FFX_UPSCALE_ENABLE_DEBUG_CHECKING;
    up.maxRenderSize = {w, h};
    up.maxUpscaleSize = {c.desc.width, c.desc.height};
    up.fpMessage = Message;
    auto &backend = c.backend_desc;
    backend = {};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    backend.deviceContext = {c.device, c.physical, DeviceProcAddr()};
    auto &api_version = c.api_version;
    api_version = {};
    api_version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
    api_version.version = FFX_UPSCALER_VERSION;
    auto &override_version = c.version_override;
    override_version = {};
    override_version.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    override_version.versionId = c.version;
    up.header.pNext = &backend.header;
    backend.header.pNext = &api_version.header;
    api_version.header.pNext = &override_version.header;
    ClearMessage();
    auto result = amd.create(&c.amd, &up.header, nullptr);
    if ((result != FFX_API_RETURN_OK || !c.amd) && Flag("VR_FSR41_ACCEPT_FALLBACK")) {
        // Tests on other cards: a listed 4.x that cannot run here, then AMD's own choice.
        c.amd = nullptr;
        api_version.header.pNext = nullptr;
        c.version_name = "default";
        result = amd.create(&c.amd, &up.header, nullptr);
    }
    if (result != FFX_API_RETURN_OK || !c.amd) {
        c.amd = nullptr;
        std::string why = "AMD's FSR " + c.version_name + " context failed (" +
                          std::to_string(result) + ")";
        if (const auto detail = LastMessage(); !detail.empty())
            why += ": " + Utf8(detail);
        return UseFsr31(c, why);
    }
    // Confirm the version of the created context, not just the earlier device's offer.
    ffxQueryGetProviderVersion running{};
    running.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (amd.query(&c.amd, &running.header) != FFX_API_RETURN_OK || !running.versionName ||
        (Major(running.versionName) < 4 && !Flag("VR_FSR41_ACCEPT_FALLBACK"))) {
        amd.destroy(&c.amd, nullptr);
        c.amd = nullptr;
        return UseFsr31(c, "AMD's context did not confirm an FSR 4.x version");
    }
    // Only the confirmed AMD 4.x provider uses read-only inputs. Keep the 3.1.5
    // bridge and diagnostic runs of the SDK on other GPUs on their existing ABI.
    if (Major(running.versionName) == 4 && VendorId(c.physical) == 0x1002) {
        c.input_barrier = reinterpret_cast<PFN_vkCmdPipelineBarrier2>(
            DeviceProcAddr()(c.device, "vkCmdPipelineBarrier2"));
        if (!c.input_barrier) {
            amd.destroy(&c.amd, nullptr);
            c.amd = nullptr;
            return UseFsr31(c, "FSR 4.1 input synchronization unavailable");
        }
    }
    c.version_name = running.versionName;
    c.render_width = w;
    c.render_height = h;
    SetStatus("AMD FSR Upscaling " + c.version_name + " (" + std::to_string(w) + "x" +
              std::to_string(h) + " -> " + std::to_string(c.desc.width) + "x" +
              std::to_string(c.desc.height) + " per eye)");
    return true;
}
// All views are still unused. If any AMD allocation fails, release the others before the
// fallback allocates GPU resources. This never switches a context with work in flight.
int32_t PrepareViews(const VrFsr41PrepareView *views, uint32_t count) {
    if (!views || count < 1 || count > 3)
        return 0;
    for (uint32_t i = 0; i < count; ++i) {
        const auto *c = static_cast<Context *>(views[i].context);
        if (!c || c->prepared || c->failed || c->submitted || !views[i].width || !views[i].height ||
            views[i].width > c->desc.width || views[i].height > c->desc.height)
            return 0;
        for (uint32_t j = 0; j < i; ++j)
            if (views[i].context == views[j].context)
                return 0;
        const auto &first = *static_cast<Context *>(views[0].context);
        if (c->device != first.device || c->physical != first.physical)
            return 0;
    }
    bool fallback = false;
    std::string why;
    for (uint32_t i = 0; i < count; ++i) {
        auto &c = *static_cast<Context *>(views[i].context);
        if (c.fsr31) {
            fallback = true;
            why = c.fallback_reason;
            break;
        }
    }
    if (!fallback) {
        for (uint32_t i = 0; i < count; ++i) {
            auto &c = *static_cast<Context *>(views[i].context);
            if (!Open(c, views[i].width, views[i].height, count > 1))
                return 0;
            if (c.fsr31) {
                fallback = true;
                why = c.fallback_reason;
                break;
            }
            const auto &first = *static_cast<Context *>(views[0].context);
            if (c.version_name != first.version_name) {
                fallback = true;
                why = "AMD selected different versions for the views";
                break;
            }
        }
    }
    if (fallback) {
        if (why.empty())
            why = "AMD FSR 4.1 is unavailable";
        for (uint32_t i = 0; i < count; ++i) {
            auto &c = *static_cast<Context *>(views[i].context);
            if (c.amd) {
                AmdLoader().destroy(&c.amd, nullptr);
                c.amd = nullptr;
            }
        }
        for (uint32_t i = 0; i < count; ++i) {
            auto &c = *static_cast<Context *>(views[i].context);
            if (!c.fsr31 && !UseFsr31(c, why))
                return 0;
        }
        SetStatus("FSR 3.1.5 in place of FSR 4.1: " + why);
    }
    for (uint32_t i = 0; i < count; ++i) {
        auto &c = *static_cast<Context *>(views[i].context);
        c.prepared = true;
        c.reset = true;
    }
    return 1;
}
bool Invalid(const Context &c, const VrFsr4Frame &f) {
    const auto valid = [](const VrFsr4Image &i) { return i.image && i.width && i.height; };
    // Each transition covers mip 0, layer 0. Reject overlapping barriers or a read-only
    // transition of the output before recording anything.
    if (c.input_barrier &&
        (f.color.image == f.depth.image || f.color.image == f.motion.image ||
         f.depth.image == f.motion.image || f.output.image == f.color.image ||
         f.output.image == f.depth.image || f.output.image == f.motion.image))
        return true;
    return !f.command || f.ticket <= c.completed || f.ticket < c.submitted || !valid(f.color) ||
           !valid(f.depth) || !valid(f.motion) || !valid(f.output) ||
           f.output.width != c.desc.width || f.output.height != c.desc.height ||
           f.color.width > f.output.width || f.color.height > f.output.height ||
           f.depth.width != f.color.width || f.depth.height != f.color.height ||
           f.motion.width != f.color.width || f.motion.height != f.color.height ||
           !std::isfinite(f.jitter_x) || !std::isfinite(f.jitter_y) || !std::isfinite(f.frame_ms) ||
           !std::isfinite(f.near_plane) || f.near_plane <= 0 || !std::isfinite(f.far_plane) ||
           f.far_plane <= f.near_plane || !std::isfinite(f.vertical_fov) ||
           f.vertical_fov <= 0 || f.vertical_fov >= 3.141593f ||
           (c.amd && (f.color.width > c.render_width || f.color.height > c.render_height));
}
// The host supplies private, single-layer compute images in GENERAL. AMD SDK 2.4
// recommends read-only inputs at dispatch. Depth here is an R32F colour image.
// Batch the three transitions without touching the output or the game's attachments.
void TransitionInputs(PFN_vkCmdPipelineBarrier2 barrier, const VrFsr4Frame &f, bool entering) {
    const std::array images{f.color.image, f.depth.image, f.motion.image};
    std::array<VkImageMemoryBarrier2, 3> transitions{};
    constexpr auto compute = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    constexpr auto reuse = compute | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    constexpr auto reuse_access = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT |
                                  VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
    constexpr auto read_only = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    for (size_t i = 0; i < images.size(); ++i) {
        transitions[i] = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = compute,
            .srcAccessMask = entering ? VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT : VK_ACCESS_2_SHADER_READ_BIT,
            .dstStageMask = entering ? compute : reuse,
            .dstAccessMask = entering ? VK_ACCESS_2_SHADER_READ_BIT : reuse_access,
            .oldLayout = entering ? VK_IMAGE_LAYOUT_GENERAL : read_only,
            .newLayout = entering ? read_only : VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = images[i],
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
        };
    }
    const VkDependencyInfo dependency{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = static_cast<uint32_t>(transitions.size()),
        .pImageMemoryBarriers = transitions.data(),
    };
    barrier(f.command, &dependency);
}
FfxApiResource Resource(const VrFsr4Image &i, uint32_t format, bool write, uint32_t state) {
    FfxApiResource r{};
    r.resource = reinterpret_cast<void *>(i.image);
    r.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    r.description.format = format;
    r.description.width = i.width;
    r.description.height = i.height;
    r.description.depth = 1;
    r.description.mipCount = 1;
    r.description.flags = FFX_API_RESOURCE_FLAGS_NONE;
    r.description.usage = write ? FFX_API_RESOURCE_USAGE_UAV : FFX_API_RESOURCE_USAGE_READ_ONLY;
    r.state = state;
    return r;
}
int32_t Evaluate(void *opaque, const VrFsr4Frame *frame) {
    if (!opaque || !frame)
        return 0;
    auto &c = *static_cast<Context *>(opaque);
    // An older executable must not accidentally take the old per-eye fallback path with this
    // DLL. The matching runtime requires the PrepareViews export before loading FSR 4.1.
    if (!c.prepared) {
        c.problem = "FSR 4.1 views were not prepared together; update the game executable";
        return 0;
    }
    if (c.fsr31) {
        auto f = *frame;
        f.reset = f.reset || c.reset;
        const auto result = Fsr31().api->Evaluate(c.fsr31, &f);
        if (result == 1)
            c.reset = false;
        return result;
    }
    const auto &f = *frame;
    if (c.failed)
        return 0;
    if (Invalid(c, f)) {
        c.problem = "invalid FSR 4.1 frame inputs";
        return 0; // no commands on invalid input
    }
    if (c.flight_count >= MaxInFlight)
        return 2; // nothing recorded; the owner retries once a dispatch has completed
    ffxDispatchDescUpscale d{};
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    d.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
    d.commandList = reinterpret_cast<void *>(f.command);
    const auto input_state = c.input_barrier ? FFX_API_RESOURCE_STATE_COMPUTE_READ
                                             : FFX_API_RESOURCE_STATE_UNORDERED_ACCESS;
    // Under dynamic resolution the frame names the view's size, in the corner of images that keep
    // the prepared one: AMD is told both, each where it belongs (renderSize below).
    const auto input = [&](VrFsr4Image image, uint32_t format) {
        image.width = c.render_width;
        image.height = c.render_height;
        return Resource(image, format, false, input_state);
    };
    d.color = input(f.color, FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT);
    d.depth = input(f.depth, FFX_API_SURFACE_FORMAT_R32_FLOAT);
    d.motionVectors = input(f.motion, FFX_API_SURFACE_FORMAT_R16G16_FLOAT);
    d.output = Resource(f.output, FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT, true,
                        FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    d.jitterOffset = {f.jitter_x, f.jitter_y};
    d.motionVectorScale = {1, 1}; // pixel-space vectors, as the FSR 4 bridge gives them
    d.renderSize = {f.color.width, f.color.height};
    d.upscaleSize = {f.output.width, f.output.height};
    d.enableSharpening = false; // matching the other FSR bridges
    d.frameTimeDelta = std::max(f.frame_ms, 0.01f);
    d.preExposure = 1;
    d.reset = c.reset || f.reset;
    d.cameraNear = f.near_plane;
    d.cameraFar = f.far_plane;
    d.cameraFovAngleVertical = f.vertical_fov;
    d.viewSpaceToMetersFactor = 1;
    c.submitted = f.ticket; // an error can still leave commands referencing AMD's resources
    if (c.input_barrier)
        TransitionInputs(c.input_barrier, f, true);
    const auto result = AmdLoader().dispatch(&c.amd, &d.header);
    // Restore the host layout on the error path too, before a retry or retirement.
    if (c.input_barrier)
        TransitionInputs(c.input_barrier, f, false);
    if (result != FFX_API_RETURN_OK) {
        c.failed = true;
        c.problem = "AMD's FSR " + c.version_name + " dispatch failed";
        SetStatus("FSR 4.1 failed: " + c.problem);
        return 0;
    }
    c.reset = false;
    c.flight[c.flight_count++] = f.ticket;
    return 1;
}
void Completed(void *opaque, uint64_t ticket) {
    if (!opaque)
        return;
    auto &c = *static_cast<Context *>(opaque);
    if (c.fsr31) {
        Fsr31().api->Completed(c.fsr31, ticket);
        return;
    }
    c.completed = std::max(c.completed, ticket);
    size_t kept = 0;
    for (size_t i = 0; i < c.flight_count; ++i)
        if (c.flight[i] > c.completed)
            c.flight[kept++] = c.flight[i];
    c.flight_count = kept;
}
int32_t Release(void *opaque) {
    auto *c = static_cast<Context *>(opaque);
    if (!c)
        return 1;
    if (c->fsr31) {
        if (!Fsr31().api->Release(c->fsr31))
            return 0;
        c->fsr31 = nullptr;
    } else if (c->submitted > c->completed)
        return 0; // AMD's resources may still be read by the GPU
    delete c;
    return 1;
}
const char *Problem(void *opaque) {
    auto *c = static_cast<Context *>(opaque);
    if (!c)
        return "no FSR 4.1 context";
    if (c->fsr31)
        return Fsr31().api->Problem(c->fsr31);
    return c->problem.c_str();
}
const VrFsr4Api api{VR_FSR4_ABI_V1, Create, Evaluate, Completed, Release, Problem};
thread_local std::string status_copy;
} // namespace
#ifndef VR_FSR41_BRIDGE_TEST
#define FSR41_EXPORT extern "C" __declspec(dllexport)
#else
#define FSR41_EXPORT extern "C"
#endif
FSR41_EXPORT const VrFsr4Api *VrFsr4GetStereoApi() { return &api; }
FSR41_EXPORT uint32_t VrFsr41SupportsDynamicResolution() { return DynamicResolutionEnabled(); }
FSR41_EXPORT int32_t VrFsr41PrepareViews(const VrFsr41PrepareView *views, uint32_t count) {
    return PrepareViews(views, count);
}
// What the bridge runs, for the game's diagnostics: "AMD FSR Upscaling 4.1.2 (...)" or the FSR
// 3.1.5 fallback and why. Valid until this thread's next call.
FSR41_EXPORT const char *VrFsr41GetStatus() {
    std::scoped_lock lock(status_mutex);
    status_copy = status;
    return status_copy.c_str();
}
