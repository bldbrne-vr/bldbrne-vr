// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2026 BB-VR contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <SDL3/SDL.h>
#include <xbyak/xbyak_util.h>
#include <fmt/core.h>
#include <fmt/xchar.h>
#include <hwinfo/hwinfo.h>

#include "common/debug.h"
#include "common/logging/log.h"
#include "common/string_util.h"
#include "common/thread.h"
#include "core/emulator_settings.h"
#include "core/ipc/ipc.h"
#ifdef ENABLE_DISCORD_RPC
#include "common/discord_rpc_handler.h"
#endif
#include "common/elf_info.h"
#include "common/memory_patcher.h"
#include "common/ntapi.h"
#include "common/path_util.h"
#include "common/addon_content.h"
#include "common/render_diagnostic.h"
#include "common/polyfill_thread.h"
#include "common/scm_rev.h"
#include "common/singleton.h"
#include "core/cpu_patches.h" // Windows static guest red-zone protection
#include "core/debugger.h"
#include "core/devtools/widget/module_list.h"
#include "core/emulator_settings.h"
#include "core/emulator_state.h"
#include "core/file_format/psf.h"
#include "core/file_format/trp.h"
#include "core/file_sys/fs.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/libs.h"
#include "core/libraries/np/np_trophy.h"
#include "core/libraries/save_data/save_backup.h"
#include "core/libraries/save_data/savedata.h"
#include "core/linker.h"
#include "core/memory.h"
#include "core/user_settings.h"
#include "core/vr/exit_sequence.h"
#include "core/vr/soft_save.h"
#include "core/vr/soft_save_paths.h"
#include "core/vr/vr_session.h"
#include "emulator.h"
#ifdef __linux__
#include "platform/linux/core_layout.h"
#endif
#include "core/vr/graphics_settings.h"
#include "core/vr/graphics_restart.h"
#include "video_core/cache_storage.h"
#include "video_core/renderdoc.h"
#include "video_core/renderer_vulkan/openxr_presenter.h"
#include "video_core/renderer_vulkan/vr_dlss_runtime.h"
#include "video_core/renderer_vulkan/vr_overlay_guard.h"
#include "core/libraries/np/friends/friends_coop.h"

#ifdef _WIN32
#include <WinSock2.h>
#endif

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <core/file_format/npbind.h>

Frontend::WindowSDL* g_window = nullptr;

static std::atomic_bool recovery_exit{false};

void VR::SoftSave::RequestRecoveryExit() {
    recovery_exit.store(true, std::memory_order_release);
    SDL_Event event{};
    event.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&event); // wake WaitEvent; the flag also covers a full event queue
}

namespace Libraries::Kernel {
extern char const* g_environment[64];
}

namespace Core {

std::mutex exit_mutex{};

namespace {
// EndAfterClose (Windows, vr.ini xr_exit_terminate): the process ends with TerminateProcess at the
// end of Emulator::Shutdown, the last of quick_exit's handlers that does anything (they run newest
// first: the save backup thread's stop, the ImGui ini, then Shutdown; only the log's own flush is
// older), so no DLL detach can hang it.
VR::Exit::Clock::time_point g_close_start{};

#ifdef _WIN32
std::atomic_bool g_terminate_armed{false};
int g_terminate_code{0};

// The close's watchdog: the process ends with TerminateProcess if the close has not ended it within
// `budget` (from now): a hang anywhere in it, our own log lines included (a log write blocked on
// the console), the quick_exit handlers or ExitProcess waiting for the loader lock. It logs (at
// most 250 ms: the log itself may be what hangs) and terminates. Re-arming replaces the deadline.
void ArmExitWatchdog(std::chrono::milliseconds budget) {
    static VR::Exit::Watchdog watchdog;
    watchdog.Arm(budget, [] {
        VR::Exit::RunBounded(
            [] {
                LOG_WARNING(Loader,
                            "VR exit: the process had not ended {:.0f} ms after the close: "
                            "terminating it (watchdog)",
                            VR::Exit::MsSince(g_close_start));
                Common::Log::Flush();
            },
            std::chrono::milliseconds{250});
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(g_terminate_code));
    });
}
#endif

// --openxr: the game boots only once a headset is connected (asleep is fine). Its eye sizes make the
// VR resolution patch, and Vulkan is created for its runtime, both once at boot: without one the
// game would run flat at the preset's size for the whole session. Until then a window of its own
// shows the message (the game window is Vulkan's) and a thread looks for a headset every second.
// Closing the window quits.
// A headset that has just appeared is a runtime still starting: the game waits HeadsetSettleS more
// without probing, looks once again on the same OpenXR instance, and boots
// only then. Booting at the first sight of it raced Meta Link's own start: the session was made a
// second before Link's home (Dash) was ready, the game's request for the display came first, Dash
// took the display when it came up and never gave it over; the session ran SYNCHRONIZED (never
// VISIBLE) with the game playing on the desktop and the headset black (2026-11-17: "if I
// start the game and the headset is not running and get the 'please enter vr' then the game is all
// black, I hear sound but don't see anything"; Meta's service log of that run: Link's session
// started 11:10:25.8, ours connected 11:10:28.7, Dash ready 11:10:29.1 and unblocked 11:10:30.4;
// in another run 7.9 s lay between Link's session and Dash's first frame).
// Meta's runtime only (vr_xr_queue_policy.h Classify, by the runtime's own name): the evidence is
// Meta Link's, and a SteamVR or Virtual Desktop headset that connects after the window appeared
// would wait for nothing; any other runtime boots at the first sight of its headset, as before
// (a review's point, 2026-11-17). Not covered: a Link that is only just up when the game's FIRST
// look already finds the headset (no wait window at all), and a session already stuck is not
// recovered.
constexpr int HeadsetSettleS = 3;
void WaitForHeadset(const std::string& title, int width, int height) {
    using Presenter = Vulkan::OpenXRPresenter;
    using Status = Presenter::BootHeadset;
    const Status initial = Presenter::PollBootHeadset();
    if (initial == Status::Ready) {
        return;
    }
    if (initial == Status::Waiting) {
        LOG_INFO(Loader, "VR: no headset found; the game boots once one is connected");
    }
    std::atomic status{initial};
    std::jthread probe([&status, initial](std::stop_token stop) {
        auto next = initial;
        while (next == Status::Waiting || next == Status::SettleMeta) {
            const bool settling = next == Status::SettleMeta;
            if (!Common::StoppableTimedWait(stop, std::chrono::seconds(settling ? HeadsetSettleS : 1))) {
                return;
            }
            next = Presenter::PollBootHeadset(!settling);
            if (next == Status::SettleMeta) {
                LOG_INFO(Loader, "VR: headset found; giving Meta's runtime {} s to finish starting",
                         HeadsetSettleS);
            } else if (settling && next == Status::Waiting) {
                LOG_INFO(Loader, "VR: Meta Link became unavailable during startup; still waiting");
            }
            status.store(next);
        }
    });
    SDL_SetHint(SDL_HINT_APP_NAME, Common::g_application_name);
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        LOG_ERROR(Loader, "VR: video initialization failed ({})", SDL_GetError());
        std::quick_exit(1);
    }
    SDL_Window* window = SDL_CreateWindow(
        title.c_str(), width, height, EmulatorSettings.IsFullScreen() ? SDL_WINDOW_FULLSCREEN : 0);
    SDL_Renderer* renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
    if (renderer == nullptr) {
        LOG_ERROR(Loader, "VR: the headset message window failed ({})", SDL_GetError());
        std::quick_exit(1);
    }
    SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    // A line centred horizontally, `dy` pixels below the centre of the window.
    const auto line = [renderer](const char* text, float scale, float dy) {
        int w = 0, h = 0;
        SDL_GetCurrentRenderOutputSize(renderer, &w, &h);
        constexpr float glyph = SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE;
        SDL_SetRenderScale(renderer, scale, scale);
        SDL_RenderDebugText(renderer, (w / scale - SDL_strlen(text) * glyph) * 0.5f,
                            (h * 0.5f + dy) / scale - glyph * 0.5f, text);
    };
    while (status.load() != Status::Ready) {
        SDL_Event event;
        if (SDL_WaitEventTimeout(&event, 100) &&
            (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)) {
            LOG_INFO(Loader, "VR: closed while waiting for a headset");
            std::quick_exit(0);
        }
        if (renderer != nullptr) {
            SDL_SetRenderScale(renderer, 1.0f, 1.0f);
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            SDL_RenderClear(renderer);
            SDL_SetRenderDrawColor(renderer, 230, 220, 200, 255);
            line("Please continue in VR", 4.0f, -32.0f);
            SDL_SetRenderDrawColor(renderer, 140, 135, 125, 255);
            const auto state = status.load();
            const char* message = state == Status::Failed ? "OpenXR startup failed. See the game log."
                : state == Status::SettleMeta ? "Headset found. Starting in a moment..."
                                              : "Waiting for a headset...";
            line(message, 2.0f, 36.0f);
            SDL_RenderPresent(renderer);
        }
    }
    LOG_INFO(Loader, "VR: headset found; booting the game");
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}
} // Anonymous namespace

Emulator::Emulator() {
    // Initialize NT API functions, set high priority and disable WER
#ifdef _WIN32
    Common::NtApi::Initialize();
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    SetErrorMode(SetErrorMode(0) | SEM_NOGPFAULTERRORBOX);
    // need to init this in order for winsock2 to work
    WORD versionWanted = MAKEWORD(2, 2);
    WSADATA wsaData;
    WSAStartup(versionWanted, &wsaData);
#endif
    std::at_quick_exit([]() { Common::Singleton<Core::Emulator>::Instance()->Shutdown(); });
}

Emulator::~Emulator() {}

void Emulator::Shutdown() {
    static bool exit_done = false;
    static thread_local bool in_shutdown = false;
    if (in_shutdown) {
        return;
    }
    in_shutdown = true;
    std::scoped_lock l{exit_mutex};
    if (exit_done) {
        return;
    }
    Common::Log::Flush();
    if (controllers) {
        controllers->ResetLightbarColors();
        // need to give SDL time to do this before the runtime exits
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    }
    exit_done = true;
#ifdef _WIN32
    if (g_terminate_armed.load()) {
        LOG_INFO(Loader,
                 "VR exit: terminating the process (DLL detach skipped), {:.0f} ms after the close",
                 VR::Exit::MsSince(g_close_start));
        Common::Log::Flush();
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(g_terminate_code));
    }
#endif
}

s32 ReadCompiledSdkVersion(const std::string& guest_or_host_path) {
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    std::unique_ptr<Core::FileSys::IFile> handle;
    if (!guest_or_host_path.empty() && guest_or_host_path.front() == '/') {
        handle = mnt->Open(guest_or_host_path, /*writable=*/false);
    }

    Core::Loader::Elf elf;
    if (handle) {
        elf.Open(std::move(handle));
    } else {
        elf.Open(std::filesystem::path{guest_or_host_path});
    }

    if (!elf.IsElfFile()) {
        return 0;
    }
    const auto elf_pheader = elf.GetProgramHeader();
    auto i_procparam = std::find_if(elf_pheader.begin(), elf_pheader.end(), [](const auto& entry) {
        return entry.p_type == PT_SCE_PROCPARAM;
    });

    if (i_procparam != elf_pheader.end()) {
        Core::OrbisProcParam param{};
        elf.LoadSegment(u64(&param), i_procparam->p_offset, i_procparam->p_filesz);
        return param.sdk_version;
    }
    return 0;
}

std::map<s32, std::string> ExtractTrophies(std::string_view npbind_guest,
                                           std::string_view trophy_dir_guest) {
    std::map<s32, std::string> trophy_index_map{};

    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();

    NPBindFile npbind;
    const auto npbind_bytes = mnt->ReadFile(npbind_guest);
    if (!npbind_bytes || !npbind.Load(std::span<const u8>{*npbind_bytes})) {
        LOG_WARNING(Common_Filesystem, "Failed to load npbind.dat file");
        return trophy_index_map;
    }

    auto np_comm_ids = npbind.GetNpCommIds();
    if (np_comm_ids.empty()) {
        LOG_WARNING(Common_Filesystem, "No NPCommIDs in npbind.dat");
        return trophy_index_map;
    }
    auto& game_info = Common::ElfInfo::Instance();
    game_info.SetNpCommIds(np_comm_ids);

    if (!mnt->IsDirectory(trophy_dir_guest)) {
        LOG_WARNING(Common_Filesystem, "Game does not contain a trophy directory");
        return trophy_index_map;
    }

    auto dir = mnt->OpenDir(trophy_dir_guest);
    if (!dir) {
        return trophy_index_map;
    }

    const std::string pattern = "trophy";
    Core::FileSys::DirEntry entry;
    while (dir->Next(entry)) {
        if (entry.is_directory) {
            continue;
        }
        // Extension check: match TROPHY00.TRP as well as trophy00.trp.
        const std::string name_lower = Common::ToLower(entry.name);
        if (!name_lower.ends_with(".trp")) {
            continue;
        }
        const std::string stem = name_lower.substr(0, name_lower.size() - 4);
        if (!stem.starts_with(pattern)) {
            continue;
        }

        // Extract the number part
        const std::string num_str = stem.substr(pattern.length());
        s32 trophy_index;
        try {
            trophy_index = std::stoi(num_str);
        } catch (...) {
            continue;
        }

        if (static_cast<s32>(np_comm_ids.size()) <= trophy_index) {
            LOG_WARNING(Common_Filesystem, "Trophy index {} does not have a corresponding NPCommId",
                        trophy_index);
            continue;
        }

        const std::string np_comm_id = np_comm_ids[trophy_index];
        trophy_index_map[trophy_index] = np_comm_id;
        LOG_DEBUG(Loader, "Mapped trophy index {} to NPCommID: {}", trophy_index, np_comm_id);

        // Extract the actual trophies if they're not extracted yet.
        const auto& trophy_output_dir =
            Common::FS::GetUserPath(Common::FS::PathType::TrophyDir) / np_comm_id;
        if (!std::filesystem::exists(trophy_output_dir)) {
            const std::string entry_guest = std::string(trophy_dir_guest) + "/" + entry.name;
            std::filesystem::path trp_source;
            std::filesystem::path temp_extract;
            if (auto handle = mnt->Open(entry_guest, /*writable=*/false)) {
                if (auto host = handle->GetHostPath(); host.has_value()) {
                    trp_source = *host;
                } else {
                    // Archive-backed: dump bytes to a temp file for TRP.
                    if (auto bytes = mnt->ReadFile(entry_guest)) {
                        temp_extract = std::filesystem::temp_directory_path() /
                                       (np_comm_id + "_" + entry.name);
                        Common::FS::IOFile out(temp_extract, Common::FS::FileAccessMode::Create);
                        out.WriteRaw<u8>(bytes->data(), bytes->size());
                        out.Close();
                        trp_source = temp_extract;
                    }
                }
            }
            if (trp_source.empty()) {
                LOG_ERROR(Loader, "Couldn't read trophy file {}", entry.name);
                continue;
            }
            TRP trp;
            bool ok = trp.Extract(trp_source, np_comm_id, trophy_output_dir);
            if (!ok) {
                // if it's an update and doesn't contain trophies fallback to base
                const auto base_source = mnt->GetHostPath(
                    entry_guest, nullptr, Core::FileSys::MntPoints::HostPathType::Base);
                if (!base_source.empty() && base_source != trp_source &&
                    std::filesystem::is_regular_file(base_source)) {
                    LOG_WARNING(Loader, "Retrying trophy extraction with base game file {}",
                                base_source.string());
                    ok = trp.Extract(base_source, np_comm_id, trophy_output_dir);
                }
            }
            if (!temp_extract.empty()) {
                std::error_code ec;
                std::filesystem::remove(temp_extract, ec);
            }
            if (!ok) {
                LOG_ERROR(Loader, "Couldn't extract trophy file {}", entry.name);
                continue;
            }
        }

        // Move extracted trophy contents into each user's folder
        for (User user : UserSettings.GetUserManager().GetValidUsers()) {
            auto const user_trophy_file = EmulatorSettings.GetHomeDir() /
                                          std::to_string(user.user_id) / "trophy" /
                                          (np_comm_id + ".xml");
            if (!std::filesystem::exists(user_trophy_file)) {
                auto temp = user_trophy_file.parent_path();
                std::filesystem::create_directories(temp);
                std::error_code ec;
                const auto tropconf = trophy_output_dir / "Xml" / "TROPCONF.XML";
                std::filesystem::copy_file(tropconf, user_trophy_file, ec);
                if (ec) {
                    LOG_ERROR(Loader, "Failed to copy {} to {}: {}", tropconf.string(),
                              user_trophy_file.string(), ec.message());
                }
            }
        }
    }

    if (trophy_index_map.empty()) {
        LOG_WARNING(Common_Filesystem, "No usable trophy files found in {}", trophy_dir_guest);
    }

    return trophy_index_map;
}

void Emulator::Run(std::filesystem::path file, std::vector<std::string> args,
                   std::optional<std::filesystem::path> p_game_folder,
                   std::vector<std::pair<std::filesystem::path, std::string>> mounts,
                   std::vector<std::string> const& env_vars) {
    Common::SetCurrentThreadName("shadPS4:Main");
    if (waitForDebuggerBeforeRun) {
        Debugger::WaitForDebuggerAttach();
    }

    if (std::filesystem::is_directory(file)) {
        file /= "eboot.bin";
    }

    std::filesystem::path game_folder;

    // Archive detection.
    std::filesystem::path archive_path;
    std::filesystem::path archive_inner;
    {
        std::filesystem::path accum;
        bool found = false;
        for (const auto& comp : file) {
            if (!found) {
                accum /= comp;
                if (comp.extension() == ".zar") {
                    found = true;
                    archive_path = accum;
                }
            } else {
                archive_inner /= comp;
            }
        }
        // Only treat it as an archive if the .zar element is a real file.
        if (found && !std::filesystem::is_regular_file(archive_path)) {
            found = false;
        }
        if (found && archive_inner.empty()) {
            archive_inner = "eboot.bin";
        }
    }
    const bool from_archive = !archive_path.empty();

    const auto rebase_to_base_game = [](std::filesystem::path& folder) {
        if (const auto base = FileSys::BaseGameFromOverlay(folder)) {
            if (const auto resolved = FileSys::ResolveGameRoot(*base)) {
                LOG_INFO(Loader, "Launched from overlay {}, using base game {} as /app0",
                         folder.string(), resolved->string());
                folder = *resolved;
            } else {
                LOG_WARNING(Loader, "Launched from overlay {} but no base game was found",
                            folder.string());
            }
        }
    };

    const auto resolve_relative_path = [](const std::filesystem::path& path,
                                          const std::filesystem::path& base) {
        // WinFSP-backed mounts can reject canonical path queries while normal reads still work.
        std::error_code relative_error;
        auto relative_path = std::filesystem::relative(path, base, relative_error);
        if (relative_error) {
            LOG_WARNING(Common_Filesystem,
                        "Failed to canonicalize executable path {} relative to {}: {}. Falling "
                        "back to lexical path resolution.",
                        Common::FS::PathToUTF8String(path), Common::FS::PathToUTF8String(base),
                        relative_error.message());

            relative_path = path.lexically_relative(base);
        }
        return relative_path;
    };

    std::filesystem::path eboot_name;
    if (from_archive) {
        game_folder = archive_path;
        file = archive_path / archive_inner;
        eboot_name = archive_inner;
        rebase_to_base_game(game_folder);
    } else {
        if (p_game_folder.has_value()) {
            game_folder = p_game_folder.value();
            // For executables launched from an update, we need to use the update path as the root
            std::filesystem::path relative_root = game_folder;
            for (auto dir = file.parent_path(); dir.has_relative_path(); dir = dir.parent_path()) {
                const auto overlay_base = FileSys::BaseGameFromOverlay(dir);
                if (overlay_base &&
                    overlay_base->lexically_normal() == game_folder.lexically_normal()) {
                    // Found the update/mod root dir
                    relative_root = dir;
                    break;
                }
            }
            eboot_name = resolve_relative_path(file, relative_root);
        } else {
            game_folder = file.parent_path();
            eboot_name = resolve_relative_path(file, game_folder);
            rebase_to_base_game(game_folder);
        }
    }

    if (eboot_name.empty()) {
        LOG_ERROR(Common_Filesystem, "Failed to derive executable path {} relative to {}",
                  Common::FS::PathToUTF8String(file), Common::FS::PathToUTF8String(game_folder));
        return;
    }

    // Applications expect to be run from /app0 so mount the file's parent path as app0.
    auto* mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    mnt->Mount(game_folder, "/app0", true);
    // Certain games may use /hostapp as well such as CUSA001100
    mnt->Mount(game_folder, "/hostapp", true);

    // Load param.sfo details if it exists
    std::string id;
    std::string title;
    std::string app_version;
    u32 sdk_version;
    u32 fw_version;
    bool param_sfo_exists = false;
    Common::PSFAttributes psf_attributes{};

    if (auto psf_handle = mnt->Open("/app0/sce_sys/param.sfo", /*writable=*/false)) {
        std::vector<u8> psf_buf(psf_handle->Size());
        if (psf_handle->Read(psf_buf.data(), psf_buf.size()) == static_cast<s64>(psf_buf.size())) {
            auto* param_sfo = Common::Singleton<PSF>::Instance();
            ASSERT_MSG(param_sfo->Open(psf_buf), "Failed to open param.sfo");
            param_sfo_exists = true;

            const auto content_id = param_sfo->GetString("CONTENT_ID");
            const auto title_id = param_sfo->GetString("TITLE_ID");
            if (content_id.has_value() && !content_id->empty()) {
                id = std::string(*content_id, 7, 9);
            } else if (title_id.has_value()) {
                id = *title_id;
            }
            title = param_sfo->GetString("TITLE").value_or("Unknown title");
            fw_version = param_sfo->GetInteger("SYSTEM_VER").value_or(0x4700000);
            app_version = param_sfo->GetString("APP_VER").value_or("Unknown version");
            if (const auto raw_attributes = param_sfo->GetInteger("ATTRIBUTE")) {
                psf_attributes.raw = *raw_attributes;
            }

            // Extract sdk version from pubtool info.
            std::string_view pubtool_info =
                param_sfo->GetString("PUBTOOLINFO").value_or("Unknown value");
            u64 sdk_ver_offset = pubtool_info.find("sdk_ver");

            if (sdk_ver_offset == pubtool_info.npos) {
                // Default to using firmware version if SDK version is not found.
                sdk_version = fw_version;
            } else {
                // Increment offset to account for sdk_ver= part of string.
                sdk_ver_offset += 8;
                u64 sdk_ver_len = pubtool_info.find(",", sdk_ver_offset);
                if (sdk_ver_len == pubtool_info.npos) {
                    // If there's no more commas, this is likely the last entry of pubtool info.
                    // Use string length instead.
                    sdk_ver_len = pubtool_info.size();
                }
                sdk_ver_len -= sdk_ver_offset;
                std::string sdk_ver_string =
                    pubtool_info.substr(sdk_ver_offset, sdk_ver_len).data();
                // Number is stored in base 16.
                sdk_version = std::stoi(sdk_ver_string, nullptr, 16);
            }
        }
    }

    EmulatorSettings.Load(id);
    // Co-op with friends (a password in the launcher's Online tab): online for this run.
    // (Also the local service alone, no password: Chalice glyphs with no internet.)
    if (Libraries::Np::Friends::ServiceOn()) {
        EmulatorSettings.SetFriendsSession(true);
    }
    // Windows static guest red-zone protection
    WindowsGuestRedZoneProtection::SetActiveMode(
        EmulatorSettings.GetWindowsGuestRedZoneProtectionMode());
    // Switch to configured log
    Common::Log::Switch((!id.empty() && EmulatorSettings.IsLogSeparate()) ? id + ".log"
                                                                          : "shad_log.txt");
#ifdef _WIN32
    // Hybrid Intel CPUs: never on the efficiency cores because the window is in the background.
    const int unthrottled = Common::DisableProcessPowerThrottling();
    LOG_BENCHMARK_INFO(Core, "Power throttling (EcoQoS) opt-out: {}",
                       unthrottled == 2   ? "execution speed and timer resolution"
                       : unthrottled == 1 ? "execution speed (no timer control on this Windows)"
                                          : "not accepted by this Windows");
    // The runtime enforces this even when an existing profile contains Disabled.
    LOG_INFO(Core, "Windows guest red-zone protection: always enabled in this Bloodborne build "
                   "(existing Disabled settings are ignored)");
    if (WindowsGuestRedZoneProtection::IsStaticPatchingEnabled()) {
        LOG_INFO(Core,
                 "Windows guest red-zone static protection uses module EH metadata and cannot "
                 "cover code without function entries");
    }
#endif

    auto guest_eboot_path = "/app0/" + eboot_name.generic_string();

    auto& game_info = Common::ElfInfo::Instance();
    game_info.initialized = true;
    game_info.game_serial = id;
    game_info.title = title;
    game_info.app_ver = app_version;
    game_info.firmware_ver = fw_version & 0xFFF00000;
    game_info.raw_firmware_ver = fw_version;
    game_info.sdk_ver = ReadCompiledSdkVersion(guest_eboot_path);
    game_info.psf_attributes = psf_attributes;

    if (auto splash = mnt->ReadFile("/app0/sce_sys/pic1.png")) {
        game_info.splash_data = std::move(*splash);
    } else {
        LOG_INFO(Loader, "No splash image found at /app0/sce_sys/pic1.png");
    }

    game_info.game_folder = game_folder;

    ASSERT_MSG(mnt->Exists(guest_eboot_path), "Guest app's main executable {} does not exist",
               guest_eboot_path);

    LOG_INFO(Loader, "Starting shadps4 emulator v{} ", Common::g_version);
    LOG_INFO(Loader, "Revision {}", Common::g_scm_rev);
    LOG_INFO(Loader, "Branch {}", Common::g_scm_branch);
    LOG_INFO(Loader, "Description {}", Common::g_scm_desc);
    LOG_INFO(Loader, "Remote {}", Common::g_scm_remote_url);

    LOG_INFO(Config, "Game-specific config used: {}",
             EmulatorState::GetInstance()->IsGameSpecifigConfigUsed());

    LOG_INFO(Config, "General isNeo: {}", EmulatorSettings.IsNeo());
    LOG_INFO(Config, "General isDevKit: {}", EmulatorSettings.IsDevKit());
    LOG_INFO(Config, "General isConnectedToNetwork: {}", EmulatorSettings.IsConnectedToNetwork());
    LOG_INFO(Config, "General isShadNetEnabled: {}", EmulatorSettings.IsShadNetEnabled());
    LOG_INFO(Config, "Log sync: {}", EmulatorSettings.IsLogSync());
    LOG_INFO(Config, "Log skipDuplicate: {}", EmulatorSettings.IsLogSkipDuplicate());
#ifdef _WIN32
    LOG_INFO(Config, "Log type: {}", EmulatorSettings.GetLogType());
#endif
    LOG_INFO(Config, "GPU isNullGpu: {}", EmulatorSettings.IsNullGPU());
    LOG_INFO(Config, "GPU readbacksMode: {}", EmulatorSettings.GetReadbacksMode());
    LOG_INFO(Config, "GPU readbackLinearImages: {}",
             EmulatorSettings.IsReadbackLinearImagesEnabled());
    LOG_INFO(Config, "GPU directMemoryAccess: {}", EmulatorSettings.IsDirectMemoryAccessEnabled());
    LOG_INFO(Config, "GPU shouldDumpShaders: {}", EmulatorSettings.IsDumpShaders());
    LOG_INFO(Config, "GPU vblankFrequency: {}", EmulatorSettings.GetVblankFrequency());
    LOG_INFO(Config, "GPU shouldCopyGPUBuffers: {}", EmulatorSettings.IsCopyGpuBuffers());
    LOG_INFO(Config, "Vulkan gpuId: {}", EmulatorSettings.GetGpuId());
    LOG_INFO(Config, "Vulkan vkValidation: {}", EmulatorSettings.IsVkValidationEnabled());
    LOG_INFO(Config, "Vulkan vkValidationCore: {}", EmulatorSettings.IsVkValidationCoreEnabled());
    LOG_INFO(Config, "Vulkan vkValidationSync: {}", EmulatorSettings.IsVkValidationSyncEnabled());
    LOG_INFO(Config, "Vulkan vkValidationGpu: {}", EmulatorSettings.IsVkValidationGpuEnabled());
    LOG_INFO(Config, "Vulkan crashDiagnostics: {}", EmulatorSettings.IsVkCrashDiagnosticEnabled());
    LOG_INFO(Config, "Vulkan hostMarkers: {}", EmulatorSettings.IsVkHostMarkersEnabled());
    LOG_INFO(Config, "Vulkan guestMarkers: {}", EmulatorSettings.IsVkGuestMarkersEnabled());
    LOG_INFO(Config, "Vulkan rdocEnable: {}", EmulatorSettings.IsRenderdocEnabled());
    LOG_INFO(Config, "Vulkan PipelineCacheEnabled: {}", EmulatorSettings.IsPipelineCacheEnabled());
    LOG_INFO(Config, "Vulkan PipelineCacheArchived: {}",
             EmulatorSettings.IsPipelineCacheArchived());

    hwinfo::Memory ram;
    hwinfo::OS os;
    const auto cpus = hwinfo::getAllCPUs();
    std::string cpu_model = cpus.empty() ? std::string{"unknown"} : cpus.front().modelName();
    for (const auto& cpu : cpus) {
        LOG_INFO(Config, "CPU Model: {}", cpu.modelName());
        LOG_INFO(Config, "CPU Physical Cores: {}, Logical Cores: {}", cpu.numPhysicalCores(),
                 cpu.numLogicalCores());
    }
    LOG_INFO(Config, "Total RAM: {} GB", std::round(ram.total_Bytes() / pow(1024, 3)));
    LOG_INFO(Config, "Operating System: {}", os.name());

    if (param_sfo_exists) {
        LOG_INFO(Loader, "Game id: {} Title: {}", id, title);
        LOG_INFO(Loader, "Fw: {:#x} App Version: {}", fw_version, app_version);
        LOG_INFO(Loader, "param.sfo SDK version: {:#x}", sdk_version);
        LOG_INFO(Loader, "eboot SDK version: {:#x}", game_info.sdk_ver);
        LOG_INFO(Loader, "PSVR Supported: {}", (bool)psf_attributes.support_ps_vr.Value());
        LOG_INFO(Loader, "PSVR Required: {}", (bool)psf_attributes.require_ps_vr.Value());
        // The game, kept in every build (render-diagnostics.txt and the crash reports): its id,
        // version (an update's when one is mounted over it), The Old Hunters, the folders beside.
        try {
            const auto sfo_title = Common::Singleton<PSF>::Instance()->GetString("TITLE_ID");
            const std::string title_id = sfo_title ? std::string(*sfo_title) : id;
            const auto beside = [&](std::string_view suffix) {
                std::error_code ec;
                auto path = game_folder;
                path += std::string(suffix);
                return std::filesystem::exists(path, ec);
            };
            const char* update = beside("-UPDATE") ? "-UPDATE" : beside("-patch") ? "-patch" : "none";
            const bool old_hunters = Common::Addons::HasOldHunters(
                title_id, Common::Addons::Scan(EmulatorSettings.GetAddonInstallDir(), title_id));
            // The game's SSE4a instructions run as substitutes on a CPU without it (every Intel
            // one; core/cpu_patches.cpp), patched in memory as its code loads.
            const bool sse4a = Xbyak::util::Cpu{}.has(Xbyak::util::Cpu::tSSE4a);
            Common::RenderDiagnostic::SetGame(fmt::format(
                "Game: {} (TITLE_ID {}) version {} \"{}\", fw {:#x}, sdk {:#x} (eboot {:#x}), The "
                "Old Hunters {}, update folder {}, mods folder {}, from {}; CPU {} (SSE4a {})",
                id, title_id, app_version, title, fw_version, sdk_version, game_info.sdk_ver,
                old_hunters ? "yes" : "no", update, beside("-mods") ? "yes" : "no",
                from_archive ? "an archive" : "a folder", cpu_model,
                sse4a ? "native" : "substituted"));
        } catch (...) {
            Common::RenderDiagnostic::SetGame(fmt::format("Game: {} version {}", id, app_version));
        }
    }
    if (!args.empty()) {
        const auto argc = std::min<size_t>(args.size(), 32);
        for (auto i = 0; i < argc; i++) {
            LOG_INFO(Loader, "Game argument {}: {}", i, args[i]);
        }
        if (args.size() > 32) {
            LOG_ERROR(Loader, "Too many game arguments, only passing the first 32");
        }
    } else {
        args.insert(args.begin(), guest_eboot_path);
    }

    const auto mods_folder = FileSys::OverlayPath(game_folder, "-mods");

    if (std::filesystem::exists(mods_folder) && !std::filesystem::is_empty(mods_folder)) {
        LOG_INFO(Loader, "Files found in game mods folder");
    }

    // Create stdin/stdout/stderr
    Common::Singleton<FileSys::HandleTable>::Instance()->CreateStdHandles();

    // GPU Tweak III's OSD layer stays out of every Vulkan instance, DLSS's early one below too
    // (it loaded the layer before CreateInstance's guard ran, 2026-11-11).
    Vulkan::KeepOverlayLayersOut();
    // NVIDIA binary import needs host VA before the guest claims its address ranges.
    if (VR::IsEnabled()) Vulkan::VrDlssRuntime::Get().PrepareDriverAddressSpace();

    // Initialize components
    memory = Core::Memory::Instance();
    controllers = Common::Singleton<Input::GameControllers>::Instance();
    linker = Common::Singleton<Core::Linker>::Instance();

    // Load renderdoc module
    VideoCore::LoadRenderDoc();

    // Initialize patcher
    if (!id.empty()) {
        MemoryPatcher::g_game_serial = id;
    }

    // Extract and load trophies.
    game_info.trophy_index_map =
        ExtractTrophies("/app0/sce_sys/npbind.dat", "/app0/sce_sys/trophy");

    const std::string window_title = Common::g_application_title;
    if (Vulkan::OpenXRPresenter::IsRequested()) {
        WaitForHeadset(window_title, EmulatorSettings.GetWindowWidth(),
                       EmulatorSettings.GetWindowHeight());
    }
    window = std::make_unique<Frontend::WindowSDL>(EmulatorSettings.GetWindowWidth(),
                                                   EmulatorSettings.GetWindowHeight(), controllers,
                                                   window_title);

    g_window = window.get();

    if (auto icon = mnt->ReadFile("/app0/sce_sys/icon0.png")) {
        window->SetIcon(*icon);
    } else {
        window->SetIcon({});
    }

    const auto& mount_data_dir = Common::FS::GetUserPath(Common::FS::PathType::GameDataDir);
    mnt->Mount(mount_data_dir, "/data");

    // Mounting temp folders
    const auto& mount_temp_dir = Common::FS::GetUserPath(Common::FS::PathType::TempDataDir) / id;
    if (std::filesystem::exists(mount_temp_dir)) {
        // Temp folder should be cleared on each boot.
        std::filesystem::remove_all(mount_temp_dir);
    }
    std::filesystem::create_directory(mount_temp_dir);
    mnt->Mount(mount_temp_dir, "/temp0");
    mnt->Mount(mount_temp_dir, "/temp");

    const auto& mount_download_dir =
        Common::FS::GetUserPath(Common::FS::PathType::DownloadDir) / id;
    if (!std::filesystem::exists(mount_download_dir)) {
        std::filesystem::create_directory(mount_download_dir);
    }
    mnt->Mount(mount_download_dir, "/download0");

    const auto& mount_captures_dir = Common::FS::GetUserPath(Common::FS::PathType::CapturesDir);
    if (!std::filesystem::exists(mount_captures_dir)) {
        std::filesystem::create_directory(mount_captures_dir);
    }
    VideoCore::SetOutputDir(mount_captures_dir, id);

    // Mount system fonts
    const auto& fonts_dir = EmulatorSettings.GetFontsDir();
    if (!std::filesystem::exists(fonts_dir)) {
        std::filesystem::create_directory(fonts_dir);
    }

    // Fonts are mounted into the sandboxed system directory, construct the appropriate path.
    const char* sandbox_root = Libraries::Kernel::sceKernelGetFsSandboxRandomWord();
    std::string guest_font_dir = "/";
    guest_font_dir.append(sandbox_root).append("/common/font");
    const auto& host_font_dir = fonts_dir / "font";
    if (!std::filesystem::exists(host_font_dir)) {
        std::filesystem::create_directory(host_font_dir);
    }
    mnt->Mount(host_font_dir, guest_font_dir);

    // There is a second font directory, mount that too.
    guest_font_dir.append("2");
    const auto& host_font2_dir = fonts_dir / "font2";
    if (!std::filesystem::exists(host_font2_dir)) {
        std::filesystem::create_directory(host_font2_dir);
    }
    mnt->Mount(host_font2_dir, guest_font_dir);

    for (auto const& mount_pair : mounts) {
        LOG_INFO(Loader, "Mounting {} to {}", mount_pair.first.string(), mount_pair.second);
        mnt->Mount(mount_pair.first, mount_pair.second);
    }

    if (std::filesystem::is_empty(host_font_dir) || std::filesystem::is_empty(host_font2_dir)) {
        LOG_WARNING(Loader, "No dumped system fonts, expect missing text or instability");
    }

    auto env_max = std::min<u64>(env_vars.size(), 63);
    for (int i = 0; i < env_max; i++) {
        LOG_INFO(Loader, "Env {:02}: {}", i, env_vars[i]);
        Libraries::Kernel::g_environment[i] = env_vars[i].c_str();
    }
    Libraries::Kernel::g_environment[env_max] = nullptr;

    // Initialize kernel and library facilities.
    Libraries::InitHLELibs(&linker->GetHLESymbols());

    // A failed VR restore must be settled before either flat or VR play reads the save.
    const auto* save_user = UserManagement.GetUserByPlayerIndex(1);
    if (!VR::SoftSave::RecoverBeforeStartup(EmulatorSettings.GetHomeDir(),
                                            save_user ? save_user->user_id : -1,
                                            Libraries::SaveData::DefaultSaveTitle()))
        std::quick_exit(VR::SoftSave::RecoveryExitCode);

    // Load the module with the linker.
    if (linker->LoadModule(guest_eboot_path) == -1) {
        LOG_CRITICAL(Loader, "Failed to load game's eboot.bin: {}", guest_eboot_path);
        std::quick_exit(0);
    }

#ifdef ENABLE_DISCORD_RPC
    // Discord RPC
    if (EmulatorSettings.IsDiscordRPCEnabled()) {
        auto* rpc = Common::Singleton<DiscordRPCHandler::RPC>::Instance();
        if (rpc->getRPCEnabled() == false) {
            rpc->init();
        }
        rpc->setStatusPlaying(game_info.title, id);
    }
#endif

    if (!id.empty()) {
        start_time = std::chrono::steady_clock::now();

        play_time_thread = std::jthread([this, id](std::stop_token stop) {
            while (Common::StoppableTimedWait(stop, std::chrono::seconds(60))) {
                UpdatePlayTime(id);
            }
        });
    }

    linker->Execute(args);

    window->InitTimers();
    while (window->IsOpen()) {
        window->WaitEvent();
        if (recovery_exit.load(std::memory_order_acquire))
            break;
        if (VR::Graphics::restart_requested.exchange(false, std::memory_order_acquire)) {
            const auto refuse = [](const char* why) {
                VR::Graphics::restart_failure.store(why, std::memory_order_release);
                LOG_WARNING(Loader, "VR graphics restart cancelled: {}", why);
            };
            if (launch_arguments.empty()) {
                refuse("Cannot restore this launch configuration. Settings saved; restart manually.");
                continue;
            }
            if (!VR::SaveGraphicsForRestart()) {
                refuse("Settings could not be saved. Restart cancelled; please try again.");
                continue;
            }
            auto* files = Common::Singleton<Core::FileSys::HandleTable>::Instance();
            const auto saved = VR::Exit::WaitWhile(
                [files] { return files->CountOpen("/savedata") > 0; },
                std::chrono::milliseconds{2000});
            if (!saved.done) {
                refuse("The game is still saving. Restart cancelled; please try again.");
                continue;
            }
            graphics_restart = true;
            break;
        }
    }

    EndAfterClose(id);
}

// The window closed: its own close, or the headset's exit (OpenXR CheckSessionExit pushed the
// quit: Quit in the headset's menu, EXITING). core/vr/exit_sequence.h: the 2026-10-09 log
// had the play time and the shader cache written and then a process that never ended (stuck in
// quick_exit's end - its handlers or ExitProcess - with the OpenXR session still alive).
void Emulator::EndAfterClose(const std::string& serial) {
    using namespace std::chrono_literals;
    g_close_start = VR::Exit::Clock::now();
    const int exit_code = recovery_exit.load(std::memory_order_acquire)
                              ? VR::SoftSave::RecoveryExitCode : 0;
    const auto& vs = VR::GetSettings();
    const auto teardown_budget = std::chrono::milliseconds{std::lround(vs.xr_exit_teardown_ms)};
#ifdef _WIN32
    // The whole close, generously (the play time, the shader cache, the teardown, a save, the
    // handlers: normally ~0.1 s); re-armed shorter before the handlers.
    if (vs.xr_exit_terminate) {
        g_terminate_code = exit_code;
        ArmExitWatchdog(10000ms + teardown_budget + 2000ms);
    }
#endif
    const s64 quit_ns = VR::Exit::QuitRequestedNs().load();
    if (quit_ns != 0) {
        LOG_INFO(Loader, "VR exit: the window closes {:.0f} ms after the headset's exit",
                 static_cast<double>(VR::Exit::NowNs() - quit_ns) * 1e-6);
    } else {
        LOG_INFO(Loader, "VR exit: the window was closed");
    }
    // The minute timer first, so the two never update the play time at once (upstream #5142).
    play_time_thread.request_stop();
    if (play_time_thread.joinable()) {
        play_time_thread.join();
    }
    UpdatePlayTime(serial);
    Storage::DataBase::Instance().Close();

    // 1. A save the game is writing finishes (its files open on /savedata*; the game writes them
    // on its own threads, open-write-close in a few ms), first: nothing of the teardown below can
    // cut it (it holds the GPU's submit lock to the end; a runtime could fault in it).
    auto* handles = Common::Singleton<Core::FileSys::HandleTable>::Instance();
    if (const int open = handles->CountOpen("/savedata"); open > 0) {
        const auto w =
            VR::Exit::WaitWhile([handles] { return handles->CountOpen("/savedata") > 0; }, 2000ms);
        LOG_INFO(Loader, "VR exit: {} save file(s) were open: {} after {:.0f} ms", open,
                 w.done ? "all closed" : "still open, ending anyway", w.ms);
    }

    // 2. OpenXR ended in order (renderer_vulkan/openxr_presenter.cpp TeardownForExit), on its own
    // thread: a runtime that hangs is left behind.
    if (VR::Exit::HasTeardown()) {
        if (teardown_budget.count() <= 0) {
            LOG_INFO(Loader, "VR exit: OpenXR left as it is (xr_exit_teardown_ms=0)");
        } else if (const auto r = VR::Exit::RunTeardown(teardown_budget); !r.done) {
            LOG_WARNING(Loader,
                        "VR exit: the OpenXR teardown still running after {:.0f} ms: ending "
                        "without it",
                        r.ms);
        }
    }

    if (graphics_restart && !exit_code) {
        Libraries::SaveData::Backup::StopThread();
        Relaunch(VR::Graphics::RestartArguments(launch_arguments));
    }

    // 3. quick_exit's handlers (the save backup thread, the ImGui ini, the log), then on Windows
    // TerminateProcess at the end of Shutdown; the watchdog ends the process if they hang.
#ifdef _WIN32
    if (vs.xr_exit_terminate) {
        g_terminate_armed = true;
        ArmExitWatchdog(3000ms);
    }
    const char* end =
        vs.xr_exit_terminate ? "TerminateProcess" : "ExitProcess (xr_exit_terminate=0)";
#else
    const char* end = "the process's exit";
#endif
    LOG_INFO(Loader, "VR exit: {:.0f} ms after the close: quick_exit's handlers, then {}",
             VR::Exit::MsSince(g_close_start), end);
    if (std::getenv("VR_EXIT_TEST_HANG") != nullptr) {
        // Test (mock runs): a quick_exit handler that never returns; the watchdog must end it.
        LOG_INFO(Loader, "VR exit: VR_EXIT_TEST_HANG: hanging here, as a stuck handler would");
        Common::Log::Flush();
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds{1});
        }
    }
    std::quick_exit(exit_code);
}

void Emulator::Restart(std::filesystem::path eboot_path,
                       const std::vector<std::string>& guest_args) {
    std::vector<std::string> args;

    auto& game_info = Common::ElfInfo::Instance();
    const auto& game_folder = game_info.GetGameFolder();
    const bool from_archive =
        std::filesystem::is_regular_file(game_folder) && game_folder.extension() == ".zar";

    args.push_back("--log-append");

    if (from_archive) {
        // Archive-backed base game: relaunch by pointing --game at the
        // .zar itself. Run() re-detects the extension and re-mounts it.
        std::filesystem::path relaunch = game_folder;
        std::string guest = Common::FS::PathToUTF8String(eboot_path);
        for (const std::string_view prefix : {"/app0/", "/hostapp/"}) {
            if (guest.starts_with(prefix)) {
                guest.erase(0, prefix.size());
                break;
            }
        }
        if (!guest.empty() && guest != "eboot.bin") {
            relaunch /= guest;
        }

        args.push_back("--game");
        args.push_back(Common::FS::PathToUTF8String(relaunch));
    } else {
        auto mnt = Common::Singleton<Core::FileSys::MntPoints>::Instance();
        auto game_path = mnt->GetHostPath("/app0");

        args.push_back("--game");
        args.push_back(Common::FS::PathToUTF8String(eboot_path));

        args.push_back("--override-root");
        args.push_back(Common::FS::PathToUTF8String(game_path));
    }

    if (FileSys::MntPoints::ignore_game_patches) {
        args.push_back("--ignore-game-patch");
    }

    if (!MemoryPatcher::patch_file.empty()) {
        args.push_back("--patch");
        args.push_back(MemoryPatcher::patch_file);
    }

    if (waitForDebuggerBeforeRun) {
        args.push_back("--wait-for-debugger");
    }

    if (guest_args.size() > 0) {
        args.push_back("--");
        for (const auto& arg : guest_args) {
            args.push_back(arg);
        }
    }

    Libraries::SaveData::Backup::StopThread();
    Relaunch(std::move(args));
}

[[noreturn]] void Emulator::Relaunch(std::vector<std::string> args) {
    const auto guest_args = std::find(args.begin(), args.end(), "--");
    args.insert(guest_args, {"--wait-for-pid", std::to_string(Debugger::GetCurrentPid())});

    LOG_INFO(Common, "Relaunching the emulator with args: {}", fmt::join(args, " "));
    Common::Log::Shutdown();

    auto& ipc = IPC::Instance();

    if (ipc.IsEnabled()) {
        ipc.SendRestart(args);
        while (true) {
            std::this_thread::sleep_for(std::chrono::minutes(1));
        }
    }
#if defined(_WIN32)
    std::wstring cmdline;
    // Emulator executable
    const auto executable = Common::UTF8ToUTF16W(executableName);
    cmdline += L"\"";
    cmdline += executable;
    cmdline += L"\"";
    for (const auto& arg : args) {
        cmdline += L" \"";
        cmdline += Common::UTF8ToUTF16W(arg);
        cmdline += L"\"";
    }
    cmdline += L'\0';

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    bool success = CreateProcessW(executable.c_str(), cmdline.data(), nullptr, nullptr, TRUE, 0,
                                  nullptr, nullptr, &si, &pi);

    if (!success) {
        std::cerr << "Failed to restart game: {}" << GetLastError() << std::endl;
        std::quick_exit(1);
    }

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
#elif defined(__APPLE__) || defined(__linux__) || defined(__FreeBSD__)
    std::vector<char*> argv;

    // Emulator executable
    argv.push_back(const_cast<char*>(executableName));

    for (const auto& arg : args) {
        argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);

#ifdef __linux__
    // This process exits after fork. Don't pass the renderer's affinity to the new game.
    Linux::ReleaseThisThread();
#endif
    pid_t pid = fork();
    if (pid == 0) {
        // Child process - execute the new instance
        execvp(executableName, argv.data());
        std::cerr << "Failed to restart game: execvp failed" << std::endl;
        std::quick_exit(1);
    } else if (pid < 0) {
        std::cerr << "Failed to restart game: fork failed" << std::endl;
        std::quick_exit(1);
    }
#else
#error "Unsupported platform"
#endif

    std::quick_exit(0);
}

void Emulator::UpdatePlayTime(const std::string& serial) {
    if (serial.empty() || start_time == std::chrono::steady_clock::time_point{}) {
        return;
    }

    const auto user_dir = Common::FS::GetUserPath(Common::FS::PathType::UserDir);
    const auto filePath = (user_dir / "play_time.txt").string();

    std::ifstream in(filePath);
    if (!in && !std::ofstream(filePath)) {
        LOG_INFO(Loader, "Error opening play_time.txt");
        return;
    }

    const auto end_time = std::chrono::steady_clock::now();
    const auto duration = std::chrono::duration_cast<std::chrono::seconds>(end_time - start_time);
    start_time = end_time;
    const int total_seconds = static_cast<int>(duration.count());

    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        lines.push_back(line);
    }
    in.close();

    int accumulated_seconds = 0;
    bool found = false;

    for (const auto& l : lines) {
        std::istringstream iss(l);
        std::string s, time_str;
        if (iss >> s >> time_str && s == serial) {
            int h, m, s_;
            char c1, c2;
            std::istringstream ts(time_str);
            if (ts >> h >> c1 >> m >> c2 >> s_ && c1 == ':' && c2 == ':') {
                accumulated_seconds = h * 3600 + m * 60 + s_;
                found = true;
                break;
            }
        }
    }

    accumulated_seconds += total_seconds;
    int hours = accumulated_seconds / 3600;
    int minutes = (accumulated_seconds % 3600) / 60;
    int seconds = accumulated_seconds % 60;

    std::string playTimeSaved = fmt::format("{:d}:{:02d}:{:02d}", hours, minutes, seconds);

    const std::time_t last_time_played = std::time(nullptr);

    std::ofstream outfile(filePath, std::ios::trunc);
    bool lineUpdated = false;
    for (const auto& l : lines) {
        std::istringstream iss(l);
        std::string s;
        if (iss >> s && s == serial) {
            outfile << fmt::format("{} {} {}\n", serial, playTimeSaved, last_time_played);
            lineUpdated = true;
        } else {
            outfile << l << "\n";
        }
    }

    if (!lineUpdated) {
        outfile << fmt::format("{} {} {}\n", serial, playTimeSaved, last_time_played);
    }

    LOG_INFO(Loader, "Playing time for {}: {} {}", serial, playTimeSaved, last_time_played);
}

} // namespace Core
