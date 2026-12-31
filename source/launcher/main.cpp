// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: LicenseRef-GPTL-1.0
// Copyright (C) 2026 BB-VR contributors. Part of Bldbrne-VR (https://github.com/bldbrne-vr/bldbrne-vr).
// Licensed under the General Purpose Training License 1.0 (GPTL 1.0, https://gptl.ai; its text is
// LICENSES/LicenseRef-GPTL-1.0.txt). Keep every copyright notice, credit Bldbrne-VR, offer your
// changes under the same licence, and release any model trained on this file as it requires.
#include "core.h"
#include "first_run.h"
#include "mods.h"
#include "benchmark.h"
#include "benchmark_gpu.h"
#include "controls_guide.h"
#include "controller_diagram.h"
#include "hunter_theme.h"
#include "install_root.h"
#include "release_version.h"
#include "sky_upscale.h"
#include "core/vr/card_memory.h"
#include "core/vr/card_tier.h"
#include "core/vr/play_style.h"
#include "core/vr/graphics_resolution.h"
#include "core/vr/headset_panels.h"
#include "core/vr/mirror_world.h"
#include "core/vr/soft_save_paths.h"
#include <span>
#include <mutex>
#include "resource.h"
#include <Velopack.hpp>
#include <atomic>
#include <chrono>
#include <cmath>
#include <d3d11.h>
#include <dwmapi.h>
#include <future>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <imgui_stdlib.h>
#include <memory>
#include <psapi.h>
#include <regex>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>
using namespace Launcher;
using Microsoft::WRL::ComPtr;
// The bridge (BBVR_BRIDGE=1): the last release under the old installer id, BloodborneVR, which every
// launcher up to 0.2.6 updates to. It checks the old update channel and moves the player to the
// new installer (id Bldbrne-VR) with one button. Its locks are its own, so the new launcher the new
// installer starts is not taken for this one.
#ifndef BBVR_BRIDGE
#define BBVR_BRIDGE 0
#endif
static constexpr const char *UpdateChannel = BBVR_BRIDGE ? "vr-win" : "win";
#if BBVR_BRIDGE
#define BBVR_LOCK L"Bldbrne-VR.Bridge"
#else
#define BBVR_LOCK L"Bldbrne-VR"
#endif
#if BBVR_BRIDGE
#include <urlmon.h>
#include <wininet.h>
static constexpr const wchar_t *NewSetupUrl =
    L"https://github.com/bldbrne-vr/bldbrne-vr/releases/latest/download/Bldbrne-VR-win-Setup.exe";
static constexpr const wchar_t *NewPortableUrl =
    L"https://github.com/bldbrne-vr/bldbrne-vr/releases/latest/download/Bldbrne-VR-win-Portable.zip";
// An installed copy: <root>\Update.exe and <root>\current\<this exe>, without the portable ZIP's
// .portable mark.
static bool InstalledCopy() {
    const auto dir = ExecutableDirectory();
    const auto root = dir.parent_path();
    return dir.filename() == L"current" && fs::exists(root / "Update.exe") &&
           !fs::exists(root / ".portable");
}
static std::wstring Environment(const wchar_t *name) {
    std::wstring value(32768, L'\0');
    const DWORD size = GetEnvironmentVariableW(name, value.data(), DWORD(value.size()));
    value.resize(size < value.size() ? size : 0);
    return value;
}
// Downloads the new installer, runs it and waits: it installs Bldbrne-VR and starts it. Throws
// unless the new launcher is then in place. Tests: BBVR_BRIDGE_SETUP is a local Setup.exe,
// BBVR_BRIDGE_INSTALLTO a folder to install to silently.
static void InstallNewVersion() {
    fs::path setup = Environment(L"BBVR_BRIDGE_SETUP");
    if (setup.empty()) {
        std::wstring temp(MAX_PATH + 1, L'\0');
        temp.resize(GetTempPathW(DWORD(temp.size()), temp.data()));
        setup = fs::path(temp) / L"Bldbrne-VR-win-Setup.exe";
        std::error_code ignored;
        fs::remove(setup, ignored);
        DeleteUrlCacheEntryW(NewSetupUrl); // never yesterday's installer
        if (FAILED(URLDownloadToFileW(nullptr, NewSetupUrl, setup.c_str(), 0, nullptr)) ||
            !fs::exists(setup))
            throw std::runtime_error(
                "Could not download the new installer. Check your connection and try again.");
    }
    const auto install_to = Environment(L"BBVR_BRIDGE_INSTALLTO");
    const auto root = install_to.empty() ? LocalAppData() / L"Bldbrne-VR" : fs::path(install_to);
    std::wstring command = Quote(setup.native());
    if (!install_to.empty())
        command += L" --silent --installto " + Quote(install_to);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                        &startup, &process))
        throw std::runtime_error("Could not start the new installer.");
    CloseHandle(process.hThread);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    if (code != 0 || !fs::exists(root / L"current" / L"Bldbrne-VR.exe"))
        throw std::runtime_error("The new installer did not finish. This copy still works; try "
                                 "again.");
}
// This installation removes itself (files, Start menu entry, Apps list entry) a few seconds after
// this launcher has closed. The data folder is outside it and stays.
static void UninstallThisCopy() {
    const auto update = ExecutableDirectory().parent_path() / L"Update.exe";
    std::wstring command = L"cmd.exe /c ping -n 6 127.0.0.1 >nul & " + Quote(update.native()) +
                           L" --uninstall --silent";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &startup, &process))
        throw std::runtime_error("The new version is installed. Remove this old copy from "
                                 "Windows' Apps list.");
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
}
#endif
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);
static HWND window_handle{};
static fs::path dropped_mod;
static bool invalid_mod_drop{};
static int repaint = 3;
static bool close_requested{};
static UINT resize_width{}, resize_height{};
static ComPtr<ID3D11Device> device;
static ComPtr<ID3D11DeviceContext> context;
static ComPtr<IDXGISwapChain> swapchain;
static ComPtr<ID3D11RenderTargetView> target;
static ImFont *heading_font{};
static ImFont *brand_font{};
static ImFont *logo_font{};
static ImFont *display_font{}, *italic_font{}, *launch_font{};
static ImFont *sidebar_nav_font{}, *sidebar_tag_font{};
static ImVec4 gold{0.70f, 0.65f, 0.54f, 1}, muted{0.62f, 0.63f, 0.62f, 1};
static float scale = 1;
static float font_scale = 1;
static float S(float v) {
    return v * scale;
}
static void Require(HRESULT r, const char *message) {
    if (FAILED(r))
        throw std::runtime_error(message);
}
static void RenderTarget() {
    ComPtr<ID3D11Texture2D> buffer;
    Require(swapchain->GetBuffer(0, IID_PPV_ARGS(&buffer)), "Cannot access the display buffer.");
    Require(device->CreateRenderTargetView(buffer.Get(), nullptr, &target),
            "Cannot create display target.");
}
static void CreateGraphics(HWND window) {
    DXGI_SWAP_CHAIN_DESC d{};
    d.BufferCount = 2;
    d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.OutputWindow = window;
    d.SampleDesc.Count = 1;
    d.Windowed = TRUE;
    d.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    auto r = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                           D3D11_SDK_VERSION, &d, &swapchain, &device, nullptr,
                                           &context);
    if (FAILED(r))
        r = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
                                          D3D11_SDK_VERSION, &d, &swapchain, &device, nullptr,
                                          &context);
    Require(r, "Direct3D 11 is unavailable.");
    RenderTarget();
}
static void Capture(const fs::path &path) {
    ComPtr<ID3D11Texture2D> buffer, staging;
    Require(swapchain->GetBuffer(0, IID_PPV_ARGS(&buffer)), "Cannot read preview.");
    D3D11_TEXTURE2D_DESC d{};
    buffer->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    Require(device->CreateTexture2D(&d, nullptr, &staging), "Cannot stage preview.");
    context->CopyResource(staging.Get(), buffer.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Require(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Cannot map preview.");
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    Require(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                             IID_PPV_ARGS(&factory)),
            "Cannot create PNG writer.");
    Require(factory->CreateStream(&stream), "Cannot create PNG stream.");
    Require(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE), "Cannot create PNG file.");
    Require(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder),
            "Cannot encode PNG.");
    Require(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "Cannot initialize PNG.");
    Require(encoder->CreateNewFrame(&frame, nullptr), "Cannot create PNG frame.");
    frame->Initialize(nullptr);
    frame->SetSize(d.Width, d.Height);
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    frame->SetPixelFormat(&format);
    std::vector<BYTE> pixels(size_t(d.Width) * d.Height * 4);
    for (UINT y = 0; y < d.Height; ++y) {
        const auto *source = static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch;
        auto *dest = pixels.data() + size_t(y) * d.Width * 4;
        for (UINT x = 0; x < d.Width; ++x) {
            dest[x * 4] = source[x * 4 + 2];
            dest[x * 4 + 1] = source[x * 4 + 1];
            dest[x * 4 + 2] = source[x * 4];
            dest[x * 4 + 3] = source[x * 4 + 3];
        }
    }
    Require(frame->WritePixels(d.Height, d.Width * 4, DWORD(pixels.size()), pixels.data()),
            "Cannot write preview pixels.");
    frame->Commit();
    encoder->Commit();
    context->Unmap(staging.Get(), 0);
}
static LRESULT WINAPI WindowProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    repaint = 3;
    if (ImGui_ImplWin32_WndProcHandler(window, msg, wp, lp))
        return 1;
    switch (msg) {
    case WM_DROPFILES: {
        const auto drop = reinterpret_cast<HDROP>(wp);
        wchar_t name[32768]{};
        invalid_mod_drop = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0) != 1 ||
                           !DragQueryFileW(drop, 0, name, DWORD(std::size(name)));
        if (!invalid_mod_drop)
            dropped_mod = name;
        else dropped_mod.clear();
        DragFinish(drop);
        return 0;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            resize_width = LOWORD(lp);
            resize_height = HIWORD(lp);
        }
        return 0;
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO *>(lp)->ptMinTrackSize = {LONG(S(860)), LONG(S(690))};
        return 0;
    case WM_CLOSE:
        close_requested = true;
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_KEYMENU)
            return 0;
        break;
    case WM_DPICHANGED: {
        const float next_scale = float(HIWORD(wp)) / 96.0f;
        if (ImGui::GetCurrentContext()) {
            ImGui::GetStyle().ScaleAllSizes(next_scale / scale);
            ImGui::GetIO().FontGlobalScale = next_scale / font_scale;
        }
        scale = next_scale;
        const auto r = reinterpret_cast<RECT *>(lp);
        SetWindowPos(window, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    }
    return DefWindowProcW(window, msg, wp, lp);
}
#include "ui_style.inl"
// The main window has no padding; dialogs and their lists need some.
static bool ThemedModal(const char *name, bool *open, ImGuiWindowFlags flags,
                        const HunterTheme::Art& art) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {S(20), S(16)});
    ImGui::PushFont(brand_font);
    const bool shown = ImGui::BeginPopupModal(name, open, flags);
    ImGui::PopFont();
    if (shown) {
        const auto* window = ImGui::GetCurrentWindow();
        const auto p = window->Pos, size = window->Size;
        auto* d = window->DrawList;
        const float body_top = p.y + window->TitleBarHeight;
        // Draw the body and frame to the window edges, outside the content clip.
        d->PushClipRect(window->OuterRectClipped.Min, window->OuterRectClipped.Max, false);
        HunterTheme::Leather(d,{p.x+S(1),body_top},{p.x+size.x-S(1),p.y+size.y-S(1)},
                             art,S(1),IM_COL32(147,144,140,255));
        HunterTheme::MetalFrame(d,{p.x+S(1),p.y+S(1)},{p.x+size.x-S(1),p.y+size.y-S(1)},
                                art.frame,S(1),{23,23},{.14f,.14f});
        d->PopClipRect();
    }
    ImGui::PopStyleVar();
    return shown;
}
#include "ui_framed_list.inl"
struct UpdateResult {
    std::optional<Velopack::UpdateInfo> release;
    std::string message, error;
    bool downloaded{};
};
struct App {
    HunterTheme::Art theme_art;
#include "ui_sidebar.inl"
#include "ui_controls.inl"
    bool Modal(const char *name, bool *open, ImGuiWindowFlags flags) {
        return ThemedModal(name,open,flags,theme_art);
    }
    Paths paths;
    Profile profile;
    std::string ini;
    std::map<std::string, std::optional<std::string>> edits;
    std::string close_edit_summary;
    int page{}, category{};
    std::optional<HeadsetRequest> headset_request;
    double headset_request_read{-1};
    std::string search, error;
    // The bottom line's words while nothing waits to be saved, and while something does (the
    // user, 2026-12-08: "the launcher has some confusing messages at the bottom eg settings not
    // saved": "Unsaved settings. Save or launch to apply." read as a warning, and "Settings match
    // the saved file." told a player nothing).
    static constexpr const char *ReadyStatus = "Ready when you are.";
    static constexpr const char *PendingStatus =
        "Changes will be saved when you press Save or Launch.";
    std::string status = ReadyStatus;
    bool running{}, quit{}, preview{};
    HANDLE game_process{};
    std::unique_ptr<Velopack::UpdateManager> updater;
    std::optional<Velopack::UpdateInfo> available;
    std::future<UpdateResult> task;
    std::future<Benchmark::Report> benchmark_task;
    std::future<Benchmark::Headset> headset_task;
    struct PendingGameLaunch {
        Profile profile;
        std::string expected_ini, expected_profile;
        bool bypass_mods{};
    };
    std::optional<PendingGameLaunch> pending_game_launch;
    fs::path mod_game;
    std::vector<Mods::Package> mods;
    std::optional<Mods::Package> mod_selection;
    bool confirm_mod_removal{};
    Mods::Report mod_report;
    struct ModResult {
        std::optional<Mods::Package> selection;
        Mods::Report report;
        std::string note;
        Mods::ZipPreview preview{};
    };
    std::future<ModResult> mod_task;
    bool mod_refresh = true;
    bool mod_list_ok = false;
    size_t mod_file_page = 0;
    std::string mod_note;
    int frame_rate_draft=90;
    bool frame_rate_editing=false;
    struct PendingBenchmarkApply {
        Benchmark::Candidate candidate;
        int target_hz;
        std::string expected_ini, expected_profile;
        fs::path folder; // the scan report's
        Profile before;
    };
    std::optional<PendingBenchmarkApply> pending_benchmark_apply;
    // The scan suggestion applied last (its report and candidate) and the settings before it: the
    // scan window lists what Apply changed while the saved settings still hold it.
    struct AppliedScan {
        fs::path folder;
        std::string id;
        Profile before;
        std::string before_ini;
    };
    std::optional<AppliedScan> benchmark_applied;
    std::future<Benchmark::Headset> benchmark_apply_task;
    bool close_after_benchmark_apply{};
    std::optional<Benchmark::Headset> benchmark_headset;
    std::string headset_error;
    bool open_perf_scan = false;
    std::optional<Benchmark::Report> benchmark_report;
    std::atomic_bool benchmark_cancel{false};
    std::mutex benchmark_mutex;
    std::string benchmark_progress;
    std::vector<std::string> benchmark_log;
    std::chrono::steady_clock::time_point benchmark_log_start;
    bool benchmark_log_new = false;
    std::optional<std::chrono::steady_clock::time_point> benchmark_run_start;

    void LogBenchmark(const std::string& message) {
        std::lock_guard lock(benchmark_mutex);
        benchmark_progress=message;
        const auto seconds=std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now()-benchmark_log_start).count();
        const auto stamp=std::to_string(seconds/60)+":"+(seconds%60<10?"0":"")+std::to_string(seconds%60);
        if(benchmark_log.size()>=200) benchmark_log.erase(benchmark_log.begin());
        benchmark_log.push_back(stamp+"  "+message);
        benchmark_log_new=true;
    }
    void BenchmarkLog() {
        std::vector<std::string> lines;
        bool added;
        {
            std::lock_guard lock(benchmark_mutex);
            lines=benchmark_log;
            added=benchmark_log_new;
            benchmark_log_new=false;
        }
        if(lines.empty()) return;
        ImGui::TextUnformatted("SCAN ACTIVITY");
        if(ImGui::BeginChild("scan-activity",{0,S(110)},ImGuiChildFlags_Borders)) {
            const bool at_bottom=ImGui::GetScrollY()>=ImGui::GetScrollMaxY()-S(4);
            for(const auto& line:lines) ImGui::TextWrapped("%s",line.c_str());
            if(added && at_bottom) ImGui::SetScrollHereY(1.0f);
        }
        ImGui::EndChild();
    }
    int benchmark_hz = 90;
    bool benchmark_auto_hz = true;
    bool benchmark_thorough = false;

#if BBVR_BRIDGE
    std::future<std::string> moving; // InstallNewVersion's error, empty when it worked
    std::string move_error;
    bool installed_copy = InstalledCopy();
#endif
    std::atomic<int> progress{};
    bool downloaded{};
    bool downloading{};
    std::string setup_issue;
    bool game_folder_needed{true};
    bool reveal_play_setup{};
    std::string dlc_game, dlc_path;
    DlcStatus dlc_status;
    bool dlc_checked = false, dlc_game_found = false;
    std::string update_status = "Check for a new version.";
    SystemInfo system;
    std::future<SystemInfo> system_task; // the full ReadSystem, with the multiview probe
    // The system with the multiview probe's result (waits for it the first time, ~0.1 s).
    const SystemInfo &FullSystem() {
        if (system_task.valid())
            system = system_task.get();
        return system;
    }
    std::string xr_runtime;
    bool shaders_ready{};
    // Recheck the build when either its executable or version metadata changes.
    std::string build_selection, checked_saves, checked_runtime;
    int checked_refresh{};
    fs::path build_checked;
    GameFiles build_files;
    fs::file_time_type build_time{}, build_sfo_time{}, build_base_time{};
    ULONGLONG build_poll{};
    const std::string& GameSource() const { return build_files.source; }
    std::vector<SaveBackup> backups;
    std::optional<fs::path> restore_target;
    bool show_backups{}, show_crash{};
    std::optional<DWORD> last_exit;
    std::string session_game_info;
    struct Crash {
        DWORD code;
        std::string reason;
        std::vector<std::string> lines;
        std::string game_info;
    };
    std::optional<Crash> crash;
    struct Upscalers {
        std::string runtime;
        bool dlss{}, fsr4{}, dlss5{}, fsr31{};
        bool fsr41{}; // AMD cards only, as DLSS is NVIDIA's
        bool rtx{}, amd{}; // invalidate provider checks on a capability change
    } upscalers{"\x01"};
    // The player's DLSS 5 file (user/dlss5; core/vr/dlss5_file.h): checked, found or copied off the
    // UI thread. dlss5_added is empty while that runs.
    struct Dlss5Result {
        VR::Dlss5File::Check added;
        std::string note;
    };
    std::future<Dlss5Result> dlss5_task;
    std::optional<VR::Dlss5File::Check> dlss5_added;
    std::string dlss5_note;
    // Sharper skies and sharper weapons (DetailRows): made off the UI thread, one at a time (both
    // use the graphics card); `state` is what the folder holds.
    struct DetailJob {
        Skies::Kind kind;
        std::future<std::string> task;
        Skies::Progress progress;
        Skies::State state;
        std::string note;
    };
    DetailJob sky{Skies::Kind::Skies}, weapons{Skies::Kind::Weapons};
    template <class Work> void Dlss5Work(Work work) {
        if (dlss5_task.valid())
            return;
        dlss5_added.reset();
        dlss5_task = std::async(std::launch::async, [user = paths.User(), work] {
            Dlss5Result r;
            try {
                r.note = work();
            } catch (const std::exception &e) {
                r.note = e.what();
            }
            r.added = VR::Dlss5File::Verify(VR::Dlss5File::InUser(user));
            return r;
        });
    }
    const SystemInfo& GraphicsSystem() const {
        if (const auto* gpu = Benchmark::HeadsetGpu(profile, benchmark_headset)) return *gpu;
        return system;
    }
    const Upscalers &Available() {
        const auto& gpu = GraphicsSystem();
        const bool rtx = gpu.IsRtx();
        if (upscalers.runtime != profile.runtime || upscalers.rtx != rtx ||
            upscalers.amd != gpu.amd) {
            const auto runtime = RuntimePath();
            upscalers = {profile.runtime, rtx && DlssIncluded(runtime),
                         Fsr4Included(runtime), rtx && Dlss5Included(runtime), Fsr31Included(runtime),
                         gpu.amd && Fsr41Included(runtime), rtx, gpu.amd};
        }
        return upscalers;
    }
    App(Paths p, bool pv) : paths(std::move(p)), preview(pv) {
        fs::create_directories(paths.User());
        std::error_code error;
        const bool new_player = !fs::exists(paths.Profile(), error) && !error;
        // Profile::Load creates user/home, even on the very first run.
        const bool fresh_data = new_player && !preview && FreshPlayerData(paths.root);
        profile = Profile::Load(paths);
        Reload();
        // The Vulkan multiview probe (0.1 s or more with overlay layers) runs off the UI thread;
        // until it reports, the window shows the DXGI facts.
        system = ReadSystem(false);
        system_task = std::async(std::launch::async, [] { return ReadSystem(); });
        if (new_player && !preview) {
            if (fresh_data)
                StartNewPlayerAssists();
            StartNewPlayerGraphics();
        }
        xr_runtime = OpenXrRuntime();
        Dlss5Work([] { return std::string(); });
        sky.state = Skies::Look(paths.User(), sky.kind);
        weapons.state = Skies::Look(paths.User(), weapons.kind);
        // The Controls page (and the settings' button names) open on the controllers of the
        // headset the game last ran on.
        if (const auto headset = LastHeadsetRequest(paths))
            controls_select = controls_platform =
                static_cast<int>(ControlsGuide::PlatformOf(headset->system));
        shaders_ready = ShaderCacheReady(paths);
        shader_cache_bytes.reset();
        if (!shaders_ready)
            status = FirstLaunchNote;
    }
    void StartNewPlayerAssists() {
        try {
            if (!ini.empty() || RuntimeRunning())
                return;
            Write(paths.Ini(), VR::Ini::ApplyEdits(ini, NewPlayerAssists()), ini);
            Reload();
        } catch (const std::exception &) {
            // Leave the game's fallback in place if the file can't be updated.
        }
    }
    // A new player (no launcher profile yet) starts with the upscaler their card runs well
    // (StartupUpscaler), on a fast card with Light foveation (StartupFoveation) and with 8 GB or less on
    // Reduced far shadows (StartupReducedShadows); a player with a
    // profile keeps their own settings, and a choice already in vr.ini (the game's VR page)
    // stays. The profile is written at once, so a later reset of the graphics row is never undone
    // at the next start.
    void StartNewPlayerGraphics() {
        if (VR::Ini::ValueOf(ini, "graphics_config") || RuntimeRunning())
            return;
        auto fields = StartupGraphics(system);
        const auto &have = Available();
        if ((fields[2] == 1 && !have.dlss) || (fields[2] == 3 && !have.fsr31) ||
            (fields[2] == 4 && !have.fsr41))
            return; // the build lacks that upscaler: the game's default (off)
        try {
            profile.Save(paths);
            std::vector<VR::Ini::Edit> edits;
            if (fields != DefaultGraphics)
                edits.push_back({"graphics_config", GraphicsText(fields)});
            const bool light =
                StartupFoveation(system) == 3 && !VR::Ini::ValueOf(ini, "foveation");
            if (light)
                edits.push_back({"foveation", "3"});
            const bool shadows_reduced =
                StartupReducedShadows(system) && !VR::Ini::ValueOf(ini, "shadows_far");
            if (shadows_reduced)
                edits.push_back({"shadows_far", "reduced"});
            if (edits.empty())
                return;
            Write(paths.Ini(), VR::Ini::ApplyEdits(ini, edits), ini);
            Reload();
            if (fields != DefaultGraphics)
                new_player_upscaler = std::string(fields[2] == 1 ? "DLSS " : "FSR 3.1.5 ") +
                                      PresetName(fields[2] == 1 ? fields[3] : fields[4]) +
                                      (light ? " with Light foveation" : "");
            new_player_shadows_reduced = shadows_reduced;
        } catch (const std::exception &) {
            // Unwritable: the game's defaults, as before.
        }
    }
    // What StartNewPlayerGraphics chose ("DLSS Quality with Light foveation"), shown on the Play
    // page; empty otherwise.
    std::string new_player_upscaler;
    bool new_player_shadows_reduced{false};
    static constexpr const char *FirstLaunchNote =
        "First launch may stutter while shaders build.";
    ~App() {
        benchmark_cancel=true;
        for (DetailJob *job : {&sky, &weapons}) {
            job->progress.cancel = true;
            if (job->task.valid())
                job->task.wait();
        }
        if(system_task.valid()) system_task.wait();
        if(benchmark_task.valid()) benchmark_task.wait();
        if(headset_task.valid()) headset_task.wait();
        if(benchmark_apply_task.valid()) benchmark_apply_task.wait();
        if (task.valid())
            task.wait();
        if (game_process)
            CloseHandle(game_process);
    }
    bool Busy() const {
#if BBVR_BRIDGE
        if (moving.valid())
            return true;
#endif
        return task.valid() || benchmark_task.valid() || headset_task.valid() || benchmark_apply_task.valid() || mod_task.valid();
    }
    // Busy, or making sharper skies or weapons (repaints for its progress; Play waits for it).
    bool Working() const {
        return Busy() || sky.task.valid() || weapons.task.valid();
    }
    template <class F> void Try(F action) {
        try {
            action();
        } catch (const std::exception &ex) {
            error = ex.what();
            status = error;
        }
    }
    void RequireStopped() {
        HANDLE benchmark=OpenMutexW(SYNCHRONIZE,FALSE,L"Local\\BldbrneVRBenchmark");
        if(benchmark) {CloseHandle(benchmark);throw std::runtime_error("Cancel or finish the benchmark first.");}
        if (RuntimeRunning())
            throw std::runtime_error("Close shadPS4 before changing files or installing updates.");
    }
    void Reload() {
        ini = Read(paths.Ini());
        edits.clear();
        // An old default the rows show, changed once as the game does (MigrateIni). While the game
        // runs, or should the file be locked, the game's own start does it instead.
        if (const auto migrated = MigrateIni(ini); migrated != ini && !RuntimeRunning()) {
            try {
                Write(paths.Ini(), migrated, ini);
                ini = migrated;
            } catch (const std::exception &) {
            }
        }
    }
    void SaveIni() {
        RequireStopped();
        std::vector<VR::Ini::Edit> list;
        for (const auto &[key, value] : edits)
            list.push_back({key, value});
        auto backup = Write(paths.Ini(), MigrateIni(ini, list), ini);
        Reload();
        status = backup.empty() ? "Settings saved."
                                : "Settings saved.";
    }
    void SaveProfile() {
        profile.saves = PathText(NormalizeSaveHome(Path(profile.saves)));
        profile.Save(paths);
        profile_pending = false;
        status = "Saved.";
    }
    // The launcher's own options (profile.json) save as soon as one is changed: a folder typed
    // and left (Enter or a click elsewhere), or picked with Browse; the mirror checkbox. They used
    // to wait for Save paths or Play, and closing the launcher before either lost them. Not on
    // every key: each changed write keeps a backup of the file (core.cpp Write). A folder typed
    // and never left is saved as the launcher closes (profile_pending). The game reads them at Play.
    void SaveChange() {
        Try([&] { SaveProfile(); });
    }
    bool profile_pending{}; // a folder typed, its field not left yet: saved at the latest on close
    void Check() {
        if (Busy())
            return;
        downloaded = false;
        downloading = false;
        progress = 0;
        available.reset();
        update_status = "Checking for updates...";
        task = std::async(std::launch::async, [this] {
            UpdateResult r;
            try {
                if (!updater) {
                    const Velopack::HttpOptions http{{}, 180000};
                    const Velopack::UpdateOptions options{false, UpdateChannel, -1};
                    updater = std::make_unique<Velopack::UpdateManager>(
                        std::make_unique<Velopack::HttpSource>(
                            "https://github.com/bldbrne-vr/bldbrne-vr/releases/latest/download",
                            http),
                        &options);
                }
                if (updater->GetCurrentVersion().empty())
                    r.message = "Development build: updates are off.";
                else {
                    r.release = updater->CheckForUpdates();
                    r.message = r.release ? "Version " +
                                                ReleaseVersion::Display(r.release->TargetFullRelease.Version) +
                                                " is available."
                                          : "You are up to date.";
                }
            } catch (const std::exception &ex) {
                r.message = "Can't check for updates. You can still play.";
                r.error = ex.what();
            }
            return r;
        });
    }
    void Download() {
        if (Busy() || !available || !updater)
            return;
        progress = 0;
        downloading = true;
        update_status = "Downloading the update...";
        task = std::async(std::launch::async, [this] {
            UpdateResult r;
            r.release = available;
            try {
                updater->DownloadUpdates(
                    *available,
                    [](void *user, size_t value) {
                        static_cast<App *>(user)->progress.store(int(value));
                    },
                    this);
                r.downloaded = true;
                r.message = "Update downloaded. Select Install now when ready.";
            } catch (const std::exception &ex) {
                r.message = "Download failed. Nothing changed.";
                r.error = ex.what();
            }
            return r;
        });
    }
    void Tick() {
        if (mod_task.valid() && mod_task.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            mod_note.clear();
            mod_selection.reset();
            mod_file_page = 0;
            confirm_mod_removal = false;
            Try([&] {
                auto result = mod_task.get();
                mod_zip = std::move(result.preview);
                zip_choice = 0;
                mod_report = std::move(result.report);
                mod_selection = std::move(result.selection);
                mod_note = std::move(result.note);
            });
            mod_refresh = true;
            play_mod_count_dirty = true;
            repaint = 3;
        }
        if(benchmark_apply_task.valid() && benchmark_apply_task.wait_for(std::chrono::seconds(0))==std::future_status::ready) {
            // WM_CLOSE can also arrive on the very frame verification completes. Only resume
            // closing once both files are saved and reloaded. A failure stays visible for review.
            const bool finish_close = close_after_benchmark_apply || close_requested;
            close_after_benchmark_apply = close_requested = false;
            Try([&] {
                const auto verified_headset=benchmark_apply_task.get();
                if(benchmark_cancel) throw std::runtime_error("Applying the recommendation was cancelled. Settings unchanged.");
                RequireStopped();
                const auto& pending=*pending_benchmark_apply;
                if (!edits.empty())
                    throw std::runtime_error("Settings changed during verification. Save or discard your edits and apply the scan again.");
                if(profile_pending || Read(paths.Profile())!=pending.expected_profile)
                    throw std::runtime_error("Launcher settings changed during verification. Review and apply again.");
                profile=Benchmark::ApplySettings(paths,profile,pending.candidate,pending.target_hz,pending.expected_ini);
                benchmark_applied=AppliedScan{pending.folder,pending.candidate.id,pending.before,pending.expected_ini};
                benchmark_headset=verified_headset;
                Reload();
                status="Recommendation applied. Check how it looks in VR.";
                LogBenchmark(status);
                close_requested = finish_close;
            });
            pending_benchmark_apply.reset();
            repaint=3;
        }
        if(system_task.valid() && system_task.wait_for(std::chrono::seconds(0))==std::future_status::ready)
            system=system_task.get();
        if (dlss5_task.valid() && dlss5_task.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            auto r = dlss5_task.get();
            dlss5_added = r.added;
            dlss5_note = r.note;
            repaint = 3;
        }
        for (DetailJob *job : {&sky, &weapons}) {
            if (!job->task.valid() ||
                job->task.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                continue;
            try {
                job->note = job->task.get();
            } catch (const std::exception &e) {
                job->note = e.what();
            }
            job->state = Skies::Look(paths.User(), job->kind);
            repaint = 3;
        }
        if(headset_task.valid() && headset_task.wait_for(std::chrono::seconds(0))==std::future_status::ready) {
            try { benchmark_headset=headset_task.get(); headset_error.clear(); }
            catch(const std::exception& e) { benchmark_headset.reset(); headset_error=e.what(); }
            if(pending_game_launch) {
                auto pending=std::move(*pending_game_launch);
                pending_game_launch.reset();
                Try([&] {
                    if(benchmark_cancel) throw std::runtime_error("Launch cancelled.");
                    RequireStopped();
                    if(Read(paths.Profile())!=pending.expected_profile || Read(paths.Ini())!=pending.expected_ini)
                        throw std::runtime_error("Settings changed during headset detection. Launch again.");
                    pending.profile.refresh_hz = GameRefreshRate(pending.profile.follow_headset,
                        pending.profile.refresh_hz, benchmark_headset ? benchmark_headset->refresh_hz : 0);
                    LaunchGame(pending.profile, pending.bypass_mods);
                });
            }
            repaint=3;
        }
        // Benchmark processes have their own lifecycle; never report them as normal gameplay
        // or read crash information from the player's unrelated live profile.
        if(benchmark_task.valid()) {
            if(benchmark_task.wait_for(std::chrono::seconds(0))==std::future_status::ready) {
                benchmark_report=benchmark_task.get();
                if (benchmark_headset && benchmark_report->detected_hz > 0)
                    benchmark_headset->refresh_hz = benchmark_report->detected_hz;
                if(!benchmark_report->error.empty()) status=benchmark_report->error;
                else if(benchmark_report->cancelled) status="Benchmark cancelled. Your settings were not changed.";
                else status="Scan done. Open PERF SCAN to review.";
                if(!benchmark_report->error.empty()) LogBenchmark("Scan stopped: "+benchmark_report->error);
                else if(benchmark_report->cancelled) LogBenchmark("Scan cancelled. Settings unchanged.");
                else if(benchmark_report->recommended)
                    LogBenchmark(std::string(benchmark_report->results[*benchmark_report->recommended].meets_target ? "Recommended: " : "Limited-headroom fallback: ")+benchmark_report->results[*benchmark_report->recommended].candidate.label+". Review below; settings are not applied yet.");
                else if(benchmark_report->provisional) LogBenchmark("One usable run, not confirmed yet. Review below.");
                else LogBenchmark("No confirmed recommendation. See the reasons below.");
                repaint=3;
            }
            return;
        }

        if (task.valid() && task.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            auto r = task.get();
            available = std::move(r.release);
            downloaded = r.downloaded;
            downloading = false;
            update_status = std::move(r.message);
            if (!r.error.empty())
                status = std::move(r.error);
            repaint = 3;
        }
#if BBVR_BRIDGE
        if (moving.valid() &&
            moving.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            move_error = moving.get();
            if (move_error.empty()) {
                // The new launcher is open: this old copy closes and removes itself.
                try {
                    UninstallThisCopy();
                } catch (const std::exception &) {
                }
                quit = true;
            }
            repaint = 3;
        }
#endif
        // Headset probes are shadPS4 processes too, but are not gameplay sessions.
        if(headset_task.valid() || benchmark_apply_task.valid()) return;
        const bool before = running;
        if (game_process && WaitForSingleObject(game_process, 0) == WAIT_OBJECT_0) {
            DWORD code = 0;
            GetExitCodeProcess(game_process, &code);
            // A graphics restart: follow the relaunched game instead of reporting an exit. Its
            // parent is looked up while the old handle still holds that PID.
            const DWORD next = code == 0 ? RestartedProcess(GetProcessId(game_process)) : 0;
            CloseHandle(game_process);
            game_process =
                next ? OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, next)
                     : nullptr;
            if (!game_process)
                last_exit = code;
        }
        Try([&] { running = !preview && (game_process || RuntimeRunning()); });
        if (before != running)
            repaint = 3;
        if (before && !running) {
            const auto problems = LogProblems(paths);
            const bool load_failed =
                std::any_of(problems.begin(), problems.end(), [](const std::string &line) {
                    return line.find("Failed to load game's eboot.bin") != std::string::npos;
                });
            if (last_exit && (*last_exit || load_failed)) {
                // The game's crash record names an out-of-memory stop (LogProblems puts its advice
                // first): say that, not the generic check.
                const bool out_of_memory =
                    *last_exit != VR::SoftSave::RecoveryExitCode &&
                    std::any_of(problems.begin(), problems.end(), [](const std::string &line) {
                        return line.find("ran out of memory") != std::string::npos;
                    });
                crash = Crash{*last_exit,
                              out_of_memory ? "the PC running out of memory"
                              : *last_exit  ? ExitReason(*last_exit)
                                            : "the game could not be loaded",
                              problems, session_game_info};
                show_crash = true;
                status = "The game stopped because of " + crash->reason + ".";
            } else
                status = "The hunt has ended. Ready for your next journey.";
            last_exit.reset();
            shaders_ready = ShaderCacheReady(paths);
            shader_cache_bytes.reset();
            if (edits.empty())
                Try([&] { Reload(); });
            ShowWindow(window_handle, SW_RESTORE);
        }
    }
    bool Field(const char *label, const char *hint, std::string &value, bool folder,
               const wchar_t *pattern = L"*.*") {
        ImGui::TextUnformatted(label);
        ImGui::PushID(label);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - S(98));
        bool changed = TextField("##path", value);
        bool done = ImGui::IsItemDeactivatedAfterEdit(); // typed, then left: saved (not per key)
        ImGui::SameLine();
        if (Button("Browse", {S(88), 0}))
            Try([&] {
                if (auto p = PickPath(window_handle, folder, Wide(label).c_str(), pattern)) {
                    value = PathText(
                        &value == &profile.saves ? NormalizeSaveHome(*p) : *p);
                    changed = done = true;
                }
            });
        if (done)
            SaveChange();
        else if (changed)
            profile_pending = true;
        Hint(hint);
        ImGui::PopID();
        ImGui::Dummy({0, S(2)});
        return changed;
    }
    // Match the effective setting in the Graphics tab. If Auto would pick Simplified Rendering,
    // clearing the checkbox explicitly selects native stereo.
#include "ui_play_options.inl"
    void LaunchOptions() {
        bool changed = WideMirrorOption(profile.stream_mirror);
        changed |= MirrorStabilizationOption(profile.mirror_stabilization, profile.stream_mirror);
        changed |= NoMirrorOption(profile.stream_mirror);
        if (changed)
            SaveChange();
    }
#if BBVR_BRIDGE
    // Updates continue under the new installer: one button installs it (settings and saves come
    // along, they are outside both installations) and removes this copy. A portable copy gets the
    // new portable ZIP instead.
    void BridgeNotice() {
        ImGui::Dummy({0, S(4)});
        ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x - S(130)); // clear of the motif
        if (installed_copy)
            ImGui::TextColored(gold, "Bldbrne-VR has a new installer. Install it once to keep updating; settings and saves come along.");
        else
            ImGui::TextColored(gold, "Bldbrne-VR has a new download. Get the new portable ZIP to keep updating.");
        ImGui::PopTextWrapPos();
        ImGui::BeginDisabled(running || Busy());
        if (installed_copy) {
            if (Button(moving.valid() ? "Installing the new version..."
                                             : "Install the new version"))
                Try([&] {
                    RequireStopped();
                    if (!edits.empty())
                        SaveIni();
                    SaveProfile();
                    move_error.clear();
                    moving = std::async(std::launch::async, [] {
                        try {
                            InstallNewVersion();
                            return std::string{};
                        } catch (const std::exception &ex) {
                            return std::string(ex.what());
                        }
                    });
                });
        } else if (Button("Get the new portable ZIP")) {
            Try([&] { OpenPath(NewPortableUrl); });
        }
        ImGui::EndDisabled();
        if (!move_error.empty())
            ImGui::TextWrapped("%s", move_error.c_str());
    }
#endif
    void ValidatePlaySetup() {
        // Poll file changes at most once per second, including on errors. Edits
        // take effect immediately and Prepare always validates again at launch.
        const auto now = GetTickCount64();
        if (now < build_poll && profile.game == build_selection && profile.saves == checked_saves &&
            profile.runtime == checked_runtime && profile.refresh_hz == checked_refresh)
            return;
        build_selection = profile.game;
        checked_saves = profile.saves;
        checked_runtime = profile.runtime;
        checked_refresh = profile.refresh_hz;
        build_poll = now + 1000;
        setup_issue.clear();
        game_folder_needed = true;
        try {
            if (profile.game.empty())
                throw std::runtime_error("Choose the extracted Bloodborne 1.09 folder containing eboot.bin.");
            const auto game = GameExecutable(Path(profile.game));
            GameArgumentPath(game);
            const auto files = ResolveGameFiles(game);
            std::error_code ec;
            const auto time = fs::last_write_time(files.executable, ec);
            const auto sfo_time = fs::last_write_time(files.metadata, ec);
            const auto base_time = files.base_metadata == files.metadata ? sfo_time
                : fs::last_write_time(files.base_metadata, ec);
            if (game != build_checked || files != build_files || time != build_time ||
                sfo_time != build_sfo_time || base_time != build_base_time) {
                build_checked = game;
                build_files = files;
                build_time = time;
                build_sfo_time = sfo_time;
                build_base_time = base_time;
                dlc_checked = false;
                CheckGameBuild(files);
            }
            game_folder_needed = false;
            ValidateSetup(profile);
        } catch (const std::exception &ex) {
            setup_issue = ex.what();
            if (game_folder_needed) {
                build_checked.clear();
                build_files = {};
                dlc_checked = false;
            }
        }
    }
    void HuntStatus() {
        const bool ready = setup_issue.empty() && !Working() && !running;
        const char* message = running ? "The hunt is in progress"
            : game_folder_needed ? (profile.game.empty() ? "Game folder needed" : "Check your game folder")
            : !setup_issue.empty() ? setup_issue.c_str()
            : pending_game_launch ? "Detecting your headset's refresh rate."
            : benchmark_task.valid() ? "PERF SCAN is running. Wait for it to finish before playing."
            : downloading ? "Wait for the update to finish downloading before playing."
            : Working() ? "Wait for the current launcher task to finish before playing."
            : "Ready to play";
        if (available) {
            const auto version = ReleaseVersion::Display(available->TargetFullRelease.Version);
            const bool can_download = !downloaded && !Busy();
            const std::string label = downloading ? "Downloading " + version + "  /  View progress"
                : downloaded ? "Update " + version + " ready  /  Review update"
                : can_download ? "NEW VERSION AVAILABLE " + version + " - Click here to download"
                : "View update " + version;
            ImGui::PushFont(brand_font);
            if (UpdateButton(label.c_str(), {-1,S(34)})) {
                page = 2;
                if (can_download)
                    Download();
            }
            ImGui::PopFont();
            if (!ready)
                Hint(message);
            return;
        }

        DrawHuntStatus(ready, message, BBVR_VERSION);
    }
#include "ui_hunt_status.inl"
    void CopyGameError() {
        // Only hash on request. The Play panel is drawn every frame.
        std::string hash = "unavailable";
        try {
            const auto exe = ResolveGameFiles(GameExecutable(Path(profile.game))).executable;
            if (fs::file_size(exe) <= 256 * 1024 * 1024)
                hash = FileSha256(exe);
        } catch (const std::exception&) {
            // Keep the original error even if the file is unavailable.
        }
        ImGui::SetClipboardText((setup_issue + "\nGame eboot.bin SHA-256 " + hash).c_str());
        status = "Game folder error details copied.";
    }
    void ChooseGameFolder() {
        Try([&] {
            if (const auto folder = PickPath(window_handle, true, L"Game folder", L"*.*")) {
                profile.game = PathText(*folder);
                build_checked.clear(); // Recheck even if the same folder was chosen.
                build_poll = 0;
                dlc_checked = false;
                ValidatePlaySetup();
                SaveProfile();
                repaint = 3;
            }
        });
    }
#include "ui_play.inl"
    bool PlayDlcFound() const { return dlc_status.found; }
    const char* ScannedHeadset() const {
        return benchmark_headset ? benchmark_headset->name.c_str() : nullptr;
    }
    bool play_mod_count_dirty{true};
    int play_mod_count{-1};
    int PlayModCount() {
        if (play_mod_count_dirty && !mod_task.valid()) {
            play_mod_count_dirty = false;
            play_mod_count = -1;
            try {
                play_mod_count = Mods::EnabledCount(Mods::GameRoot(build_checked));
            } catch (const fs::filesystem_error&) {
                // A missing folder or inaccessible patch must not block the Play page.
            }
        }
        return play_mod_count;
    }
    void RefreshPlayDlc() {
        // Discover only when a selection changes (including reselecting the same folder).
        // Launch always rechecks; there is no directory scan in the UI's steady-state loop.
        if (!dlc_checked || dlc_game != profile.game || dlc_path != profile.dlc) {
            play_mod_count_dirty = true;
            dlc_game = profile.game; dlc_path = profile.dlc; dlc_checked = true;
            dlc_game_found = false;
            try {
                GameExecutable(Path(profile.game));
                dlc_game_found = true;
                dlc_status = ResolveDlc(paths, profile);
            } catch (const std::exception& e) {
                dlc_status = {{}, dlc_game_found
                                      ? std::string("Couldn't check for DLC (the game starts without it): ") + e.what()
                                      : e.what(), false};
            }
        }
    }
    void OptionalSetup() {
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(5));
            LaunchOptions();
            if (dlc_game_found) {
                Hint(dlc_status.message.c_str());
                // Bundled or discovered DLC needs no folder picker unless one was set before.
                if ((!dlc_status.found || !profile.dlc.empty()) &&
                    Field("DLC folder (optional)",
                          "If installed elsewhere, choose the extracted DLC folder or its parent. "
                          "Leave empty for automatic detection.", profile.dlc, true))
                    dlc_checked = false;
            }
            if (Field("Saves folder (optional)",
                      "Leave as is, or pick another shadPS4's home or savedata folder to use its saves.",
                      profile.saves, true))
                ValidatePlaySetup();
            if (profile.runtime.empty())
                Hint("The included runtime is missing. Reinstall Bldbrne-VR.");
            if (Button("Open system modules folder"))
                Try([&] {
                    const auto modules = paths.User() / "sys_modules";
                    fs::create_directories(modules);
                    OpenPath(modules);
                });
            Hint("Optional system modules go in user / sys_modules in the data folder.");
    }
    void TextureUpgrades() {
        DetailRows(sky, "Sharper skies",
                   "Sky, moon and clouds upscaled by AI on this PC, once (a few minutes).",
                   "Makes sharper copies of the game's sky, moon and cloud textures on your PC. "
                   "The one-time job uses your GPU for a few minutes. The game uses the copies "
                   "on its next launch. Remove deletes the generated copies and restores the original skies.",
                   "Sharper skies removed: the game uses its own skies.");
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + S(5));
        DetailRows(weapons, "Sharper weapons",
                   "Every weapon's textures, both hands, upscaled 2x by AI on this PC, once "
                   "(a few minutes).",
                   "Doubles the colour texture resolution for weapons in both hands, even with sky detail off. "
                   "The one-time job runs on your GPU for a few minutes and stores about 500 MB on your PC. "
                   "The game uses the copies on its next launch. Remove restores the original textures.",
                   "Sharper weapons removed: the game uses its own weapon textures.");
    }
    // The Play page's last section (the user, 2026-12-17: "add a clear shader cache button to the
    // launcher ... the very bottom of the main screen's scrollview"): a picture that draws wrong
    // after an update or a change of rendering mode is tried against a fresh cache in one click.
    std::optional<uint64_t> shader_cache_bytes; // (read from disk once, again after a clear or a game)
    static std::string SizeOnDisk(uint64_t bytes) {
        return bytes < 1024 * 1024 ? "less than 1 MB" : std::to_string(bytes / (1024 * 1024)) + " MB";
    }
    void ShaderCacheSection() {
        if (!shader_cache_bytes)
            shader_cache_bytes = ShaderCacheBytes(paths);
        const bool empty = *shader_cache_bytes == 0;
        Hint(empty ? "Nothing stored yet. The game builds its shaders on its first launch."
                   : "The game's compiled shaders. Clearing them is safe: the game builds them "
                     "again on its next launch, with some stutter at first. Worth a try if things "
                     "draw wrong after an update or a change of rendering mode.");
        ImGui::BeginDisabled(running || Working() || empty);
        // (The utility face centres its label in a fixed-height plaque and lifts the ink a pixel:
        // on the standard face a button shorter than the font plus its padding sets the text low.)
        const float clear_height = S(32);
        constexpr float clear_lift = 1.f; // (the user, 2026-12-17: its text one pixel higher)
        if (HunterTheme::Button("Clear shader cache", {S(190), clear_height}, theme_art, S(1),
                                HunterTheme::ButtonFace::Utility, false, clear_lift))
            ImGui::OpenPopup("Clear the shader cache?");
        ImGui::EndDisabled();
        if (!empty) {
            ImGui::SameLine();
            // On the label's own line: the plaque centres its text and lifts it a pixel, while
            // text beside a button starts one frame padding down.
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (clear_height - ImGui::GetFontSize()) * .5f -
                                 HunterTheme::PlaqueLabelLift(S(1)) - std::round(S(clear_lift)) -
                                 ImGui::GetStyle().FramePadding.y);
            Hint((SizeOnDisk(*shader_cache_bytes) + " on disk").c_str());
        }
        if (Modal("Clear the shader cache?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::PushTextWrapPos(S(460));
            ImGui::TextWrapped("The game builds its shaders again on its next launch. Expect some "
                               "stutter for the first minutes, as on a first launch. Your saves "
                               "and settings are not touched.");
            ImGui::PopTextWrapPos();
            if (Button("Clear", {S(100), 0}, HunterTheme::ButtonFace::Gilt)) {
                Try([&] {
                    const uint64_t freed = ClearShaderCache(paths);
                    status = "Shader cache cleared (" + SizeOnDisk(freed) +
                             "). The next launch builds it again.";
                });
                shaders_ready = ShaderCacheReady(paths);
                shader_cache_bytes.reset();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (Button("Cancel", {S(100), 0}))
                ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }
    void StartGame(bool bypass_mods = false) {
        if (preview) throw std::runtime_error("Open the regular launcher to play.");
        if(Working()) throw std::runtime_error("Wait for the current launcher operation to finish.");
        RequireStopped();
        SaveProfile();
        if (!edits.empty())
            SaveIni();
        if (Benchmark::NeedsLaunchProbe(profile, system)) {
            PendingGameLaunch pending{profile,Read(paths.Ini()),Read(paths.Profile()),bypass_mods};
            DetectBenchmarkHeadset();
            if(!headset_task.valid()) throw std::runtime_error("Headset detection could not start.");
            pending_game_launch=std::move(pending);
            status="Detecting headset settings before launch...";
            return;
        }
        LaunchGame(profile, bypass_mods);
    }
    void LaunchGame(const Profile& launch_profile, bool bypass_mods) {
        dlc_checked = false; // Refresh the picker/status even if a removed DLC folder aborts launch.
        const auto* gpu = Benchmark::HeadsetGpu(launch_profile, benchmark_headset);
        const auto adapter = gpu ? *gpu : ReadSystem();
        const auto preset = launch_profile.SelectedStereo(adapter);
        auto plan = Prepare(launch_profile, paths, preset, bypass_mods, &adapter);
        Reload();
        shaders_ready = ShaderCacheReady(paths, ShaderCacheKind(launch_profile, preset));
        game_process = Launch(plan);
        session_game_info = std::move(plan.game_support_info);
        last_exit.reset();
        crash.reset();
        running = true;
        status = shaders_ready ? "Starting Bldbrne-VR..." : FirstLaunchNote;
        ShowWindow(window_handle, SW_MINIMIZE);
    }
    // Everything a bug report needs, in one paste.
    std::string SupportInfo() const {
        std::string out = "Bldbrne-VR launcher " BBVR_VERSION "\n";
        try {
            const auto info = Json::parse(Read(ExecutableDirectory() / "build-info.json"));
            out += "Package " + info.value("version", std::string{}) + " from " +
                   info.value("source_commit", std::string{}) + "\n";
        } catch (const std::exception &) {
            out += "Package: development build\n";
        }
        out += "Runtime " + profile.runtime + "\n";
        // A crash keeps the identity of the game we launched, even if the selected folder changes.
        if (crash && !crash->game_info.empty())
            out += crash->game_info;
        else if (!session_game_info.empty())
            out += session_game_info;
        else {
            try {
                out += GameSupportInfo(GameExecutable(Path(profile.game)));
            } catch (const std::exception &) {
                out += "Game metadata unavailable\nGame eboot.bin SHA-256 unavailable\n";
            }
        }
        using RtlGetVersion = LONG(WINAPI *)(OSVERSIONINFOW *);
        OSVERSIONINFOW os{sizeof(os)};
        if (auto get = reinterpret_cast<RtlGetVersion>(
                GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")))
            get(&os);
        out += "Windows " + std::to_string(os.dwMajorVersion) + "." +
               std::to_string(os.dwMinorVersion) + " build " + std::to_string(os.dwBuildNumber) +
               "\n";
        out += (system.multiple_gpus ? "Desktop GPU estimate " : "GPU ") + system.gpu +
               ", driver " + system.driver + ", " +
               std::to_string(system.vram >> 20) + " MB video memory, " +
               std::to_string(system.ram >> 20) + " MB system memory\n";
        if (!profile.flat_screen && benchmark_headset && !benchmark_headset->adapter.gpu.empty())
            out += "Last OpenXR probe GPU " + benchmark_headset->adapter.gpu + "\n";
        out += "OpenXR runtime " + (xr_runtime.empty() ? std::string("none") : xr_runtime) + "\n";
        out += std::string("Stereo preset ") + StereoLabel(profile.SelectedStereo(GraphicsSystem())) + "\n";
        out += std::string("Desktop mirror ") +
               (profile.stream_mirror                    ? "fullscreen, full FPS wide (streaming)"
                : MirrorOff(VR::Ini::ValueOf(ini, "desktop_mirror").value_or("")) ? "off"
                                                                                  : "windowed") +
               "\n";
        out += "graphics_config " +
               GraphicsText(ParseGraphics(VR::Ini::ValueOf(ini, "graphics_config"))) +
               ", aa_mode " + VR::Ini::ValueOf(ini, "aa_mode").value_or("default") + "\n";
        if (crash) {
            char code[16];
            snprintf(code, sizeof(code), "0x%08lX", crash->code);
            out += "Exit " + std::string(code) + " (" + crash->reason + ")\n";
            for (const auto &line : crash->lines)
                out += "  " + line + "\n";
        }
        return out;
    }
    // Always visible on Play, below the editable launch options.
#include "ui_system_cards.inl"
    void StatusCards() {
        DrawStatusCards("Set your active OpenXR runtime in Meta Quest Link, Virtual Desktop "
                        "(VDXR) or SteamVR.");
    }
    void BackupsWindow() {
        if (show_backups) {
            Try([&] { backups = SaveBackups(paths); });
            ImGui::OpenPopup("Save backups");
            show_backups = false;
        }
        ImGui::SetNextWindowSize({S(600), 0});
        if (!Modal("Save backups", nullptr, ImGuiWindowFlags_NoResize))
            return;
        ImGui::PushTextWrapPos(0);
        Hint("Saves are backed up at every launch (last 10). Restoring backs up the current saves first.");
        ImGui::PopTextWrapPos();
        InsetList("backup-list",S(backups.empty() ? 58 : 220),theme_art);
        if (backups.empty())
            Hint("No backups yet. One is made when you start the game.");
        for (const auto &backup : backups) {
            ImGui::PushID(PathText(backup.folder.filename()).c_str());
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(backup.label.c_str());
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - S(70));
            ImGui::BeginDisabled(running);
            if (SmallButton("Restore"))
                restore_target = backup.folder;
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        EndInsetList();
        ImGui::BeginDisabled(running);
        if (Button("Back up now",{}))
            Try([&] {
                const auto made = BackupSaves(paths, NormalizeSaveHome(Path(profile.saves)));
                backups = SaveBackups(paths);
                status = made.empty() ? "Your saves match the newest backup."
                                      : "Saves backed up.";
            });
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (Button("Open folder"))
            Try([&] {
                fs::create_directories(SaveBackupRoot(paths));
                OpenPath(SaveBackupRoot(paths));
            });
        ImGui::SameLine();
        if (Button("Close"))
            ImGui::CloseCurrentPopup();
        if (restore_target)
            ImGui::OpenPopup("Restore saves?");
        if (Modal("Restore saves?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("Replace your saves with this backup?");
            Hint("Current saves are backed up first.");
            if (Button("Restore")) {
                Try([&] {
                    RequireStopped();
                    RestoreSaves(paths, NormalizeSaveHome(Path(profile.saves)), *restore_target);
                    backups = SaveBackups(paths);
                    status = "Saves restored. The previous saves are in the newest backup.";
                });
                restore_target.reset();
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (Button("Cancel")) {
                restore_target.reset();
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::EndPopup();
    }
    void CrashWindow() {
        if (show_crash) {
            ImGui::OpenPopup("The game stopped");
            show_crash = false;
        }
        ImGui::SetNextWindowSize({S(660), 0});
        if (!crash || !Modal("The game stopped", nullptr,
                                               ImGuiWindowFlags_NoResize))
            return;
        char code[16];
        snprintf(code, sizeof(code), "0x%08lX", crash->code);
        ImGui::PushTextWrapPos(0);
        ImGui::TextWrapped("Bldbrne-VR closed because of %s (code %s).", crash->reason.c_str(), code);
        if (crash->code == VR::SoftSave::RecoveryExitCode)
            Hint("The game closed to protect your saves. Restart to retry recovery. If this "
                 "continues, keep your backups and use Save backups or contact support.");
        else
            Hint("Your saves were backed up. Copy the support info into a bug report.");
        ImGui::PopTextWrapPos();
        if (!crash->lines.empty()) {
            ImGui::TextColored(gold, "LAST PROBLEMS IN THE LOG");
            const float log_height = std::clamp(36.f+float(crash->lines.size())*24.f,72.f,150.f);
            InsetList("crash-lines",S(log_height),theme_art,ImGuiWindowFlags_HorizontalScrollbar);
            for (const auto &line : crash->lines)
                Hint(line.c_str());
            EndInsetList();
        }
        if (Button("Try again")) {
            ImGui::CloseCurrentPopup();
            Try([&] { StartGame(); });
        }
        ImGui::SameLine();
        if (Button("Open log"))
            Try([&] {
                const auto log = LogFile(paths);
                OpenPath(log.empty() ? paths.User() / "log" : log);
            });
        ImGui::SameLine();
        if (Button("Copy support info")) {
            ImGui::SetClipboardText(SupportInfo().c_str());
            status = "Support info copied. Paste it into your bug report.";
        }
        ImGui::SameLine();
        if (Button("Close"))
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    std::optional<std::string> Value(const std::string &key) {
        auto it = edits.find(key);
        return it == edits.end() ? VR::Ini::ValueOf(ini, key) : it->second;
    }
#include "ui_settings_navigation.inl"
    // One settings row: label and help on the left, the control on the right (ValueWidth: what
    // goes there fits it, one item to a line).
    // (`unset_default`: a number row's own default in the file's words; choice rows' keys are
    // looked up, CodeDefault.)
    void Edit(const std::string &key, std::optional<std::string> value,
              const std::optional<std::string> &unset_default = std::nullopt) {
        // A reset (the game default, a tab's defaults, a right-click) goes through ResetValue.
        const bool reset = !value;
        if (!value)
            value = ResetValue(key);
        const auto file = VR::Ini::ValueOf(ini, key);
        bool same = value == file;
        // Picking what the game already does without the line is no change (the user,
        // 2026-12-08: the bottom line said "Unsaved settings" for it).
        if (!same && !reset && !file && value) {
            const auto fallback = unset_default ? unset_default : CodeDefault(key);
            same = fallback && SameValue(*fallback, *value);
        }
        if (same)
            edits.erase(key);
        else
            edits[key] = value;
        status = edits.empty() ? ReadyStatus : PendingStatus;
        // A reset also removes the keys that would undo it (ResetAlsoRemoves: Light attack stamina's
        // old switch, when on), as the VR page's reset does.
        if (reset)
            for (const std::string &other : ResetAlsoRemoves(key, LinesOf("melee_stamina")))
                Edit(other, std::nullopt);
    }
    // A key's lines for the next launch: a pending edit's value alone (none for a removal: the save
    // writes it so, every line of the key replaced), else the file's, in order.
    std::vector<std::string> LinesOf(const std::string &key) {
        if (const auto it = edits.find(key); it != edits.end())
            return it->second ? std::vector<std::string>{*it->second} : std::vector<std::string>{};
        return VR::Ini::ValuesOf(ini, key);
    }
    GraphicsFields PendingGraphics() {
        return ParseGraphics(Value("graphics_config"));
    }
    // The headset's request from the game's last start, re-read every two seconds (a launch
    // rewrites it).
    const HeadsetRequest *KnownHeadset() {
        if (headset_request_read < 0 || ImGui::GetTime() - headset_request_read > 2) {
            headset_request_read = ImGui::GetTime();
            headset_request = LastHeadsetRequest(paths);
        }
        return headset_request ? &*headset_request : nullptr;
    }
    void ApplyFittingScale(const GraphicsFields& scaled, VR::Graphics::Extent fitted) {
        Try([&] {
            RequireStopped();
            SetGraphics(scaled);
            SaveIni();
            status = "Scaled to " + std::to_string(fitted.width) + " x " +
                     std::to_string(fitted.height) + ".";
        });
    }
#include "ui_resolution_warning.inl"
    void SetGraphics(const GraphicsFields &fields) {
        const auto saved = VR::Ini::ValueOf(ini, "graphics_config");
        Edit("graphics_config", !saved && fields == DefaultGraphics
                                    ? std::nullopt : std::optional<std::string>(GraphicsText(fields)));
    }
    fs::path RuntimePath() const {
        try {
            return Path(profile.runtime);
        } catch (const std::exception &) {
            return {};
        }
    }
    void DetectBenchmarkHeadset() {
        if(Working() || running) return;
        benchmark_headset.reset();
        headset_error.clear();
        const auto runtime=RuntimePath();
        benchmark_cancel=false;
        headset_task = std::async(std::launch::async, [this, runtime] {
            try {
                return Benchmark::ScanHeadset(runtime, &benchmark_cancel);
            } catch (const std::exception& e) {
                if (benchmark_cancel.load()) throw;
                // The player can switch runtimes between retries. Read the Windows setting
                // off the UI thread, and never let a missing manifest hide the probe error.
                std::string configured;
                try {
                    configured = OpenXrRuntime();
                } catch (const std::exception&) {
                    throw std::runtime_error(e.what());
                }
                if (configured.empty()) throw;
                throw std::runtime_error(std::string(e.what()) + "\nWindows OpenXR setting: " + configured);
            }
        });
    }
#include "ui_scan.inl"
    void ScanBody() {
            if (benchmark_apply_task.valid()) {
                Hint(close_after_benchmark_apply ? "Applying settings. The launcher will close when they are saved."
                                                 : "Verifying hardware and headset before applying settings...");
                if (Button("Cancel apply")) benchmark_cancel = true;
            }
            if (!benchmark_report || Header("Headset and scan setup"))
                BenchmarkSetup();
            BenchmarkResults();
            BenchmarkLog();
    }
    void BenchmarkSetup() {
        if(headset_task.valid()) {
            ImGui::TextUnformatted("Detecting VR headset...");
            if(Button("Cancel detection")) benchmark_cancel=true;
        }
        else if(benchmark_headset) {
            const auto& h=*benchmark_headset;
            ImGui::PushFont(brand_font);
            ImGui::TextColored(gold,"Headset: %s",h.name.c_str());
            ImGui::PopFont();
            if (!h.adapter.gpu.empty())
                ImGui::TextWrapped("OpenXR GPU: %s", h.adapter.gpu.c_str());
            if (h.adapter.integrated && h.discrete_available)
                ImGui::TextWrapped("OpenXR selected integrated graphics. A dedicated GPU is available. "
                                   "Check Windows graphics settings for shadps4.exe and your VR software.");
            if (const auto* error = Benchmark::ScanGpuError(h, system)) Hint(error);
            if(!benchmark_task.valid()) {
                if(h.refresh_hz>0) ImGui::Text("Last detected refresh rate: %.0f Hz",h.refresh_hz);
                else Hint(benchmark_auto_hz ? "Headset refresh rate unknown. Using 90 FPS."
                                            : "Headset refresh rate unknown. Using the selected target FPS.");
            }
            ImGui::Text("Headset-requested resolution per eye: left %u x %u, right %u x %u",h.width[0],h.height[0],h.width[1],h.height[1]);
        } else if (!headset_error.empty()) {
            ImGui::TextUnformatted("Headset check incomplete");
            Hint(headset_error.c_str());
        } else {
            ImGui::TextUnformatted("Headset not checked");
            Hint("Start a PC VR session in your headset, then run detection.");
        }
        if(!benchmark_task.valid()) {
            ImGui::BeginDisabled(Working() || running);
            if(Button("Detect headset again")) DetectBenchmarkHeadset();
            ImGui::EndDisabled();
        }
        if(running) Hint("Stop the game before detecting the headset or running a scan.");
        if (sky.task.valid() || weapons.task.valid())
            Hint("Finish or cancel the texture upgrade before running a scan.");
        const bool available=ScanFilesPresent();
        if(!available) Hint("This build has no scan files.");
        if(!edits.empty()) Hint("Save or discard your edits first.");
        if(benchmark_task.valid()) {
            {std::lock_guard lock(benchmark_mutex);ImGui::TextWrapped("%s",benchmark_progress.c_str());}
            const auto elapsed=std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now()-benchmark_log_start).count();
            std::optional<std::chrono::steady_clock::time_point> started;
            {std::lock_guard lock(benchmark_mutex);started=benchmark_run_start;}
            if(!benchmark_thorough) {
                // The adaptive search can finish early. This is time-budget progress,
                // not a fabricated count of completed tests; never show 100% while running.
                const auto scan_seconds=started ? std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now()-*started).count() : 0;
                const int percent=int(std::clamp<long long>(scan_seconds*100/Benchmark::QuickScanHardSeconds,0,99));
                const auto label=std::to_string(percent)+"% of time budget";
                ImGui::ProgressBar(float(percent)/100,{ -1,S(20)},label.c_str());
                ImGui::Text("Elapsed: %lld:%02lld",static_cast<long long>(elapsed/60),static_cast<long long>(elapsed%60));
                if(benchmark_cancel) Hint("Cancelling and stopping the test game...");
                else if(!started) Hint("Preparing scan...");
                else {
                    const auto remaining=std::max<long long>(0,Benchmark::QuickScanHardSeconds-scan_seconds);
                    ImGui::Text("Testing budget remaining: %lld:%02lld (may finish sooner)",
                        static_cast<long long>(remaining/60),static_cast<long long>(remaining%60));
                }
            } else {
                ImGui::Text("Elapsed: %lld:%02lld",static_cast<long long>(elapsed/60),static_cast<long long>(elapsed%60));
                const auto seconds=started ? std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now()-*started).count() : 0;
                const int percent=int(std::clamp<long long>(seconds*100/Benchmark::LongScanBudgetSeconds,0,99));
                const auto label=std::to_string(percent)+"% of 30-minute budget";
                ImGui::ProgressBar(float(percent)/100,{-1,S(20)},label.c_str());
                const auto remaining=std::max<long long>(0,Benchmark::LongScanBudgetSeconds-seconds);
                ImGui::Text("Budget remaining: %lld:%02lld (may finish sooner)",remaining/60,remaining%60);
                Hint("Tests more settings. Can finish early.");
            }
            Hint("Controls are off during the scan; it plays by itself.");
            if(Button("Cancel scan")) benchmark_cancel=true;
        } else {
            ScanOptions(Working() || running || preview || !available || !edits.empty() ||
                        (benchmark_headset && Benchmark::ScanGpuError(*benchmark_headset, system)));
        }
    }
#include "ui_scan_options.inl"
    fs::path ScanPackage() const { return ExecutableDirectory()/"benchmark"; }
    bool ScanFilesPresent() const { return fs::is_regular_file(ScanPackage()/"manifest.json"); }
    // Why a scan cannot start now (the setup's button and the applied suggestion's), nullptr when
    // it can.
    const char* ScanBlocked() const {
        if(running) return "Close the game to scan again.";
        if(Working()) return "Wait for the current launcher task to finish.";
        if(!edits.empty()) return "Save or discard your setting changes to scan again.";
        if(!benchmark_headset) return "Open Headset and scan setup to check the headset before scanning.";
        if (const auto* error = Benchmark::ScanGpuError(*benchmark_headset, system)) return error;
        if(!ScanFilesPresent()) return "This build has no scan files.";
        return nullptr;
    }
    void StartScan(bool reduced_effects=false) {
        if(preview || ScanBlocked()) return;
        Try([&] {
            RequireStopped();
            Benchmark::Request request{profile,paths,ScanPackage(),*benchmark_headset,FullSystem(),benchmark_auto_hz?0:benchmark_hz,150};
            request.quick=!benchmark_thorough;
            request.reduced_effects=reduced_effects;
            benchmark_cancel=false; benchmark_report.reset();
            {std::lock_guard lock(benchmark_mutex);benchmark_log.clear();benchmark_run_start.reset();benchmark_log_start=std::chrono::steady_clock::now();}
            LogBenchmark("Checking headset settings...");
            benchmark_task=std::async(std::launch::async,[this,request]() mutable {
                try {
                    const auto current=Benchmark::ScanHeadset(Path(request.profile.runtime),&benchmark_cancel);
                    if(const auto* error=Benchmark::RescanError(request.headset,current))
                        throw std::runtime_error(error);
                    request.headset=current;
                    {std::lock_guard lock(benchmark_mutex);benchmark_run_start=std::chrono::steady_clock::now();}
                    return Benchmark::Run(request,benchmark_cancel,[this](const std::string& message) {
                        LogBenchmark(message);
                    });
                } catch(const std::exception& e) { Benchmark::Report r; r.cancelled=benchmark_cancel.load(); if(!r.cancelled) r.error=e.what(); return r; }
            });
        });
    }
    // The scan report's suggestion (recommended, else provisional); nullptr without one.
    const Benchmark::Result* ScanSuggestion() const {
        if(!benchmark_report || benchmark_report->cancelled || !benchmark_report->error.empty()) return nullptr;
        const auto& r=*benchmark_report;
        const auto at=r.recommended ? r.recommended : r.provisional;
        return at ? &r.results[*at] : nullptr;
    }

    // A tick in the launcher's ready green (the Play page's ready light), a line of `font` tall,
    // before the heading on its right.
#include "ui_scan_results.inl"
    bool HasUiEdits() const { return !edits.empty(); }
    void OpenReportFolder(const fs::path& folder) { OpenPath(folder); }
    void ApplyScanReport(const Benchmark::Report& report,const Benchmark::Candidate& c) {
        Try([&] {
                RequireStopped();
                if (const char* changed = Benchmark::ScanMismatch(report, profile, ini))
                    throw std::runtime_error(std::string(changed) + " Run Perf Scan again before applying.");
                const auto hardware=Json::parse(Read(report.folder/"hardware.json"));
                if (hardware.value("intel_sfx_workaround", Json{}) !=
                    Json(profile.intel_sfx_workaround))
                    throw std::runtime_error("Effects protection differs from this scan or was "
                                             "not recorded. Run a fresh benchmark.");
                const auto runtime=RuntimePath(), game=Path(profile.game);
                if (hardware.at("target_hz").get<int>() != report.target_hz)
                    throw std::runtime_error("The saved scan target changed. Run Perf Scan again.");
                PendingBenchmarkApply pending{c,report.target_hz,ini,Read(paths.Profile()),
                                              report.folder,profile};
                benchmark_cancel=false;
                benchmark_apply_task=std::async(std::launch::async,[this,runtime,game,hardware] {
                    const auto current_system=ReadSystem();
                    if(FileSha256(runtime)!=hardware.at("runtime_sha256").get<std::string>() ||
                       GameSupportInfo(GameExecutable(game))!=hardware.at("game").get<std::string>())
                        throw std::runtime_error("Hardware or runtime changed. Run a fresh benchmark.");
                    for(auto it=hardware.at("upscaler_files").begin();it!=hardware.at("upscaler_files").end();++it)
                        if(FileSha256(runtime.parent_path()/it.key())!=it.value().get<std::string>())
                            throw std::runtime_error("An upscaler library changed. Run a fresh benchmark.");
                    const auto headset=Benchmark::ScanHeadset(runtime,&benchmark_cancel);
                    if (!Benchmark::MatchesScanGpu(hardware, headset, current_system))
                        throw std::runtime_error("OpenXR GPU or driver changed. Run a fresh benchmark.");
                    if(headset.name!=hardware.at("headset").get<std::string>())
                        throw std::runtime_error("Headset changed. Run a fresh benchmark.");
                    if(!Benchmark::MatchesScanResolution(hardware, headset))
                        throw std::runtime_error("Headset resolution changed. Run a fresh benchmark.");
                    const auto measured_hz = hardware.at("headset_refresh_hz").get<float>();
                    if (measured_hz > 0 && headset.refresh_hz == 0)
                        throw std::runtime_error("Could not confirm the headset refresh rate. Check the connection and retry Apply.");
                    if (!Benchmark::MatchesScanRate(measured_hz, headset.refresh_hz))
                        throw std::runtime_error("Headset refresh rate changed. Run Perf Scan again.");
                    return headset;
                });
                pending_benchmark_apply=std::move(pending);
                status="Verifying hardware and headset before applying the recommendation...";
            });
    }
#include "ui_settings_search.inl"
    // Graphics: the in-game Upscaling tab on graphics_config (vr_page.h graphics rows and
    // GraphicsDraftStore::Set; the page's read-only headset resolution is left out), DLSS 5 in the
    // Upscaler row with the player's own file below it, the stereo and frame-rate launch options,
    // then the Performance rows (Settings, drawn after this).
#include "ui_graphics.inl"
    void SaveUiProfile(const Profile& updated) { updated.Save(paths); }
    void GraphicsTab() {
        const bool dlss5_busy = dlss5_task.valid();
        const bool dlss5_file = dlss5_added && dlss5_added->ok;
        GraphicsControls(dlss5_file);
        const auto& gpu = GraphicsSystem();
        const bool rtx50 = gpu.nvidia && VR::Graphics::Rtx50(0x10de, gpu.gpu);
        auto f = PendingGraphics();
        const bool neural = f[2] == 1 && f[5] == 1;
        // The player's DLSS 5 file, on every card as the DLSS 5 tab had it (it runs on RTX 50).
        const auto user = paths.User();
        const char *dlss5_group = "DLSS 5 (experimental)";
        std::string state =
            dlss5_busy   ? "Checking..."
            : dlss5_file ? "NVIDIA DLSS 5 " + dlss5_added->version + ", signed by NVIDIA."
                         : "Not added. NVIDIA's file is not included: a game with DLSS 5 has it.";
        if (!rtx50)
            state += " DLSS 5 runs on GeForce RTX 50-series cards.";
        if (Finds(dlss5_group, "dlss 5 file nvngx_dlssnr find on this pc neural add search"))
            Row("DLSS 5 file", state.c_str(),
                "Searches Steam, Epic and Xbox game folders and NVIDIA's driver downloads, and "
                "adds the newest signed copy. Only NVIDIA's signed, unmodified file is accepted.",
                [&] {
                    ImGui::BeginDisabled(dlss5_busy);
                    if (Button(dlss5_busy ? "Working..." : "Find on this PC", {-1, 0}))
                        Dlss5Work([user, runtime = RuntimePath()] {
                            const auto found = FindDlss5(runtime);
                            if (found.empty())
                                return std::string("No DLSS 5 file found on this PC.");
                            const auto &best = found.front();
                            if (!best.check.ok)
                                return std::to_string(found.size()) +
                                       " found; none is NVIDIA's signed file. " + best.check.problem;
                            const auto mine = VR::Dlss5File::Verify(VR::Dlss5File::InUser(user));
                            if (mine.ok && !VR::Dlss5File::Newer(best.check.version, mine.version))
                                return "Your DLSS 5 file is already the newest found (" + mine.version + ").";
                            AddDlss5(Paths{user.parent_path()}, best.file);
                            return "Added DLSS 5 " + best.check.version + " from " + PathText(best.file) + ".";
                        });
                    ImGui::EndDisabled();
                });
        if (Finds(dlss5_group, "dlss 5 file nvngx_dlssnr choose browse pick"))
            Row("Choose the file", "Pick nvngx_dlssnr.dll yourself.",
                "It is copied to the launcher's data folder; the original stays where it is.", [&] {
                    ImGui::BeginDisabled(dlss5_busy);
                    if (Button("Browse", {-1, 0}))
                        Try([&] {
                            if (auto file = PickPath(window_handle, false, L"Choose nvngx_dlssnr.dll",
                                                     L"nvngx_dlssnr.dll;*.dll"))
                                Dlss5Work([user, file = *file] {
                                    const auto added = AddDlss5(Paths{user.parent_path()}, file);
                                    return "Added DLSS 5 " + added.version + ".";
                                });
                        });
                    ImGui::EndDisabled();
                });
        if (dlss5_file && Finds(dlss5_group, "dlss 5 file remove delete"))
            Row("Remove the file", "DLSS 5 turns off.", "Deletes the launcher's copy only.", [&] {
                ImGui::BeginDisabled(dlss5_busy);
                if (Button("Remove", {-1, 0})) {
                    if (neural) {
                        f[2] = 0;
                        f[5] = 0;
                        SetGraphics(f);
                    }
                    Dlss5Work([user] {
                        RemoveDlss5(Paths{user.parent_path()});
                        return std::string("DLSS 5 file removed.");
                    });
                }
                ImGui::EndDisabled();
            });
        if (!dlss5_note.empty() && needle.empty())
            Hint(dlss5_note.c_str());
    }
    // Extras: the launch options outside the game's VR page (Launcher Profile), then the
    // launcher's own vr.ini rows (Settings).
#include "ui_extras.inl"
#include "ui_online.inl"
    // Sharper skies and sharper weapons (sky_upscale.h): the game's sky, moon and cloud
    // textures, and its weapons' (2x), upscaled by the bundled Real-ESRGAN, once, from the
    // player's own game folder. Only skies depend on sky_detail. One job at a time.
    void DetailRows(DetailJob &job, const char *label, const char *idle, const char *help,
                    const char *removed) {
        const bool busy = job.task.valid();
        const bool other = (&job == &sky ? weapons : sky).task.valid();
        const bool tool = Skies::ToolIncluded(Skies::ToolFolder());
        const bool made = job.state.images > 0;
        const bool old = made && job.state.recipe != Skies::RecipeFor(job.kind);
        const bool off = job.kind == Skies::Kind::Skies && Value("sky_detail") == "0";
        std::string state =
            busy   ? job.progress.Text()
            : old  ? "Made with an older version: make them again for the newest look."
            : made ? "Made: " + std::to_string(job.state.images) + " textures (" +
                         std::to_string(job.state.bytes >> 20) + " MB)."
                   : idle;
        if (off && made && !busy)
            state += " Sky detail is off in vr.ini, so they are not used.";
        Row(label, state.c_str(), help, [&] {
            if (busy) {
                ImGui::ProgressBar(job.progress.fraction, {-1, 0}, "");
                // The settings list is disabled while a launch or update runs, not this.
                if (Button("Cancel", {-1, 0}))
                    job.progress.cancel = true;
                return;
            }
            // Made: Remove under it, in plain sight (2026-10-30, the user; side by side the
            // narrow column cut both words).
            ImGui::BeginDisabled(!tool || running || Working() || game_folder_needed);
            if (Button(made && !old ? "Check again" : made ? "Make again" : "Make",
                              {-1, 0}))
                Try([&] {
                    RequireStopped();
                    const auto game = Path(profile.game);
                    job.progress.cancel = false;
                    job.progress.fraction = 0;
                    job.progress.Set("Starting");
                    job.note.clear();
                    job.task = std::async(std::launch::async, [this, game, &job] {
                        return Skies::Make(game, paths.User(), Skies::ToolFolder(), job.progress,
                                           job.kind);
                    });
                });
            ImGui::EndDisabled();
            if (!tool)
                Details("This package is missing the texture upscaler.");
            else if (game_folder_needed)
                Details("Choose a supported game folder first.");
            else if (other)
                Details("Wait for the other texture job to finish.");
            else if (Busy())
                Details("Wait for the current launcher task to finish.");
            if (!made)
                return;
            ImGui::BeginDisabled(running || Working());
            if (Button("Remove", {-1, 0}))
                Try([&] {
                    RequireStopped();
                    Skies::Remove(paths.User(), job.kind);
                    job.state = Skies::Look(paths.User(), job.kind);
                    job.note = removed;
                });
            ImGui::EndDisabled();
        }, [] {}, true);
        if (!job.note.empty() && !busy)
            Hint(job.note.c_str());
    }
    // Left-handed play as the file has it (ControlsGuide::LeftHanded): the tooltips, the Move with
    // choices and the notes for the other side.
    bool LeftHandedNow() {
        return ControlsGuide::LeftHanded([this](const std::string &key) { return Value(key); });
    }
#include "ui_settings_words.inl"
    // What the search looks through: the tab, the heading, the words, the tooltip, the choices,
    // the vr.ini keys (as written and as words) and the row's own search words.
    uint64_t CardBytes() const { return VR::CardMemoryBytes(); }
#include "ui_setting_rows.inl"
    void OpenSearchPlace(int target) {
        if (target < 0) show_backups = true;
        else if (target == 4) OpenModLibrary();
        else page = target;
    }
#include "ui_settings_places.inl"
    int found_last{};      // rows the search found last frame
    float preview_scroll{-1}, settings_scroll_max{}; // --preview: the settings list's scroll
    bool preview_play_bottom{}; // --preview with BBVR_PREVIEW_PLAY_BOTTOM: the Play page scrolled down
    void PageStatus() const {
        if (status != FirstLaunchNote && status != "Ready when you are.")
            Hint(status.c_str());
    }
#include "ui_settings_header.inl"
#include "ui_settings_list.inl"
    void SettingsPage() {
        SettingsList();
        const auto& categories = Categories();
        ImGui::BeginDisabled(running || Busy());
        const bool can_save = !edits.empty();
        ImGui::BeginDisabled(!can_save);
        if (can_save) HunterTheme::PushAccent();
        if (Button("Save settings",{}))
            Try([&] { SaveIni(); });
        if (can_save) ImGui::PopStyleColor(4);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (Button("Reload")) {
            if (edits.empty())
                Try([&] {
                    Reload();
                    status = "Settings reloaded.";
                });
            else
                ImGui::OpenPopup("Discard changes?");
        }
        ImGui::SameLine();
        if (Button("Import vr.ini"))
            Try([&] {
                RequireStopped();
                if (!edits.empty())
                    throw std::runtime_error("Save or reload your edits before importing.");
                if (auto file = PickPath(window_handle, false, L"Import settings", L"*.ini")) {
                    auto incoming = Read(*file);
                    if (incoming.find('\0') != incoming.npos)
                        throw std::runtime_error("Choose a text vr.ini file.");
                    Write(paths.Ini(), incoming, ini);
                    Reload();
                    status = "Imported. Previous settings were backed up.";
                }
            });
        ImGui::SameLine();
        if (Button("Reset defaults"))
            ImGui::OpenPopup("Restore defaults?");
        Details("Restore defaults for all settings.");
        if (needle.empty()) {
            ImGui::SameLine();
            if (Button(DefaultsLabel(categories[category]).c_str()))
                CategoryDefaults(categories[category]);
            Details("Restore defaults for this section only. Save to apply. Launch options stay as they are.");
        }
        ImGui::EndDisabled();
        Hint("Reset restores every VR option.");
        if (Modal("Discard changes?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted("Discard unsaved settings and reload the file?");
            if (Button("Discard")) {
                Try([&] { Reload(); });
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (Button("Keep editing"))
                ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (Modal("Restore defaults?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted(
                "Reset all VR options, including calibration and custom entries?");
            ImGui::TextUnformatted("A backup is kept. Saves and paths stay.");
            if (Button("Restore defaults")) {
                Try([&] {
                    RequireStopped();
                    Write(paths.Ini(), "", ini);
                    Reload();
                    status = "Defaults restored (backup kept).";
                });
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (Button("Cancel"))
                ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }
    AssetDevice* ArtDevice() { return device.Get(); }
#include "ui_controller_guide.inl"
    void UpdatesPage() {
        Title("T H E   L A T E S T   B U I L D", "Keep the hunt going.");
        Hint("Check when you want. Install when you are ready.");
        PageStatus();
        ImGui::Dummy({0, S(10)});
        ImGui::Text("Installed version  %s", BBVR_VERSION);
        ImGui::TextWrapped("%s", update_status.c_str());
        if (available)
            ImGui::TextColored(gold, "Version %s  /  %.1f MiB",
                               ReleaseVersion::Display(available->TargetFullRelease.Version).c_str(),
                               double(available->TargetFullRelease.Size) / (1024 * 1024));
        if (Checkbox("Check for updates at startup", &profile.check_updates)) {
            profile.check_updates_chosen = true; // the player's own choice from now on
            Try([&] { profile.Save(paths); });
        }
        ImGui::Dummy({0, S(6)});
        const ImVec2 update_action{0,S(36)};
        ImGui::BeginDisabled(Busy());
        const bool check = !available && !Busy() ? UpdateButton("Check for updates",update_action)
                                                  : Button("Check for updates",update_action);
        if (check && !preview)
            Check();
        ImGui::EndDisabled();
        ImGui::SameLine();
        const bool can_download = !Busy() && available && !downloaded;
        ImGui::BeginDisabled(!can_download);
        const bool download = can_download ? UpdateButton("Download update",update_action)
                                           : Button("Download update",update_action);
        if (download)
            Download();
        ImGui::EndDisabled();
        ImGui::SameLine();
        const bool installable = !Working() && available && downloaded && !running;
        ImGui::BeginDisabled(!installable);
        const bool install = installable ? UpdateButton("Install now",{S(190),update_action.y})
                                         : Button("Install now",{S(190),update_action.y});
        if (install && !preview)
            Try([&] {
                RequireStopped();
                if (!edits.empty())
                    SaveIni();
                SaveProfile();
                updater->WaitExitThenApplyUpdates(*available);
                // The updater cannot wait on this process (every update in
                // velopack_Bldbrne-VR.log: "Failed to wait for process ... Access is denied"),
                // so it starts swapping current\ about 3 s later whether we are gone or not. A
                // launcher still closing (std::async tasks block their destructors) held current\
                // open, the swap was refused for 10 s and the update gave up, reopening the old
                // launcher (the user's 0.9.85 -> 0.9.86, 2026-12-15: two of three tries).
                // Settings and paths are saved above: end now, current\ is free long before.
                TerminateProcess(GetCurrentProcess(), 0);
                quit = true;
            });
        ImGui::EndDisabled();
        if (Busy() && downloading) {
            const auto percent = std::clamp(progress.load(), 0, 100);
            const auto label = std::to_string(percent) + "% downloaded";
            ImGui::ProgressBar(float(percent) / 100, {-1, S(22)}, label.c_str());
        }
        if (downloaded)
            Hint(running ? "Close the game to install this update."
                         : sky.task.valid() || weapons.task.valid()
                             ? "Finish or cancel the texture upgrade before installing this update."
                         : "Ready. The launcher restarts to install.");
        ImGui::Dummy({0, S(12)});
        ImGui::Separator();
        ImGui::PushFont(brand_font);
        ImGui::TextColored(gold, "Release notes");
        ImGui::PopFont();
        InsetList("release-notes",S(150),theme_art);
        const char *notes = "Release notes appear here after checking.";
        if (available)
            notes = available->TargetFullRelease.NotesMarkdown.empty()
                        ? "No release notes were provided for this version."
                        : available->TargetFullRelease.NotesMarkdown.c_str();
        // Older releases used the original name. Update the displayed prose only.
        static const std::regex old_rendering_name(R"(\bDIBR\b)");
        const auto display_notes = std::regex_replace(notes, old_rendering_name,
                                                     StereoLabel(StereoPreset::Dibr));
        ImGui::TextWrapped("%s", display_notes.c_str());
        EndInsetList();
        Hint("Updates keep your settings and saves. Play works offline.");
        if (HunterTheme::Link("View releases"))
            Try([&] { OpenPath(L"https://github.com/bldbrne-vr/bldbrne-vr/releases"); });
    }
    static ModResult ReviewMod(const fs::path& game, const Mods::Package& pkg, std::string note = {}, Mods::Options options = {}) {
        ModResult result{pkg, {}, std::move(note)};
        // Keep Disable and Remove reachable even if the imported data cannot be scanned.
        try { result.report = Mods::Scan(game, pkg, options); }
        catch (const std::exception& e) { result.report.conflicts.emplace_back(e.what()); }
        return result;
    }
    enum class ModAccess { Read, Change };
    template<class F> void StartModTask(std::string note, F action, ModAccess access = ModAccess::Change) {
        if (preview) throw std::runtime_error("Open the regular launcher to change mods.");
        if (game_folder_needed) throw std::runtime_error("On Play, choose your Bloodborne game folder, then open Mods.");
        if (Working() || pending_game_launch)
            throw std::runtime_error("Wait for the current launcher operation to finish, then try again.");
        if (access == ModAccess::Change) RequireStopped();
        mod_task = std::async(std::launch::async, std::move(action));
        mod_note = std::move(note);
        confirm_mod_removal = false;
    }
    void ImportMod(fs::path zip, std::string token = {}, size_t folder = 0) {
        if (game_folder_needed || build_checked.empty())
            throw std::runtime_error("On Play, choose your Bloodborne game folder, then open Mods to import the archive.");
        const auto game = Mods::GameRoot(build_checked);
        StartModTask("Checking " + PathText(zip.filename()) + "...", [game, zip, token, folder] {
            if (token.empty()) {
                auto preview = Mods::PreviewZip(zip);
                if (preview.NeedsChoice()) return ModResult{{}, {}, {}, std::move(preview)};
            }
            return ReviewMod(game, Mods::Import(game, zip, token, folder),
                             "Imported and disabled. Review the files before enabling.");
        });
        mod_game = game;
        mod_zip = {};
        mod_selection.reset();
    }
    static constexpr const char* mod_import_hint = "Drop a ZIP or 7z here, or choose one to import. Imported mods start disabled.";
    void RefreshMods() {
        const auto game = Mods::GameRoot(build_checked);
        if (game != mod_game) {
            mod_zip = {};
            confirm_without_mods = false;
            mod_game = game;
            mod_refresh = true;
            mod_selection.reset();
            mod_note.clear();
        }
        if (mod_refresh) {
            mod_refresh = false;
            mods.clear();
            mod_list_ok = false;
            Try([&] { mods = Mods::List(game); PreviewModOrder(); mod_list_ok = true; });
            play_mod_count = mod_list_ok ? int(std::count_if(mods.begin(), mods.end(),
                [](const auto& pkg) { return pkg.enabled; })) : -1;
            play_mod_count_dirty = false;
        }
    }
    void PickModZip() {
        if (auto file = PickPath(window_handle, false, L"Bloodborne mods (ZIP, 7z)", L"*.zip;*.7z")) ImportMod(*file);
    }
    void CheckMod(const Mods::Package& pkg, Mods::Options options = {}) {
        StartModTask("Checking " + PathText(pkg.path.stem()) + "...",
                     [game=mod_game,pkg,options] { return ReviewMod(game,pkg,{},options); }, ModAccess::Read);
    }
    void ApplyMod(const Mods::Package& pkg) {
        StartModTask("Applying mod priorities...", [game=mod_game,pkg,report=mod_report] {
            Mods::Apply(game, pkg, report);
            return ReviewMod(game, pkg, "Mod priorities saved for the next launch.");
        });
    }
    void ToggleMod(const Mods::Package& pkg) {
        const auto title = PathText(pkg.path.stem());
        StartModTask(pkg.enabled ? "Disabling mod..." : "Checking files before enabling...",
                     [game=mod_game,pkg,report=mod_report,title] {
                         const auto updated = Mods::Toggle(game, pkg, report);
                         return ReviewMod(game, updated, title + (pkg.enabled ? " is disabled." : " is enabled for the next launch."));
                     });
    }
    void RemoveMod(const Mods::Package& pkg) {
        const auto title = PathText(pkg.path.stem());
        StartModTask("Removing " + title + "...", [game=mod_game,pkg,title] {
            Mods::Remove(game, pkg);
            return ModResult{{}, {}, "Removed the imported copy of " + title + ". Your archive was kept."};
        });
    }
#include "ui_mods.inl"
    std::string CloseEditSummary() {
        std::vector<std::string> names;
        for (const auto& [key, value] : edits) {
            std::string name = key;
            if (key == "play_style") name = "Play style";
            else if (key == "truthful_soulslike") name = "Soulslike Experience";
            else if (key == "graphics_config") name = "Scaling and upscaling";
            else {
                for (const auto& row : Settings()) {
                    if (std::find(row.keys.begin(), row.keys.end(), key) != row.keys.end()) {
                        name = Words(row).label;
                        break;
                    }
                }
            }
            if (std::find(names.begin(), names.end(), name) == names.end())
                names.push_back(std::move(name));
        }
        std::string summary;
        for (size_t i = 0; i < names.size() && i < 3; ++i) {
            if (i) summary += ", ";
            summary += names[i];
        }
        if (names.size() > 3)
            summary += " and " + std::to_string(names.size() - 3) + " more";
        return summary;
    }
    void Draw() {
        if (invalid_mod_drop) {
            invalid_mod_drop = false;
            page = 4;
            error = "Drop one archive at a time. You can also use Import mod.";
        }
        if (!dropped_mod.empty()) {
            const auto zip = std::move(dropped_mod);
            dropped_mod.clear();
            page = 4;
            if (ModPreviewActive())
                error = "Apply or discard your mod changes before dropping another archive.";
            else Try([&] { ImportMod(zip); });
        }
        theme_art.Load(device.Get());
        auto size = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize(size);
        ImGui::Begin("Bldbrne-VR", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, {0.035f, 0.038f, 0.04f, 1});
        ImGui::BeginChild("sidebar", {S(205), 0});
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {S(10),S(7)});
        const float sidebar_center = DrawSidebar(size, !edits.empty(), bool(available), [&](int i) {
            if (i == 4) OpenModLibrary();
            else page = i;
        });
        const float utility_inset = sidebar_center-S(71);
        const ImVec2 utility_button{S(142),S(30)};
        const auto utility_face = HunterTheme::ButtonFace::Utility;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{S(10),S(10)});
        ImGui::SetCursorPos({utility_inset, size.y - S(254)});
        ImGui::PushFont(brand_font);
        if (Button("Desktop shortcut", utility_button,utility_face))
            Try([&] {
                CreateDesktopShortcut();
                status = "\"Bldbrne-VR\" added to your desktop.";
            });
        Details("Opens this launcher from your desktop.");
        ImGui::SetCursorPosX(utility_inset);
        if (Button("Save backups", utility_button,utility_face))
            show_backups = true;
        ImGui::SetCursorPosX(utility_inset);
        if (Button("Data folder", utility_button,utility_face))
            Try([&] { OpenPath(paths.root); });
        ImGui::SetCursorPosX(utility_inset);
        if (Button("Open logs", utility_button,utility_face))
            Try([&] {
                fs::create_directories(paths.User() / "log");
                OpenPath(paths.User() / "log");
            });
        ImGui::PopFont();
        ImGui::Dummy({0, S(6)});
        ImGui::SetCursorPosX(utility_inset);
        if (HunterTheme::TextButton("NATIVE / WINDOWS   " BBVR_VERSION, muted, {.93f,.89f,.79f,1}))
            Try([&] { OpenPath(L"https://github.com/bldbrne-vr/bldbrne-vr"); });
        Details("Bldbrne-VR on GitHub");
        ImGui::PopStyleVar(2);
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::SameLine(0, 0);
        ImGui::BeginChild("main", {0, 0});
        const auto main_pos = ImGui::GetWindowPos();
        HunterTheme::Leather(ImGui::GetWindowDrawList(), main_pos,
            {main_pos.x + ImGui::GetWindowWidth(), main_pos.y + size.y}, theme_art, S(1),
            IM_COL32(143,167,183,255),IM_COL32(34,39,43,40));
        // The outer trim covers only the window edges. The hero can bleed beneath it.
        const bool play = page == 0;
        auto* trim = ImGui::GetForegroundDrawList();
        HunterTheme::CabinetFrame(trim,size,theme_art,S(1),play);
        const float main_width = ImGui::GetWindowWidth();
        const float content_inset = play ? std::max(S(24),(main_width-S(1080))*.5f) : S(24);
        const float content_width = main_width-2*content_inset;
        ImGui::SetCursorPos({content_inset, S(24)});
        ImGui::PushStyleColor(ImGuiCol_ChildBg, {0,0,0,0});
        const bool compact = size.y < S(700);
        const float button_height = S(compact ? 55 : 60);
        const float spacing = ImGui::GetStyle().ItemSpacing.y;
        const float action_height = button_height + (pending_game_launch
            ? ImGui::GetTextLineHeight() + ImGui::GetFrameHeight() + 2.f*spacing : 0.f);
        const float action_gap = S(8);
        std::string footer;
        float bottom_reserve = S(24);
        if (play) {
            if (!game_folder_needed && !setup_issue.empty() && !running && !Working())
                footer = setup_issue; // Keep the reason visible when Review Setup scrolls past the status strip.
            else if (profile.game.empty() && (status == FirstLaunchNote || status == "Ready when you are."))
                footer = "Have an existing shadPS4 save? Add it under Optional Setup.";
            else
                footer = status == "Ready when you are." ? "Settings and saves stay yours." : status;
            ImGui::PushFont(italic_font);
            const float text_height = ImGui::CalcTextSize(footer.c_str(), nullptr, false, content_width).y;
            ImGui::PopFont();
            const float frame_clearance = S(compact ? 26 : 32);
            bottom_reserve = action_gap + action_height + 2.f*spacing + text_height + frame_clearance;
        }
        ImGuiWindow* play_scroll = nullptr;
        ImGui::BeginChild("content", {content_width,
            ImGui::GetContentRegionAvail().y - bottom_reserve});
        if (play) {
            PlayPage(content_inset);
            ImGui::Dummy({0,S(18)});
            if (preview_play_bottom)
                ImGui::SetScrollY(ImGui::GetScrollMaxY());
            play_scroll = ImGui::GetCurrentWindow();
        } else if (page == 1)
            SettingsPage();
        else if (page == 3)
            ControlsPage();
        else if (page == 4)
            ModsPage();
        else
            UpdatesPage();
        ImGui::EndChild();
        if (play) {
            ImGui::SetCursorPosX(content_inset);
            ImGui::SetCursorPosY(ImGui::GetCursorPosY()+action_gap);
            ImGui::BeginChild("play-action", {content_width, action_height}, 0,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            PlayButton(button_height);
            ImGui::EndChild();
            PlayFooter(footer, content_inset, content_width);
        }
        ImGui::PopStyleColor();
        ImGui::EndChild();
        BenchmarkWindow();
        BackupsWindow();
        CrashWindow();
        if (!error.empty())
            ImGui::OpenPopup("Something needs attention");
        if (Modal("Something needs attention", nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::PushTextWrapPos(S(500));
            ImGui::TextWrapped("%s", error.c_str());
            ImGui::PopTextWrapPos();
            if (Button("OK", {S(100), 0})) {
                error.clear();
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        if (close_requested && profile_pending) {
            SaveChange(); // a folder typed into a field that was never left
            if (profile_pending) {
                // SaveProfile clears the flag only after writing successfully.
                close_after_benchmark_apply = close_requested = false;
            }
        }
        if (close_requested) {
            if (benchmark_apply_task.valid()) {
                close_after_benchmark_apply = true;
                close_requested = false;
                status = "Applying scan settings. The launcher will close when they are saved.";
            } else if (Busy()) {
                if (mod_task.valid()) {
                    page = 4;
                    mod_note = "Please wait for the mod operation to finish before closing the launcher.";
                } else status = "Please wait for the current launcher operation to finish before closing.";
                close_requested = false;
            } else if (edits.empty())
                quit = true;
            else {
                close_edit_summary = CloseEditSummary();
                ImGui::OpenPopup("Unsaved settings");
                close_requested = false;
            }
        }
        if (ImGui::IsPopupOpen("Unsaved settings")) {
            // The native window border follows the outer edge even as the text wraps or DPI changes.
            ImGui::SetNextWindowSize({S(424), 0});
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {S(20), S(16)});
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, S(1));
            ImGui::PushStyleColor(ImGuiCol_Border, {.42f, .36f, .28f, 1});
            ImGui::PushFont(brand_font);
            const bool open = ImGui::BeginPopupModal("Unsaved settings", nullptr,
                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
            ImGui::PopFont();
            ImGui::PopStyleColor();
            ImGui::PopStyleVar(2);
            if (open) {
                ImGui::TextUnformatted("Save your changes before closing?");
                Hint(close_edit_summary.c_str());
                ImGui::Separator();
                if (Button("Save & close", {}, HunterTheme::ButtonFace::Gilt))
                    Try([&] {
                        SaveIni();
                        quit = true;
                    });
                ImGui::SameLine();
                if (Button("Discard & close"))
                    quit = true;
                ImGui::SameLine();
                if (Button("Keep editing"))
                    ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
        }
        ImGui::End();
        HunterTheme::PaintScrollbars(theme_art, S(1));
        if (play_scroll)
            HunterTheme::PlayScrollEdge(play_scroll, theme_art, S(1));
    }
};
// The install folder's copy of the launcher only hands over to the updater (install_root.h).
static std::optional<int> RunAsInstallRootCopy() {
    std::wstring self(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, self.data(), DWORD(self.size()));
    if (length == 0 || length >= self.size())
        return std::nullopt;
    self.resize(length);
    const fs::path exe(self);
    auto command = InstallRootHandOver(exe, GetCommandLineW());
    if (!command)
        return std::nullopt;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command->data(), nullptr, nullptr, FALSE, 0, nullptr,
                        exe.parent_path().c_str(), &startup, &process)) {
        MessageBoxW(nullptr,
                    L"Bldbrne-VR could not start its updater (Update.exe). Reinstall Bldbrne-VR.",
                    L"Bldbrne-VR", MB_OK | MB_ICONERROR);
        return 1;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return 0;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    if (const auto handed_over = RunAsInstallRootCopy())
        return *handed_over;
    try {
        Velopack::VelopackApp::Build().SetAutoApplyOnStartup(false).Run();
        int argc = 0;
        auto args = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argc == 3 && std::wstring_view(args[1]) == L"--version-file") {
            Write(fs::absolute(args[2]), BBVR_VERSION);
            LocalFree(args);
            return 0;
        }
        if (argc == 3 && std::wstring_view(args[1]) == L"--release-version-file") {
            const auto file = fs::absolute(args[2]);
            LocalFree(args);
            const auto version = ReleaseVersion::Package(BBVR_VERSION);
            if (!version)
                return 1;
            Write(file, Json{{"version", BBVR_VERSION}, {"package_version", *version}}.dump());
            return 0;
        }
        if (argc == 4 && std::wstring_view(args[1]) == L"--update-smoke") {
            auto feed = fs::absolute(args[2]);
            auto marker = fs::absolute(args[3]);
            LocalFree(args);
            try {
                const Velopack::UpdateOptions options{false, UpdateChannel, -1};
                Velopack::UpdateManager manager(PathText(feed), &options);
                auto update = manager.CheckForUpdates();
                if (!update)
                    throw std::runtime_error("No newer test package.");
                manager.DownloadUpdates(*update);
                manager.WaitExitThenApplyUpdates(*update, true, true,
                                                 {"--version-file", PathText(marker)});
                return 0;
            } catch (const std::exception &ex) {
                Write(fs::path(marker.native() + L".error"), ex.what());
                return 1;
            }
        }
#if BBVR_BRIDGE
        if (argc == 3 && std::wstring_view(args[1]) == L"--bridge-smoke") {
            // The Install the new version button without the window (release tests).
            auto marker = fs::absolute(args[2]);
            LocalFree(args);
            try {
                InstallNewVersion();
                if (InstalledCopy())
                    UninstallThisCopy();
                Write(marker, "moved");
                return 0;
            } catch (const std::exception &ex) {
                Write(fs::path(marker.native() + L".error"), ex.what());
                return 1;
            }
        }
#endif
        if (argc == 2 && std::wstring_view(args[1]) == L"--play") {
            // The old "Play Bldbrne-VR" desktop shortcut (before 2026-11-29; the launcher replaces
            // its own at start, another copy's may still use it): start the game with the saved
            // launcher settings, no window.
            LocalFree(args);
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            const HANDLE starting = CreateMutexW(nullptr, FALSE, L"Local\\" BBVR_LOCK L".Play");
            WaitForSingleObject(starting, 30000);
            struct Release {
                HANDLE h;
                ~Release() {
                    ReleaseMutex(h);
                    CloseHandle(h);
                }
            } release{starting};
            try {
                HANDLE benchmark=OpenMutexW(SYNCHRONIZE,FALSE,L"Local\\BldbrneVRBenchmark");
                if(benchmark) {CloseHandle(benchmark);throw std::runtime_error("Cancel or finish the benchmark first.");}
                if (RuntimeRunning())
                    throw std::runtime_error("Bldbrne-VR is already running.");
                MigrateLegacyData();
                const auto paths = Paths::Default();
                auto launch_profile=Profile::Load(paths);
                std::optional<Benchmark::Headset> detected;
                // Manual FPS can still need OpenXR for stereo or lighting defaults.
                std::optional<SystemInfo> desktop;
                if (!launch_profile.follow_headset && !launch_profile.flat_screen)
                    desktop = ReadSystem();
                if (Benchmark::NeedsLaunchProbe(launch_profile, desktop ? *desktop : SystemInfo{})) {
                    try { detected = Benchmark::ScanHeadset(Path(launch_profile.runtime)); }
                    catch (const std::exception&) { /* Same fallback as the launcher UI. */ }
                    launch_profile.refresh_hz = GameRefreshRate(launch_profile.follow_headset,
                        launch_profile.refresh_hz, detected ? detected->refresh_hz : 0);
                    if (RuntimeRunning()) throw std::runtime_error("Bldbrne-VR is already running.");
                }
                const auto* gpu = Benchmark::HeadsetGpu(launch_profile, detected);
                if (!gpu && !desktop) desktop = ReadSystem();
                const auto& adapter = gpu ? *gpu : *desktop;
                const auto preset = launch_profile.SelectedStereo(adapter);
                CloseHandle(Launch(Prepare(launch_profile, paths, preset, false, &adapter)));
            } catch (const std::exception &ex) {
                MessageBoxW(nullptr,
                            (Wide(ex.what()) + L"\n\nOpen Bldbrne-VR from the Start menu to fix this.")
                                .c_str(),
                            L"Bldbrne-VR", MB_OK | MB_ICONWARNING);
                return 1;
            }
            return 0;
        }
        bool preview = argc == 3 && std::wstring_view(args[1]) == L"--preview";
        bool idle_smoke = argc == 3 && std::wstring_view(args[1]) == L"--idle-smoke";
        fs::path preview_dir = (preview || idle_smoke) ? fs::absolute(args[2]) : fs::path{};
        LocalFree(args);
        HANDLE singleton = CreateMutexW(nullptr, FALSE, L"Local\\" BBVR_LOCK L".Native");
        if (GetLastError() == ERROR_ALREADY_EXISTS && !preview) {
            if (HWND existing = FindWindowW(BBVR_LOCK L".Native", nullptr)) {
                ShowWindow(existing, SW_RESTORE);
                SetForegroundWindow(existing);
            }
            CloseHandle(singleton);
            return 0;
        }
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (!preview) {
            // The desktop shortcut: an old "Play" one of this app's (it started the game) becomes
            // the launcher's "Bldbrne-VR", and one made before the rename (it points at
            // BloodborneVR.exe, which an update removes) points at this launcher.
            try {
                RepairDesktopShortcut();
            } catch (const std::exception &) {
            }
        }
        ImGui_ImplWin32_EnableDpiAwareness();
        // --preview draws at 100%, or at BBVR_PREVIEW_SCALE (1.5: Windows' 150%) to check a
        // scaled screen's layout.
        float preview_scale = 1;
        if (wchar_t text[16]{}; preview && GetEnvironmentVariableW(L"BBVR_PREVIEW_SCALE", text, 16))
            preview_scale = std::clamp(float(_wtof(text)), 1.0f, 3.0f);
        const auto monitor = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
        scale = preview ? preview_scale : ImGui_ImplWin32_GetDpiScaleForMonitor(monitor);
        WNDCLASSEXW wc{sizeof(wc),
                       CS_CLASSDC,
                       WindowProc,
                       0,
                       0,
                       instance,
                       nullptr,
                       LoadCursor(nullptr, IDC_ARROW),
                       nullptr,
                       nullptr,
                       BBVR_LOCK L".Native",
                       nullptr};
        wc.hIcon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP_ICON),
                                               IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                                               GetSystemMetrics(SM_CYICON), LR_SHARED));
        wc.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP_ICON),
                                                 IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                                 GetSystemMetrics(SM_CYSMICON), LR_SHARED));
        RegisterClassExW(&wc);
        const bool preview_small = preview && GetEnvironmentVariableW(L"BBVR_PREVIEW_SMALL", nullptr, 0)>0;
        int client_width = preview_small ? 844 : 1024;
        int client_height = preview_small ? 651 : 768;
        // Capture custom client sizes at the same DPI to inspect window resizing.
        if (wchar_t text[32]{}; preview && GetEnvironmentVariableW(L"BBVR_PREVIEW_SIZE",text,32)<32) {
            int width{}, height{};
            wchar_t trailing{};
            if (swscanf_s(text,L"%dx%d%c",&width,&height,&trailing,1u)==2 &&
                width>=844 && width<=2560 && height>=651 && height<=1600) {
                client_width = width;
                client_height = height;
            }
        }
        RECT r{0, 0, LONG(S(client_width)), LONG(S(client_height))};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        LONG window_width = r.right-r.left, window_height = r.bottom-r.top;
        MONITORINFO monitor_info{sizeof(monitor_info)};
        if (!preview && GetMonitorInfoW(monitor, &monitor_info)) {
            const auto& work = monitor_info.rcWork;
            window_width = std::min(window_width, work.right-work.left);
            window_height = std::min(window_height, work.bottom-work.top);
        }
        window_handle = CreateWindowW(wc.lpszClassName, L"Bldbrne-VR", WS_OVERLAPPEDWINDOW,
                                      CW_USEDEFAULT, CW_USEDEFAULT, window_width,
                                      window_height, nullptr, nullptr, instance, nullptr);
        BOOL dark = TRUE;
        DragAcceptFiles(window_handle, TRUE);
        DwmSetWindowAttribute(window_handle, 20, &dark, sizeof(dark));
        CreateGraphics(window_handle);
        ImGui::CreateContext();
        auto &io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        wchar_t win_dir[MAX_PATH]{};
        GetWindowsDirectoryW(win_dir, MAX_PATH);
        auto fonts = fs::path(win_dir) / "Fonts";
        auto add_font = [&](const wchar_t *name, float size) {
            auto f = fonts / name;
            return fs::exists(f) ? io.Fonts->AddFontFromFileTTF(PathText(f).c_str(), S(size))
                                 : io.Fonts->AddFontDefault();
        };
        add_font(L"segoeui.ttf", 16);
        // The game's button symbols on the Controls page (the in-game Show VR controls' words:
        // ○ □ △ and arrows) from Segoe UI Symbol, merged into the text font.
        if (const auto symbols = fonts / L"seguisym.ttf"; fs::exists(symbols)) {
            static const ImWchar ranges[]{0x2190, 0x21FF, 0x25A0, 0x25FF, 0};
            ImFontConfig merge;
            merge.MergeMode = true;
            merge.GlyphRanges = ranges;
            io.Fonts->AddFontFromFileTTF(PathText(symbols).c_str(), S(16), &merge);
        }
        heading_font = add_font(L"georgia.ttf", 36);
        brand_font = add_font(L"georgia.ttf", 17);
        logo_font = add_font(L"georgia.ttf", 34);
        display_font = add_font(L"georgiai.ttf", 56);
        sidebar_nav_font = add_font(L"georgia.ttf", 18);
        sidebar_tag_font = add_font(L"georgia.ttf", 12);
        italic_font = add_font(L"georgiai.ttf", 18);
        launch_font = add_font(L"georgia.ttf", 31);
        font_scale = scale;
        Theme();
        ImGui_ImplWin32_Init(window_handle);
        ImGui_ImplDX11_Init(device.Get(), context.Get());
        if (preview)
            fs::create_directories(preview_dir);
        if (!preview && !idle_smoke) {
            // The data folder of a launcher before 0.2.7 (BloodborneVRData), moved once.
            try {
                MigrateLegacyData();
            } catch (const std::exception &) {
            }
        }
        App app((preview || idle_smoke) ? Paths{preview_dir / "data"} : Paths::Default(),
                preview || idle_smoke);
        // Offline visual review only; never reads or modifies the player's real profile.
        const bool theme_preview = preview && GetEnvironmentVariableW(L"BBVR_PREVIEW_THEME", nullptr, 0)>0;
        wchar_t preview_pointer[16]{};
        if (theme_preview) {
            GetEnvironmentVariableW(L"BBVR_PREVIEW_POINTER", preview_pointer, 16);
        } else if (preview) {
            auto& release = app.available.emplace().TargetFullRelease;
            release.Version = "0.8.9";
            release.Size = 125 * 1024 * 1024;
            release.NotesMarkdown = "Sample release notes for the offline launcher preview.";
            app.update_status = "Version 0.8.9 is available.";
            app.new_player_upscaler = "DLSS Quality";
        }
        app.controls_diagram_menus =
            preview && GetEnvironmentVariableW(L"BBVR_PREVIEW_CONTROLS_MENUS", nullptr, 0) > 0;
        app.preview_play_bottom =
            preview && GetEnvironmentVariableW(L"BBVR_PREVIEW_PLAY_BOTTOM", nullptr, 0) > 0;
        if (!preview && !idle_smoke) {
            ShowWindow(window_handle, SW_SHOWDEFAULT);
            UpdateWindow(window_handle);
            if (app.profile.check_updates)
                app.Check();
        }
        uint64_t last_tick = 0;
        int preview_frames = 0, preview_step = 0;
        // BBVR_PREVIEW_SETTINGS with --preview: every VR settings tab, then searches, each
        // scrolled through a page at a time (settings-<shot>-<what>-<page>.png).
        const bool settings_preview =
            preview && GetEnvironmentVariableW(L"BBVR_PREVIEW_SETTINGS", nullptr, 0) > 0;
        // Offline capture of the Mods page using a fixture beside the preview output.
        const bool mods_preview =
            preview && GetEnvironmentVariableW(L"BBVR_PREVIEW_MODS", nullptr, 0) > 0;
        if (mods_preview) {
            app.page = 4;
            app.mod_game = preview_dir / "game";
            app.build_checked = app.mod_game / "eboot.bin";
            app.game_folder_needed = false;
            const auto packages = Mods::List(app.mod_game);
            if (!packages.empty()) {
                auto result = App::ReviewMod(app.mod_game, packages.front());
                app.mod_selection = std::move(result.selection);
                app.mod_report = std::move(result.report);
            }
        }
        static constexpr const char *preview_searches[]{"boss",  "dlss", "turn",   "vibration",
                                                        "left handed", "fps", "sky", "shadow"};
        int settings_shot = 0, settings_page = 0;
        if (settings_preview) {
            app.page = 1;
            app.preview_scroll = 0;
        }
        const auto idle_start = GetTickCount64();
        uint64_t baseline_cpu = 0;
        int rendered_frames = 0, baseline_frames = 0;
        auto cpu_ticks = [] {
            FILETIME creation{}, exit{}, kernel{}, user{};
            GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user);
            return (uint64_t(kernel.dwHighDateTime) << 32 | kernel.dwLowDateTime) +
                   (uint64_t(user.dwHighDateTime) << 32 | user.dwLowDateTime);
        };
        while (!app.quit) {
            if (idle_smoke && !baseline_cpu && GetTickCount64() - idle_start > 1000) {
                baseline_cpu = cpu_ticks();
                baseline_frames = rendered_frames;
            }
            if (idle_smoke && GetTickCount64() - idle_start > 6000) {
                PROCESS_MEMORY_COUNTERS counters{sizeof(counters)};
                GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters));
                Write(preview_dir / "idle.json",
                      Json{{"idle_cpu_ms", (cpu_ticks() - baseline_cpu) / 10000.0},
                           {"sample_seconds", 5},
                           {"working_set_bytes", counters.WorkingSetSize},
                           {"idle_rendered_frames", rendered_frames - baseline_frames}}
                          .dump(2));
                app.quit = true;
                break;
            }
            const bool waiting_for_tooltip = HunterTheme::tooltip_pending && !IsIconic(window_handle);
            if (!preview) {
                DWORD wait_ms = repaint > 0 ? 16 : waiting_for_tooltip ? 24 : app.Working() ? 100 : 1000;
                if (app.password_copied_until) {
                    const auto left = std::chrono::ceil<std::chrono::milliseconds>(
                        *app.password_copied_until - std::chrono::steady_clock::now());
                    wait_ms = static_cast<DWORD>(std::clamp<std::chrono::milliseconds::rep>(
                        left.count(), 0, wait_ms));
                }
                MsgWaitForMultipleObjectsEx(0, nullptr, wait_ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                if (app.password_copied_until && std::chrono::steady_clock::now() >= *app.password_copied_until) {
                    app.password_copied_until.reset();
                    repaint = std::max(repaint, 1);
                }
            }
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                if (msg.message == WM_QUIT)
                    app.quit = true;
            }
            if (GetTickCount64() - last_tick >= 1000 || app.Working()) {
                app.Tick();
                last_tick = GetTickCount64();
                if (app.Working())
                    repaint = 1;
            }
            if (!preview && (IsIconic(window_handle) ||
                (repaint == 0 && !io.WantTextInput && !HunterTheme::tooltip_pending)))
                continue;
            if (resize_width && resize_height) {
                target.Reset();
                Require(swapchain->ResizeBuffers(0, resize_width, resize_height,
                                                 DXGI_FORMAT_UNKNOWN, 0),
                        "Cannot resize.");
                resize_width = resize_height = 0;
                RenderTarget();
            }
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            if (theme_preview && preview_pointer[0]) {
                // Exercise the actual hover/held states without sending OS input or actions.
                if (std::wstring_view(preview_pointer)==L"keyboard") {
                    io.AddKeyEvent(ImGuiKey_Tab, preview_frames==1);
                } else if (std::wstring_view(preview_pointer)==L"launch-hover") {
                    if (preview_step==0)
                        io.AddMousePosEvent(io.DisplaySize.x*.62f,io.DisplaySize.y-S(100));
                } else {
                    io.AddMousePosEvent(S(85), S(198));
                    io.AddMouseButtonEvent(0, preview_frames>=2 &&
                        std::wstring_view(preview_pointer)==L"pressed");
                }
            }
            ImGui::NewFrame();
            HunterTheme::BeginTooltipFrame();
            app.Draw();
            ++rendered_frames;
            ImGui::Render();
            const float clear[]{0.033f, 0.040f, 0.046f, 1};
            auto *rt = target.Get();
            context->OMSetRenderTargets(1, &rt, nullptr);
            context->ClearRenderTargetView(rt, clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            if (preview && !theme_preview && !settings_preview &&
                preview_step == 2 && preview_frames % 4 == 1) {
                Capture(preview_dir / "update-available.png");
                app.downloaded = true;
                app.update_status = "Update downloaded. Select Install now when ready.";
            }
            if (preview && ++preview_frames % 4 == 0 && mods_preview) {
                Capture(preview_dir / "mods.png");
                app.quit = true;
            } else if (preview && preview_frames % 4 == 0 && settings_preview) {
                const auto &categories = Categories();
                const int tabs = int(categories.size());
                const int shots = tabs + int(std::size(preview_searches));
                std::string what = settings_shot < tabs
                                       ? std::string(categories[settings_shot])
                                       : "search-" + std::string(preview_searches[settings_shot - tabs]);
                for (auto &c : what)
                    if (!std::isalnum(static_cast<unsigned char>(c)))
                        c = '-';
                char name[96];
                std::snprintf(name, sizeof(name), "settings-%02d-%s-%d.png", settings_shot,
                              what.c_str(), settings_page);
                Capture(preview_dir / name);
                if (app.settings_scroll_max > app.preview_scroll + 1) {
                    app.preview_scroll = std::min(app.settings_scroll_max, app.preview_scroll + S(360));
                    ++settings_page;
                } else if (++settings_shot < shots) {
                    settings_page = 0;
                    app.preview_scroll = 0;
                    if (settings_shot < tabs) {
                        app.search.clear();
                        app.category = settings_shot;
                    } else
                        app.search = preview_searches[settings_shot - tabs];
                } else
                    app.quit = true;
            } else if (preview && preview_frames % 4 == 0) {
                // Each page, then the Graphics tab and the backups and crash windows.
                const char *names[]{"play.png",     "settings.png", "updates.png",
                                    "graphics.png", "controls-quest.png", "controls-psvr2.png",
                                    "controls-frame.png", "controls-index.png", "controls-vive.png",
                                    "controls-wmr.png", "controls-guide.png",
                                    "controls-guide-search.png", "controls-search-more.png",
                                    "benchmark-results.png", "perf-scan-applied.png", "perf-scan-no-headset.png",
                                    "perf-scan-ready.png", "crash.png", "backups.png"};
                Capture(preview_dir / names[preview_step]);
                switch (++preview_step) {
                case 1:
                case 2:
                    app.page = preview_step;
                    break;
                case 3:
                    app.page = 1;
                    app.OpenTab("Graphics");
                    break;
                case 4: // the Controls page: each controller's tab
                    app.page = 3;
                    app.controls_select = 0;
                    break;
                case 5:
                case 6:
                case 7:
                case 8:
                case 9:
                    app.controls_select = preview_step - 4;
                    break;
                case 10: // the VR interactions guide, then a search in it and on a controller's tab
                    app.controls_select = ControlsGuide::PlatformCount;
                    break;
                case 11:
                    app.controls_search = "lantern";
                    break;
                case 12:
                    app.controls_select = 0;
                    app.controls_search = "visceral";
                    break;
                case 13: {
                    app.controls_search.clear();
                    const auto fixture=preview_dir/"benchmark-results.json";
                    if(fs::exists(fixture)) {
                        Benchmark::Report report;
                        for(const auto& item:Json::parse(Read(fixture))) {
                            Benchmark::Result result;result.candidate.label=item.at("label");
                            result.candidate.id=item.at("id");result.candidate.quality=item.at("quality_rank");
                            result.target_hz=item.value("target_hz",90);report.target_hz=result.target_hz;
                            result.candidate.graphics=ParseGraphics(item.at("graphics").get<std::string>());
                            result.candidate.upscale_focus=item.value("upscale_focus",0);
                            result.candidate.light_foveation=item.value("light_foveation",false);
                            result.candidate.reduced_effects=item.value("reduced_effects",false);
                            result.candidate.stereo=item.at("stereo")=="native"?StereoPreset::Native:StereoPreset::Dibr;
                            result.gpu_ms=item.at("gpu_ms");
                            result.suggested_hz=item.value("suggested_hz",0);
                            result.long_hitch=item.value("long_hitch",false);
                            result.candidate.model=item.value("dlss_model",std::string("builtin"));
                            result.fps=item.at("fps");result.reliable=item.at("reliable");
                            result.provisional=item.value("provisional",false);
                            result.meets_target=item.at("meets_target");result.near_target=item.value("near_target",false);result.reason=item.at("reason");
                            for(const auto& entry:item.at("repeats")) {
                                Benchmark::Sample sample;sample.valid=entry.at("valid");sample.fps=entry.value("fps",0.0);
                                sample.frame_p99=entry.at("frame_p99");
                                sample.warning=entry.value("warning",std::string{});
                                sample.input_width=entry.value("input_width",0u);sample.input_height=entry.value("input_height",0u);
                                sample.output_width=entry.value("output_width",0u);sample.output_height=entry.value("output_height",0u);
                                sample.peak_device_heap_mib=entry.at("peak_logged_device_heap_mib");
                                result.repeats.push_back(sample);
                            }
                            report.results.push_back(result);
                        }
                        report.recommended=Benchmark::Recommend(report.results);
                        if(!report.recommended) report.provisional=Benchmark::Recommend(report.results,true);
                        report.picture=Benchmark::PictureSettings(app.ini); // measured as the preview's
                        report.frame_hooks=Benchmark::ScanFrameHooks(app.ini);
                        report.native_views=app.profile.native_views;
                        report.intel_sfx_workaround=app.profile.intel_sfx_workaround;
                        app.benchmark_report=std::move(report);
                        app.benchmark_headset=Benchmark::Headset{"Quest 3 (preview)",{1840,1840},{2016,2016},3680,4032,90};
                        app.open_perf_scan=true;
                    }
                    break;
                }
                case 14: // the suggestion applied, in memory only: the preview never writes
                    if (const auto *s = app.ScanSuggestion()) {
                        const int hz = app.benchmark_report->target_hz;
                        app.benchmark_applied = App::AppliedScan{app.benchmark_report->folder,
                                                                 s->candidate.id, app.profile, app.ini};
                        app.ini = VR::Ini::ApplyEdits(app.ini, Benchmark::SettingEdits(s->candidate, hz));
                        app.profile = Benchmark::AppliedProfile(app.profile, s->candidate, hz);
                    }
                    break;
                case 15:
                    if (app.benchmark_applied) {
                        app.profile = app.benchmark_applied->before;
                        app.ini = app.benchmark_applied->before_ini;
                        app.benchmark_applied.reset();
                    }
                    app.benchmark_report.reset();
                    app.benchmark_headset.reset();
                    break;
                case 16:
                    app.benchmark_headset=Benchmark::Headset{"Quest 3 (preview)",{1840,1840},{2016,2016},3680,4032,90};
                    break;
                case 17:
                    app.page = 0;
                    app.crash = App::Crash{0xC0000005, ExitReason(0xC0000005),
                                           {"[Debug] <Critical> signals.cpp:175 Unhandled "
                                            "Exception code 0xC0000005 (preview)"}};
                    app.show_crash = true;
                    break;
                case 18:
                    // Opening it at the same popup level replaces the crash window.
                    app.show_backups = true;
                    break;
                default:
                    app.quit = true;
                }
            }
            swapchain->Present(1, 0);
            if (repaint > 0)
                --repaint;
        }
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        target.Reset();
        swapchain.Reset();
        context.Reset();
        device.Reset();
        DestroyWindow(window_handle);
        UnregisterClassW(wc.lpszClassName, instance);
        CloseHandle(singleton);
        CoUninitialize();
        return 0;
    } catch (const std::exception &ex) {
        MessageBoxW(nullptr, Wide(ex.what()).c_str(), L"Bldbrne-VR", MB_OK | MB_ICONERROR);
        return 1;
    }
}
